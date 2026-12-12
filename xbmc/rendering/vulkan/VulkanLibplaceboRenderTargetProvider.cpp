#include "VulkanLibplaceboRenderTargetProvider.h"

#include <limits>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
using namespace KODI::VIDEO::LIBPLACEBO;
namespace
{
std::optional<VkFormat> ToVulkanTargetFormat(LibplaceboRenderTargetFormat format) noexcept
{
  switch (format)
  {
    case LibplaceboRenderTargetFormat::FLOAT_RGBA_16:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case LibplaceboRenderTargetFormat::UNORM_RGBA_16:
      return VK_FORMAT_R16G16B16A16_UNORM;
    case LibplaceboRenderTargetFormat::UNORM_A2B10G10R10:
      return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case LibplaceboRenderTargetFormat::UNORM_RGBA_8:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case LibplaceboRenderTargetFormat::UNORM_BGRA_8:
      return VK_FORMAT_B8G8R8A8_UNORM;
    case LibplaceboRenderTargetFormat::NONE:
      return std::nullopt;
  }
  return std::nullopt;
}
} // namespace

void CVulkanLibplaceboRenderTargetPhysicalResource::Destroy(pl_tex& texture) noexcept
{
  if (texture && m_api.destroyTexture)
    m_api.destroyTexture(m_gpu, &texture);
  if (!texture)
  {
    m_texture = nullptr;
    m_image.reset();
  }
}

bool CVulkanLibplaceboRenderTargetPhysicalResource::ReleaseToLibplacebo(
    const GraphicsExecutionContextIdentity& identity,
    uint64_t targetGeneration,
    uint64_t imageGeneration) noexcept
{
  if (!m_image || m_texture == nullptr || identity != ExecutionContext() ||
      targetGeneration != m_targetGeneration || imageGeneration != ImageGeneration() ||
      m_ownership != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD || m_api.release == nullptr)
    return false;

  pl_vulkan_release_params params{};
  params.tex = m_texture;
  params.layout = m_image->Layout();
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  params.semaphore = {VK_NULL_HANDLE, 0};
  m_api.release(m_gpu, &params);
  m_ownership = VulkanLibplaceboPhysicalOwnership::LIBPLACEBO_HELD;
  return true;
}

bool CVulkanLibplaceboRenderTargetPhysicalResource::HoldFromLibplacebo(
    const GraphicsExecutionContextIdentity& identity,
    uint64_t targetGeneration,
    uint64_t imageGeneration,
    VkSemaphore semaphore,
    uint64_t semaphoreValue,
    VkImageLayout& outLayout) noexcept
{
  if (!m_image || m_texture == nullptr || identity != ExecutionContext() ||
      targetGeneration != m_targetGeneration || imageGeneration != ImageGeneration() ||
      m_ownership != VulkanLibplaceboPhysicalOwnership::LIBPLACEBO_HELD ||
      semaphore == VK_NULL_HANDLE || semaphoreValue == 0 || m_api.hold == nullptr)
    return false;

  VkImageLayout layout{};
  pl_vulkan_hold_params params{};
  params.tex = m_texture;
  params.out_layout = &layout;
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  params.semaphore = {semaphore, semaphoreValue};
  if (!m_api.hold(m_gpu, &params))
  {
    m_ownership = VulkanLibplaceboPhysicalOwnership::CONTAINED;
    return false;
  }
  m_image->CommitCompletedLayout(m_image->Layout(), layout);
  outLayout = layout;
  m_ownership = VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION;
  return true;
}

void CVulkanLibplaceboRenderTargetPhysicalResource::MarkCompletion() noexcept
{
  if (m_ownership == VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION)
    m_ownership = VulkanLibplaceboPhysicalOwnership::NATIVE_HELD;
}

VkImage CVulkanLibplaceboRenderTargetPhysicalResource::ImageHandle() const noexcept
{
  return m_image ? m_image->Image() : VK_NULL_HANDLE;
}

VkImageView CVulkanLibplaceboRenderTargetPhysicalResource::ImageView() const noexcept
{
  return m_image ? m_image->View() : VK_NULL_HANDLE;
}

VkFormat CVulkanLibplaceboRenderTargetPhysicalResource::Format() const noexcept
{
  return m_image ? m_image->Format() : VK_FORMAT_UNDEFINED;
}

VkExtent2D CVulkanLibplaceboRenderTargetPhysicalResource::Extent() const noexcept
{
  return m_image ? m_image->Extent() : VkExtent2D{};
}

uint64_t CVulkanLibplaceboRenderTargetPhysicalResource::ImageGeneration() const noexcept
{
  return m_image ? m_image->Generation() : 0;
}

LibplaceboRenderTargetAdmission CVulkanLibplaceboRenderTargetProvider::CanProvide(
    const LibplaceboBackendSnapshot& backend,
    const LibplaceboRenderTargetRequest& request) const
{
  if (!request.IsStructurallyValid())
    return LibplaceboRenderTargetAdmission::INVALID_DESCRIPTOR;
  if (!backend.IsReady() || !m_device || !m_api.wrap || !m_api.destroyTexture)
    return LibplaceboRenderTargetAdmission::UNAVAILABLE;
  if (backend.executionContext.backendType != GraphicsBackendType::VULKAN ||
      backend.executionContext != request.executionContext ||
      backend.executionContext != m_device->ExecutionContext())
    return LibplaceboRenderTargetAdmission::STALE_CONTEXT;
  if (backend.executionDomain.kind != LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE)
    return LibplaceboRenderTargetAdmission::UNSUPPORTED_CONTEXT;
  if (!ToVulkanTargetFormat(request.format))
    return LibplaceboRenderTargetAdmission::UNSUPPORTED_FORMAT;
  return LibplaceboRenderTargetAdmission::ACCEPTED;
}

LibplaceboRenderTargetResult CVulkanLibplaceboRenderTargetProvider::Create(
    const LibplaceboBackendSnapshot& backend,
    const LibplaceboRenderTargetRequest& request)
{
  const auto admission = CanProvide(backend, request);
  if (admission != LibplaceboRenderTargetAdmission::ACCEPTED)
  {
    switch (admission)
    {
      case LibplaceboRenderTargetAdmission::INVALID_DESCRIPTOR:
        return {LibplaceboRenderTargetStatus::INVALID_STATE, {}};
      case LibplaceboRenderTargetAdmission::UNSUPPORTED_FORMAT:
        return {LibplaceboRenderTargetStatus::UNSUPPORTED, {}};
      case LibplaceboRenderTargetAdmission::UNSUPPORTED_CONTEXT:
        return {LibplaceboRenderTargetStatus::UNSUPPORTED, {}};
      case LibplaceboRenderTargetAdmission::STALE_CONTEXT:
        return {LibplaceboRenderTargetStatus::STALE_CONTEXT, {}};
      case LibplaceboRenderTargetAdmission::UNAVAILABLE:
      case LibplaceboRenderTargetAdmission::ACCEPTED:
        return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};
    }
  }
  const auto format = ToVulkanTargetFormat(request.format);
  if (!format)
    return {LibplaceboRenderTargetStatus::UNSUPPORTED, {}};
  if (m_lastTargetGeneration == std::numeric_limits<uint64_t>::max())
    return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};

  const auto targetGeneration = ++m_lastTargetGeneration;
  const auto identity = LibplaceboRenderTargetIdentity{request.executionContext, targetGeneration};
  auto image = CreateVulkanOwnedImage(
      m_api.imageApi, m_device->PhysicalDevice(), m_device->Get(),
      {request.executionContext, *format,
       {request.width, request.height},
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT});
  if (!image.image)
    return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};

  pl_vulkan_wrap_params params{};
  params.image = image.image->Image();
  params.width = static_cast<int>(request.width);
  params.height = static_cast<int>(request.height);
  params.format = *format;
  params.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  pl_tex texture = m_api.wrap(backend.gpu, &params);
  if (!texture)
    return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};
  if (!IsLibplaceboRenderTargetTextureCompatible(request.format, texture))
  {
    m_api.destroyTexture(backend.gpu, &texture);
    return {LibplaceboRenderTargetStatus::UNSUPPORTED, {}};
  }

  auto physical = std::make_unique<CVulkanLibplaceboRenderTargetPhysicalResource>(
      backend.gpu, texture, std::move(image.image), targetGeneration, m_api);
  LibplaceboRenderTargetDescriptor descriptor{identity, request.width, request.height,
                                              request.format};
  return {LibplaceboRenderTargetStatus::SUCCESS,
          std::unique_ptr<LibplaceboRenderTargetResource>(
              new LibplaceboRenderTargetResource(std::move(descriptor), texture,
                                                 std::move(physical)))};
}

LibplaceboRenderTargetStatus CVulkanLibplaceboRenderTargetProvider::Retire(
    LibplaceboRenderTargetResource& target, const LibplaceboBackendSnapshot& backend) const
{
  const auto request = target.RequestRetirement();
  if (request != LibplaceboRenderTargetStatus::SUCCESS &&
      request != LibplaceboRenderTargetStatus::PENDING_BORROW)
    return request;
  return target.Retire(backend, m_api.destroyTexture);
}

CVulkanLibplaceboRenderTargetPhysicalResource*
GetVulkanLibplaceboRenderTargetPhysicalResource(LibplaceboRenderTargetResource& target) noexcept
{
  return dynamic_cast<CVulkanLibplaceboRenderTargetPhysicalResource*>(target.PhysicalResource());
}

const CVulkanLibplaceboRenderTargetPhysicalResource*
GetVulkanLibplaceboRenderTargetPhysicalResource(
    const LibplaceboRenderTargetResource& target) noexcept
{
  return dynamic_cast<const CVulkanLibplaceboRenderTargetPhysicalResource*>(
      target.PhysicalResource());
}
} // namespace KODI::RENDERING::VULKAN

#pragma once

#include "VulkanDevice.h"
#include "VulkanOwnedImage.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"

#include <memory>

#include <libplacebo/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
struct VulkanLibplaceboRenderTargetApi
{
  VulkanOwnedImageNativeApi imageApi{};
  pl_tex (*wrap)(pl_gpu, const pl_vulkan_wrap_params*){pl_vulkan_wrap};
  void (*destroyTexture)(pl_gpu, pl_tex*){pl_tex_destroy};
  void (*release)(pl_gpu, const pl_vulkan_release_params*){pl_vulkan_release_ex};
  bool (*hold)(pl_gpu, const pl_vulkan_hold_params*){pl_vulkan_hold_ex};
  VkSemaphore (*createSemaphore)(pl_gpu, const pl_vulkan_sem_params*){pl_vulkan_sem_create};
  void (*destroySemaphore)(pl_gpu, VkSemaphore*){pl_vulkan_sem_destroy};
};

enum class VulkanLibplaceboPhysicalOwnership
{
  NATIVE_HELD,
  LIBPLACEBO_HELD,
  NATIVE_HELD_PENDING_COMPLETION,
  CONTAINED,
};

class CVulkanLibplaceboRenderTargetPhysicalResource final
  : public KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetPhysicalResource
{
public:
  CVulkanLibplaceboRenderTargetPhysicalResource(
      pl_gpu gpu, pl_tex texture, std::unique_ptr<VulkanOwnedImage> image,
      uint64_t targetGeneration, VulkanLibplaceboRenderTargetApi api) noexcept
    : m_gpu(gpu), m_image(std::move(image)), m_targetGeneration(targetGeneration), m_texture(texture),
      m_api(api)
  {
  }

  void Destroy(pl_tex& texture) noexcept override;

  [[nodiscard]] const VulkanOwnedImage* Image() const noexcept { return m_image.get(); }
  [[nodiscard]] VkImage ImageHandle() const noexcept;
  [[nodiscard]] VkImageView ImageView() const noexcept;
  [[nodiscard]] VkFormat Format() const noexcept;
  [[nodiscard]] VkExtent2D Extent() const noexcept;
  [[nodiscard]] uint64_t ImageGeneration() const noexcept;
  [[nodiscard]] uint64_t TargetGeneration() const noexcept { return m_targetGeneration; }
  [[nodiscard]] VkImageLayout Layout() const noexcept
  {
    return m_image ? m_image->Layout() : VK_IMAGE_LAYOUT_UNDEFINED;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    static const GraphicsExecutionContextIdentity invalid{};
    return m_image ? m_image->ExecutionContext() : invalid;
  }
  [[nodiscard]] pl_tex Texture() const noexcept { return m_texture; }
  [[nodiscard]] VulkanLibplaceboPhysicalOwnership Ownership() const noexcept
  {
    return m_ownership;
  }

  [[nodiscard]] bool ReleaseToLibplacebo(const GraphicsExecutionContextIdentity& identity,
                                          uint64_t targetGeneration,
                                          uint64_t imageGeneration) noexcept;
  [[nodiscard]] bool HoldFromLibplacebo(const GraphicsExecutionContextIdentity& identity,
                                         uint64_t targetGeneration,
                                         uint64_t imageGeneration,
                                         VkSemaphore semaphore,
                                         uint64_t semaphoreValue,
                                         VkImageLayout& outLayout) noexcept;
  void MarkCompletion() noexcept;
  void Contain() noexcept { m_ownership = VulkanLibplaceboPhysicalOwnership::CONTAINED; }

private:
  pl_gpu m_gpu{};
  std::unique_ptr<VulkanOwnedImage> m_image;
  uint64_t m_targetGeneration{};
  VulkanLibplaceboPhysicalOwnership m_ownership{VulkanLibplaceboPhysicalOwnership::NATIVE_HELD};
  pl_tex m_texture{};
  VulkanLibplaceboRenderTargetApi m_api;
};

class CVulkanLibplaceboRenderTargetProvider final
  : public KODI::VIDEO::LIBPLACEBO::IBackendRenderTargetRealizer
{
public:
  explicit CVulkanLibplaceboRenderTargetProvider(
      const VulkanDevice& device, VulkanLibplaceboRenderTargetApi api = {})
    : m_device(&device), m_api(api)
  {
  }

  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetAdmission CanProvide(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot& backend,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetRequest& request) const override;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResult Create(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot& backend,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetRequest& request) override;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus Retire(
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot& backend) const override;

private:
  const VulkanDevice* m_device{};
  VulkanLibplaceboRenderTargetApi m_api;
  uint64_t m_lastTargetGeneration{};
};

[[nodiscard]] CVulkanLibplaceboRenderTargetPhysicalResource*
GetVulkanLibplaceboRenderTargetPhysicalResource(
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target) noexcept;
[[nodiscard]] const CVulkanLibplaceboRenderTargetPhysicalResource*
GetVulkanLibplaceboRenderTargetPhysicalResource(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target) noexcept;
} // namespace KODI::RENDERING::VULKAN

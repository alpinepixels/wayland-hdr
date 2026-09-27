#include "VulkanWaylandSwapchain.h"

#include "utils/log.h"

#include <algorithm>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
template<typename Handle>
uint64_t HandleValue(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}

} // namespace

uint32_t ResolveVulkanWaylandSwapchainImageCount(
    const VkSurfaceCapabilitiesKHR& capabilities) noexcept
{
  uint32_t count = capabilities.minImageCount + 1;
  if (capabilities.maxImageCount != 0)
    count = std::min(count, capabilities.maxImageCount);
  return count;
}

VulkanWaylandSwapchain::~VulkanWaylandSwapchain()
{
  Destroy();
}

VulkanWaylandSwapchain::VulkanWaylandSwapchain(VulkanWaylandSwapchain&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_swapchain(std::exchange(other.m_swapchain, VK_NULL_HANDLE)),
    m_lastCreateResult(std::exchange(other.m_lastCreateResult, VK_SUCCESS)),
    m_format(other.m_format),
    m_colorSpace(other.m_colorSpace),
    m_compositeAlpha(other.m_compositeAlpha),
    m_extent(other.m_extent),
    m_swapchainGeneration(std::exchange(other.m_swapchainGeneration, 0)),
    m_surfaceGeneration(std::exchange(other.m_surfaceGeneration, 0)),
    m_executionContext(other.m_executionContext),
    m_presentationContract(other.m_presentationContract),
    m_presentationRepresentation(std::move(other.m_presentationRepresentation)),
    m_api(other.m_api),
    m_images(std::move(other.m_images))
{
}

VulkanWaylandSwapchain& VulkanWaylandSwapchain::operator=(
    VulkanWaylandSwapchain&& other) noexcept
{
  if (this != &other)
  {
    Destroy();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_swapchain = std::exchange(other.m_swapchain, VK_NULL_HANDLE);
    m_lastCreateResult = std::exchange(other.m_lastCreateResult, VK_SUCCESS);
    m_format = other.m_format;
    m_colorSpace = other.m_colorSpace;
    m_compositeAlpha = other.m_compositeAlpha;
    m_extent = other.m_extent;
    m_swapchainGeneration = std::exchange(other.m_swapchainGeneration, 0);
    m_surfaceGeneration = std::exchange(other.m_surfaceGeneration, 0);
    m_executionContext = other.m_executionContext;
    m_presentationContract = other.m_presentationContract;
    m_presentationRepresentation = std::move(other.m_presentationRepresentation);
    m_api = other.m_api;
    m_images = std::move(other.m_images);
  }
  return *this;
}

VulkanWaylandSwapchainStatus VulkanWaylandSwapchain::Create(
    const VulkanWaylandSwapchainRequest& request,
    VulkanWaylandSwapchainNativeApi api) noexcept
{
  if (IsValid())
    return VulkanWaylandSwapchainStatus::CREATE_FAILED;
  if (request.device == VK_NULL_HANDLE || request.surface == VK_NULL_HANDLE ||
      !request.executionContext.IsValid() || request.swapchainGeneration == 0 ||
      request.surfaceGeneration == 0 || request.extent.width == 0 || request.extent.height == 0 ||
      !request.presentationContract.IsValidFor(request.format, request.colorSpace) ||
      request.presentMode != VK_PRESENT_MODE_FIFO_KHR ||
      api.createSwapchain == nullptr ||
      api.destroySwapchain == nullptr || api.getSwapchainImages == nullptr ||
      api.createImageView == nullptr || api.destroyImageView == nullptr ||
      api.createSemaphore == nullptr || api.destroySemaphore == nullptr)
    return VulkanWaylandSwapchainStatus::INVALID_REQUEST;
  const uint32_t resolvedImageCount =
      ResolveVulkanWaylandSwapchainImageCount(request.capabilities);
  if (request.presentationContract.signal == VulkanWaylandPresentationSignal::PQ &&
      !request.presentationRepresentation)
    return VulkanWaylandSwapchainStatus::INVALID_REQUEST;
  if (request.presentationRepresentation)
  {
    const auto& representation = *request.presentationRepresentation;
    if (!representation.IsValid() || representation.signal != request.presentationContract ||
        representation.format != request.format || representation.colorSpace != request.colorSpace ||
        representation.extent.width != request.extent.width ||
        representation.extent.height != request.extent.height ||
        representation.imageUsage != request.presentationContract.requiredImageUsage ||
        representation.imageCount != resolvedImageCount)
      return VulkanWaylandSwapchainStatus::INVALID_REQUEST;
  }
  if ((request.capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0)
    return VulkanWaylandSwapchainStatus::TRANSFER_DESTINATION_UNSUPPORTED;
  if (request.presentationContract.requireOpaqueComposite &&
      ((request.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0 ||
       (request.presentationRepresentation &&
        request.presentationRepresentation->compositeAlpha != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)))
    return VulkanWaylandSwapchainStatus::OPAQUE_COMPOSITE_UNSUPPORTED;

  VkSwapchainCreateInfoKHR createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  createInfo.surface = request.surface;
  createInfo.oldSwapchain = request.oldSwapchain;
  createInfo.minImageCount = request.presentationRepresentation
                                 ? request.presentationRepresentation->imageCount
                                 : resolvedImageCount;
  createInfo.imageFormat = request.format;
  createInfo.imageColorSpace = request.colorSpace;
  createInfo.imageExtent = request.extent;
  createInfo.imageArrayLayers = 1;
  createInfo.imageUsage = request.presentationContract.requiredImageUsage;
  createInfo.imageSharingMode = request.graphicsFamily == request.presentFamily
                                    ? VK_SHARING_MODE_EXCLUSIVE
                                    : VK_SHARING_MODE_CONCURRENT;
  const uint32_t families[2]{request.graphicsFamily, request.presentFamily};
  if (createInfo.imageSharingMode == VK_SHARING_MODE_CONCURRENT)
  {
    createInfo.queueFamilyIndexCount = 2;
    createInfo.pQueueFamilyIndices = families;
  }
  createInfo.preTransform = request.capabilities.currentTransform;
  createInfo.compositeAlpha = request.presentationRepresentation
                                  ? request.presentationRepresentation->compositeAlpha
                                  : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!request.presentationRepresentation &&
      (request.capabilities.supportedCompositeAlpha & createInfo.compositeAlpha) == 0)
  {
    constexpr VkCompositeAlphaFlagBitsKHR candidates[] = {
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (const auto candidate : candidates)
    {
      if ((request.capabilities.supportedCompositeAlpha & candidate) != 0)
      {
        createInfo.compositeAlpha = candidate;
        break;
      }
    }
  }
  if ((request.capabilities.supportedCompositeAlpha & createInfo.compositeAlpha) == 0)
    return VulkanWaylandSwapchainStatus::INVALID_REQUEST;
  if (request.presentationContract.requireOpaqueComposite &&
      createInfo.compositeAlpha != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
    return VulkanWaylandSwapchainStatus::OPAQUE_COMPOSITE_UNSUPPORTED;
  createInfo.presentMode = request.presentMode;
  createInfo.clipped = VK_TRUE;

  CLog::Log(LOGINFO,
            "VULKAN_SWAPCHAIN state=CREATE surface_generation={} swapchain_generation={} "
            "extent={}x{} surface=0x{:x} old_swapchain=0x{:x} execution_generation={}",
            request.surfaceGeneration, request.swapchainGeneration, request.extent.width,
            request.extent.height, HandleValue(request.surface), HandleValue(request.oldSwapchain),
            request.executionContext.contextGeneration);

  VkSwapchainKHR swapchain{};
  m_lastCreateResult = api.createSwapchain(request.device, &createInfo, nullptr, &swapchain);
  if (m_lastCreateResult != VK_SUCCESS ||
      swapchain == VK_NULL_HANDLE)
  {
    CLog::Log(LOGERROR,
              "VULKAN_SWAPCHAIN state=CREATE_FAILED surface_generation={} "
              "swapchain_generation={} old_swapchain=0x{:x} vk_result={}",
              request.surfaceGeneration, request.swapchainGeneration,
              HandleValue(request.oldSwapchain), static_cast<int>(m_lastCreateResult));
    return VulkanWaylandSwapchainStatus::CREATE_FAILED;
  }

  uint32_t count{};
  if (api.getSwapchainImages(request.device, swapchain, &count, nullptr) != VK_SUCCESS || count == 0)
  {
    api.destroySwapchain(request.device, swapchain, nullptr);
    return VulkanWaylandSwapchainStatus::IMAGE_QUERY_FAILED;
  }
  std::vector<VkImage> images(count);
  if (api.getSwapchainImages(request.device, swapchain, &count, images.data()) != VK_SUCCESS)
  {
    api.destroySwapchain(request.device, swapchain, nullptr);
    return VulkanWaylandSwapchainStatus::IMAGE_QUERY_FAILED;
  }

  std::vector<ImageRecord> records;
  records.reserve(count);
  for (const auto image : images)
  {
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = request.format;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.layerCount = 1;
    ImageRecord record;
    record.image = image;
    record.generation = static_cast<uint64_t>(records.size()) + 1;
    if (api.createImageView(request.device, &viewInfo, nullptr, &record.view) != VK_SUCCESS)
    {
      for (const auto& created : records)
        api.destroyImageView(request.device, created.view, nullptr);
      api.destroySwapchain(request.device, swapchain, nullptr);
      return VulkanWaylandSwapchainStatus::IMAGE_VIEW_FAILED;
    }
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (api.createSemaphore(request.device, &semaphoreInfo, nullptr, &record.acquireSemaphore) !=
            VK_SUCCESS ||
        api.createSemaphore(request.device, &semaphoreInfo, nullptr, &record.renderFinishedSemaphore) !=
            VK_SUCCESS)
    {
      if (record.acquireSemaphore != VK_NULL_HANDLE)
        api.destroySemaphore(request.device, record.acquireSemaphore, nullptr);
      api.destroyImageView(request.device, record.view, nullptr);
      for (const auto& created : records)
      {
        api.destroySemaphore(request.device, created.acquireSemaphore, nullptr);
        api.destroySemaphore(request.device, created.renderFinishedSemaphore, nullptr);
        api.destroyImageView(request.device, created.view, nullptr);
      }
      api.destroySwapchain(request.device, swapchain, nullptr);
      return VulkanWaylandSwapchainStatus::SYNCHRONIZATION_FAILED;
    }
    records.emplace_back(record);
  }

  m_device = request.device;
  m_swapchain = swapchain;
  m_format = request.format;
  m_colorSpace = request.colorSpace;
  m_compositeAlpha = createInfo.compositeAlpha;
  m_extent = request.extent;
  m_swapchainGeneration = request.swapchainGeneration;
  m_surfaceGeneration = request.surfaceGeneration;
  m_executionContext = request.executionContext;
  m_presentationContract = request.presentationContract;
  m_presentationRepresentation = request.presentationRepresentation;
  m_api = api;
  m_images = std::move(records);
  CLog::Log(LOGINFO,
            "VULKAN_SWAPCHAIN state=READY surface_generation={} swapchain_generation={} "
            "swapchain=0x{:x} old_swapchain=0x{:x} image_count={}",
            m_surfaceGeneration, m_swapchainGeneration, HandleValue(m_swapchain),
            HandleValue(request.oldSwapchain), m_images.size());
  return VulkanWaylandSwapchainStatus::SUCCESS;
}

void VulkanWaylandSwapchain::Destroy() noexcept
{
  if (m_device != VK_NULL_HANDLE)
  {
    for (const auto& image : m_images)
    {
      if (image.acquireSemaphore != VK_NULL_HANDLE && m_api.destroySemaphore)
        m_api.destroySemaphore(m_device, image.acquireSemaphore, nullptr);
      if (image.renderFinishedSemaphore != VK_NULL_HANDLE && m_api.destroySemaphore)
        m_api.destroySemaphore(m_device, image.renderFinishedSemaphore, nullptr);
      if (image.view != VK_NULL_HANDLE && m_api.destroyImageView)
        m_api.destroyImageView(m_device, image.view, nullptr);
    }
    if (m_swapchain != VK_NULL_HANDLE && m_api.destroySwapchain)
      m_api.destroySwapchain(m_device, m_swapchain, nullptr);
  }
  m_images.clear();
  m_device = VK_NULL_HANDLE;
  m_swapchain = VK_NULL_HANDLE;
  m_lastCreateResult = VK_SUCCESS;
  m_format = VK_FORMAT_UNDEFINED;
  m_colorSpace = VK_COLOR_SPACE_MAX_ENUM_KHR;
  m_compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  m_extent = {};
  m_swapchainGeneration = 0;
  m_surfaceGeneration = 0;
  m_presentationRepresentation.reset();
  m_executionContext = {};
  m_presentationContract = {};
}

VkImage VulkanWaylandSwapchain::Image(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].image : VK_NULL_HANDLE;
}

VkImageView VulkanWaylandSwapchain::ImageView(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].view : VK_NULL_HANDLE;
}

uint64_t VulkanWaylandSwapchain::ImageGeneration(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].generation : 0;
}

VkSemaphore VulkanWaylandSwapchain::RenderFinishedSemaphore(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].renderFinishedSemaphore : VK_NULL_HANDLE;
}

VkSemaphore VulkanWaylandSwapchain::AcquireSemaphore(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].acquireSemaphore : VK_NULL_HANDLE;
}

VulkanWaylandAcquireStatus VulkanWaylandSwapchain::Acquire(
    uint32_t semaphoreIndex,
    VkFence fence,
    uint64_t timeout,
    VulkanWaylandAcquiredImage& acquired) noexcept
{
  acquired = {};
  if (!IsValid() || m_api.acquireNextImage == nullptr || semaphoreIndex >= m_images.size())
    return VulkanWaylandAcquireStatus::FAILED;
  uint32_t imageIndex{};
  const VkResult result = m_api.acquireNextImage(m_device, m_swapchain, timeout,
                                                  m_images[semaphoreIndex].acquireSemaphore,
                                                  fence, &imageIndex);
  switch (result)
  {
    case VK_SUCCESS:
      if (imageIndex >= m_images.size())
        return VulkanWaylandAcquireStatus::FAILED;
      acquired = {imageIndex, m_images[semaphoreIndex].acquireSemaphore,
                  m_swapchainGeneration, m_images[imageIndex].generation};
      return VulkanWaylandAcquireStatus::ACQUIRED;
    case VK_NOT_READY: return VulkanWaylandAcquireStatus::NOT_READY;
    case VK_TIMEOUT: return VulkanWaylandAcquireStatus::TIMEOUT;
    case VK_SUBOPTIMAL_KHR:
      if (imageIndex >= m_images.size())
        return VulkanWaylandAcquireStatus::SUBOPTIMAL;
      acquired = {imageIndex, m_images[semaphoreIndex].acquireSemaphore,
                  m_swapchainGeneration, m_images[imageIndex].generation};
      return VulkanWaylandAcquireStatus::SUBOPTIMAL;
    case VK_ERROR_OUT_OF_DATE_KHR: return VulkanWaylandAcquireStatus::OUT_OF_DATE;
    case VK_ERROR_SURFACE_LOST_KHR: return VulkanWaylandAcquireStatus::SURFACE_LOST;
    case VK_ERROR_DEVICE_LOST: return VulkanWaylandAcquireStatus::DEVICE_LOST;
    default: return VulkanWaylandAcquireStatus::FAILED;
  }
}

VulkanWaylandPresentStatus VulkanWaylandSwapchain::Present(
    VkQueue presentQueue,
    uint32_t imageIndex,
    VkSemaphore renderFinishedSemaphore) noexcept
{
  if (!IsValid() || presentQueue == VK_NULL_HANDLE || imageIndex >= m_images.size() ||
      renderFinishedSemaphore == VK_NULL_HANDLE || m_api.queuePresent == nullptr)
    return VulkanWaylandPresentStatus::FAILED;
  VkPresentInfoKHR presentInfo{};
  presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
  presentInfo.waitSemaphoreCount = 1;
  presentInfo.pWaitSemaphores = &renderFinishedSemaphore;
  presentInfo.swapchainCount = 1;
  presentInfo.pSwapchains = &m_swapchain;
  presentInfo.pImageIndices = &imageIndex;
  const VkResult result = m_api.queuePresent(presentQueue, &presentInfo);
  switch (result)
  {
    case VK_SUCCESS: return VulkanWaylandPresentStatus::SUCCESS;
    case VK_SUBOPTIMAL_KHR: return VulkanWaylandPresentStatus::SUBOPTIMAL;
    case VK_ERROR_OUT_OF_DATE_KHR: return VulkanWaylandPresentStatus::OUT_OF_DATE;
    case VK_ERROR_SURFACE_LOST_KHR: return VulkanWaylandPresentStatus::SURFACE_LOST;
    case VK_ERROR_DEVICE_LOST: return VulkanWaylandPresentStatus::DEVICE_LOST;
    default: return VulkanWaylandPresentStatus::FAILED;
  }
}
} // namespace KODI::RENDERING::VULKAN

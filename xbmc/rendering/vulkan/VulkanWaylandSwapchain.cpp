#include "VulkanWaylandSwapchain.h"

#include "utils/log.h"
#include "utils/FlightRecorder.h"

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
    m_images(std::move(other.m_images)),
    m_nextPresentSerial(std::exchange(other.m_nextPresentSerial, 1)),
    m_presentFenceEnabled(std::exchange(other.m_presentFenceEnabled, false)),
    m_acquiredImageReleaseEnabled(std::exchange(other.m_acquiredImageReleaseEnabled, false)),
    m_hostObservableAcquire(std::exchange(other.m_hostObservableAcquire, false))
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
    m_nextPresentSerial = std::exchange(other.m_nextPresentSerial, 1);
    m_presentFenceEnabled = std::exchange(other.m_presentFenceEnabled, false);
    m_acquiredImageReleaseEnabled =
        std::exchange(other.m_acquiredImageReleaseEnabled, false);
    m_hostObservableAcquire = std::exchange(other.m_hostObservableAcquire, false);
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
      api.createSemaphore == nullptr || api.destroySemaphore == nullptr ||
      (request.hostObservableAcquire &&
       (api.createFence == nullptr || api.destroyFence == nullptr || api.resetFences == nullptr ||
        api.getFenceStatus == nullptr)) ||
      (request.presentFenceEnabled &&
       (api.createFence == nullptr || api.destroyFence == nullptr || api.resetFences == nullptr ||
        api.getFenceStatus == nullptr)) ||
      (request.acquiredImageReleaseEnabled && api.releaseSwapchainImages == nullptr))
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
    if (request.hostObservableAcquire)
    {
      VkFenceCreateInfo acquireFenceInfo{};
      acquireFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      acquireFenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      if (api.createFence(request.device, &acquireFenceInfo, nullptr, &record.acquireFence) !=
              VK_SUCCESS ||
          record.acquireFence == VK_NULL_HANDLE)
      {
        api.destroySemaphore(request.device, record.acquireSemaphore, nullptr);
        api.destroySemaphore(request.device, record.renderFinishedSemaphore, nullptr);
        api.destroyImageView(request.device, record.view, nullptr);
        for (const auto& created : records)
        {
          if (created.acquireFence != VK_NULL_HANDLE)
            api.destroyFence(request.device, created.acquireFence, nullptr);
          if (created.presentFence != VK_NULL_HANDLE)
            api.destroyFence(request.device, created.presentFence, nullptr);
          api.destroySemaphore(request.device, created.acquireSemaphore, nullptr);
          api.destroySemaphore(request.device, created.renderFinishedSemaphore, nullptr);
          api.destroyImageView(request.device, created.view, nullptr);
        }
        api.destroySwapchain(request.device, swapchain, nullptr);
        return VulkanWaylandSwapchainStatus::SYNCHRONIZATION_FAILED;
      }
    }
    if (request.presentFenceEnabled)
    {
      VkFenceCreateInfo fenceInfo{};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      if (api.createFence(request.device, &fenceInfo, nullptr, &record.presentFence) != VK_SUCCESS ||
          record.presentFence == VK_NULL_HANDLE)
      {
        api.destroyFence(request.device, record.acquireFence, nullptr);
        api.destroySemaphore(request.device, record.acquireSemaphore, nullptr);
        api.destroySemaphore(request.device, record.renderFinishedSemaphore, nullptr);
        api.destroyImageView(request.device, record.view, nullptr);
        for (const auto& created : records)
        {
          if (created.acquireFence != VK_NULL_HANDLE)
            api.destroyFence(request.device, created.acquireFence, nullptr);
          if (created.presentFence != VK_NULL_HANDLE)
            api.destroyFence(request.device, created.presentFence, nullptr);
          api.destroySemaphore(request.device, created.acquireSemaphore, nullptr);
          api.destroySemaphore(request.device, created.renderFinishedSemaphore, nullptr);
          api.destroyImageView(request.device, created.view, nullptr);
        }
        api.destroySwapchain(request.device, swapchain, nullptr);
        return VulkanWaylandSwapchainStatus::SYNCHRONIZATION_FAILED;
      }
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
  m_nextPresentSerial = 1;
  m_presentFenceEnabled = request.presentFenceEnabled;
  m_acquiredImageReleaseEnabled = request.acquiredImageReleaseEnabled;
  m_hostObservableAcquire = request.hostObservableAcquire;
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
      if (image.acquireFence != VK_NULL_HANDLE && m_api.destroyFence)
        m_api.destroyFence(m_device, image.acquireFence, nullptr);
      if (image.presentFence != VK_NULL_HANDLE && m_api.destroyFence)
        m_api.destroyFence(m_device, image.presentFence, nullptr);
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
  m_nextPresentSerial = 1;
  m_presentFenceEnabled = false;
  m_acquiredImageReleaseEnabled = false;
  m_hostObservableAcquire = false;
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

VkFence VulkanWaylandSwapchain::AcquireFence(uint32_t index) const noexcept
{
  return index < m_images.size() ? m_images[index].acquireFence : VK_NULL_HANDLE;
}

VulkanWaylandAcquireStatus VulkanWaylandSwapchain::Acquire(
    uint32_t semaphoreIndex,
    VkFence fence,
    uint64_t timeout,
    VulkanWaylandAcquiredImage& acquired,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  static_cast<void>(fence);
  acquired = {};
  if (!IsValid() || m_api.acquireNextImage == nullptr || semaphoreIndex >= m_images.size())
    return VulkanWaylandAcquireStatus::FAILED;
  auto& acquireRecord = m_images[semaphoreIndex];
  VkSemaphore acquireSemaphore = acquireRecord.acquireSemaphore;
  VkFence acquireFence = fence;
  if (m_hostObservableAcquire)
  {
    if (acquireRecord.acquireFence == VK_NULL_HANDLE || acquireRecord.acquireFencePending ||
        m_api.resetFences(m_device, 1, &acquireRecord.acquireFence) != VK_SUCCESS)
      return VulkanWaylandAcquireStatus::FAILED;
    acquireSemaphore = VK_NULL_HANDLE;
    acquireFence = acquireRecord.acquireFence;
  }
  uint32_t imageIndex{};
  // Host-observable acquire mode exists to move the WSI dependency off the shared graphics
  // queue. Keep acquisition itself nonblocking as well; readiness is observed via
  // vkGetFenceStatus from the normal owner progression.
  const uint64_t acquireTimeout = m_hostObservableAcquire ? 0 : timeout;
  const VkResult result = m_api.acquireNextImage(m_device, m_swapchain, acquireTimeout,
                                                  acquireSemaphore, acquireFence, &imageIndex);
  const uint64_t acquireIdentity = m_hostObservableAcquire
                                       ? HandleValue(acquireRecord.acquireFence)
                                       : HandleValue(acquireSemaphore);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR
          ? KODI::UTILS::FlightEvent::ADMIT
          : KODI::UTILS::FlightEvent::DEFER,
      static_cast<uint16_t>(result), 101,
      {m_surfaceGeneration, m_swapchainGeneration, imageIndex,
       imageIndex < m_images.size() ? m_images[imageIndex].generation : 0,
       semaphoreIndex, m_executionContext.contextGeneration,
       static_cast<uint64_t>(m_colorSpace), static_cast<uint64_t>(m_format), acquireTimeout,
       m_images.size(),
       acquireIdentity, diagnosticOpportunityIdentity});
  switch (result)
  {
    case VK_SUCCESS:
      if (imageIndex >= m_images.size())
        return VulkanWaylandAcquireStatus::FAILED;
      acquired = {imageIndex, acquireSemaphore,
                  m_swapchainGeneration, m_images[imageIndex].generation,
                  m_hostObservableAcquire ? acquireRecord.acquireFence : fence,
                  semaphoreIndex};
      if (m_hostObservableAcquire)
      {
        acquireRecord.acquireFencePending = true;
        acquireRecord.acquireFenceObserved = false;
      }
      return VulkanWaylandAcquireStatus::ACQUIRED;
    case VK_NOT_READY: return VulkanWaylandAcquireStatus::NOT_READY;
    case VK_TIMEOUT: return VulkanWaylandAcquireStatus::TIMEOUT;
    case VK_SUBOPTIMAL_KHR:
      if (imageIndex >= m_images.size())
        return VulkanWaylandAcquireStatus::SUBOPTIMAL;
      acquired = {imageIndex, acquireSemaphore,
                  m_swapchainGeneration, m_images[imageIndex].generation,
                  m_hostObservableAcquire ? acquireRecord.acquireFence : fence,
                  semaphoreIndex};
      if (m_hostObservableAcquire)
      {
        acquireRecord.acquireFencePending = true;
        acquireRecord.acquireFenceObserved = false;
      }
      return VulkanWaylandAcquireStatus::SUBOPTIMAL;
    case VK_ERROR_OUT_OF_DATE_KHR: return VulkanWaylandAcquireStatus::OUT_OF_DATE;
    case VK_ERROR_SURFACE_LOST_KHR: return VulkanWaylandAcquireStatus::SURFACE_LOST;
    case VK_ERROR_DEVICE_LOST: return VulkanWaylandAcquireStatus::DEVICE_LOST;
    default: return VulkanWaylandAcquireStatus::FAILED;
  }
}

VulkanWaylandAcquireStatus VulkanWaylandSwapchain::PollAcquireReady(
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  if (!IsValid() || acquired.swapchainGeneration != m_swapchainGeneration ||
      acquired.index >= m_images.size() || acquired.acquireFenceIndex >= m_images.size() ||
      m_images[acquired.index].generation != acquired.imageGeneration ||
      (m_hostObservableAcquire &&
       (m_images[acquired.acquireFenceIndex].acquireFence != acquired.acquireFence ||
        acquired.acquireFence == VK_NULL_HANDLE)))
    return VulkanWaylandAcquireStatus::FAILED;
  if (!m_hostObservableAcquire)
    return VulkanWaylandAcquireStatus::ACQUIRED;
  auto& record = m_images[acquired.acquireFenceIndex];
  if (record.acquireFenceObserved)
    return VulkanWaylandAcquireStatus::ACQUIRED;
  if (!record.acquireFencePending || m_api.getFenceStatus == nullptr)
    return VulkanWaylandAcquireStatus::FAILED;
  const VkResult status = m_api.getFenceStatus(m_device, acquired.acquireFence);
  if (status == VK_NOT_READY)
    return VulkanWaylandAcquireStatus::NOT_READY;
  if (status != VK_SUCCESS)
    return status == VK_ERROR_DEVICE_LOST ? VulkanWaylandAcquireStatus::DEVICE_LOST
                                          : VulkanWaylandAcquireStatus::FAILED;
  record.acquireFencePending = false;
  record.acquireFenceObserved = true;
  return VulkanWaylandAcquireStatus::ACQUIRED;
}

VulkanWaylandPresentStatus VulkanWaylandSwapchain::Present(
    VkQueue presentQueue,
    uint32_t imageIndex,
    VkSemaphore renderFinishedSemaphore,
    VulkanWaylandPresentOperation& operation,
    const std::function<bool()>& beforeNativePresent) noexcept
{
  operation = {};
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
  if (!IsValid() || presentQueue == VK_NULL_HANDLE || imageIndex >= m_images.size() ||
      renderFinishedSemaphore == VK_NULL_HANDLE || m_api.queuePresent == nullptr)
    return VulkanWaylandPresentStatus::FAILED;
  auto& image = m_images[imageIndex];
  if ((m_presentFenceEnabled &&
       (image.presentFence == VK_NULL_HANDLE || image.presentFenceArmed)) ||
      m_nextPresentSerial == 0 || m_nextPresentSerial == std::numeric_limits<uint64_t>::max())
    return VulkanWaylandPresentStatus::FAILED;
  const VulkanWaylandPresentOperationIdentity attemptedIdentity{
      m_executionContext, m_surfaceGeneration, m_swapchainGeneration, image.generation,
      m_nextPresentSerial++};

  VkSwapchainPresentFenceInfoKHR presentFenceInfo{};
  VkFence presentFence = image.presentFence;
  if (m_presentFenceEnabled)
  {
    presentFenceInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR;
    presentFenceInfo.swapchainCount = 1;
    presentFenceInfo.pFences = &presentFence;
  }
  VkPresentInfoKHR presentInfo{};
  presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
  presentInfo.pNext = m_presentFenceEnabled ? &presentFenceInfo : nullptr;
  presentInfo.waitSemaphoreCount = 1;
  presentInfo.pWaitSemaphores = &renderFinishedSemaphore;
  presentInfo.swapchainCount = 1;
  presentInfo.pSwapchains = &m_swapchain;
  presentInfo.pImageIndices = &imageIndex;
  // The local present serial is allocated before the driver call, so ENTER and RETURN can be
  // joined exactly even though source/ticket authority belongs to the higher presentation owner.
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SPAN_BEGIN,
        0, 274,
        {attemptedIdentity.serial, attemptedIdentity.surfaceGeneration,
         attemptedIdentity.swapchainGeneration, attemptedIdentity.imageGeneration, imageIndex,
         m_executionContext.contextGeneration, HandleValue(presentQueue),
         HandleValue(renderFinishedSemaphore), HandleValue(presentFence), m_presentFenceEnabled,
         static_cast<uint64_t>(m_colorSpace), static_cast<uint64_t>(m_format)});
  if (beforeNativePresent && !beforeNativePresent())
  {
    operation.status = VulkanWaylandPresentStatus::FAILED;
    operation.enqueue = VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED;
    operation.result = VK_NOT_READY;
    operation.identity = attemptedIdentity;
    operation.releaseFenceRequired = false;
    return operation.status;
  }
  const VkResult result = m_api.queuePresent(presentQueue, &presentInfo);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SPAN_END,
        static_cast<uint16_t>(result), 275,
        {attemptedIdentity.serial, attemptedIdentity.surfaceGeneration,
         attemptedIdentity.swapchainGeneration, attemptedIdentity.imageGeneration, imageIndex,
         m_executionContext.contextGeneration, static_cast<uint64_t>(result),
         HandleValue(presentQueue), HandleValue(renderFinishedSemaphore),
         HandleValue(presentFence), m_presentFenceEnabled, 0});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR
          ? KODI::UTILS::FlightEvent::SUBMIT
          : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result), 100,
      {attemptedIdentity.surfaceGeneration, attemptedIdentity.swapchainGeneration,
       attemptedIdentity.imageGeneration, imageIndex, attemptedIdentity.serial,
       m_executionContext.contextGeneration, static_cast<uint64_t>(m_colorSpace),
       static_cast<uint64_t>(m_format),
       HandleValue(renderFinishedSemaphore), HandleValue(presentQueue),
       HandleValue(presentFence), m_presentFenceEnabled});
  operation.result = result;
  operation.identity = attemptedIdentity;
  operation.releaseFenceRequired = m_presentFenceEnabled;
  switch (result)
  {
    case VK_SUCCESS:
      operation.status = VulkanWaylandPresentStatus::SUCCESS;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
      break;
    case VK_SUBOPTIMAL_KHR:
      operation.status = VulkanWaylandPresentStatus::SUBOPTIMAL;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
      break;
    case VK_ERROR_OUT_OF_DATE_KHR:
      operation.status = VulkanWaylandPresentStatus::OUT_OF_DATE;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
      break;
    case VK_ERROR_SURFACE_LOST_KHR:
      operation.status = VulkanWaylandPresentStatus::SURFACE_LOST;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
      break;
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
      operation.status = VulkanWaylandPresentStatus::OUT_OF_MEMORY;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED;
      operation.releaseFenceRequired = false;
      operation.identity = {};
      return operation.status;
    case VK_ERROR_DEVICE_LOST:
      operation.status = VulkanWaylandPresentStatus::DEVICE_LOST;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
      operation.releaseFenceRequired = m_presentFenceEnabled;
      if (m_presentFenceEnabled)
      {
        image.presentSerial = attemptedIdentity.serial;
        image.presentFenceArmed = true;
        image.presentReleaseObserved = false;
      }
      return operation.status;
    default:
      operation.status = VulkanWaylandPresentStatus::FAILED;
      operation.enqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
      operation.releaseFenceRequired = m_presentFenceEnabled;
      if (m_presentFenceEnabled)
      {
        image.presentSerial = attemptedIdentity.serial;
        image.presentFenceArmed = true;
        image.presentReleaseObserved = false;
      }
      return operation.status;
  }
  if (operation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED)
  {
    operation.releaseFenceRequired = m_presentFenceEnabled;
    if (m_presentFenceEnabled)
    {
      image.presentSerial = attemptedIdentity.serial;
      image.presentFenceArmed = true;
      image.presentReleaseObserved = false;
    }
  }
  return operation.status;
}

VulkanWaylandPresentReleaseStatus VulkanWaylandSwapchain::PollPresentRelease(
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  if (!m_presentFenceEnabled)
    return VulkanWaylandPresentReleaseStatus::UNSUPPORTED;
  if (!operation.IsValid() || operation.executionContext != m_executionContext ||
      operation.surfaceGeneration != m_surfaceGeneration ||
      operation.swapchainGeneration != m_swapchainGeneration)
    return VulkanWaylandPresentReleaseStatus::STALE_OPERATION;
  auto it = std::find_if(m_images.begin(), m_images.end(), [&operation](const auto& image) {
    return image.generation == operation.imageGeneration;
  });
  if (it == m_images.end() || !it->presentFenceArmed ||
      it->presentSerial != operation.serial || it->presentFence == VK_NULL_HANDLE)
    return VulkanWaylandPresentReleaseStatus::STALE_OPERATION;
  if (it->presentReleaseObserved)
    return VulkanWaylandPresentReleaseStatus::RELEASED;
  const VkResult status = m_api.getFenceStatus(m_device, it->presentFence);
  if (status == VK_NOT_READY)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        KODI::UTILS::FlightEvent::DEFER, static_cast<uint16_t>(status), 102,
        {operation.surfaceGeneration, operation.swapchainGeneration,
         operation.imageGeneration, operation.serial,
         operation.executionContext.contextGeneration, it->presentSerial,
         it->presentFenceArmed, it->presentReleaseObserved, 0, 0, 0, 0});
    return VulkanWaylandPresentReleaseStatus::PENDING;
  }
  if (status != VK_SUCCESS)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        KODI::UTILS::FlightEvent::REJECT, static_cast<uint16_t>(status), 103,
        {operation.surfaceGeneration, operation.swapchainGeneration,
         operation.imageGeneration, operation.serial,
         operation.executionContext.contextGeneration, it->presentSerial,
         it->presentFenceArmed, it->presentReleaseObserved, 0, 0, 0, 0});
    return VulkanWaylandPresentReleaseStatus::QUERY_FAILED;
  }
  it->presentReleaseObserved = true;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      KODI::UTILS::FlightEvent::COMPLETE, static_cast<uint16_t>(status), 104,
      {operation.surfaceGeneration, operation.swapchainGeneration,
       operation.imageGeneration, operation.serial,
       operation.executionContext.contextGeneration, it->presentSerial,
       it->presentFenceArmed, it->presentReleaseObserved, 0, 0, 0, 0});
  return VulkanWaylandPresentReleaseStatus::RELEASED;
}

VulkanWaylandPresentReleaseStatus VulkanWaylandSwapchain::WaitPresentRelease(
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  if (!m_presentFenceEnabled)
    return VulkanWaylandPresentReleaseStatus::UNSUPPORTED;
  if (!operation.IsValid() || operation.executionContext != m_executionContext ||
      operation.surfaceGeneration != m_surfaceGeneration ||
      operation.swapchainGeneration != m_swapchainGeneration)
    return VulkanWaylandPresentReleaseStatus::STALE_OPERATION;
  auto it = std::find_if(m_images.begin(), m_images.end(), [&operation](const auto& image) {
    return image.generation == operation.imageGeneration;
  });
  if (it == m_images.end() || !it->presentFenceArmed ||
      it->presentSerial != operation.serial || it->presentFence == VK_NULL_HANDLE ||
      !m_api.waitForFences)
    return VulkanWaylandPresentReleaseStatus::STALE_OPERATION;
  const VkResult status = m_api.waitForFences(m_device, 1, &it->presentFence, VK_TRUE, UINT64_MAX);
  if (status != VK_SUCCESS)
    return status == VK_ERROR_DEVICE_LOST ? VulkanWaylandPresentReleaseStatus::QUERY_FAILED
                                          : VulkanWaylandPresentReleaseStatus::QUERY_FAILED;
  return PollPresentRelease(operation);
}

VulkanWaylandPresentReleaseStatus VulkanWaylandSwapchain::ResetPresentFenceForReuse(
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  if (PollPresentRelease(operation) != VulkanWaylandPresentReleaseStatus::RELEASED)
    return VulkanWaylandPresentReleaseStatus::RESET_FAILED;
  auto it = std::find_if(m_images.begin(), m_images.end(), [&operation](const auto& image) {
    return image.generation == operation.imageGeneration;
  });
  if (it == m_images.end() || m_api.resetFences(m_device, 1, &it->presentFence) != VK_SUCCESS)
    return VulkanWaylandPresentReleaseStatus::RESET_FAILED;
  it->presentFenceArmed = false;
  it->presentReleaseObserved = false;
  it->presentSerial = 0;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      KODI::UTILS::FlightEvent::RETIRE, static_cast<uint16_t>(VK_SUCCESS), 105,
      {operation.surfaceGeneration, operation.swapchainGeneration,
       operation.imageGeneration, operation.serial,
       operation.executionContext.contextGeneration, it->presentSerial,
       it->presentFenceArmed, it->presentReleaseObserved, 0, 0, 0, 0});
  return VulkanWaylandPresentReleaseStatus::RELEASED;
}

VulkanWaylandAcquiredReleaseStatus VulkanWaylandSwapchain::ReleaseAcquiredImage(
    const VulkanWaylandAcquiredImage& acquired,
    bool acquireSemaphoreConsumed,
    bool renderFinishedSemaphoreConsumed) noexcept
{
  if (!m_acquiredImageReleaseEnabled || m_api.releaseSwapchainImages == nullptr)
    return VulkanWaylandAcquiredReleaseStatus::UNSUPPORTED;
  // The acquire semaphore signal is asynchronous. This API cannot wait for or consume that
  // signal, so do not release/destroy a semaphore unless a completed queue wait proved it was
  // consumed. An aborted pre-submit acquisition therefore remains ACQUIRED and fail-closed.
  if ((!acquireSemaphoreConsumed && acquired.acquireSemaphore != VK_NULL_HANDLE) ||
      (acquired.acquireSemaphore == VK_NULL_HANDLE &&
       (acquired.acquireFence == VK_NULL_HANDLE ||
        acquired.acquireFenceIndex >= m_images.size() ||
        m_images[acquired.acquireFenceIndex].acquireFence != acquired.acquireFence ||
        !m_images[acquired.acquireFenceIndex].acquireFenceObserved)))
    return VulkanWaylandAcquiredReleaseStatus::FAILED;
  if (!acquired.IsValid() || acquired.swapchainGeneration != m_swapchainGeneration ||
      acquired.index >= m_images.size() ||
      m_images[acquired.index].generation != acquired.imageGeneration)
    return VulkanWaylandAcquiredReleaseStatus::STALE_IMAGE;

  VkReleaseSwapchainImagesInfoKHR release{};
  release.sType = VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_KHR;
  release.swapchain = m_swapchain;
  release.imageIndexCount = 1;
  release.pImageIndices = &acquired.index;
  auto& image = m_images[acquired.index];
  const auto createReplacementSemaphore = [this](VkSemaphore& semaphore) {
    VkSemaphoreCreateInfo create{};
    create.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    return m_api.createSemaphore(m_device, &create, nullptr, &semaphore) == VK_SUCCESS &&
           semaphore != VK_NULL_HANDLE;
  };
  VkSemaphore newRenderFinishedSemaphore = image.renderFinishedSemaphore;
  const bool replaceRenderFinished = !renderFinishedSemaphoreConsumed;
  if (replaceRenderFinished && !createReplacementSemaphore(newRenderFinishedSemaphore))
  {
    if (newRenderFinishedSemaphore != image.renderFinishedSemaphore &&
        newRenderFinishedSemaphore != VK_NULL_HANDLE)
      m_api.destroySemaphore(m_device, newRenderFinishedSemaphore, nullptr);
    return VulkanWaylandAcquiredReleaseStatus::FAILED;
  }
  if (m_api.releaseSwapchainImages(m_device, &release) != VK_SUCCESS)
  {
    if (replaceRenderFinished)
      m_api.destroySemaphore(m_device, newRenderFinishedSemaphore, nullptr);
    return VulkanWaylandAcquiredReleaseStatus::FAILED;
  }
  if (acquired.acquireFence != VK_NULL_HANDLE)
  {
    auto& acquire = m_images[acquired.acquireFenceIndex];
    acquire.acquireFencePending = false;
    acquire.acquireFenceObserved = false;
  }
  if (replaceRenderFinished)
  {
    m_api.destroySemaphore(m_device, image.renderFinishedSemaphore, nullptr);
    image.renderFinishedSemaphore = newRenderFinishedSemaphore;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      KODI::UTILS::FlightEvent::RETIRE, static_cast<uint16_t>(VK_SUCCESS), 106,
      {acquired.swapchainGeneration, acquired.imageGeneration, acquired.index,
       m_surfaceGeneration, m_executionContext.contextGeneration,
       acquireSemaphoreConsumed, renderFinishedSemaphoreConsumed,
       replaceRenderFinished, 0, 0, 0, 0});
  return VulkanWaylandAcquiredReleaseStatus::RELEASED;
}
} // namespace KODI::RENDERING::VULKAN

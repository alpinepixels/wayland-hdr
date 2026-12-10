#include "VulkanOwnedImage.h"

#include "utils/FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic<uint64_t> g_nextGeneration{1};

uint64_t NextGeneration()
{
  auto value = g_nextGeneration.fetch_add(1, std::memory_order_relaxed);
  return value == 0 ? g_nextGeneration.fetch_add(1, std::memory_order_relaxed) : value;
}

template<typename Handle>
uint64_t HandleValue(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}

void TraceImage(KODI::UTILS::FlightVulkanResourceReason reason,
                KODI::UTILS::FlightEvent event,
                uint64_t generation,
                const GraphicsExecutionContextIdentity& context,
                VkFormat format,
                VkExtent2D extent,
                VkImageUsageFlags usage,
                VkDeviceSize allocationSize,
                uint32_t memoryTypeBits,
                uint32_t memoryTypeIndex,
                VkImage image,
                VkDeviceMemory memory) noexcept
{
  if (!KODI::UTILS::FlightRecorderProfileIsEnabled(KODI::UTILS::FlightRecorderProfile::FULL))
    return;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_RESOURCE, event, 0,
      static_cast<uint16_t>(reason),
      {generation, context.contextGeneration, context.physicalDevice.value, extent.width,
       extent.height, static_cast<uint64_t>(format), usage, allocationSize, memoryTypeBits,
       memoryTypeIndex, HandleValue(image), HandleValue(memory)});
}

bool ValidIdentity(const GraphicsExecutionContextIdentity& identity)
{
  return identity.IsValid() && identity.backendType == GraphicsBackendType::VULKAN;
}

bool ValidRequest(const VulkanOwnedImageRequest& request)
{
  return ValidIdentity(request.executionContext) && request.format != VK_FORMAT_UNDEFINED &&
         request.extent.width > 0 && request.extent.height > 0 && request.usage != 0 &&
         request.extent.width <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) &&
         request.extent.height <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
}

uint32_t SelectMemoryType(const VkPhysicalDeviceMemoryProperties& properties,
                          uint32_t typeBits,
                          VkMemoryPropertyFlags preferred)
{
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((typeBits & (uint32_t{1} << i)) &&
        (properties.memoryTypes[i].propertyFlags & preferred) == preferred)
      return i;
  }
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if (typeBits & (uint32_t{1} << i))
      return i;
  }
  return VK_MAX_MEMORY_TYPES;
}
} // namespace

VulkanOwnedImage::VulkanOwnedImage(VkPhysicalDevice physicalDevice,
                                   VkDevice device,
                                   GraphicsExecutionContextIdentity executionContext,
                                   uint64_t generation,
                                   VkFormat format,
                                   VkExtent2D extent,
                                   VkImageUsageFlags usage,
                                   VkImage image,
                                   VkDeviceMemory memory,
                                   VkImageView view,
                                   VkDeviceSize allocationBytes,
                                   VulkanOwnedImageNativeApi api) noexcept
  : m_physicalDevice(physicalDevice),
    m_device(device),
    m_executionContext(executionContext),
    m_generation(generation),
    m_format(format),
    m_extent(extent),
    m_usage(usage),
    m_image(image),
    m_memory(memory),
    m_view(view),
    m_allocationBytes(allocationBytes),
    m_api(api)
{
}

VulkanOwnedImage::~VulkanOwnedImage()
{
  Reset();
}

VulkanOwnedImage::VulkanOwnedImage(VulkanOwnedImage&& other) noexcept
  : m_physicalDevice(std::exchange(other.m_physicalDevice, VK_NULL_HANDLE)),
    m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_executionContext(other.m_executionContext),
    m_generation(std::exchange(other.m_generation, 0)),
    m_format(other.m_format),
    m_extent(other.m_extent),
    m_usage(other.m_usage),
    m_layout(other.m_layout),
    m_image(std::exchange(other.m_image, VK_NULL_HANDLE)),
    m_memory(std::exchange(other.m_memory, VK_NULL_HANDLE)),
    m_view(std::exchange(other.m_view, VK_NULL_HANDLE)),
    m_allocationBytes(std::exchange(other.m_allocationBytes, 0)),
    m_api(other.m_api)
{
  other.m_executionContext = {};
}

VulkanOwnedImage& VulkanOwnedImage::operator=(VulkanOwnedImage&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_physicalDevice = std::exchange(other.m_physicalDevice, VK_NULL_HANDLE);
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_executionContext = other.m_executionContext;
    m_generation = std::exchange(other.m_generation, 0);
    m_format = other.m_format;
    m_extent = other.m_extent;
    m_usage = other.m_usage;
    m_layout = other.m_layout;
    m_image = std::exchange(other.m_image, VK_NULL_HANDLE);
    m_memory = std::exchange(other.m_memory, VK_NULL_HANDLE);
    m_view = std::exchange(other.m_view, VK_NULL_HANDLE);
    m_allocationBytes = std::exchange(other.m_allocationBytes, 0);
    m_api = other.m_api;
    other.m_executionContext = {};
  }
  return *this;
}

void VulkanOwnedImage::Reset() noexcept
{
  if (m_generation != 0)
    TraceImage(KODI::UTILS::FlightVulkanResourceReason::IMAGE_RELEASED,
               KODI::UTILS::FlightEvent::FREE, m_generation, m_executionContext, m_format,
               m_extent, m_usage, 0, 0, UINT32_MAX,
               m_image, m_memory);
  if (m_view != VK_NULL_HANDLE && m_api.destroyImageView != nullptr)
    m_api.destroyImageView(m_device, m_view, nullptr);
  if (m_image != VK_NULL_HANDLE && m_api.destroyImage != nullptr)
    m_api.destroyImage(m_device, m_image, nullptr);
  if (m_memory != VK_NULL_HANDLE && m_api.freeMemory != nullptr)
    m_api.freeMemory(m_device, m_memory, nullptr);
  m_view = VK_NULL_HANDLE;
  m_image = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_generation = 0;
  m_allocationBytes = 0;
}

void VulkanOwnedImage::CommitCompletedLayout(VkImageLayout expectedOld,
                                             VkImageLayout newLayout) noexcept
{
  if (m_layout == expectedOld)
    m_layout = newLayout;
}

void VulkanOwnedImage::AbandonForDeviceTeardown() noexcept
{
  if (m_generation != 0)
    TraceImage(KODI::UTILS::FlightVulkanResourceReason::IMAGE_ABANDONED,
               KODI::UTILS::FlightEvent::RETIRE, m_generation, m_executionContext, m_format,
               m_extent, m_usage, 0, 0, UINT32_MAX,
               m_image, m_memory);
  m_image = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_view = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_physicalDevice = VK_NULL_HANDLE;
  m_generation = 0;
  m_allocationBytes = 0;
}

VulkanOwnedImageResult CreateVulkanOwnedImage(const VulkanOwnedImageNativeApi& api,
                                              VkPhysicalDevice physicalDevice,
                                              VkDevice device,
                                              const VulkanOwnedImageRequest& request)
{
  VulkanOwnedImageResult result;
  if (!ValidRequest(request) || physicalDevice == VK_NULL_HANDLE || device == VK_NULL_HANDLE)
  {
    result.status = VulkanOwnedImageCreateStatus::INVALID_REQUEST;
    return result;
  }
  if (api.getImageFormatProperties == nullptr || api.getMemoryProperties == nullptr ||
      api.createImage == nullptr || api.destroyImage == nullptr ||
      api.getImageMemoryRequirements == nullptr || api.allocateMemory == nullptr ||
      api.freeMemory == nullptr || api.bindImageMemory == nullptr ||
      api.createImageView == nullptr || api.destroyImageView == nullptr)
  {
    result.status = VulkanOwnedImageCreateStatus::INVALID_REQUEST;
    return result;
  }

  VkImageFormatProperties formatProperties{};
  const VkResult formatResult = api.getImageFormatProperties(
      physicalDevice, request.format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, request.usage,
      0, &formatProperties);
  result.nativeResult = formatResult;
  if (formatResult == VK_ERROR_FORMAT_NOT_SUPPORTED)
  {
    result.status = VulkanOwnedImageCreateStatus::FORMAT_NOT_SUPPORTED;
    return result;
  }
  if (formatResult != VK_SUCCESS)
  {
    result.status = VulkanOwnedImageCreateStatus::IMAGE_FORMAT_QUERY_FAILED;
    return result;
  }
  if (request.extent.width > formatProperties.maxExtent.width ||
      request.extent.height > formatProperties.maxExtent.height ||
      formatProperties.maxMipLevels < 1 || formatProperties.maxArrayLayers < 1)
  {
    result.status = VulkanOwnedImageCreateStatus::EXTENT_NOT_SUPPORTED;
    return result;
  }
  if ((formatProperties.sampleCounts & VK_SAMPLE_COUNT_1_BIT) == 0)
  {
    result.status = VulkanOwnedImageCreateStatus::SAMPLE_COUNT_NOT_SUPPORTED;
    return result;
  }

  VkImageCreateInfo imageInfo{};
  imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  imageInfo.imageType = VK_IMAGE_TYPE_2D;
  imageInfo.format = request.format;
  imageInfo.extent = {request.extent.width, request.extent.height, 1};
  imageInfo.mipLevels = 1;
  imageInfo.arrayLayers = 1;
  imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
  imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
  imageInfo.usage = request.usage;
  imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  VkImage image{};
  const VkResult imageResult = api.createImage(device, &imageInfo, nullptr, &image);
  result.nativeResult = imageResult;
  if (imageResult != VK_SUCCESS)
  {
    result.status = VulkanOwnedImageCreateStatus::IMAGE_CREATION_FAILED;
    return result;
  }
  VkMemoryRequirements requirements{};
  api.getImageMemoryRequirements(device, image, &requirements);
  if (requirements.size == 0 || requirements.memoryTypeBits == 0)
  {
    api.destroyImage(device, image, nullptr);
    result.status = VulkanOwnedImageCreateStatus::INVALID_MEMORY_REQUIREMENTS;
    return result;
  }
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  api.getMemoryProperties(physicalDevice, &memoryProperties);
  const uint32_t memoryType = SelectMemoryType(
      memoryProperties, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (memoryType == VK_MAX_MEMORY_TYPES)
  {
    api.destroyImage(device, image, nullptr);
    result.status = VulkanOwnedImageCreateStatus::NO_COMPATIBLE_MEMORY_TYPE;
    return result;
  }
  VkMemoryAllocateInfo allocationInfo{};
  allocationInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocationInfo.allocationSize = requirements.size;
  allocationInfo.memoryTypeIndex = memoryType;
  VkDeviceMemory memory{};
  const VkResult allocationResult = api.allocateMemory(device, &allocationInfo, nullptr, &memory);
  result.nativeResult = allocationResult;
  if (allocationResult != VK_SUCCESS)
  {
    api.destroyImage(device, image, nullptr);
    result.status = VulkanOwnedImageCreateStatus::MEMORY_ALLOCATION_FAILED;
    return result;
  }
  const VkResult bindResult = api.bindImageMemory(device, image, memory, 0);
  result.nativeResult = bindResult;
  if (bindResult != VK_SUCCESS)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyImage(device, image, nullptr);
    result.status = VulkanOwnedImageCreateStatus::MEMORY_BIND_FAILED;
    return result;
  }
  VkImageViewCreateInfo viewInfo{};
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = image;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = request.format;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.baseMipLevel = 0;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.baseArrayLayer = 0;
  viewInfo.subresourceRange.layerCount = 1;
  VkImageView view{};
  const VkResult viewResult = api.createImageView(device, &viewInfo, nullptr, &view);
  result.nativeResult = viewResult;
  if (viewResult != VK_SUCCESS)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyImage(device, image, nullptr);
    result.status = VulkanOwnedImageCreateStatus::IMAGE_VIEW_CREATION_FAILED;
    return result;
  }
  result.status = VulkanOwnedImageCreateStatus::SUCCESS;
  const uint64_t generation = NextGeneration();
  result.image = std::unique_ptr<VulkanOwnedImage>(new VulkanOwnedImage(
      physicalDevice, device, request.executionContext, generation, request.format,
      request.extent, request.usage, image, memory, view, requirements.size, api));
  TraceImage(KODI::UTILS::FlightVulkanResourceReason::IMAGE_ALLOCATED,
             KODI::UTILS::FlightEvent::ADMIT, generation, request.executionContext, request.format,
             request.extent, request.usage, requirements.size, requirements.memoryTypeBits,
             memoryType, image, memory);
  return result;
}

} // namespace KODI::RENDERING::VULKAN

#include "VulkanDevice.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr char Swapchain[] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
constexpr char SwapchainMaintenance1[] = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
constexpr char HdrMetadata[] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
constexpr char ExternalMemoryFd[] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
constexpr char ExternalMemoryDmaBuf[] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
constexpr char ImageDrmFormatModifier[] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
constexpr char VideoQueue[] = VK_KHR_VIDEO_QUEUE_EXTENSION_NAME;
constexpr char VideoDecodeQueue[] = VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME;
constexpr char VideoDecodeH264[] = VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME;
constexpr char VideoDecodeH265[] = VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME;
constexpr char VideoDecodeAV1[] = VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME;
constexpr char VideoDecodeVP9[] = VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME;
uint64_t NextGeneration()
{
  static uint64_t generation{};
  return ++generation;
}

bool HasExtension(PFN_vkEnumerateDeviceExtensionProperties enumerate,
                  VkPhysicalDevice device,
                  const char* name)
{
  uint32_t count{};
  if (enumerate(device, nullptr, &count, nullptr) != VK_SUCCESS)
    return false;
  std::vector<VkExtensionProperties> extensions(count);
  if (enumerate(device, nullptr, &count, extensions.data()) != VK_SUCCESS)
    return false;
  return std::any_of(extensions.begin(), extensions.end(),
                     [name](const auto& ext) { return std::strcmp(ext.extensionName, name) == 0; });
}
} // namespace

VulkanDeviceNativeApi SystemVulkanDeviceNativeApi()
{
  return {vkGetPhysicalDeviceQueueFamilyProperties,
          vkGetPhysicalDeviceWaylandPresentationSupportKHR,
          vkEnumerateDeviceExtensionProperties,
          vkGetPhysicalDeviceFeatures2,
          vkGetPhysicalDeviceProperties2,
          vkCreateDevice,
          vkDestroyDevice,
          vkGetDeviceQueue,
          vkGetDeviceProcAddr,
          vkDeviceWaitIdle,
          vkGetPhysicalDeviceQueueFamilyProperties2};
}

VulkanTerminalDeviceTeardownAuthority::VulkanTerminalDeviceTeardownAuthority(
    VkDevice device,
    GraphicsExecutionContextIdentity executionContext,
    VulkanTerminalDeviceTeardownDisposition disposition,
    VkResult result) noexcept
  : m_device(device),
    m_executionContext(executionContext),
    m_disposition(disposition),
    m_result(result)
{
}

VulkanTerminalDeviceTeardownAuthority::VulkanTerminalDeviceTeardownAuthority(
    VulkanTerminalDeviceTeardownAuthority&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_executionContext(std::exchange(other.m_executionContext, GraphicsExecutionContextIdentity{})),
    m_disposition(other.m_disposition),
    m_result(std::exchange(other.m_result, VK_NOT_READY)),
    m_consumed(std::exchange(other.m_consumed, true))
{
}

VulkanTerminalDeviceTeardownAuthority& VulkanTerminalDeviceTeardownAuthority::operator=(
    VulkanTerminalDeviceTeardownAuthority&& other) noexcept
{
  if (this != &other)
  {
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_executionContext =
        std::exchange(other.m_executionContext, GraphicsExecutionContextIdentity{});
    m_disposition = other.m_disposition;
    m_result = std::exchange(other.m_result, VK_NOT_READY);
    m_consumed = std::exchange(other.m_consumed, true);
  }
  return *this;
}

bool VulkanTerminalDeviceTeardownAuthority::IsValid() const noexcept
{
  if (m_consumed || m_device == VK_NULL_HANDLE || !m_executionContext.IsValid())
    return false;
  return (m_disposition == VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN &&
          m_result == VK_SUCCESS) ||
         (m_disposition == VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN &&
          m_result == VK_ERROR_DEVICE_LOST);
}

void VulkanTerminalDeviceTeardownAuthority::Consume() noexcept
{
  m_consumed = true;
  m_device = VK_NULL_HANDLE;
  m_executionContext = {};
  m_result = VK_NOT_READY;
}

VulkanEnabledFeatureChain::VulkanEnabledFeatureChain(
    bool swapchainMaintenance1Enabled,
    VkVideoCodecOperationFlagsKHR videoCodecOperations,
    bool synchronization2Enabled) noexcept
{
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  vulkan12.hostQueryReset = VK_TRUE;
  vulkan12.timelineSemaphore = VK_TRUE;
  swapchainMaintenance1.sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR;
  swapchainMaintenance1.swapchainMaintenance1 = swapchainMaintenance1Enabled ? VK_TRUE : VK_FALSE;
  vulkan13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  vulkan13.dynamicRendering = VK_TRUE;
  vulkan13.synchronization2 = synchronization2Enabled ? VK_TRUE : VK_FALSE;
  videoVP9.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR;
  videoVP9.videoDecodeVP9 =
      (videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR) ? VK_TRUE : VK_FALSE;
  features.pNext = &vulkan12;
  vulkan12.pNext = swapchainMaintenance1Enabled ? static_cast<void*>(&swapchainMaintenance1)
                                                : static_cast<void*>(&vulkan13);
  swapchainMaintenance1.pNext = &vulkan13;
  vulkan13.pNext = videoVP9.videoDecodeVP9 ? &videoVP9 : nullptr;
}

VulkanDevice::VulkanDevice(VkInstance instance,
                           VkPhysicalDevice physicalDevice,
                           VkDevice device,
                           PFN_vkDestroyDevice destroy,
                           uint32_t graphicsFamily,
                           uint32_t presentFamily,
                           VkQueue graphicsQueue,
                           VkQueue presentQueue,
                           GraphicsExecutionContextIdentity identity,
                           std::vector<std::string> enabledExtensions,
                           uint64_t timelineSemaphoreMaxValueDifference,
                           VulkanDynamicRenderingCommands dynamicRenderingCommands,
                           uint32_t apiVersion,
                           PFN_vkDeviceWaitIdle waitIdle,
                           std::shared_ptr<const VulkanEnabledFeatureChain> enabledFeatures,
                           std::vector<VulkanDeviceQueueFamily> queueFamilies,
                           float timestampPeriod,
                           uint32_t maxImageDimension2D,
                           VkPhysicalDeviceType physicalDeviceType) noexcept
  : m_instance(instance),
    m_physicalDevice(physicalDevice),
    m_device(device),
    m_destroy(destroy),
    m_graphicsFamily(graphicsFamily),
    m_presentFamily(presentFamily),
    m_graphicsQueue(graphicsQueue),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_queueAuthority(
        [&]()
        {
          std::vector<VulkanQueueAuthority::QueueBinding> bindings;
          for (const auto& family : queueFamilies)
            for (uint32_t index = 0; index < family.createdQueues.size(); ++index)
            {
              VkQueue queue = family.createdQueues[index];
              if (index == 0 && family.familyIndex == graphicsFamily)
                queue = graphicsQueue;
              else if (index == 0 && family.familyIndex == presentFamily)
                queue = presentQueue;
              bindings.push_back({{family.familyIndex, index}, queue, family.timestampValidBits});
            }
          if (bindings.empty())
          {
            bindings.push_back({{graphicsFamily, 0}, graphicsQueue});
            bindings.push_back({{presentFamily, 0}, presentQueue});
          }
          return std::make_unique<VulkanQueueAuthority>(identity, std::move(bindings),
                                                        timestampPeriod);
        }()),
    m_enabledExtensions(std::move(enabledExtensions)),
    m_enabledFeatures(enabledFeatures ? std::move(enabledFeatures)
                                      : std::make_shared<VulkanEnabledFeatureChain>()),
    m_queueFamilies(std::move(queueFamilies)),
    m_timelineSemaphoreMaxValueDifference(timelineSemaphoreMaxValueDifference),
    m_maxImageDimension2D(maxImageDimension2D),
    m_physicalDeviceType(physicalDeviceType),
    m_apiVersion(apiVersion),
    m_dynamicRenderingCommands(dynamicRenderingCommands),
    m_waitIdle(waitIdle)
{
  if (m_enabledExtensions.empty())
    m_enabledExtensions.emplace_back(Swapchain);
  m_capabilities.directDmaBufImport =
      std::find(m_enabledExtensions.begin(), m_enabledExtensions.end(), ExternalMemoryFd) !=
          m_enabledExtensions.end() &&
      std::find(m_enabledExtensions.begin(), m_enabledExtensions.end(), ExternalMemoryDmaBuf) !=
          m_enabledExtensions.end() &&
      std::find(m_enabledExtensions.begin(), m_enabledExtensions.end(), ImageDrmFormatModifier) !=
          m_enabledExtensions.end();
  m_capabilities.dynamicRendering =
      m_dynamicRenderingCommands.IsValid() && m_apiVersion >= VK_API_VERSION_1_3;
  m_capabilities.swapchainMaintenance1 =
      std::find(m_enabledExtensions.begin(), m_enabledExtensions.end(), SwapchainMaintenance1) !=
      m_enabledExtensions.end();
  // The feature is enabled with the extension. Fence entry-point availability is
  // independently qualified by the target after resolving device procedures.
  m_capabilities.swapchainPresentFence = m_capabilities.swapchainMaintenance1;
  // vkReleaseSwapchainImagesKHR has its own entry point and is not a prerequisite for
  // present-fence tracking; target creation separately checks that procedure.
  m_capabilities.swapchainImageRelease = m_capabilities.swapchainMaintenance1;
  m_capabilities.hdrMetadata = std::find(m_enabledExtensions.begin(), m_enabledExtensions.end(),
                                         HdrMetadata) != m_enabledExtensions.end();
}

VulkanDevice::~VulkanDevice()
{
  Reset();
}

VulkanDevice::VulkanDevice(VulkanDevice&& other) noexcept
  : m_instance(other.m_instance),
    m_physicalDevice(other.m_physicalDevice),
    m_device(other.m_device),
    m_destroy(other.m_destroy),
    m_graphicsFamily(other.m_graphicsFamily),
    m_presentFamily(other.m_presentFamily),
    m_graphicsQueue(other.m_graphicsQueue),
    m_presentQueue(other.m_presentQueue),
    m_identity(other.m_identity),
    m_queueAuthority(std::move(other.m_queueAuthority)),
    m_enabledExtensions(std::move(other.m_enabledExtensions)),
    m_enabledFeatures(std::move(other.m_enabledFeatures)),
    m_queueFamilies(std::move(other.m_queueFamilies)),
    m_capabilities(other.m_capabilities),
    m_timelineSemaphoreMaxValueDifference(other.m_timelineSemaphoreMaxValueDifference),
    m_maxImageDimension2D(other.m_maxImageDimension2D),
    m_physicalDeviceType(other.m_physicalDeviceType),
    m_apiVersion(other.m_apiVersion),
    m_dynamicRenderingCommands(other.m_dynamicRenderingCommands),
    m_waitIdle(other.m_waitIdle)
{
  other.m_instance = VK_NULL_HANDLE;
  other.m_physicalDevice = VK_NULL_HANDLE;
  other.m_device = VK_NULL_HANDLE;
  other.m_waitIdle = nullptr;
  other.m_destroy = nullptr;
  other.m_capabilities = {};
  other.m_dynamicRenderingCommands = {};
}

VulkanDevice& VulkanDevice::operator=(VulkanDevice&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_instance = other.m_instance;
    m_physicalDevice = other.m_physicalDevice;
    m_device = other.m_device;
    m_destroy = other.m_destroy;
    m_graphicsFamily = other.m_graphicsFamily;
    m_presentFamily = other.m_presentFamily;
    m_graphicsQueue = other.m_graphicsQueue;
    m_presentQueue = other.m_presentQueue;
    m_identity = other.m_identity;
    m_apiVersion = other.m_apiVersion;
    m_queueAuthority = std::move(other.m_queueAuthority);
    m_enabledExtensions = std::move(other.m_enabledExtensions);
    m_enabledFeatures = std::move(other.m_enabledFeatures);
    m_queueFamilies = std::move(other.m_queueFamilies);
    m_capabilities = other.m_capabilities;
    m_timelineSemaphoreMaxValueDifference = other.m_timelineSemaphoreMaxValueDifference;
    m_maxImageDimension2D = other.m_maxImageDimension2D;
    m_physicalDeviceType = other.m_physicalDeviceType;
    m_dynamicRenderingCommands = other.m_dynamicRenderingCommands;
    m_waitIdle = other.m_waitIdle;
    other.m_instance = VK_NULL_HANDLE;
    other.m_physicalDevice = VK_NULL_HANDLE;
    other.m_device = VK_NULL_HANDLE;
    other.m_waitIdle = nullptr;
    other.m_destroy = nullptr;
    other.m_capabilities = {};
    other.m_dynamicRenderingCommands = {};
  }
  return *this;
}

void VulkanDevice::Reset() noexcept
{
  m_queueAuthority.reset();
  if (m_device != VK_NULL_HANDLE && m_destroy)
    m_destroy(m_device, nullptr);
  m_device = VK_NULL_HANDLE;
  m_instance = VK_NULL_HANDLE;
  m_physicalDevice = VK_NULL_HANDLE;
  m_destroy = nullptr;
  m_waitIdle = nullptr;
}

VulkanDeviceTerminalTeardownAttempt VulkanDevice::EstablishTerminalTeardownAuthority() noexcept
{
  VulkanDeviceTerminalTeardownAttempt attempt;
  if (m_device == VK_NULL_HANDLE || !m_identity.IsValid())
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::INVALID_DEVICE;
    return attempt;
  }
  if (!m_waitIdle)
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::WAIT_FUNCTION_UNAVAILABLE;
    return attempt;
  }
  if (!m_queueAuthority)
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::QUEUE_AUTHORITY_UNAVAILABLE;
    return attempt;
  }

  auto queueLocks = m_queueAuthority->CloseAndAcquireAll();
  if (!queueLocks)
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::QUEUE_AUTHORITY_UNAVAILABLE;
    return attempt;
  }

  attempt.result = m_waitIdle(m_device);
  if (attempt.result == VK_SUCCESS)
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::AUTHORIZED;
    attempt.authority = VulkanTerminalDeviceTeardownAuthority(
        m_device, m_identity, VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN,
        attempt.result);
  }
  else if (attempt.result == VK_ERROR_DEVICE_LOST)
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::AUTHORIZED;
    attempt.authority = VulkanTerminalDeviceTeardownAuthority(
        m_device, m_identity, VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN,
        attempt.result);
  }
  else
  {
    attempt.status = VulkanDeviceTerminalTeardownStatus::WAIT_FAILED;
  }
  return attempt;
}

VulkanDeviceResult CreateVulkanDevice(const VulkanDeviceNativeApi& api,
                                      const VulkanPhysicalDeviceCandidate& selected,
                                      wl_display* display,
                                      GraphicsExecutionContextIdentity identity,
                                      VkInstance instance,
                                      bool surfaceMaintenance1Enabled)
{
  VulkanDeviceResult result;
  if (selected.handle == VK_NULL_HANDLE || !selected.canonicalIdentity.IsValid() || !instance ||
      !display || !api.getQueueFamilies || !api.getWaylandSupport || !api.enumerateExtensions ||
      !api.getFeatures2 || !api.getProperties2 || !api.createDevice || !api.destroyDevice ||
      !api.getDeviceQueue || !api.getDeviceProcAddr)
  {
    result.status = VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT;
    return result;
  }
  if (identity.backendType != GraphicsBackendType::VULKAN ||
      identity.physicalDevice != selected.canonicalIdentity || identity.contextGeneration != 0)
  {
    result.status = VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT;
    return result;
  }
  if (selected.apiVersion < VK_API_VERSION_1_3)
  {
    result.status = VulkanDeviceStatus::PHYSICAL_DEVICE_API_VERSION_UNSUPPORTED;
    return result;
  }
  if (!HasExtension(api.enumerateExtensions, selected.handle, Swapchain))
  {
    result.status = VulkanDeviceStatus::REQUIRED_DEVICE_EXTENSION_MISSING;
    return result;
  }

  const bool hasExternalMemoryFd =
      HasExtension(api.enumerateExtensions, selected.handle, ExternalMemoryFd);
  const bool hasExternalMemoryDmaBuf =
      HasExtension(api.enumerateExtensions, selected.handle, ExternalMemoryDmaBuf);
  const bool hasImageDrmFormatModifier =
      HasExtension(api.enumerateExtensions, selected.handle, ImageDrmFormatModifier);
  const bool hasSwapchainMaintenance1 =
      surfaceMaintenance1Enabled &&
      HasExtension(api.enumerateExtensions, selected.handle, SwapchainMaintenance1);
  std::vector<std::string> enabledExtensions{Swapchain};
  // Optional device capability. The ordinary KWin/Wayland image-description
  // route never calls vkSetHdrMetadataEXT. Only the explicit, provenance-gated
  // Gamescope WSI activation path may submit HDR metadata.
  if (HasExtension(api.enumerateExtensions, selected.handle, HdrMetadata))
    enabledExtensions.emplace_back(HdrMetadata);
  if (hasExternalMemoryFd && hasExternalMemoryDmaBuf && hasImageDrmFormatModifier)
  {
    enabledExtensions.emplace_back(ExternalMemoryFd);
    enabledExtensions.emplace_back(ExternalMemoryDmaBuf);
    enabledExtensions.emplace_back(ImageDrmFormatModifier);
  }
  uint32_t count{};
  api.getQueueFamilies(selected.handle, &count, nullptr);
  std::vector<VkQueueFamilyProperties> queueProperties(count);
  api.getQueueFamilies(selected.handle, &count, queueProperties.data());
  std::vector<VkVideoCodecOperationFlagsKHR> videoOperations(count);
  const bool hasVideoQueue = HasExtension(api.enumerateExtensions, selected.handle, VideoQueue);
  if (hasVideoQueue && api.getQueueFamilies2)
  {
    std::vector<VkQueueFamilyProperties2> properties2(count);
    std::vector<VkQueueFamilyVideoPropertiesKHR> videoProperties(count);
    for (uint32_t i = 0; i < count; ++i)
    {
      properties2[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
      videoProperties[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR;
      properties2[i].pNext = &videoProperties[i];
    }
    uint32_t properties2Count = count;
    api.getQueueFamilies2(selected.handle, &properties2Count, properties2.data());
    for (uint32_t i = 0; i < std::min(count, properties2Count); ++i)
      videoOperations[i] = videoProperties[i].videoCodecOperations;
  }
  std::vector<VulkanQueueFamilyCandidate> candidates;
  candidates.reserve(count);
  for (uint32_t index = 0; index < count; ++index)
    candidates.push_back({index, queueProperties[index].queueCount,
                          queueProperties[index].queueFlags,
                          api.getWaylandSupport(selected.handle, index, display) == VK_TRUE,
                          videoOperations[index]});
  const auto queues = SelectQueueFamilies(candidates);
  if (!queues.Succeeded())
  {
    result.status = queues.status == VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE
                        ? VulkanDeviceStatus::NO_GRAPHICS_QUEUE
                        : VulkanDeviceStatus::NO_WAYLAND_PRESENT_QUEUE;
    return result;
  }

  const bool hasVideoDecodeQueue =
      hasVideoQueue && HasExtension(api.enumerateExtensions, selected.handle, VideoDecodeQueue);
  const auto codecExtensionAvailable =
      [&](VkVideoCodecOperationFlagBitsKHR operation, const char* extension)
  {
    if (!hasVideoDecodeQueue || !HasExtension(api.enumerateExtensions, selected.handle, extension))
      return false;
    return std::any_of(candidates.begin(), candidates.end(),
                       [operation](const auto& family)
                       {
                         return family.queueCount &&
                                (family.flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) &&
                                (family.videoCodecOperations & operation);
                       });
  };
  VkVideoCodecOperationFlagsKHR availableOperations{};
  if (codecExtensionAvailable(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, VideoDecodeH264))
    availableOperations |= VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
  if (codecExtensionAvailable(VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, VideoDecodeH265))
    availableOperations |= VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
  if (codecExtensionAvailable(VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, VideoDecodeAV1))
    availableOperations |= VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
  const bool hasVP9Extension =
      codecExtensionAvailable(VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, VideoDecodeVP9);

  VkPhysicalDeviceVulkan12Features supported12{};
  supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR supportedSwapchainMaintenance1{};
  supportedSwapchainMaintenance1.sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR;
  VkPhysicalDeviceVulkan13Features supported13{};
  supported13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  VkPhysicalDeviceVideoDecodeVP9FeaturesKHR supportedVP9{};
  supportedVP9.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR;
  supported13.pNext = hasVP9Extension ? &supportedVP9 : nullptr;
  supported12.pNext = hasSwapchainMaintenance1 ? static_cast<void*>(&supportedSwapchainMaintenance1)
                                               : static_cast<void*>(&supported13);
  supportedSwapchainMaintenance1.pNext = &supported13;
  VkPhysicalDeviceFeatures2 supported{};
  supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  supported.pNext = &supported12;
  api.getFeatures2(selected.handle, &supported);
  if (hasVP9Extension && supportedVP9.videoDecodeVP9)
    availableOperations |= VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
  if (!supported12.hostQueryReset || !supported12.timelineSemaphore)
  {
    result.status = VulkanDeviceStatus::REQUIRED_DEVICE_FEATURE_MISSING;
    return result;
  }
  if (!supported13.dynamicRendering)
  {
    result.status = VulkanDeviceStatus::DYNAMIC_RENDERING_FEATURE_MISSING;
    return result;
  }
  const bool enableSwapchainPresentFence =
      hasSwapchainMaintenance1 && supportedSwapchainMaintenance1.swapchainMaintenance1;
  if (enableSwapchainPresentFence)
  {
    enabledExtensions.emplace_back(SwapchainMaintenance1);
  }
  if (availableOperations)
  {
    enabledExtensions.emplace_back(VideoQueue);
    enabledExtensions.emplace_back(VideoDecodeQueue);
    if (availableOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)
      enabledExtensions.emplace_back(VideoDecodeH264);
    if (availableOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR)
      enabledExtensions.emplace_back(VideoDecodeH265);
    if (availableOperations & VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR)
      enabledExtensions.emplace_back(VideoDecodeAV1);
    if (availableOperations & VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR)
      enabledExtensions.emplace_back(VideoDecodeVP9);
  }
  VkPhysicalDeviceTimelineSemaphoreProperties timelineProperties{};
  timelineProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES;
  VkPhysicalDeviceProperties2 deviceProperties{};
  deviceProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  deviceProperties.pNext = &timelineProperties;
  api.getProperties2(selected.handle, &deviceProperties);
  // FFmpeg's Vulkan decoder records synchronization2 barriers and submissions on this device
  // (it receives this feature chain), so enable the feature wherever the device supports it.
  const bool enableSynchronization2 = supported13.synchronization2 == VK_TRUE;
  auto enabledFeatureChain = std::make_shared<VulkanEnabledFeatureChain>(
      enableSwapchainPresentFence, availableOperations, enableSynchronization2);
  std::vector<uint32_t> requestedFamilies{queues.graphicsFamily};
  if (queues.presentFamily != queues.graphicsFamily)
    requestedFamilies.push_back(queues.presentFamily);
  for (const auto operation :
       {VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
        VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR})
  {
    if (!(availableOperations & operation))
      continue;
    const uint32_t family = SelectVideoDecodeFamily(candidates, operation, queues.graphicsFamily,
                                                    queues.presentFamily, true);
    if (family != UINT32_MAX && std::find(requestedFamilies.begin(), requestedFamilies.end(),
                                          family) == requestedFamilies.end())
      requestedFamilies.push_back(family);
  }
  const float priority = 1.0F;
  std::vector<VkDeviceQueueCreateInfo> queueInfos(requestedFamilies.size());
  for (uint32_t i = 0; i < requestedFamilies.size(); ++i)
  {
    queueInfos[i].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfos[i].queueFamilyIndex = requestedFamilies[i];
    queueInfos[i].queueCount = 1;
    queueInfos[i].pQueuePriorities = &priority;
  }
  // Retain the complete physical inventory. A zero createdQueueCount explicitly
  // means the family cannot be offered to a borrower on this VkDevice.
  std::vector<VulkanDeviceQueueFamily> createdQueueFamilies;
  createdQueueFamilies.reserve(count);
  for (uint32_t family = 0; family < count; ++family)
  {
    const auto candidate =
        std::find_if(candidates.begin(), candidates.end(),
                     [family](const auto& item) { return item.index == family; });
    const bool requested = std::find(requestedFamilies.begin(), requestedFamilies.end(), family) !=
                           requestedFamilies.end();
    VkVideoCodecOperationFlagsKHR operations =
        candidate == candidates.end() ? 0 : candidate->videoCodecOperations;
    operations &= availableOperations;
    createdQueueFamilies.push_back(
        {family,
         queueProperties[family].queueCount,
         requested ? 1u : 0u,
         queueProperties[family].queueFlags,
         candidate != candidates.end() && candidate->waylandPresentSupported,
         {},
         candidate == candidates.end() ? 0 : candidate->videoCodecOperations,
         operations,
         hasVideoQueue && api.getQueueFamilies2 != nullptr,
         queueProperties[family].timestampValidBits});
  }

  VkDeviceCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  createInfo.pNext = &enabledFeatureChain->features;
  createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
  createInfo.pQueueCreateInfos = queueInfos.data();
  std::vector<const char*> enabledExtensionNames;
  enabledExtensionNames.reserve(enabledExtensions.size());
  for (const auto& extension : enabledExtensions)
    enabledExtensionNames.push_back(extension.c_str());
  createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensionNames.size());
  createInfo.ppEnabledExtensionNames = enabledExtensionNames.data();
  VkDevice device{};
  if (api.createDevice(selected.handle, &createInfo, nullptr, &device) != VK_SUCCESS ||
      device == VK_NULL_HANDLE)
  {
    result.status = VulkanDeviceStatus::DEVICE_CREATION_FAILED;
    return result;
  }
  VkQueue graphicsQueue{}, presentQueue{};
  api.getDeviceQueue(device, queues.graphicsFamily, 0, &graphicsQueue);
  api.getDeviceQueue(device, queues.presentFamily, 0, &presentQueue);
  if (!graphicsQueue || !presentQueue)
  {
    api.destroyDevice(device, nullptr);
    result.status = VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED;
    return result;
  }
  for (auto& family : createdQueueFamilies)
  {
    if (!family.createdQueueCount)
      continue;
    VkQueue queue{};
    api.getDeviceQueue(device, family.familyIndex, 0, &queue);
    if (!queue)
    {
      api.destroyDevice(device, nullptr);
      result.status = VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED;
      return result;
    }
    family.createdQueues.push_back(queue);
  }
  VulkanDynamicRenderingCommands dynamicRenderingCommands;
  dynamicRenderingCommands.beginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(
      api.getDeviceProcAddr(device, "vkCmdBeginRendering"));
  dynamicRenderingCommands.endRendering =
      reinterpret_cast<PFN_vkCmdEndRendering>(api.getDeviceProcAddr(device, "vkCmdEndRendering"));
  if (!dynamicRenderingCommands.IsValid())
  {
    api.destroyDevice(device, nullptr);
    result.status = VulkanDeviceStatus::DYNAMIC_RENDERING_FUNCTION_MISSING;
    return result;
  }
  identity.contextGeneration = NextGeneration();
  result.device = std::make_unique<VulkanDevice>(
      instance, selected.handle, device, api.destroyDevice, queues.graphicsFamily,
      queues.presentFamily, graphicsQueue, presentQueue, identity, std::move(enabledExtensions),
      timelineProperties.maxTimelineSemaphoreValueDifference, dynamicRenderingCommands,
      selected.apiVersion, api.waitIdle, std::move(enabledFeatureChain),
      std::move(createdQueueFamilies), deviceProperties.properties.limits.timestampPeriod,
      deviceProperties.properties.limits.maxImageDimension2D,
      deviceProperties.properties.deviceType);
  result.status = queues.status == VulkanQueueSelectionStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT
                      ? VulkanDeviceStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT
                      : VulkanDeviceStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT;
  return result;
}
} // namespace KODI::RENDERING::VULKAN

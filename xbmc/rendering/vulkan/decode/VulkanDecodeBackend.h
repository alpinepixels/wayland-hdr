#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN::DECODE
{
struct VulkanQueueFamilyDescriptor
{
  uint32_t familyIndex{};
  // Physical-device inventory count; it does not imply Kodi created these queues.
  uint32_t queueCount{};
  // Number of queues Kodi actually created and made available to consumers.
  uint32_t createdQueueCount{};
  VkQueueFlags queueFlags{};
  VkVideoCodecOperationFlagsKHR videoCodecOperations{};
  bool presentSupported{};
  bool videoCodecOperationsKnown{};
};

// Owning feature snapshot. If features.pNext is non-null, pNextOwner must retain
// the entire stable chain (including any data referenced by its nodes) for at
// least as long as any FFmpeg device context created from this backend.
struct VulkanEnabledFeatureSnapshot
{
  VulkanEnabledFeatureSnapshot() { features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; }
  VkPhysicalDeviceFeatures2 features{};
  std::shared_ptr<const void> pNextOwner;
};

// Snapshot of the canonical Vulkan backend. Vulkan handles remain borrowed from
// Kodi's backend lease; enabled feature-chain storage has an explicit owner.
struct VulkanDecodeBackend
{
  VkInstance instance{VK_NULL_HANDLE};
  VkPhysicalDevice physicalDevice{VK_NULL_HANDLE};
  VkDevice device{VK_NULL_HANDLE};
  PFN_vkGetInstanceProcAddr getInstanceProcAddr{};
  uint32_t apiVersion{};
  VulkanEnabledFeatureSnapshot enabledFeatures;
  std::vector<std::string> enabledInstanceExtensions;
  std::vector<std::string> enabledDeviceExtensions;
  std::vector<VulkanQueueFamilyDescriptor> queueFamilies;
  // Retains the external runtime lease while FFmpeg owns this adopted device context.
  std::shared_ptr<const void> lifetimeOwner;
};
} // namespace KODI::RENDERING::VULKAN::DECODE

#pragma once

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
//! Native descriptor operations owned by Vulkan pipeline/descriptor construction.
struct VulkanDescriptorNativeApi
{
  PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout{vkCreateDescriptorSetLayout};
  PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout{vkDestroyDescriptorSetLayout};
  PFN_vkCreateDescriptorPool createDescriptorPool{vkCreateDescriptorPool};
  PFN_vkDestroyDescriptorPool destroyDescriptorPool{vkDestroyDescriptorPool};
  PFN_vkAllocateDescriptorSets allocateDescriptorSets{vkAllocateDescriptorSets};
  PFN_vkUpdateDescriptorSets updateDescriptorSets{vkUpdateDescriptorSets};
  PFN_vkCreateSampler createSampler{vkCreateSampler};
  PFN_vkDestroySampler destroySampler{vkDestroySampler};
};
} // namespace KODI::RENDERING::VULKAN

#include "../VulkanCompositionPipeline.h"
#include "../VulkanNativeRuntimeBuilder.h"
#include "../VulkanRuntimeSdrOutputDescriptor.h"

#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING;

namespace
{
struct DescriptorState
{
  int layoutCreates{};
  int layoutDestroys{};
  std::vector<VkDescriptorSetLayoutBinding> bindings;
  int poolCreates{};
  int poolDestroys{};
  int setAllocations{};
  int samplerCreates{};
  int samplerDestroys{};
  int updateCalls{};
  VkImageView lastView{};
  VkImageLayout lastLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  std::vector<VkFilter> samplerFilters;
  std::vector<VkSampler> writtenSamplers;
};

DescriptorState* g_descriptorState{};

VKAPI_ATTR VkResult VKAPI_CALL CreateLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* info,
                                            const VkAllocationCallbacks*, VkDescriptorSetLayout* out)
{
  ++g_descriptorState->layoutCreates;
  g_descriptorState->bindings.assign(info->pBindings, info->pBindings + info->bindingCount);
  *out = reinterpret_cast<VkDescriptorSetLayout>(0x200);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyLayout(VkDevice, VkDescriptorSetLayout,
                                         const VkAllocationCallbacks*)
{
  ++g_descriptorState->layoutDestroys;
}

VKAPI_ATTR VkResult VKAPI_CALL CreatePool(VkDevice, const VkDescriptorPoolCreateInfo*,
                                          const VkAllocationCallbacks*, VkDescriptorPool* pool)
{
  ++g_descriptorState->poolCreates;
  *pool = reinterpret_cast<VkDescriptorPool>(0x101);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyPool(VkDevice, VkDescriptorPool,
                                       const VkAllocationCallbacks*)
{
  ++g_descriptorState->poolDestroys;
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateSet(VkDevice, const VkDescriptorSetAllocateInfo*,
                                           VkDescriptorSet* set)
{
  ++g_descriptorState->setAllocations;
  *set = reinterpret_cast<VkDescriptorSet>(0x102);
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSampler(VkDevice,
                                             const VkSamplerCreateInfo* info,
                                             const VkAllocationCallbacks*,
                                             VkSampler* sampler)
{
  ++g_descriptorState->samplerCreates;
  g_descriptorState->samplerFilters.push_back(info->magFilter);
  *sampler = reinterpret_cast<VkSampler>(0x103 + g_descriptorState->samplerCreates);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySampler(VkDevice, VkSampler,
                                          const VkAllocationCallbacks*)
{
  ++g_descriptorState->samplerDestroys;
}
VKAPI_ATTR void VKAPI_CALL UpdateSets(VkDevice, uint32_t count, const VkWriteDescriptorSet* writes,
                                      uint32_t, const VkCopyDescriptorSet*)
{
  ++g_descriptorState->updateCalls;
  if (count && writes[0].pImageInfo)
  {
    g_descriptorState->lastView = writes[0].pImageInfo->imageView;
    g_descriptorState->lastLayout = writes[0].pImageInfo->imageLayout;
    for (uint32_t i = 0; i < count; ++i)
      g_descriptorState->writtenSamplers.push_back(writes[i].pImageInfo->sampler);
  }
}

VulkanDescriptorNativeApi FakeDescriptorApi()
{
  VulkanDescriptorNativeApi api;
  api.createDescriptorSetLayout = CreateLayout;
  api.destroyDescriptorSetLayout = DestroyLayout;
  api.createDescriptorPool = CreatePool;
  api.destroyDescriptorPool = DestroyPool;
  api.allocateDescriptorSets = AllocateSet;
  api.createSampler = CreateSampler;
  api.destroySampler = DestroySampler;
  api.updateDescriptorSets = UpdateSets;
  return api;
}

VulkanDevice FakeDevice()
{
  const GraphicsExecutionContextIdentity identity{GraphicsBackendType::VULKAN,
                                                    GraphicsPhysicalDeviceIdentity{5}, 17};
  return VulkanDevice(reinterpret_cast<VkInstance>(0x11), reinterpret_cast<VkPhysicalDevice>(0x12),
                      reinterpret_cast<VkDevice>(0x13), nullptr, 0, 0,
                      reinterpret_cast<VkQueue>(0x14), reinterpret_cast<VkQueue>(0x14), identity);
}
} // namespace

TEST(VulkanNativeRuntimeApisTest, ProductionDefaultsBindCurrentNativeOperations)
{
  const VulkanNativeRuntimeApis apis;
  EXPECT_EQ(apis.surface.createSurface, vkCreateWaylandSurfaceKHR);
  EXPECT_EQ(apis.surface.destroySurface, vkDestroySurfaceKHR);
  EXPECT_EQ(apis.surfaceFacts.getCapabilities, vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
  EXPECT_EQ(apis.surfaceFacts.getFormats, vkGetPhysicalDeviceSurfaceFormatsKHR);
  EXPECT_EQ(apis.swapchain.createSwapchain, vkCreateSwapchainKHR);
  EXPECT_EQ(apis.swapchain.acquireNextImage, vkAcquireNextImageKHR);
  EXPECT_EQ(apis.swapchain.queuePresent, vkQueuePresentKHR);
  EXPECT_EQ(apis.descriptors.createDescriptorPool, vkCreateDescriptorPool);
  EXPECT_EQ(apis.descriptors.updateDescriptorSets, vkUpdateDescriptorSets);
  EXPECT_EQ(apis.presentation.cmdCopyImage, vkCmdCopyImage);
}

TEST(VulkanNativeRuntimeApisTest, CompositionAndOutputDescriptorsUseInjectedOperations)
{
  DescriptorState state;
  g_descriptorState = &state;
  auto device = FakeDevice();
  const auto api = FakeDescriptorApi();
  const auto layout = reinterpret_cast<VkDescriptorSetLayout>(0x201);
  const auto view = reinterpret_cast<VkImageView>(0x202);
  {
    const VulkanCompositionDescriptorImages images{
        VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VulkanCompositionMode::GUI_ONLY};
    auto result = CreateVulkanCompositionDescriptorSet(device, layout, images, api);
    ASSERT_NE(result.descriptorSet, nullptr);
    EXPECT_EQ(result.descriptorSet->Set(), reinterpret_cast<VkDescriptorSet>(0x102));
    EXPECT_EQ(state.lastView, view);
    EXPECT_EQ(state.lastLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  }
  {
    auto descriptor = VulkanRuntimeSdrOutputDescriptor::Create(
        device, layout, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 9, api);
    ASSERT_NE(descriptor, nullptr);
    EXPECT_EQ(descriptor->Set(), reinterpret_cast<VkDescriptorSet>(0x102));
    EXPECT_EQ(state.lastView, view);
  }
  {
    const VulkanCompositionDescriptorImages images{
        reinterpret_cast<VkImageView>(0x203), view, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VulkanCompositionMode::VIDEO_GUI};
    auto result = CreateVulkanCompositionDescriptorSet(device, layout, images, api);
    ASSERT_NE(result.descriptorSet, nullptr);
    EXPECT_EQ(result.descriptorSet->Binding().videoSampling,
              VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP);
    EXPECT_NE(result.descriptorSet->VideoSampler(), result.descriptorSet->GuiSampler());
    ASSERT_EQ(state.samplerFilters.size(), 4U);
    EXPECT_EQ(state.samplerFilters[2], VK_FILTER_NEAREST);
    EXPECT_EQ(state.samplerFilters[3], VK_FILTER_LINEAR);
    ASSERT_EQ(state.writtenSamplers.size(), 4U);
    EXPECT_EQ(state.writtenSamplers[2], result.descriptorSet->VideoSampler());
    EXPECT_EQ(state.writtenSamplers[3], result.descriptorSet->GuiSampler());
  }
  EXPECT_EQ(state.poolCreates, 3);
  EXPECT_EQ(state.poolDestroys, 3);
  EXPECT_EQ(state.setAllocations, 3);
  EXPECT_EQ(state.samplerCreates, 4);
  EXPECT_EQ(state.samplerDestroys, 4);
  EXPECT_EQ(state.updateCalls, 3);
  g_descriptorState = nullptr;
}

TEST(VulkanNativeRuntimeApisTest, CompositionDescriptorLayoutDoesNotRequireGraphicsPipeline)
{
  DescriptorState state;
  g_descriptorState = &state;
  auto device = FakeDevice();
  const auto api = FakeDescriptorApi();
  for (const auto mode : {VulkanCompositionMode::GUI_ONLY, VulkanCompositionMode::VIDEO_ONLY,
                          VulkanCompositionMode::VIDEO_GUI})
  {
    const auto layout = CreateVulkanCompositionDescriptorLayout(device, mode, api);
    ASSERT_NE(layout, VK_NULL_HANDLE);
    ASSERT_EQ(state.bindings.size(), VulkanCompositionDescriptorSamplersPerSet(mode));
    EXPECT_EQ(state.bindings.front().binding, mode == VulkanCompositionMode::GUI_ONLY
                                                  ? VULKAN_COMPOSITION_GUI_BINDING
                                                  : VULKAN_COMPOSITION_VIDEO_BINDING);
    if (mode == VulkanCompositionMode::VIDEO_GUI)
    {
      EXPECT_EQ(state.bindings.back().binding, VULKAN_COMPOSITION_GUI_BINDING);
    }
    for (const auto& binding : state.bindings)
    {
      EXPECT_EQ(binding.descriptorType, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
      EXPECT_EQ(binding.descriptorCount, 1U);
      EXPECT_EQ(binding.stageFlags, VK_SHADER_STAGE_FRAGMENT_BIT);
    }
    VulkanCompositionDescriptorImages images{};
    images.mode = mode;
    if (IsVideoCompositionMode(mode))
    {
      images.videoImageView = reinterpret_cast<VkImageView>(0x203);
      images.videoLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    if (HasGuiCompositionInput(mode))
    {
      images.guiImageView = reinterpret_cast<VkImageView>(0x204);
      images.guiLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    auto result = CreateVulkanCompositionDescriptorSet(device, layout, images, api);
    ASSERT_TRUE(result.descriptorSet);
    EXPECT_EQ(result.descriptorSet->Layout(), layout);
    EXPECT_EQ(result.descriptorSet->Binding().mode, mode);
    result.descriptorSet.reset();
    api.destroyDescriptorSetLayout(device.Get(), layout, nullptr);
  }
  EXPECT_EQ(CreateVulkanCompositionDescriptorLayout(
                device, static_cast<VulkanCompositionMode>(-1), api), VK_NULL_HANDLE);
  EXPECT_EQ(state.layoutCreates, 3);
  EXPECT_EQ(state.layoutDestroys, 3);
  g_descriptorState = nullptr;
}

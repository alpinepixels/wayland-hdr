#include "rendering/vulkan/VulkanDevice.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
VkPhysicalDevice g_physical = reinterpret_cast<VkPhysicalDevice>(0x11);
VkDevice g_device = reinterpret_cast<VkDevice>(0x22);
VkQueue g_queue = reinterpret_cast<VkQueue>(0x33);
uint32_t g_queueInfoCount{};
uint32_t g_queueFamilyIndices[2]{};
uint32_t g_destroyCount{};
bool g_swapchain{true};
bool g_externalMemoryFd{};
bool g_externalMemoryDmaBuf{};
bool g_imageDrmModifier{};
bool g_swapchainMaintenance1{};
bool g_hdrMetadata{};
bool g_swapchainMaintenanceFeature{};
bool g_videoDecode{};
bool g_videoShared{};
bool g_dynamicRenderingFeature{true};
bool g_reverseExtensions{};
uint64_t g_timelineLimit{UINT64_MAX};
bool g_features{true};
bool g_split{};
uint32_t g_selectedApiVersion{VK_API_VERSION_1_3};
VkPhysicalDeviceType g_physicalDeviceType{VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU};
VkPhysicalDeviceVulkan13Features g_enabledDynamic{};
VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR g_enabledSwapchainMaintenance{};
VkResult g_waitIdleResult{VK_SUCCESS};
int g_waitIdleCalls{};

VKAPI_ATTR void VKAPI_CALL GetQueues(VkPhysicalDevice,
                                     uint32_t* count,
                                     VkQueueFamilyProperties* props)
{
  if (!props)
  {
    *count = 2;
    return;
  }
  props[0] = {};
  props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
  if (g_videoDecode && g_videoShared)
    props[0].queueFlags |= VK_QUEUE_VIDEO_DECODE_BIT_KHR;
  props[0].queueCount = 1;
  props[1] = {};
  props[1].queueCount = 1;
  if (g_videoDecode)
    props[1].queueFlags = VK_QUEUE_VIDEO_DECODE_BIT_KHR;
}
VKAPI_ATTR void VKAPI_CALL GetQueues2(VkPhysicalDevice,
                                      uint32_t* count,
                                      VkQueueFamilyProperties2* props)
{
  if (!props)
  {
    *count = 2;
    return;
  }
  for (uint32_t i = 0; i < *count; ++i)
  {
    auto* video = static_cast<VkQueueFamilyVideoPropertiesKHR*>(props[i].pNext);
    if (video)
      video->videoCodecOperations = g_videoDecode && i == (g_videoShared ? 0U : 1U)
                                        ? VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR
                                        : 0;
  }
}
VKAPI_ATTR VkBool32 VKAPI_CALL Wayland(VkPhysicalDevice, uint32_t index, wl_display*)
{
  return (g_split ? index == 1 : index == 0) ? VK_TRUE : VK_FALSE;
}
VKAPI_ATTR VkResult VKAPI_CALL Extensions(VkPhysicalDevice,
                                          const char*,
                                          uint32_t* count,
                                          VkExtensionProperties* props)
{
  if (!props)
  {
    *count = (g_swapchain ? 1U : 0U) + (g_externalMemoryFd ? 1U : 0U) +
             (g_externalMemoryDmaBuf ? 1U : 0U) + (g_imageDrmModifier ? 1U : 0U) +
             (g_swapchainMaintenance1 ? 1U : 0U) + (g_hdrMetadata ? 1U : 0U) +
             (g_videoDecode ? 3U : 0U);
    return VK_SUCCESS;
  }
  uint32_t index = 0;
  const auto add = [&props, &index](bool enabled, const char* name)
  {
    if (enabled)
      std::strncpy(props[index++].extensionName, name, VK_MAX_EXTENSION_NAME_SIZE);
  };
  if (!g_reverseExtensions)
  {
    add(g_swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    add(g_externalMemoryFd, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    add(g_externalMemoryDmaBuf, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    add(g_imageDrmModifier, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
    add(g_swapchainMaintenance1, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    add(g_hdrMetadata, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
  }
  else
  {
    add(g_imageDrmModifier, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
    add(g_externalMemoryDmaBuf, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    add(g_externalMemoryFd, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    add(g_swapchain, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    add(g_swapchainMaintenance1, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    add(g_hdrMetadata, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
    add(g_videoDecode, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
  }
  *count = index;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Features(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features)
{
  auto* v12 = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(features->pNext);
  v12->hostQueryReset = g_features;
  v12->timelineSemaphore = g_features;
  auto* dynamic = reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(v12->pNext);
  if (dynamic->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR)
  {
    auto* maintenance =
        reinterpret_cast<VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(v12->pNext);
    maintenance->swapchainMaintenance1 = g_swapchainMaintenanceFeature;
    dynamic = reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(maintenance->pNext);
  }
  dynamic->dynamicRendering = g_dynamicRenderingFeature;
}
VKAPI_ATTR void VKAPI_CALL Properties(VkPhysicalDevice, VkPhysicalDeviceProperties2* properties)
{
  properties->properties.deviceType = g_physicalDeviceType;
  auto* timeline =
      reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreProperties*>(properties->pNext);
  timeline->maxTimelineSemaphoreValueDifference = g_timelineLimit;
}
VKAPI_ATTR VkResult VKAPI_CALL Create(VkPhysicalDevice,
                                      const VkDeviceCreateInfo* info,
                                      const VkAllocationCallbacks*,
                                      VkDevice* device)
{
  g_queueInfoCount = info->queueCreateInfoCount;
  for (uint32_t i = 0; i < std::min(g_queueInfoCount, 2U); ++i)
    g_queueFamilyIndices[i] = info->pQueueCreateInfos[i].queueFamilyIndex;
  const auto* enabledFeatures = static_cast<const VkPhysicalDeviceFeatures2*>(info->pNext);
  const auto* enabled12 =
      static_cast<const VkPhysicalDeviceVulkan12Features*>(enabledFeatures->pNext);
  const auto* next = static_cast<const VkBaseOutStructure*>(enabled12->pNext);
  if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR)
  {
    g_enabledSwapchainMaintenance =
        *reinterpret_cast<const VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(next);
    next = static_cast<const VkBaseOutStructure*>(next->pNext);
  }
  g_enabledDynamic = *reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(next);
  *device = g_device;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Destroy(VkDevice, const VkAllocationCallbacks*)
{
  ++g_destroyCount;
}
VKAPI_ATTR VkResult VKAPI_CALL WaitIdle(VkDevice)
{
  ++g_waitIdleCalls;
  return g_waitIdleResult;
}
VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* queue)
{
  *queue = g_queue;
}
VKAPI_ATTR void VKAPI_CALL BeginRendering(VkCommandBuffer, const VkRenderingInfoKHR*)
{
}
VKAPI_ATTR void VKAPI_CALL EndRendering(VkCommandBuffer)
{
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice, const char* name)
{
  if (std::strcmp(name, "vkCmdBeginRendering") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(BeginRendering);
  if (std::strcmp(name, "vkCmdEndRendering") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(EndRendering);
  return nullptr;
}

VulkanDeviceNativeApi Api()
{
  return {GetQueues, Wayland,        Extensions,        Features, Properties, Create,
          Destroy,   GetDeviceQueue, GetDeviceProcAddr, WaitIdle, GetQueues2};
}
VulkanPhysicalDeviceCandidate Selected()
{
  return {g_physical,
          g_selectedApiVersion,
          GraphicsPhysicalDeviceIdentity{7},
          true,
          true,
          "selected",
          1,
          2};
}
GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 0};
}

class VulkanDeviceTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_destroyCount = 0;
    g_swapchain = true;
    g_externalMemoryFd = false;
    g_externalMemoryDmaBuf = false;
    g_imageDrmModifier = false;
    g_swapchainMaintenance1 = false;
    g_hdrMetadata = false;
    g_swapchainMaintenanceFeature = false;
    g_videoDecode = false;
    g_videoShared = false;
    g_dynamicRenderingFeature = true;
    g_reverseExtensions = false;
    g_timelineLimit = UINT64_MAX;
    g_features = true;
    g_split = false;
    g_selectedApiVersion = VK_API_VERSION_1_3;
    g_physicalDeviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    g_enabledDynamic = {};
    g_enabledSwapchainMaintenance = {};
    g_queueInfoCount = 0;
    g_queueFamilyIndices[0] = 0;
    g_queueFamilyIndices[1] = 0;
    g_queue = reinterpret_cast<VkQueue>(0x33);
    g_waitIdleResult = VK_SUCCESS;
    g_waitIdleCalls = 0;
  }
};

TEST_F(VulkanDeviceTest, RetainsAuthoritativePhysicalDeviceType)
{
  g_physicalDeviceType = VK_PHYSICAL_DEVICE_TYPE_CPU;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.device->PhysicalDeviceType(), VK_PHYSICAL_DEVICE_TYPE_CPU);
}

TEST_F(VulkanDeviceTest, DiscoversVideoOperationAndCreatesSeparateUsableQueue)
{
  g_videoDecode = true;
  auto api = Api();
  auto result = CreateVulkanDevice(api, Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                   reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(g_queueInfoCount, 2U);
  const auto& families = result.device->QueueFamilies();
  ASSERT_EQ(families.size(), 2U);
  EXPECT_EQ(families[1].physicalQueueCount, 1U);
  EXPECT_EQ(families[1].createdQueueCount, 1U);
  EXPECT_EQ(families[1].videoCodecOperations, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR);
  EXPECT_TRUE(families[1].videoCodecOperationsKnown);
  EXPECT_EQ(result.device->QueueAuthority().Queue({1, 0}), g_queue);
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 4U);
}

TEST_F(VulkanDeviceTest, SharedGraphicsVideoFamilyCreatesOnlyOneQueueRequest)
{
  g_videoDecode = true;
  g_videoShared = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(g_queueInfoCount, 1U);
  ASSERT_EQ(result.device->QueueFamilies().size(), 2U);
  EXPECT_EQ(result.device->QueueFamilies()[0].createdQueueCount, 1U);
  EXPECT_EQ(result.device->QueueFamilies()[1].createdQueueCount, 0U);
}

TEST_F(VulkanDeviceTest, OptionalHdrMetadataIsEnabledOnlyWhenAdvertised)
{
  auto noExtension = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                        Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(noExtension.device);
  EXPECT_FALSE(noExtension.device->Capabilities().HdrMetadataEnabled());

  g_hdrMetadata = true;
  auto available = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                      Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(available.device);
  EXPECT_TRUE(available.device->Capabilities().HdrMetadataEnabled());
  EXPECT_NE(std::find(available.device->EnabledDeviceExtensions().begin(),
                      available.device->EnabledDeviceExtensions().end(),
                      VK_EXT_HDR_METADATA_EXTENSION_NAME),
            available.device->EnabledDeviceExtensions().end());
}

TEST_F(VulkanDeviceTest, CombinedCreatesOneQueueInfoAndPublishesIdentity)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55), true);
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.status, VulkanDeviceStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT);
  EXPECT_EQ(g_queueInfoCount, 1U);
  EXPECT_EQ(result.device->ExecutionContext().backendType, GraphicsBackendType::VULKAN);
  EXPECT_EQ(result.device->ExecutionContext().physicalDevice, GraphicsPhysicalDeviceIdentity{7});
  EXPECT_NE(result.device->ExecutionContext().contextGeneration, 0U);
}

TEST_F(VulkanDeviceTest, DeviceIdleSuccessProducesExactTerminalAuthorityAndClosesQueues)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  const auto context = result.device->ExecutionContext();

  auto attempt = result.device->EstablishTerminalTeardownAuthority();

  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority);
  EXPECT_TRUE(attempt.authority->IsValid());
  EXPECT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN);
  EXPECT_EQ(attempt.authority->Device(), result.device->Get());
  EXPECT_EQ(attempt.authority->ExecutionContext(), context);
  EXPECT_EQ(attempt.result, VK_SUCCESS);
  EXPECT_EQ(g_waitIdleCalls, 1);
  EXPECT_TRUE(result.device->QueueAuthority().IsClosedForTerminalTeardown());
  EXPECT_FALSE(result.device->QueueAuthority().Queue({0, 0}));
  EXPECT_FALSE(result.device->QueueAuthority().Acquire({0, 0}));
}

TEST_F(VulkanDeviceTest, DeviceLostWaitProducesOnlyTheDeviceLostDisposition)
{
  g_waitIdleResult = VK_ERROR_DEVICE_LOST;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);

  auto attempt = result.device->EstablishTerminalTeardownAuthority();

  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority);
  EXPECT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  EXPECT_EQ(attempt.authority->Result(), VK_ERROR_DEVICE_LOST);
}

TEST_F(VulkanDeviceTest, OtherWaitFailuresProduceNoAuthorityAndMayBeRetried)
{
  for (const auto failure : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                             VK_ERROR_UNKNOWN, VK_ERROR_VALIDATION_FAILED_EXT})
  {
    g_waitIdleResult = failure;
    auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                     Identity(), reinterpret_cast<VkInstance>(0x55));
    ASSERT_TRUE(result.device);

    auto failed = result.device->EstablishTerminalTeardownAuthority();
    EXPECT_EQ(failed.status, VulkanDeviceTerminalTeardownStatus::WAIT_FAILED);
    EXPECT_EQ(failed.result, failure);
    EXPECT_FALSE(failed.authority);
    EXPECT_TRUE(result.device->QueueAuthority().IsClosedForTerminalTeardown());

    g_waitIdleResult = VK_SUCCESS;
    auto retried = result.device->EstablishTerminalTeardownAuthority();
    EXPECT_EQ(retried.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
    EXPECT_TRUE(retried.authority.has_value());
  }
}

TEST_F(VulkanDeviceTest, RecreatedDeviceGetsAContextThatRejectsStaleAuthorityIdentity)
{
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  EXPECT_EQ(first.device->Get(), second.device->Get());
  EXPECT_NE(first.device->ExecutionContext(), second.device->ExecutionContext());
  auto firstAuthority = first.device->EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(firstAuthority.authority);
  EXPECT_NE(firstAuthority.authority->ExecutionContext(), second.device->ExecutionContext());
}

TEST_F(VulkanDeviceTest, MissingSwapchainFailsBeforeDeviceCreation)
{
  g_swapchain = false;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::REQUIRED_DEVICE_EXTENSION_MISSING);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, PhysicalDeviceVulkan12FailsClosed)
{
  g_selectedApiVersion = VK_API_VERSION_1_2;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::PHYSICAL_DEVICE_API_VERSION_UNSUPPORTED);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, ApiVersionIsRetainedExactly)
{
  g_selectedApiVersion = VK_API_VERSION_1_3;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.device->ApiVersion(), VK_API_VERSION_1_3);
  g_selectedApiVersion = VK_MAKE_API_VERSION(0, 1, 4, 0);
  auto newer = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(newer.device);
  EXPECT_EQ(newer.device->ApiVersion(), VK_MAKE_API_VERSION(0, 1, 4, 0));
}

TEST_F(VulkanDeviceTest, SplitCreatesTwoDistinctQueueInfos)
{
  g_split = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.status, VulkanDeviceStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT);
  EXPECT_EQ(g_queueInfoCount, 2U);
  EXPECT_NE(g_queueFamilyIndices[0], g_queueFamilyIndices[1]);
}

TEST_F(VulkanDeviceTest, MissingLibplaceboFeatureFailsBeforeDeviceCreation)
{
  g_features = false;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::REQUIRED_DEVICE_FEATURE_MISSING);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, DynamicRenderingExtensionIsNotRequired)
{
  // Core Vulkan 1.3 dynamic rendering does not require the KHR extension.
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_TRUE(result.device);
}

TEST_F(VulkanDeviceTest, DynamicRenderingFeatureIsRequired)
{
  g_dynamicRenderingFeature = true;
  g_features = true;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_TRUE(result.device->Capabilities().DynamicRenderingEnabled());
  EXPECT_EQ(g_enabledDynamic.sType, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
  EXPECT_EQ(g_enabledDynamic.dynamicRendering, VK_TRUE);
}

TEST_F(VulkanDeviceTest, DynamicRenderingFeatureFalseFailsClosed)
{
  g_dynamicRenderingFeature = false;
  g_features = true;
  // The mock uses this flag for the dynamic-rendering feature independently
  // of the required Vulkan 1.2 features.
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::DYNAMIC_RENDERING_FEATURE_MISSING);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, BaselineOnlyDeviceSucceedsWithoutDirectDmaBuf)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().DirectDmaBufImportCapable());
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, OptionalPresentFenceCapabilityIsEnabledOnlyWhenFullySupported)
{
  g_swapchainMaintenance1 = true;
  g_swapchainMaintenanceFeature = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55), true);
  ASSERT_TRUE(result.device);
  EXPECT_TRUE(result.device->Capabilities().SwapchainPresentFenceEnabled());
  EXPECT_TRUE(result.device->Capabilities().SwapchainMaintenance1Enabled());
  EXPECT_TRUE(result.device->Capabilities().SwapchainImageReleaseEnabled());
  EXPECT_EQ(g_enabledSwapchainMaintenance.swapchainMaintenance1, VK_TRUE);
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 2U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[1],
            VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, MissingSwapchainMaintenanceDependencyDoesNotRequireFeature)
{
  g_swapchainMaintenance1 = true;
  g_swapchainMaintenanceFeature = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55), false);
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().SwapchainPresentFenceEnabled());
  EXPECT_FALSE(result.device->Capabilities().SwapchainMaintenance1Enabled());
  EXPECT_FALSE(result.device->Capabilities().SwapchainImageReleaseEnabled());
  EXPECT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
}

TEST_F(VulkanDeviceTest, UnsupportedSwapchainMaintenanceFeatureKeepsBackendAvailable)
{
  g_swapchainMaintenance1 = true;
  g_swapchainMaintenanceFeature = false;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55), true);
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().SwapchainPresentFenceEnabled());
  EXPECT_FALSE(result.device->Capabilities().SwapchainMaintenance1Enabled());
  EXPECT_FALSE(result.device->Capabilities().SwapchainImageReleaseEnabled());
  EXPECT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
}

TEST_F(VulkanDeviceTest, TimelinePropertySnapshotIsRetained)
{
  g_timelineLimit = 41;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.device->TimelineSemaphoreMaxValueDifference(), 41U);
  auto moved = std::move(result.device);
  EXPECT_EQ(moved->TimelineSemaphoreMaxValueDifference(), 41U);
}

TEST_F(VulkanDeviceTest, ReconstructionGetsFreshTimelinePropertySnapshot)
{
  g_timelineLimit = 41;
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  g_timelineLimit = 73;
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  EXPECT_EQ(first.device->TimelineSemaphoreMaxValueDifference(), 41U);
  EXPECT_EQ(second.device->TimelineSemaphoreMaxValueDifference(), 73U);
}

TEST_F(VulkanDeviceTest, CompleteExternalGroupIsEnabled)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  g_imageDrmModifier = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_TRUE(result.device->Capabilities().DirectDmaBufImportCapable());
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 4U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[1], VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[2],
            VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[3],
            VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, PartialExternalGroupsDoNotClaimCapability)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().DirectDmaBufImportCapable());
  EXPECT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
}

TEST_F(VulkanDeviceTest, OnlyExternalMemoryFdDoesNotClaimCapability)
{
  g_externalMemoryFd = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().DirectDmaBufImportCapable());
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, FdPlusDmaBufWithoutModifierDoesNotClaimCapability)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().DirectDmaBufImportCapable());
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, ModifierWithoutCompleteFdPathDoesNotClaimCapability)
{
  g_imageDrmModifier = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_FALSE(result.device->Capabilities().DirectDmaBufImportCapable());
  ASSERT_EQ(result.device->EnabledDeviceExtensions().size(), 1U);
  EXPECT_EQ(result.device->EnabledDeviceExtensions()[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, ExtensionSnapshotOrderIsDeterministic)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  g_imageDrmModifier = true;
  g_reverseExtensions = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  const auto& extensions = result.device->EnabledDeviceExtensions();
  ASSERT_EQ(extensions.size(), 4U);
  EXPECT_EQ(extensions[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  EXPECT_EQ(extensions[1], VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
  EXPECT_EQ(extensions[2], VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
  EXPECT_EQ(extensions[3], VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
}

TEST_F(VulkanDeviceTest, MovePreservesCapabilityAndExtensionSnapshot)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  g_imageDrmModifier = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  const auto extensions = result.device->EnabledDeviceExtensions();
  auto moved = std::move(result.device);
  EXPECT_TRUE(moved->Capabilities().DirectDmaBufImportCapable());
  EXPECT_TRUE(moved->Capabilities().DynamicRenderingEnabled());
  EXPECT_EQ(moved->EnabledDeviceExtensions(), extensions);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, MoveAssignmentPreservesDynamicRenderingCapability)
{
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  *second.device = std::move(*first.device);
  EXPECT_TRUE(second.device->Capabilities().DynamicRenderingEnabled());
  EXPECT_TRUE(second.device->DynamicRenderingCommands().IsValid());
  EXPECT_FALSE(first.device->Capabilities().DynamicRenderingEnabled());
}

TEST_F(VulkanDeviceTest, ReconstructionRecomputesCapability)
{
  g_externalMemoryFd = true;
  g_externalMemoryDmaBuf = true;
  g_imageDrmModifier = true;
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  g_imageDrmModifier = false;
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  EXPECT_TRUE(first.device->Capabilities().DirectDmaBufImportCapable());
  EXPECT_FALSE(second.device->Capabilities().DirectDmaBufImportCapable());
}

TEST_F(VulkanDeviceTest, MovePreservesGenerationAndDestroysExactlyOnce)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  const auto identity = result.device->ExecutionContext();
  auto moved = std::move(result.device);
  EXPECT_FALSE(result.device);
  EXPECT_EQ(moved->ExecutionContext(), identity);
  moved.reset();
  EXPECT_EQ(g_destroyCount, 1U);
}

TEST_F(VulkanDeviceTest, QueueAcquisitionFailurePublishesNoIdentity)
{
  g_queue = VK_NULL_HANDLE;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                         Identity(), reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED);
  EXPECT_FALSE(result.device);
  EXPECT_EQ(g_destroyCount, 1U);
}

TEST_F(VulkanDeviceTest, ReconstructionAllocatesDistinctGenerations)
{
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                  Identity(), reinterpret_cast<VkInstance>(0x55));
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44),
                                   Identity(), reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  EXPECT_NE(first.device->ExecutionContext().contextGeneration,
            second.device->ExecutionContext().contextGeneration);
}

TEST(VulkanDeviceNativeApiTest, SystemFactoryProvidesRequiredFunctions)
{
  const auto api = SystemVulkanDeviceNativeApi();
  EXPECT_NE(api.getQueueFamilies, nullptr);
  EXPECT_NE(api.getWaylandSupport, nullptr);
  EXPECT_NE(api.enumerateExtensions, nullptr);
  EXPECT_NE(api.getFeatures2, nullptr);
  EXPECT_NE(api.getProperties2, nullptr);
  EXPECT_NE(api.createDevice, nullptr);
  EXPECT_NE(api.destroyDevice, nullptr);
  EXPECT_NE(api.getDeviceQueue, nullptr);
  EXPECT_NE(api.getDeviceProcAddr, nullptr);
}
} // namespace

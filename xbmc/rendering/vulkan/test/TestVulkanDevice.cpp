#include "rendering/vulkan/VulkanDevice.h"

#include <cstring>
#include <memory>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
VkPhysicalDevice g_physical = reinterpret_cast<VkPhysicalDevice>(0x11);
VkDevice g_device = reinterpret_cast<VkDevice>(0x22);
VkQueue g_queue = reinterpret_cast<VkQueue>(0x33);
VkDeviceCreateInfo g_createInfo{};
uint32_t g_queueInfoCount{};
uint32_t g_destroyCount{};
bool g_swapchain{true};
bool g_features{true};
bool g_split{};

VKAPI_ATTR void VKAPI_CALL GetQueues(VkPhysicalDevice, uint32_t* count, VkQueueFamilyProperties* props)
{
  if (!props)
  {
    *count = 2;
    return;
  }
  props[0] = {};
  props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
  props[0].queueCount = 1;
  props[1] = {};
  props[1].queueCount = 1;
}
VKAPI_ATTR VkBool32 VKAPI_CALL Wayland(VkPhysicalDevice, uint32_t index, wl_display*)
{
  return (g_split ? index == 1 : index == 0) ? VK_TRUE : VK_FALSE;
}
VKAPI_ATTR VkResult VKAPI_CALL Extensions(VkPhysicalDevice, const char*, uint32_t* count,
                                           VkExtensionProperties* props)
{
  if (!props)
  {
    *count = g_swapchain ? 1 : 0;
    return VK_SUCCESS;
  }
  std::strncpy(props[0].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME,
               VK_MAX_EXTENSION_NAME_SIZE);
  *count = 1;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Features(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features)
{
  auto* v12 = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(features->pNext);
  v12->hostQueryReset = g_features;
  v12->timelineSemaphore = g_features;
}
VKAPI_ATTR VkResult VKAPI_CALL Create(VkPhysicalDevice, const VkDeviceCreateInfo* info,
                                      const VkAllocationCallbacks*, VkDevice* device)
{
  g_createInfo = *info;
  g_queueInfoCount = info->queueCreateInfoCount;
  *device = g_device;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Destroy(VkDevice, const VkAllocationCallbacks*) { ++g_destroyCount; }
VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* queue)
{
  *queue = g_queue;
}

VulkanDeviceNativeApi Api()
{
  return {GetQueues, Wayland, Extensions, Features, Create, Destroy, GetDeviceQueue};
}
VulkanPhysicalDeviceCandidate Selected()
{
  return {g_physical, GraphicsPhysicalDeviceIdentity{7}, true, true, "selected", 1, 2};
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
    g_features = true;
    g_split = false;
    g_queue = reinterpret_cast<VkQueue>(0x33);
  }
};

TEST_F(VulkanDeviceTest, CombinedCreatesOneQueueInfoAndPublishesIdentity)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                   reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.status, VulkanDeviceStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT);
  EXPECT_EQ(g_queueInfoCount, 1U);
  EXPECT_EQ(result.device->ExecutionContext().backendType, GraphicsBackendType::VULKAN);
  EXPECT_EQ(result.device->ExecutionContext().physicalDevice, GraphicsPhysicalDeviceIdentity{7});
  EXPECT_NE(result.device->ExecutionContext().contextGeneration, 0U);
}

TEST_F(VulkanDeviceTest, MissingSwapchainFailsBeforeDeviceCreation)
{
  g_swapchain = false;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                         reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::REQUIRED_DEVICE_EXTENSION_MISSING);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, SplitCreatesTwoDistinctQueueInfos)
{
  g_split = true;
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                   reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(result.device);
  EXPECT_EQ(result.status, VulkanDeviceStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT);
  EXPECT_EQ(g_queueInfoCount, 2U);
  EXPECT_NE(g_createInfo.pQueueCreateInfos[0].queueFamilyIndex,
            g_createInfo.pQueueCreateInfos[1].queueFamilyIndex);
}

TEST_F(VulkanDeviceTest, MissingLibplaceboFeatureFailsBeforeDeviceCreation)
{
  g_features = false;
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                         reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::REQUIRED_DEVICE_FEATURE_MISSING);
  EXPECT_FALSE(result.device);
}

TEST_F(VulkanDeviceTest, MovePreservesGenerationAndDestroysExactlyOnce)
{
  auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                   reinterpret_cast<VkInstance>(0x55));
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
  const auto result = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                         reinterpret_cast<VkInstance>(0x55));
  EXPECT_EQ(result.status, VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED);
  EXPECT_FALSE(result.device);
  EXPECT_EQ(g_destroyCount, 1U);
}

TEST_F(VulkanDeviceTest, ReconstructionAllocatesDistinctGenerations)
{
  auto first = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                  reinterpret_cast<VkInstance>(0x55));
  auto second = CreateVulkanDevice(Api(), Selected(), reinterpret_cast<wl_display*>(0x44), Identity(),
                                   reinterpret_cast<VkInstance>(0x55));
  ASSERT_TRUE(first.device);
  ASSERT_TRUE(second.device);
  EXPECT_NE(first.device->ExecutionContext().contextGeneration,
            second.device->ExecutionContext().contextGeneration);
}
} // namespace

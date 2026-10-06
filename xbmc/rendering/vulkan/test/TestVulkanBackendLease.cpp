/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "rendering/GraphicsExecutionContext.h"

#include "rendering/vulkan/VulkanBackendLease.h"
#include "rendering/vulkan/VulkanRuntimeBundle.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING;

namespace KODI::RENDERING::VULKAN
{
class VulkanBackendLeaseTestAccess
{
public:
  static void Install(VulkanRuntimeFoundation& foundation,
                      std::unique_ptr<VulkanInstance> instance,
                      std::unique_ptr<VulkanDevice> device)
  {
    foundation.m_instance = std::move(instance);
    foundation.m_device = std::move(device);
  }
};
} // namespace KODI::RENDERING::VULKAN

namespace
{
const VkInstance InstanceHandle = reinterpret_cast<VkInstance>(0x101);
const VkPhysicalDevice PhysicalDeviceHandle = reinterpret_cast<VkPhysicalDevice>(0x202);
const VkDevice DeviceHandle = reinterpret_cast<VkDevice>(0x303);
const VkQueue GraphicsQueueHandle = reinterpret_cast<VkQueue>(0x404);
const VkQueue PresentQueueHandle = reinterpret_cast<VkQueue>(0x505);
const VkQueue MismatchedQueueHandle = reinterpret_cast<VkQueue>(0x606);

void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}
void VKAPI_CALL DestroyDevice(VkDevice, const VkAllocationCallbacks*) {}
VkResult VKAPI_CALL WaitIdle(VkDevice) { return VK_SUCCESS; }

KODI::RENDERING::GraphicsExecutionContextIdentity Identity()
{
  return {KODI::RENDERING::GraphicsBackendType::VULKAN,
          KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 81};
}

std::shared_ptr<VulkanRuntimeFoundation> MakeFoundation(
    bool withInstance = true,
    bool withDevice = true,
    uint32_t graphicsFamily = 3,
    uint32_t presentFamily = 3,
    VkQueue graphicsQueue = GraphicsQueueHandle,
    VkQueue presentQueue = GraphicsQueueHandle,
    uint32_t graphicsPhysicalCount = 8,
    uint32_t presentPhysicalCount = 8)
{
  auto foundation = std::make_shared<VulkanRuntimeFoundation>();
  std::unique_ptr<VulkanInstance> instance;
  if (withInstance)
  {
    instance = std::make_unique<VulkanInstance>(
        InstanceHandle, DestroyInstance, false, VK_API_VERSION_1_3,
        std::vector<std::string>{"VK_KHR_surface", "VK_KHR_wayland_surface"});
  }

  std::unique_ptr<VulkanDevice> device;
  if (withDevice)
  {
    std::vector<VulkanDeviceQueueFamily> families;
    families.push_back({graphicsFamily, graphicsPhysicalCount, 1, VK_QUEUE_GRAPHICS_BIT,
                        graphicsFamily == presentFamily, {graphicsQueue}});
    if (presentFamily != graphicsFamily)
      families.push_back({presentFamily, presentPhysicalCount, 1, VK_QUEUE_TRANSFER_BIT, true,
                          {presentQueue}});
    device = std::make_unique<VulkanDevice>(
        InstanceHandle, PhysicalDeviceHandle, DeviceHandle, DestroyDevice, graphicsFamily,
        presentFamily, graphicsQueue, presentQueue, Identity(),
        std::vector<std::string>{"VK_KHR_swapchain", "VK_KHR_dynamic_rendering"}, UINT64_MAX,
        VulkanDynamicRenderingCommands{}, VK_API_VERSION_1_3, WaitIdle,
        std::make_shared<VulkanEnabledFeatureChain>(), std::move(families));
  }
  VulkanBackendLeaseTestAccess::Install(*foundation, std::move(instance), std::move(device));
  return foundation;
}

std::optional<VulkanBackendLease> Acquire(const std::shared_ptr<VulkanRuntimeFoundation>& foundation,
                                          std::string& error)
{
  return VulkanBackendLease::Acquire(foundation, error);
}
} // namespace

TEST(VulkanBackendLease, RejectsMissingFoundationAndInvalidLiveObjects)
{
  std::string error;
  EXPECT_FALSE(Acquire({}, error));
  EXPECT_NE(error.find("foundation owner is missing"), std::string::npos);

  auto noInstance = MakeFoundation(false, true);
  EXPECT_FALSE(Acquire(noInstance, error));
  EXPECT_NE(error.find("instance/device is missing"), std::string::npos);

  auto noDevice = MakeFoundation(true, false);
  EXPECT_FALSE(Acquire(noDevice, error));
  EXPECT_NE(error.find("instance/device is missing"), std::string::npos);

  auto invalidDevice = MakeFoundation();
  auto invalid = std::make_unique<VulkanDevice>();
  VulkanBackendLeaseTestAccess::Install(*invalidDevice,
      std::make_unique<VulkanInstance>(InstanceHandle, DestroyInstance), std::move(invalid));
  EXPECT_FALSE(Acquire(invalidDevice, error));
  EXPECT_NE(error.find("live Vulkan handles are invalid"), std::string::npos);
}

TEST(VulkanBackendLease, ReportsOneCreatedQueueWhenGraphicsAndPresentShareFamily)
{
  auto foundation = MakeFoundation(true, true, 3, 3, GraphicsQueueHandle, GraphicsQueueHandle, 16);
  std::string error;
  auto lease = Acquire(foundation, error);
  ASSERT_TRUE(lease) << error;
  ASSERT_EQ(lease->QueueFamilies().size(), 1U);
  EXPECT_EQ(lease->QueueFamilies()[0].physicalQueueCount, 16U);
  EXPECT_EQ(lease->QueueFamilies()[0].createdQueueCount, 1U);
  EXPECT_EQ(lease->QueueFamilies()[0].createdQueues,
            (std::vector<VkQueue>{GraphicsQueueHandle}));
  EXPECT_TRUE(lease->QueueFamilies()[0].presentSupported);
  EXPECT_FALSE(lease->QueueFamilies()[0].videoCodecOperationsKnown);
}

TEST(VulkanBackendLease, ReportsCreatedQueuesForSeparateGraphicsAndPresentFamilies)
{
  auto foundation = MakeFoundation(true, true, 3, 5, GraphicsQueueHandle, PresentQueueHandle, 12, 4);
  std::string error;
  auto lease = Acquire(foundation, error);
  ASSERT_TRUE(lease) << error;
  ASSERT_EQ(lease->QueueFamilies().size(), 2U);
  EXPECT_EQ(lease->QueueFamilies()[0].familyIndex, 3U);
  EXPECT_EQ(lease->QueueFamilies()[0].physicalQueueCount, 12U);
  EXPECT_EQ(lease->QueueFamilies()[0].createdQueueCount, 1U);
  EXPECT_EQ(lease->QueueFamilies()[1].familyIndex, 5U);
  EXPECT_EQ(lease->QueueFamilies()[1].physicalQueueCount, 4U);
  EXPECT_EQ(lease->QueueFamilies()[1].createdQueueCount, 1U);
}

TEST(VulkanBackendLease, RejectsCreatedQueueThatDisagreesWithQueueAuthority)
{
  auto foundation = MakeFoundation(true, true, 3, 3, GraphicsQueueHandle, GraphicsQueueHandle);
  auto device = std::make_unique<VulkanDevice>(
      InstanceHandle, PhysicalDeviceHandle, DeviceHandle, DestroyDevice, 3, 3,
      GraphicsQueueHandle, GraphicsQueueHandle, Identity(),
      std::vector<std::string>{"VK_KHR_swapchain"}, UINT64_MAX, VulkanDynamicRenderingCommands{},
      VK_API_VERSION_1_3, WaitIdle, std::make_shared<VulkanEnabledFeatureChain>(),
      std::vector<VulkanDeviceQueueFamily>{{3, 8, 1, VK_QUEUE_GRAPHICS_BIT, true,
                                            {MismatchedQueueHandle}}});
  VulkanBackendLeaseTestAccess::Install(*foundation,
      std::make_unique<VulkanInstance>(InstanceHandle, DestroyInstance), std::move(device));
  std::string error;
  EXPECT_FALSE(Acquire(foundation, error));
  EXPECT_NE(error.find("does not match canonical queue authority"), std::string::npos);
}

TEST(VulkanBackendLease, RejectsClosedQueueAuthority)
{
  auto foundation = MakeFoundation();
  auto attempt = foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  std::string error;
  EXPECT_FALSE(Acquire(foundation, error));
  EXPECT_NE(error.find("queue callback authority is closed"), std::string::npos);
}

TEST(VulkanBackendLease, RetainsFoundationAndExposesCanonicalState)
{
  auto foundation = MakeFoundation(true, true, 3, 5, GraphicsQueueHandle, PresentQueueHandle);
  std::weak_ptr<VulkanRuntimeFoundation> weakFoundation = foundation;
  const auto expectedFeatures = &foundation->Device().EnabledFeatures();
  const auto expectedIdentity = foundation->Device().ExecutionContext();
  std::string error;
  auto lease = Acquire(foundation, error);
  ASSERT_TRUE(lease) << error;
  foundation.reset();
  ASSERT_FALSE(weakFoundation.expired());

  EXPECT_EQ(lease->Instance(), InstanceHandle);
  EXPECT_EQ(lease->PhysicalDevice(), PhysicalDeviceHandle);
  EXPECT_EQ(lease->Device(), DeviceHandle);
  EXPECT_EQ(lease->ApiVersion(), VK_API_VERSION_1_3);
  EXPECT_EQ(lease->EnabledInstanceExtensions(),
            (std::vector<std::string>{"VK_KHR_surface", "VK_KHR_wayland_surface"}));
  EXPECT_EQ(lease->EnabledDeviceExtensions(),
            (std::vector<std::string>{"VK_KHR_swapchain", "VK_KHR_dynamic_rendering"}));
  EXPECT_EQ(&lease->EnabledFeatures(), expectedFeatures);
  EXPECT_EQ(lease->FoundationIdentity(), expectedIdentity);
}

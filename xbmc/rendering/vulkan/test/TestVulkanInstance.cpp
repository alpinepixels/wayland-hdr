/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanInstance.h"

#include <cstring>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr char WaylandSurfaceExtensionName[] = "VK_KHR_wayland_surface";
int g_destroyCount{};
bool g_waylandExtension{};
uint32_t g_loaderVersion{VK_API_VERSION_1_3};
VkPhysicalDevice g_device = reinterpret_cast<VkPhysicalDevice>(0x42);

VKAPI_ATTR VkResult VKAPI_CALL FakeEnumerateInstanceVersion(uint32_t* version)
{
  *version = g_loaderVersion;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeEnumerateInstanceExtensions(const char*,
                                                               uint32_t* count,
                                                               VkExtensionProperties* properties)
{
  if (!properties)
  {
    *count = g_waylandExtension ? 2 : 1;
    return VK_SUCCESS;
  }
  uint32_t index = 0;
  std::strncpy(properties[index++].extensionName, VK_KHR_SURFACE_EXTENSION_NAME,
               VK_MAX_EXTENSION_NAME_SIZE);
  if (g_waylandExtension)
    std::strncpy(properties[index++].extensionName, WaylandSurfaceExtensionName,
                 VK_MAX_EXTENSION_NAME_SIZE);
  *count = index;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeCreateInstance(const VkInstanceCreateInfo*,
                                                   const VkAllocationCallbacks*,
                                                   VkInstance* instance)
{
  *instance = reinterpret_cast<VkInstance>(0x1234);
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL FakeDestroyInstance(VkInstance, const VkAllocationCallbacks*)
{
  ++g_destroyCount;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeEnumeratePhysicalDevices(VkInstance,
                                                            uint32_t* count,
                                                            VkPhysicalDevice* devices)
{
  if (!devices)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  devices[0] = g_device;
  *count = 1;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeEnumerateDeviceExtensions(VkPhysicalDevice,
                                                             const char*,
                                                             uint32_t* count,
                                                             VkExtensionProperties* properties)
{
  if (!properties)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  std::strncpy(properties[0].extensionName, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
               VK_MAX_EXTENSION_NAME_SIZE);
  *count = 1;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL FakeGetPhysicalDeviceProperties2(VkPhysicalDevice,
                                                            VkPhysicalDeviceProperties2* properties)
{
  properties->properties.apiVersion = VK_MAKE_API_VERSION(0, 1, 3, 0);
  std::strncpy(properties->properties.deviceName, "fake", VK_MAX_PHYSICAL_DEVICE_NAME_SIZE);
  if (auto* drm = reinterpret_cast<VkPhysicalDeviceDrmPropertiesEXT*>(properties->pNext))
  {
    drm->hasRender = VK_TRUE;
    drm->renderMajor = 226;
    drm->renderMinor = 128;
  }
}

VulkanNativeApi FakeApi()
{
  return {FakeEnumerateInstanceVersion,
          FakeEnumerateInstanceExtensions,
          FakeCreateInstance,
          FakeDestroyInstance,
          FakeEnumeratePhysicalDevices,
          FakeEnumerateDeviceExtensions,
          FakeGetPhysicalDeviceProperties2};
}

class VulkanInstanceTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_destroyCount = 0;
    g_waylandExtension = true;
    g_loaderVersion = VK_API_VERSION_1_3;
  }
};

TEST_F(VulkanInstanceTest, RequiredExtensionsAndRenderIdentityAreProven)
{
  const auto result = CreateVulkanBackendFoundation(FakeApi(), std::nullopt);
  ASSERT_TRUE(result.instance);
  EXPECT_EQ(result.status, VulkanInstanceStatus::SUCCESS);
  EXPECT_EQ(result.apiVersion, VK_API_VERSION_1_3);
  ASSERT_TRUE(result.deviceSelection.Succeeded());
  EXPECT_EQ(result.deviceSelection.selected->canonicalIdentity,
            GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128));
}

TEST_F(VulkanInstanceTest, MissingWaylandExtensionFailsBeforeCreation)
{
  g_waylandExtension = false;
  const auto result = CreateVulkanBackendFoundation(FakeApi(), std::nullopt);
  EXPECT_EQ(result.status, VulkanInstanceStatus::INSTANCE_EXTENSION_MISSING);
  EXPECT_FALSE(result.instance);
  EXPECT_EQ(g_destroyCount, 0);
}

TEST_F(VulkanInstanceTest, LoaderVulkan12FailsClosed)
{
  g_loaderVersion = VK_API_VERSION_1_2;
  const auto result = CreateVulkanBackendFoundation(FakeApi(), std::nullopt);
  EXPECT_EQ(result.status, VulkanInstanceStatus::API_VERSION_UNSUPPORTED);
  EXPECT_FALSE(result.instance);
}

TEST_F(VulkanInstanceTest, LoaderVulkan14IsAccepted)
{
  g_loaderVersion = VK_MAKE_API_VERSION(0, 1, 4, 0);
  const auto result = CreateVulkanBackendFoundation(FakeApi(), std::nullopt);
  EXPECT_EQ(result.status, VulkanInstanceStatus::SUCCESS);
  EXPECT_EQ(result.apiVersion, VK_API_VERSION_1_3);
}

TEST_F(VulkanInstanceTest, InstanceOwnershipIsMoveOnlyAndDestroyedOnce)
{
  {
    auto result = CreateVulkanBackendFoundation(FakeApi(), std::nullopt);
    ASSERT_TRUE(result.instance);
    auto moved = std::move(result.instance);
    EXPECT_FALSE(result.instance);
    EXPECT_TRUE(moved);
  }
  EXPECT_EQ(g_destroyCount, 1);
}
} // namespace

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanLifetime.h"

#include <gtest/gtest.h>

#include <type_traits>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanLifetimeSnapshot ActiveSnapshot()
{
  return {{VulkanLifetimeState::ACTIVE, {10}},
          {VulkanLifetimeState::ACTIVE, {20}},
          {VulkanLifetimeState::ACTIVE, {30}}};
}
} // namespace

TEST(TestVulkanLifetime, ZeroGenerationsAreInvalid)
{
  EXPECT_FALSE(VulkanDeviceGeneration{}.IsValid());
  EXPECT_FALSE(VulkanSurfaceGeneration{}.IsValid());
  EXPECT_FALSE(VulkanSwapchainGeneration{}.IsValid());
}

TEST(TestVulkanLifetime, NonzeroDeviceGenerationIsValid)
{
  EXPECT_TRUE(VulkanDeviceGeneration{1}.IsValid());
}

TEST(TestVulkanLifetime, GenerationTypesAreDistinct)
{
  static_assert(!std::is_same_v<VulkanDeviceGeneration, VulkanSurfaceGeneration>);
  static_assert(!std::is_same_v<VulkanDeviceGeneration, VulkanSwapchainGeneration>);
  static_assert(!std::is_same_v<VulkanSurfaceGeneration, VulkanSwapchainGeneration>);
  SUCCEED();
}

TEST(TestVulkanLifetime, UnavailableAndInvalidatedAreNotActive)
{
  const VulkanSurfaceLifetime invalidated{VulkanLifetimeState::INVALIDATED, {1}};
  EXPECT_FALSE(VulkanDeviceLifetime{}.IsActive());
  EXPECT_FALSE(invalidated.IsActive());
}

TEST(TestVulkanLifetime, ResizeDoesNotChangeNativeLifetimeGenerations)
{
  const auto result = ApplyVulkanLifetimeEvent(ActiveSnapshot(),
                                               VulkanLifetimeEvent::DRAWABLE_RESIZE);
  EXPECT_EQ(result, ActiveSnapshot());
}

TEST(TestVulkanLifetime, FractionalScaleChangeDoesNotChangeNativeLifetimeGenerations)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::FRACTIONAL_SCALE_CHANGE);
  EXPECT_EQ(result, ActiveSnapshot());
}

TEST(TestVulkanLifetime, GuiResourceReplacementDoesNotChangeNativeLifetimeGenerations)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::GUI_RESOURCE_REPLACED);
  EXPECT_EQ(result, ActiveSnapshot());
}

TEST(TestVulkanLifetime, SwapchainOutOfDateInvalidatesOnlySwapchain)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::SWAPCHAIN_OUT_OF_DATE);
  EXPECT_TRUE(result.device.IsActive());
  EXPECT_TRUE(result.surface.IsActive());
  EXPECT_EQ(result.swapchain.state, VulkanLifetimeState::INVALIDATED);
  EXPECT_EQ(result.swapchain.generation, VulkanSwapchainGeneration{30});
}

TEST(TestVulkanLifetime, SurfaceReplacementInvalidatesSurfaceAndSwapchain)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::SURFACE_REPLACED);
  EXPECT_TRUE(result.device.IsActive());
  EXPECT_EQ(result.surface.state, VulkanLifetimeState::INVALIDATED);
  EXPECT_EQ(result.swapchain.state, VulkanLifetimeState::INVALIDATED);
}

TEST(TestVulkanLifetime, SurfaceReplacementCanInstallNewSurfaceAndSwapchain)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::SURFACE_REPLACED, {{}, {21}, {31}});
  EXPECT_TRUE(result.device.IsActive());
  EXPECT_EQ(result.surface.state, VulkanLifetimeState::ACTIVE);
  EXPECT_EQ(result.surface.generation, VulkanSurfaceGeneration{21});
  EXPECT_EQ(result.swapchain.state, VulkanLifetimeState::ACTIVE);
  EXPECT_EQ(result.swapchain.generation, VulkanSwapchainGeneration{31});
}

TEST(TestVulkanLifetime, SwapchainReplacementUsesNewGenerationWithSameLifetime)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::SWAPCHAIN_OUT_OF_DATE, {{}, {}, {31}});
  EXPECT_TRUE(result.device.IsActive());
  EXPECT_TRUE(result.surface.IsActive());
  EXPECT_EQ(result.swapchain.generation, VulkanSwapchainGeneration{31});
}

TEST(TestVulkanLifetime, DeviceReplacementInvalidatesDependentAuthorities)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::DEVICE_REPLACED, {{11}, {}, {}});
  EXPECT_EQ(result.device.state, VulkanLifetimeState::ACTIVE);
  EXPECT_EQ(result.device.generation, VulkanDeviceGeneration{11});
  EXPECT_EQ(result.surface.state, VulkanLifetimeState::INVALIDATED);
  EXPECT_EQ(result.swapchain.state, VulkanLifetimeState::INVALIDATED);
}

TEST(TestVulkanLifetime, DeviceReplacementCanInstallIndependentSurfaceAndSwapchain)
{
  const auto result = ApplyVulkanLifetimeEvent(
      ActiveSnapshot(), VulkanLifetimeEvent::DEVICE_REPLACED, {{11}, {21}, {31}});
  EXPECT_EQ(result.device.generation, VulkanDeviceGeneration{11});
  EXPECT_EQ(result.surface.generation, VulkanSurfaceGeneration{21});
  EXPECT_EQ(result.swapchain.generation, VulkanSwapchainGeneration{31});
}

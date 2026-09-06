/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanPresentationState.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanSurfaceExtentConstraints VariableConstraints()
{
  return {false, {}, {1280, 720}, {3840, 2160}};
}
} // namespace

TEST(TestVulkanPresentationState, InRangeOddDrawableExtentRemainsExact)
{
  const auto result = QualifyVulkanSwapchainExtent({3840, 2161},
                                                   {false, {}, {1280, 720}, {4096, 4096}});
  EXPECT_EQ(result.qualification, VulkanExtentQualification::EXACT);
  EXPECT_EQ(result.requestedDrawableExtent, CSizeInt(3840, 2161));
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(3840, 2161));
}

TEST(TestVulkanPresentationState, FixedExtentOverridesRequestedExtent)
{
  const auto result = QualifyVulkanSwapchainExtent(
      {3840, 2161}, {true, {1920, 1080}, {}, {}});
  EXPECT_EQ(result.qualification, VulkanExtentQualification::FIXED);
  EXPECT_EQ(result.requestedDrawableExtent, CSizeInt(3840, 2161));
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(1920, 1080));
}

TEST(TestVulkanPresentationState, VariableExtentClampsWidthBelowMinimum)
{
  const auto result = QualifyVulkanSwapchainExtent({1000, 1080}, VariableConstraints());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::CLAMPED);
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(1280, 1080));
}

TEST(TestVulkanPresentationState, VariableExtentClampsHeightBelowMinimum)
{
  const auto result = QualifyVulkanSwapchainExtent({1920, 500}, VariableConstraints());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::CLAMPED);
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(1920, 720));
}

TEST(TestVulkanPresentationState, VariableExtentClampsWidthAboveMaximum)
{
  const auto result = QualifyVulkanSwapchainExtent({4096, 1080}, VariableConstraints());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::CLAMPED);
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(3840, 1080));
}

TEST(TestVulkanPresentationState, VariableExtentClampsHeightAboveMaximum)
{
  const auto result = QualifyVulkanSwapchainExtent({1920, 2161}, VariableConstraints());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::CLAMPED);
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(1920, 2160));
}

TEST(TestVulkanPresentationState, ExactInRangeRequestRemainsExact)
{
  const auto result = QualifyVulkanSwapchainExtent({1920, 1080}, VariableConstraints());
  EXPECT_TRUE(result.IsValid());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::EXACT);
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(1920, 1080));
}

TEST(TestVulkanPresentationState, ZeroRequestIsInvalid)
{
  const auto result = QualifyVulkanSwapchainExtent({0, 1080}, VariableConstraints());
  EXPECT_EQ(result.qualification, VulkanExtentQualification::INVALID_REQUEST);
  EXPECT_FALSE(result.IsValid());
}

TEST(TestVulkanPresentationState, IncoherentConstraintsAreInvalid)
{
  const auto result = QualifyVulkanSwapchainExtent({1920, 1080},
                                                   {false, {}, {3840, 2160}, {1280, 720}});
  EXPECT_EQ(result.qualification, VulkanExtentQualification::INVALID_CONSTRAINTS);
  EXPECT_FALSE(result.IsValid());
}

TEST(TestVulkanPresentationState, RequestedAndActualExtentsRemainObservable)
{
  const auto result = QualifyVulkanSwapchainExtent({1000, 500}, VariableConstraints());
  EXPECT_NE(result.requestedDrawableExtent, result.actualSwapchainExtent);
}

TEST(TestVulkanPresentationState, ModelUsesOnlyNativePresentationExtentValues)
{
  const auto result = QualifyVulkanSwapchainExtent({3840, 2161},
                                                   {false, {}, {1, 1}, {8192, 8192}});
  EXPECT_EQ(result.actualSwapchainExtent, CSizeInt(3840, 2161));
}

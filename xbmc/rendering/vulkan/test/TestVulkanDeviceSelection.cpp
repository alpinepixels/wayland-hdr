/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanDeviceSelection.h"

#include <algorithm>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanPhysicalDeviceCandidate Candidate(uint64_t identity, uintptr_t handle)
{
  return {reinterpret_cast<VkPhysicalDevice>(handle), VK_API_VERSION_1_3, {identity}, true, true,
          "candidate", 1, 2};
}

TEST(VulkanDeviceSelection, ExpectedExactMatch)
{
  const auto result = SelectPhysicalDevice({Candidate(11, 1), Candidate(22, 2)},
                                           GraphicsPhysicalDeviceIdentity{22});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::SUCCESS_EXPECTED_MATCH);
  EXPECT_EQ(result.selected->handle, reinterpret_cast<VkPhysicalDevice>(2));
}

TEST(VulkanDeviceSelection, ExpectedExactMatchIgnoresEnumerationOrder)
{
  const auto result = SelectPhysicalDevice({Candidate(22, 2), Candidate(11, 1)},
                                           GraphicsPhysicalDeviceIdentity{22});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.selected->canonicalIdentity, GraphicsPhysicalDeviceIdentity{22});
}

TEST(VulkanDeviceSelection, ExpectedNotFoundFailsClosed)
{
  const auto result = SelectPhysicalDevice({Candidate(11, 1), Candidate(22, 2)},
                                           GraphicsPhysicalDeviceIdentity{33});
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_NOT_FOUND);
}

TEST(VulkanDeviceSelection, ExpectedInvalidFailsCleanly)
{
  const auto result = SelectPhysicalDevice({Candidate(11, 1)}, GraphicsPhysicalDeviceIdentity{});
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_INVALID);
}

TEST(VulkanDeviceSelection, SingleProvenWithNoExpectation)
{
  auto unproven = Candidate(22, 2);
  unproven.hasRender = false;
  const auto result = SelectPhysicalDevice({unproven, Candidate(11, 1)}, std::nullopt);
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::SUCCESS_SINGLE_PROVEN_DEVICE);
  EXPECT_EQ(result.selected->canonicalIdentity, GraphicsPhysicalDeviceIdentity{11});
}

TEST(VulkanDeviceSelection, MultipleProvenWithNoExpectationIsAmbiguous)
{
  const auto result = SelectPhysicalDevice({Candidate(11, 1), Candidate(22, 2)}, std::nullopt);
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::AMBIGUOUS_PROVEN_DEVICES);
}

TEST(VulkanDeviceSelection, ZeroProvenWithNoExpectationFailsClosed)
{
  auto first = Candidate(11, 1);
  auto second = Candidate(22, 2);
  first.drmExtensionAdvertised = false;
  second.hasRender = false;
  const auto result = SelectPhysicalDevice({first, second}, std::nullopt);
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::NO_PROVEN_DRM_IDENTITY);
}

TEST(VulkanDeviceSelection, DuplicateIdentityIsAmbiguous)
{
  const auto result = SelectPhysicalDevice({Candidate(11, 1), Candidate(11, 2)},
                                           GraphicsPhysicalDeviceIdentity{11});
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::AMBIGUOUS_PROVEN_DEVICES);
}

TEST(VulkanDeviceSelection, ExtensionAndRenderProofAreRequired)
{
  auto candidate = Candidate(11, 1);
  candidate.drmExtensionAdvertised = false;
  const auto result = SelectPhysicalDevice({candidate}, GraphicsPhysicalDeviceIdentity{11});
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_NOT_FOUND);
}

TEST(VulkanDeviceSelection, DrmNumbersUseTheCommonCanonicalMapping)
{
  const auto expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  auto candidate = Candidate(expected.value, 1);
  const auto result = SelectPhysicalDevice({candidate}, expected);
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.selected->canonicalIdentity, expected);
}
TEST(VulkanDeviceSelection, OffloadTakesTheFirstProvenDeviceInEnumerationOrder)
{
  auto unproven = Candidate(0, 9);
  unproven.drmExtensionAdvertised = false;
  const auto result = SelectPhysicalDevice({unproven, Candidate(22, 2), Candidate(11, 1)},
                                           std::nullopt, VulkanDevicePlacement::OFFLOAD);
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::SUCCESS_OFFLOAD_FIRST_PROVEN);
  EXPECT_EQ(result.selected->canonicalIdentity, GraphicsPhysicalDeviceIdentity{22});
}

TEST(VulkanDeviceSelection, OffloadWithASingleVisibleDeviceUsesIt)
{
  // prime-run hides the integrated GPU (NVIDIA_only), leaving only the discrete one.
  const auto result =
      SelectPhysicalDevice({Candidate(22, 2)}, std::nullopt, VulkanDevicePlacement::OFFLOAD);
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::SUCCESS_SINGLE_PROVEN_DEVICE);
  EXPECT_EQ(result.selected->canonicalIdentity, GraphicsPhysicalDeviceIdentity{22});
}

TEST(VulkanDeviceSelection, OffloadStillFailsClosedWithoutProvenDevices)
{
  auto candidate = Candidate(11, 1);
  candidate.hasRender = false;
  const auto result =
      SelectPhysicalDevice({candidate}, std::nullopt, VulkanDevicePlacement::OFFLOAD);
  EXPECT_FALSE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanDeviceSelectionStatus::NO_PROVEN_DRM_IDENTITY);
}

TEST(VulkanDeviceSelection, PlacementResolvesFromTheStandardOffloadRequests)
{
  EXPECT_EQ(ResolveVulkanDevicePlacement(nullptr, nullptr),
            VulkanDevicePlacement::FOLLOW_COMPOSITOR);
  EXPECT_EQ(ResolveVulkanDevicePlacement("", ""), VulkanDevicePlacement::FOLLOW_COMPOSITOR);
  EXPECT_EQ(ResolveVulkanDevicePlacement("0", "0"), VulkanDevicePlacement::FOLLOW_COMPOSITOR);
  EXPECT_EQ(ResolveVulkanDevicePlacement("1", nullptr), VulkanDevicePlacement::OFFLOAD);
  EXPECT_EQ(ResolveVulkanDevicePlacement("pci-0000_01_00_0", nullptr),
            VulkanDevicePlacement::OFFLOAD);
  EXPECT_EQ(ResolveVulkanDevicePlacement(nullptr, "1"), VulkanDevicePlacement::OFFLOAD);
}

TEST(VulkanDeviceSelection, OffloadDropsTheCompositorRenderRequirement)
{
  const GraphicsPhysicalDeviceIdentity compositor{11};
  EXPECT_EQ(RequiredRenderDeviceIdentity(VulkanDevicePlacement::FOLLOW_COMPOSITOR, compositor),
            std::optional<GraphicsPhysicalDeviceIdentity>{compositor});
  EXPECT_FALSE(RequiredRenderDeviceIdentity(VulkanDevicePlacement::OFFLOAD, compositor));
}

TEST(VulkanDeviceSelection, FollowingTheCompositorIgnoresEnumerationOrder)
{
  const auto result = SelectPhysicalDevice({Candidate(22, 2), Candidate(11, 1)},
                                           GraphicsPhysicalDeviceIdentity{11},
                                           VulkanDevicePlacement::FOLLOW_COMPOSITOR);
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.selected->canonicalIdentity, GraphicsPhysicalDeviceIdentity{11});
}
} // namespace

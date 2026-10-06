/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VideoDecodeOverride.h"

#include <gtest/gtest.h>

using KODI::VIDEO::DECODE::AllowsHardwareCandidate;
using KODI::VIDEO::DECODE::AllowsVulkanCandidate;
using KODI::VIDEO::DECODE::RequiresExactHardwareCandidate;
using KODI::VIDEO::DECODE::RequiresFfmpegDecodePath;
using KODI::VIDEO::DECODE::RequiresSoftwareOnly;

TEST(TestVideoDecodeOverride, VaapiExcludesVulkanVideo)
{
  EXPECT_FALSE(AllowsVulkanCandidate(StartupDecodeOverride::VAAPI));
  EXPECT_TRUE(AllowsHardwareCandidate(StartupDecodeOverride::VAAPI, "vaapi"));
  EXPECT_FALSE(AllowsHardwareCandidate(StartupDecodeOverride::VAAPI, "vdpau"));
  EXPECT_TRUE(RequiresExactHardwareCandidate(StartupDecodeOverride::VAAPI));
  EXPECT_TRUE(RequiresFfmpegDecodePath(StartupDecodeOverride::VAAPI));
}

TEST(TestVideoDecodeOverride, VulkanExcludesVaapi)
{
  EXPECT_TRUE(AllowsVulkanCandidate(StartupDecodeOverride::VULKAN));
  EXPECT_FALSE(AllowsHardwareCandidate(StartupDecodeOverride::VULKAN, "vaapi"));
  EXPECT_FALSE(AllowsHardwareCandidate(StartupDecodeOverride::VULKAN, "vdpau"));
  EXPECT_TRUE(RequiresExactHardwareCandidate(StartupDecodeOverride::VULKAN));
  EXPECT_TRUE(RequiresFfmpegDecodePath(StartupDecodeOverride::VULKAN));
}

TEST(TestVideoDecodeOverride, SoftwareExcludesAllHardwareCandidates)
{
  EXPECT_FALSE(AllowsVulkanCandidate(StartupDecodeOverride::SOFTWARE));
  EXPECT_FALSE(AllowsHardwareCandidate(StartupDecodeOverride::SOFTWARE, "vaapi"));
  EXPECT_FALSE(AllowsHardwareCandidate(StartupDecodeOverride::SOFTWARE, "vdpau"));
  EXPECT_TRUE(RequiresSoftwareOnly(StartupDecodeOverride::SOFTWARE));
  EXPECT_TRUE(RequiresFfmpegDecodePath(StartupDecodeOverride::SOFTWARE));
}

TEST(TestVideoDecodeOverride, AutoPreservesExistingCandidateEligibility)
{
  EXPECT_TRUE(AllowsVulkanCandidate(StartupDecodeOverride::AUTO));
  EXPECT_TRUE(AllowsHardwareCandidate(StartupDecodeOverride::AUTO, "vaapi"));
  EXPECT_TRUE(AllowsHardwareCandidate(StartupDecodeOverride::AUTO, "vdpau"));
  EXPECT_FALSE(RequiresExactHardwareCandidate(StartupDecodeOverride::AUTO));
  EXPECT_FALSE(RequiresSoftwareOnly(StartupDecodeOverride::AUTO));
  EXPECT_FALSE(RequiresFfmpegDecodePath(StartupDecodeOverride::AUTO));
}

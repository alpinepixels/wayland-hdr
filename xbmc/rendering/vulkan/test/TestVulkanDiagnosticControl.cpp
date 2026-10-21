/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/VulkanDiagnosticControl.h"

#include <gtest/gtest.h>

using KODI::UTILS::VulkanDiagnosticCategory;
using KODI::UTILS::VulkanDiagnosticControl;

TEST(VulkanDiagnosticControlTest, UnsetOrEmptyConfigurationDisablesQualification)
{
  const auto unset = VulkanDiagnosticControl::Parse("");
  EXPECT_FALSE(unset.IsEnabled(VulkanDiagnosticCategory::VIDEO));
  EXPECT_FALSE(unset.IsEnabled(VulkanDiagnosticCategory::GUI));
  EXPECT_TRUE(unset.unknownCategories.empty());
}

TEST(VulkanDiagnosticControlTest, AllEnablesEveryOrdinaryCategoryOnly)
{
  const auto parsed = VulkanDiagnosticControl::Parse("all");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::OWNERSHIP));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COMPLETION));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COMPOSITION));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::OUTPUT));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::PRESENTATION));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::GUI));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COLOR));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::RUNTIME));
  EXPECT_FALSE(parsed.IsEnabled(VulkanDiagnosticCategory::SPECIAL_PROBE));
}

TEST(VulkanDiagnosticControlTest, OneCategoryEnablesOnlyThatCategory)
{
  const auto parsed = VulkanDiagnosticControl::Parse("completion");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COMPLETION));
  EXPECT_FALSE(parsed.IsEnabled(VulkanDiagnosticCategory::VIDEO));
}

TEST(VulkanDiagnosticControlTest, MultipleCategoriesAndWhitespaceAreAccepted)
{
  const auto parsed = VulkanDiagnosticControl::Parse(" color, video ,output\t");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COLOR));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::OUTPUT));
  EXPECT_FALSE(parsed.IsEnabled(VulkanDiagnosticCategory::GUI));
}

TEST(VulkanDiagnosticControlTest, CategoryNamesAreAsciiCaseInsensitive)
{
  const auto parsed = VulkanDiagnosticControl::Parse("GUI,CoMpLeTiOn");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::GUI));
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::COMPLETION));
}

TEST(VulkanDiagnosticControlTest, DuplicateCategoriesAreIdempotent)
{
  const auto parsed = VulkanDiagnosticControl::Parse("video,video,VIDEO");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.unknownCategories.empty());
}

TEST(VulkanDiagnosticControlTest, UnknownCategoriesAreReportedAndIgnored)
{
  const auto parsed = VulkanDiagnosticControl::Parse("video,not-a-category,also-unknown");
  EXPECT_TRUE(parsed.IsEnabled(VulkanDiagnosticCategory::VIDEO));
  EXPECT_FALSE(parsed.IsEnabled(VulkanDiagnosticCategory::GUI));
  ASSERT_EQ(parsed.unknownCategories.size(), 2U);
  EXPECT_EQ(parsed.unknownCategories[0], "not-a-category");
  EXPECT_EQ(parsed.unknownCategories[1], "also-unknown");
}

TEST(VulkanDiagnosticControlTest, SpecialProbeIsNeverEnabledByOrdinaryCategories)
{
  for (const auto value : {"", "all", "gui", "video,completion,gui"})
  {
    const auto parsed = VulkanDiagnosticControl::Parse(value);
    EXPECT_FALSE(parsed.IsEnabled(VulkanDiagnosticCategory::SPECIAL_PROBE));
  }
  EXPECT_FALSE(VulkanDiagnosticControl::IsEnabled(VulkanDiagnosticCategory::SPECIAL_PROBE));
}

TEST(VulkanDiagnosticControlTest, LifecycleAndFailuresRemainAlwaysVisible)
{
  EXPECT_TRUE(VulkanDiagnosticControl::IsEnabled(VulkanDiagnosticCategory::ALWAYS));
  const auto disabled = VulkanDiagnosticControl::Parse("");
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=RESULT status=REJECTED"));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGERROR, "VULKAN-VIDEO-SUBMIT status=FAILED"));
}

TEST(VulkanDiagnosticControlTest, QualificationMessagesFollowTheirCategory)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto enabled = VulkanDiagnosticControl::Parse("completion");
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-COMPLETION phase=TOKEN_POLL status=COMPLETE"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      enabled, LOGINFO, "VULKAN-VIDEO-COMPLETION phase=TOKEN_POLL status=COMPLETE"));
  EXPECT_FALSE(
      VulkanDiagnosticControl::ShouldLog(enabled, LOGINFO, "VULKAN-VIDEO-SUBMIT phase=SUCCESS"));
}

TEST(VulkanDiagnosticControlTest, Vd5PlaybackDiagnosticsUseVideoCategory)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto enabled = VulkanDiagnosticControl::Parse("video");
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, "VD5-GRAPH-ROUTE route=VULKAN_FRAME"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(enabled, LOGINFO, "VD5-GRAPH-ROUTE route=VULKAN_FRAME"));
}

TEST(VulkanDiagnosticControlTest, VideoGuiCompositionMessagesUseCompositionCategory)
{
  const auto composition = VulkanDiagnosticControl::Parse("composition");
  const auto video = VulkanDiagnosticControl::Parse("video");
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      composition, LOGINFO, "VULKAN-VIDEO-COMPOSITION phase=COMPOSITION_INPUT"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(composition, LOGINFO,
                                                 "VULKAN-VIDEO-GUI phase=COMPOSITION_INPUT"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      video, LOGINFO, "VULKAN-VIDEO-COMPOSITION phase=COMPOSITION_INPUT"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(video, LOGINFO,
                                                  "VULKAN-VIDEO-GUI phase=COMPOSITION_INPUT"));
}

TEST(VulkanDiagnosticControlTest, OnlyRoutineStaleRecoveryRejectionUsesVideoCategory)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto video = VulkanDiagnosticControl::Parse("video");
  constexpr auto message =
      "VIDEORECOVERY reject stale frame pts={} boundary={} epoch={} sequence={}";
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, message));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(video, LOGINFO, message));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "VIDEORECOVERY begin decoder-reopen trigger={}"));
}

TEST(VulkanDiagnosticControlTest, ExpectedCurrentIdentityRejectionIsCategoryGated)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto video = VulkanDiagnosticControl::Parse("video");
  constexpr auto rejection =
      "R1-CURRENT-AUTHORIZATION result=REJECTED reason=TIMELINE_GENERATION_MISMATCH";
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, rejection));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(video, LOGINFO, rejection));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(disabled, LOGERROR, rejection));
}

TEST(VulkanDiagnosticControlTest, KnownCategoryPrecedesGenericFailureWords)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto composition = VulkanDiagnosticControl::Parse("composition");
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLogCategory(
      disabled, VulkanDiagnosticCategory::COMPOSITION, LOGINFO));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLogCategory(
      composition, VulkanDiagnosticCategory::COMPOSITION, LOGINFO));
  constexpr auto unavailable =
      "VULKAN-VIDEO-COMPOSITION VIDEO_UNAVAILABLE predicate=PUBLICATION_JOIN reason={}";
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, unavailable));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(composition, LOGINFO, unavailable));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(disabled, LOGERROR, unavailable));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLogCategory(VulkanDiagnosticCategory::COMPOSITION, LOGERROR));
}

TEST(VulkanDiagnosticControlTest, UnknownMessagesRetainExistingLogging)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, "ordinary Kodi message"));
}

TEST(VulkanDiagnosticControlTest, QualificationDebugOutputIsVisibleWithoutKodiDebugMode)
{
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGDEBUG), LOGINFO);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGINFO), LOGINFO);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGWARNING), LOGWARNING);
}

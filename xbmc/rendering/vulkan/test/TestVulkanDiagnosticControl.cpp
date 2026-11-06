/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/VulkanDiagnosticControl.h"
#include "utils/VulkanDiagnosticKeys.h"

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
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=BEGIN status=PREPARING"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=SUCCESS"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                  "VULKAN-VIDEO-PREPARE phase=RESULT success=1"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "WAYLAND-VULKAN callback state=WAITING_FOR_FRAME"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "WAYLAND-VULKAN output transition recipe remains pending owner=4"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGWARNING, "WAYLAND-VULKAN output transition recipe remains pending owner=4"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=REJECTED"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=SUCCESS"));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, "WAYLAND-VULKAN render-system active"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "PHYSICAL_PROMOTION phase=COMMIT result=COMPLETE"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "VULKAN-RUNTIME-ACTIVATION result=ACTIVE"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN_OUTPUT_RESOLVE stage=COMMIT result=SELECTED"));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGERROR, "VULKAN-VIDEO-SUBMIT status=FAILED"));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGWARNING, "SUBMISSION-DIAG result=REJECTED"));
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
  EXPECT_FALSE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, "VD5-GRAPH-ROUTE route=VULKAN_FRAME"));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLog(enabled, LOGINFO, "VD5-GRAPH-ROUTE route=VULKAN_FRAME"));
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

TEST(VulkanDiagnosticControlTest, HighFrequencyFamiliesRequireTheirExplicitCategory)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "PQ_READY_OUTPUT result=BLOCKED qualification=WAIT"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                  "PRESENT_RENDER state=DECISION rendered=true"));
  EXPECT_FALSE(
      VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, "VIDEO-GEOMETRY-SOURCE frame=1:2:3"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                  "FRAME_PRESENT_SCHEDULER state=SELECTED"));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                  "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("output"), LOGINFO,
                                                 "PQ_READY_OUTPUT result=BLOCKED"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("presentation"),
                                                 LOGINFO,
                                                 "PRESENT_RENDER state=DECISION rendered=true"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("video"), LOGINFO,
                                                 "FRAME_PRESENT_SCHEDULER state=SELECTED"));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("color"), LOGINFO,
                                                 "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION"));
  constexpr auto compositionBinding =
      "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=SUCCESS";
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(disabled, LOGINFO, compositionBinding));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("runtime"),
                                                  LOGINFO, compositionBinding));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLog(VulkanDiagnosticControl::Parse("composition"),
                                                 LOGINFO, compositionBinding));
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(VulkanDiagnosticControl::Parse("composition"),
                                                    LOGDEBUG, compositionBinding),
            LOGINFO);
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLogCategory(
      disabled, VulkanDiagnosticCategory::OUTPUT, LOGDEBUG));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLogCategory(
      disabled, VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG));
  EXPECT_FALSE(VulkanDiagnosticControl::ShouldLogCategory(disabled, VulkanDiagnosticCategory::VIDEO,
                                                          LOGDEBUG));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLogCategory(
      VulkanDiagnosticControl::Parse("output"), VulkanDiagnosticCategory::OUTPUT, LOGDEBUG));
  EXPECT_TRUE(
      VulkanDiagnosticControl::ShouldLogCategory(VulkanDiagnosticControl::Parse("presentation"),
                                                 VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG));
  EXPECT_TRUE(VulkanDiagnosticControl::ShouldLogCategory(
      VulkanDiagnosticControl::Parse("video"), VulkanDiagnosticCategory::VIDEO, LOGDEBUG));
}

TEST(VulkanDiagnosticControlTest, QualificationDebugOutputIsVisibleWithoutKodiDebugMode)
{
  const auto disabled = VulkanDiagnosticControl::Parse("");
  const auto video = VulkanDiagnosticControl::Parse("video");
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGDEBUG), LOGDEBUG);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(disabled, LOGDEBUG, "VD5-GRAPH-ROUTE"),
            LOGDEBUG);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(video, LOGDEBUG, "VD5-GRAPH-ROUTE"), LOGINFO);
  EXPECT_EQ(
      VulkanDiagnosticControl::EffectiveLevel(disabled, LOGDEBUG, VulkanDiagnosticCategory::VIDEO),
      LOGDEBUG);
  EXPECT_EQ(
      VulkanDiagnosticControl::EffectiveLevel(video, LOGDEBUG, VulkanDiagnosticCategory::VIDEO),
      LOGINFO);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGINFO), LOGINFO);
  EXPECT_EQ(VulkanDiagnosticControl::EffectiveLevel(LOGWARNING), LOGWARNING);
}

TEST(VulkanDiagnosticControlTest, VideoGeometryKeyIgnoresReusedCompositionResources)
{
  using namespace KODI::VIDEO;
  VideoPresentationGeometryPublication publication;
  publication.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  publication.source.layout.decodedWidth = 1920;
  publication.source.layout.decodedHeight = 1080;
  publication.source.layout.codedWidth = 1920;
  publication.source.layout.codedHeight = 1080;
  publication.source.layout.visibleWidth = 1920;
  publication.source.layout.visibleHeight = 1080;
  publication.source.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::FRAME};
  publication.source.orientationOrigin = VideoSourceFactOrigin::FRAME;
  publication.semantic.identity.value = 7;
  publication.semantic.source = {0.0, 0.0, 1.0, 1.0};
  publication.semantic.destination = {0.0, 0.0, 1920.0, 1080.0};
  publication.semantic.view = {0.0, 0.0, 1920.0, 1080.0};

  ResolvedPresentationGeometry resolved;
  resolved.targetIdentity.surface.generation = 3;
  resolved.targetIdentity.drawable.value = 4;
  resolved.targetGeneration.value = 5;
  resolved.targetExtent = {1920, 1080};
  resolved.decodedSampleProvenance = {0.0, 0.0, 1920.0, 1080.0};
  resolved.sample = {0.0, 0.0, 1.0, 1.0};
  resolved.destination = {0.0, 0.0, 1920.0, 1080.0};
  resolved.coverage = {0, 0, 1920, 1080};

  const auto first = KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved);
  resolved.compositionResourceIdentity.targetGeneration = 100;
  resolved.compositionResourceIdentity.imageGeneration = 201;
  const auto reusedTarget =
      KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved);
  resolved.compositionResourceIdentity.targetGeneration = 101;
  resolved.compositionResourceIdentity.imageGeneration = 202;
  EXPECT_EQ(first, reusedTarget);
  EXPECT_EQ(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));

  publication.source.layout.cropLeft = 2;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.source.layout.cropLeft = 0;
  publication.source.sampleAspectRatio.numerator = 2;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.source.sampleAspectRatio.numerator = 1;
  publication.source.orientationDegrees = 90;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.source.orientationDegrees = 0;
  publication.semantic.rotation = VideoQuarterTurn::DEG_90;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.semantic.rotation = VideoQuarterTurn::DEG_0;
  publication.semantic.warp = VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.semantic.warp = VideoSpatialWarp::LINEAR;
  publication.semantic.view.x2 = 1800.0;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  publication.semantic.view.x2 = 1920.0;
  resolved.targetExtent.width = 1280;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  resolved.targetExtent.width = 1920;
  resolved.targetIdentity.surface.generation = 6;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  resolved.targetIdentity.surface.generation = 3;
  resolved.targetIdentity.drawable.value = 5;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  resolved.targetIdentity.drawable.value = 4;
  resolved.targetGeneration.value = 6;
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved));
  EXPECT_NE(first, KODI::UTILS::MakeVideoGeometryDiagnosticKey(12, 12, publication, resolved));
}

TEST(VulkanDiagnosticControlTest, Hdr10ConfigurationKeyIgnoresTargetButTracksConfiguration)
{
  using namespace KODI::UTILS;
  Hdr10ContainmentConfigurationValues values;
  values.rendererGeneration = 1;
  values.executionGeneration = 2;
  values.displayGeneration = 3;
  values.settingsGeneration = 4;
  values.targetGeneration = 10;
  values.libplaceboApiVersion = 374;
  values.oneToOneFullFrame = true;
  values.containmentCandidate = true;
  values.containmentConfigured = true;
  values.hookCount = 1;
  values.hookStages = 3;
  values.hookSignature = 88;
  const auto first = MakeHdr10ContainmentConfigurationKey(values);
  values.targetGeneration = 11;
  EXPECT_EQ(first, MakeHdr10ContainmentConfigurationKey(values));

  values.containmentConfigured = false;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.containmentConfigured = true;
  values.hookStages = 1;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.hookStages = 3;
  values.toneMap = 1;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.toneMap = 0;
  values.executionGeneration++;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.executionGeneration--;
  values.rendererGeneration++;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.rendererGeneration--;
  values.displayGeneration++;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.displayGeneration--;
  values.settingsGeneration++;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
  values.settingsGeneration--;
  values.outputMode = 3;
  EXPECT_NE(first, MakeHdr10ContainmentConfigurationKey(values));
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/VideoDiagnosticControl.h"
#include "utils/VideoDiagnosticKeys.h"

#include <functional>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using KODI::UTILS::VideoDiagnosticCategory;
using KODI::UTILS::VideoDiagnosticControl;

TEST(VideoDiagnosticControlTest, LiteralFormatPolicyPreservesVisibilityAndSeverity)
{
  constexpr auto runtime = VideoDiagnosticControl::ClassifyFormat("WAYLAND-VULKAN callback state={}");
  static_assert(runtime.category == VideoDiagnosticCategory::RUNTIME && !runtime.alwaysVisible);
  constexpr auto lifecycle =
      VideoDiagnosticControl::ClassifyFormat("WAYLAND-VULKAN render-system active");
  static_assert(lifecycle.category == VideoDiagnosticCategory::RUNTIME && lifecycle.alwaysVisible);
  constexpr auto probe = VideoDiagnosticControl::ClassifyFormat("VULKAN-GUI-PIXEL-PROBE result={}");
  static_assert(probe.category == VideoDiagnosticCategory::SPECIAL_PROBE);
  constexpr auto unclassified = VideoDiagnosticControl::ClassifyFormat("ordinary Kodi message");
  static_assert(!unclassified.category && !unclassified.alwaysVisible);

  for (const auto config : {"", "runtime", "video", "gui", "presentation", "all"})
  {
    const auto parsed = VideoDiagnosticControl::Parse(config);
    for (const std::string_view message : {
             "WAYLAND-VULKAN callback state={}",
             "WAYLAND-VULKAN render-system active",
             "VULKAN-GUI-PIXEL-PROBE result={}",
             "ordinary Kodi message",
             "VIDEO-LIFETIME-AUTHORITY state={}",
             "VULKAN-FRAME-DISPATCH GUI PRESENT result={}",
             "VULKAN-FRAME-DISPATCH GUI result={}",
             "VULKAN-FRAME-DISPATCH result={}",
             "FRAME_PRESENT_SCHEDULER state=REJECTED",
             "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status={}",
         })
    {
      const auto policy = VideoDiagnosticControl::ClassifyFormat(message);
      for (const auto level : {LOGDEBUG, LOGINFO, LOGWARNING, LOGERROR, LOGFATAL})
      {
        EXPECT_EQ(VideoDiagnosticControl::ShouldLog(parsed, level, message),
                  VideoDiagnosticControl::ShouldLog(parsed, level, policy)) << message;
        EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(parsed, level, message),
                  VideoDiagnosticControl::EffectiveLevel(parsed, level, policy)) << message;
      }
    }
  }
}

TEST(VideoDiagnosticControlTest, UnsetOrEmptyConfigurationDisablesQualification)
{
  const auto unset = VideoDiagnosticControl::Parse("");
  EXPECT_FALSE(unset.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_FALSE(unset.IsEnabled(VideoDiagnosticCategory::GUI));
  EXPECT_TRUE(unset.unknownCategories.empty());
}

TEST(VideoDiagnosticControlTest, AllEnablesEveryOrdinaryCategoryOnly)
{
  const auto parsed = VideoDiagnosticControl::Parse("all");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::OWNERSHIP));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COMPLETION));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COMPOSITION));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::OUTPUT));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::PRESENTATION));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::GUI));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COLOR));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::RUNTIME));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::SUBTITLE));
  EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::SPECIAL_PROBE));
}

TEST(VideoDiagnosticControlTest, SubtitleCategoryIsOffUnlessSelected)
{
  EXPECT_FALSE(VideoDiagnosticControl::Parse("").IsEnabled(VideoDiagnosticCategory::SUBTITLE));
  EXPECT_FALSE(
      VideoDiagnosticControl::Parse("video,color").IsEnabled(VideoDiagnosticCategory::SUBTITLE));
  const auto parsed = VideoDiagnosticControl::Parse("Subtitle");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::SUBTITLE));
  EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.unknownCategories.empty());
}

TEST(VideoDiagnosticControlTest, OneCategoryEnablesOnlyThatCategory)
{
  const auto parsed = VideoDiagnosticControl::Parse("completion");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COMPLETION));
  EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
}

TEST(VideoDiagnosticControlTest, MultipleCategoriesAndWhitespaceAreAccepted)
{
  const auto parsed = VideoDiagnosticControl::Parse(" color, video ,output\t");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COLOR));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::OUTPUT));
  EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::GUI));
}

TEST(VideoDiagnosticControlTest, CategoryNamesAreAsciiCaseInsensitive)
{
  const auto parsed = VideoDiagnosticControl::Parse("GUI,CoMpLeTiOn");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::GUI));
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::COMPLETION));
}

TEST(VideoDiagnosticControlTest, DuplicateCategoriesAreIdempotent)
{
  const auto parsed = VideoDiagnosticControl::Parse("video,video,VIDEO");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_TRUE(parsed.unknownCategories.empty());
}

TEST(VideoDiagnosticControlTest, UnknownCategoriesAreReportedAndIgnored)
{
  const auto parsed = VideoDiagnosticControl::Parse("video,not-a-category,also-unknown");
  EXPECT_TRUE(parsed.IsEnabled(VideoDiagnosticCategory::VIDEO));
  EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::GUI));
  ASSERT_EQ(parsed.unknownCategories.size(), 2U);
  EXPECT_EQ(parsed.unknownCategories[0], "not-a-category");
  EXPECT_EQ(parsed.unknownCategories[1], "also-unknown");
}

TEST(VideoDiagnosticControlTest, SpecialProbeIsNeverEnabledByOrdinaryCategories)
{
  for (const auto value : {"", "all", "gui", "video,completion,gui"})
  {
    const auto parsed = VideoDiagnosticControl::Parse(value);
    EXPECT_FALSE(parsed.IsEnabled(VideoDiagnosticCategory::SPECIAL_PROBE));
  }
  EXPECT_FALSE(VideoDiagnosticControl::IsEnabled(VideoDiagnosticCategory::SPECIAL_PROBE));
}

TEST(VideoDiagnosticControlTest, LifecycleAndFailuresRemainAlwaysVisible)
{
  EXPECT_TRUE(VideoDiagnosticControl::IsEnabled(VideoDiagnosticCategory::ALWAYS));
  const auto disabled = VideoDiagnosticControl::Parse("");
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=BEGIN status=PREPARING"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=SUCCESS"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "VULKAN-VIDEO-PREPARE phase=RESULT success=1"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "WAYLAND-VULKAN callback state=WAITING_FOR_FRAME"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "WAYLAND-VULKAN output transition recipe remains pending owner=4"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGWARNING, "WAYLAND-VULKAN output transition recipe remains pending owner=4"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=REJECTED"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=SUCCESS"));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, "WAYLAND-VULKAN render-system active"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                "PHYSICAL_PROMOTION phase=COMMIT result=COMPLETE"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-RUNTIME-QUIESCE result=WAITING reason=GUI_GRAPH_OWNERSHIP"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLogCategory(disabled, VideoDiagnosticCategory::ALWAYS,
                                                        LOGINFO));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                "VULKAN-RUNTIME-ACTIVATION result=ACTIVE"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN_OUTPUT_RESOLVE stage=COMMIT result=SELECTED"));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLog(disabled, LOGERROR, "VULKAN-VIDEO-SUBMIT status=FAILED"));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLog(disabled, LOGWARNING, "SUBMISSION-DIAG result=REJECTED"));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                        "VULKAN-CANDIDATE-RECIPE-COMPATIBILITY result=REVOKE_OUTER "
                                        "outputRequestEqual=false environmentEqual=true"));
}

TEST(VideoDiagnosticControlTest, QualificationMessagesFollowTheirCategory)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto enabled = VideoDiagnosticControl::Parse("completion");
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "VULKAN-VIDEO-COMPLETION phase=TOKEN_POLL status=COMPLETE"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      enabled, LOGINFO, "VULKAN-VIDEO-COMPLETION phase=TOKEN_POLL status=COMPLETE"));
  EXPECT_FALSE(
      VideoDiagnosticControl::ShouldLog(enabled, LOGINFO, "VULKAN-VIDEO-SUBMIT phase=SUCCESS"));
}

TEST(VideoDiagnosticControlTest, Vd5PlaybackDiagnosticsUseVideoCategory)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto enabled = VideoDiagnosticControl::Parse("video");
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "VULKAN-DECODE-GRAPH-ROUTE route=VULKAN_FRAME"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(enabled, LOGINFO,
                                                "VULKAN-DECODE-GRAPH-ROUTE route=VULKAN_FRAME"));
}

TEST(VideoDiagnosticControlTest, VideoGuiCompositionMessagesUseCompositionCategory)
{
  const auto composition = VideoDiagnosticControl::Parse("composition");
  const auto video = VideoDiagnosticControl::Parse("video");
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(
      composition, LOGINFO, "VULKAN-VIDEO-COMPOSITION phase=COMPOSITION_INPUT"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(composition, LOGINFO,
                                                "VULKAN-VIDEO-GUI phase=COMPOSITION_INPUT"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      video, LOGINFO, "VULKAN-VIDEO-COMPOSITION phase=COMPOSITION_INPUT"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(video, LOGINFO,
                                                 "VULKAN-VIDEO-GUI phase=COMPOSITION_INPUT"));
}

TEST(VideoDiagnosticControlTest, OnlyRoutineStaleRecoveryRejectionUsesVideoCategory)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto video = VideoDiagnosticControl::Parse("video");
  constexpr auto message =
      "VIDEORECOVERY reject stale frame pts={} boundary={} epoch={} sequence={}";
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, message));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(video, LOGINFO, message));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                "VIDEORECOVERY begin decoder-reopen trigger={}"));
}

TEST(VideoDiagnosticControlTest, ExpectedCurrentIdentityRejectionIsCategoryGated)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto video = VideoDiagnosticControl::Parse("video");
  constexpr auto rejection =
      "TRANSITION-CURRENT-AUTHORIZATION result=REJECTED reason=TIMELINE_GENERATION_MISMATCH";
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, rejection));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(video, LOGINFO, rejection));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGERROR, rejection));
}

TEST(VideoDiagnosticControlTest, KnownCategoryPrecedesGenericFailureWords)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto composition = VideoDiagnosticControl::Parse("composition");
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLogCategory(
      disabled, VideoDiagnosticCategory::COMPOSITION, LOGINFO));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLogCategory(
      composition, VideoDiagnosticCategory::COMPOSITION, LOGINFO));
  constexpr auto unavailable =
      "VULKAN-VIDEO-COMPOSITION VIDEO_UNAVAILABLE predicate=PUBLICATION_JOIN reason={}";
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, unavailable));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(composition, LOGINFO, unavailable));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGERROR, unavailable));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLogCategory(VideoDiagnosticCategory::COMPOSITION, LOGERROR));
}

TEST(VideoDiagnosticControlTest, UnknownMessagesRetainExistingLogging)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, "ordinary Kodi message"));
}

TEST(VideoDiagnosticControlTest, HighFrequencyFamiliesRequireTheirExplicitCategory)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(
      disabled, LOGINFO, "PQ_READY_OUTPUT result=BLOCKED qualification=WAIT"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "PRESENT_RENDER state=DECISION rendered=true"));
  EXPECT_FALSE(
      VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, "VIDEO-GEOMETRY-SOURCE frame=1:2:3"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "FRAME_PRESENT_SCHEDULER state=SELECTED"));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO,
                                                 "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("output"), LOGINFO,
                                                "PQ_READY_OUTPUT result=BLOCKED"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("presentation"),
                                                LOGINFO,
                                                "PRESENT_RENDER state=DECISION rendered=true"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("video"), LOGINFO,
                                                "FRAME_PRESENT_SCHEDULER state=SELECTED"));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("color"), LOGINFO,
                                                "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION"));
  constexpr auto compositionBinding =
      "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=SUCCESS";
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(disabled, LOGINFO, compositionBinding));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("runtime"), LOGINFO,
                                                 compositionBinding));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLog(VideoDiagnosticControl::Parse("composition"),
                                                LOGINFO, compositionBinding));
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(VideoDiagnosticControl::Parse("composition"),
                                                   LOGDEBUG, compositionBinding),
            LOGINFO);
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLogCategory(disabled, VideoDiagnosticCategory::OUTPUT,
                                                         LOGDEBUG));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLogCategory(
      disabled, VideoDiagnosticCategory::PRESENTATION, LOGDEBUG));
  EXPECT_FALSE(VideoDiagnosticControl::ShouldLogCategory(disabled, VideoDiagnosticCategory::VIDEO,
                                                         LOGDEBUG));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLogCategory(VideoDiagnosticControl::Parse("output"),
                                                        VideoDiagnosticCategory::OUTPUT, LOGDEBUG));
  EXPECT_TRUE(
      VideoDiagnosticControl::ShouldLogCategory(VideoDiagnosticControl::Parse("presentation"),
                                                VideoDiagnosticCategory::PRESENTATION, LOGDEBUG));
  EXPECT_TRUE(VideoDiagnosticControl::ShouldLogCategory(VideoDiagnosticControl::Parse("video"),
                                                        VideoDiagnosticCategory::VIDEO, LOGDEBUG));
}

TEST(VideoDiagnosticControlTest, CorrectiveEmitterFamiliesUseTheirExistingCategories)
{
  using Family = std::pair<VideoDiagnosticCategory, const char*>;
  const std::array families{
      Family{VideoDiagnosticCategory::VIDEO, "VULKAN-VIDEO-PREPARATION queued_completion"},
      Family{VideoDiagnosticCategory::VIDEO, "VULKAN-VIDEO OUTPUT_SIGNAL_ACK"},
      Family{VideoDiagnosticCategory::VIDEO, "Q2A3-SCAN VAAPI-INGRESS"},
      Family{VideoDiagnosticCategory::VIDEO, "TRANSITION-CANDIDATE-T-JOIN result=READY"},
      Family{VideoDiagnosticCategory::PRESENTATION, "PRESENTATION_FEEDBACK handoff=QUEUED"},
      Family{VideoDiagnosticCategory::OWNERSHIP, "VULKAN-VIDEO-PUBLICATION retire_source"},
      Family{VideoDiagnosticCategory::OUTPUT, "VULKAN-PQ-OUTPUT-SUPERSESSION result=RETIRED"},
      Family{VideoDiagnosticCategory::OUTPUT, "OUTPUT-PREPARATION state=ACCEPTED"},
      Family{VideoDiagnosticCategory::COLOR, "VULKAN-HDR10-CONTAINMENT phase=EXECUTION"},
      Family{VideoDiagnosticCategory::COLOR, "VKSIGNAL-ENVELOPE-DIAG POLICY"},
  };

  const auto disabled = VideoDiagnosticControl::Parse("");
  for (const auto& [category, message] : families)
  {
    EXPECT_FALSE(VideoDiagnosticControl::ShouldLogCategory(disabled, category, LOGDEBUG))
        << message;
    const auto enabled = VideoDiagnosticControl::Parse(
        [&]
        {
          switch (category)
          {
            case VideoDiagnosticCategory::VIDEO:
              return "video";
            case VideoDiagnosticCategory::PRESENTATION:
              return "presentation";
            case VideoDiagnosticCategory::OWNERSHIP:
              return "ownership";
            case VideoDiagnosticCategory::OUTPUT:
              return "output";
            case VideoDiagnosticCategory::COLOR:
              return "color";
            default:
              return "";
          }
        }());
    EXPECT_TRUE(VideoDiagnosticControl::ShouldLogCategory(enabled, category, LOGDEBUG)) << message;
  }
}

TEST(VideoDiagnosticControlTest, QualificationDebugOutputIsVisibleWithoutKodiDebugMode)
{
  const auto disabled = VideoDiagnosticControl::Parse("");
  const auto video = VideoDiagnosticControl::Parse("video");
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(LOGDEBUG), LOGDEBUG);
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(disabled, LOGDEBUG, "VULKAN-DECODE-GRAPH-ROUTE"),
            LOGDEBUG);
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(video, LOGDEBUG, "VULKAN-DECODE-GRAPH-ROUTE"),
            LOGINFO);
  EXPECT_EQ(
      VideoDiagnosticControl::EffectiveLevel(disabled, LOGDEBUG, VideoDiagnosticCategory::VIDEO),
      LOGDEBUG);
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(video, LOGDEBUG, VideoDiagnosticCategory::VIDEO),
            LOGINFO);
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(LOGINFO), LOGINFO);
  EXPECT_EQ(VideoDiagnosticControl::EffectiveLevel(LOGWARNING), LOGWARNING);
}

TEST(VideoDiagnosticControlTest, VideoGeometryKeyIgnoresReusedCompositionResources)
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
  resolved.visible = true;

  std::optional<KODI::UTILS::VideoGeometryDiagnosticKey> previous;
  const auto first = KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved);
  ASSERT_TRUE(KODI::UTILS::ShouldEmitImageQualityDiagnostic(previous, first));
  resolved.compositionResourceIdentity.targetGeneration = 100;
  resolved.compositionResourceIdentity.imageGeneration = 201;
  const auto reusedTarget =
      KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved);
  EXPECT_FALSE(KODI::UTILS::ShouldEmitImageQualityDiagnostic(previous, reusedTarget));
  resolved.compositionResourceIdentity.targetGeneration = 101;
  resolved.compositionResourceIdentity.imageGeneration = 202;
  const auto reusedSecondTarget =
      KODI::UTILS::MakeVideoGeometryDiagnosticKey(11, 12, publication, resolved);
  EXPECT_FALSE(KODI::UTILS::ShouldEmitImageQualityDiagnostic(previous, reusedSecondTarget));

  using Mutation = std::pair<const char*, std::function<void(VideoPresentationGeometryPublication&,
                                                             ResolvedPresentationGeometry&)>>;
  const std::vector<Mutation> changes{
      {"crop", [](auto& p, auto&) { p.source.layout.cropLeft = 2; }},
      {"sample-aspect", [](auto& p, auto&) { p.source.sampleAspectRatio.numerator = 2; }},
      {"source-orientation", [](auto& p, auto&) { p.source.orientationDegrees = 90; }},
      {"rotation", [](auto& p, auto&) { p.semantic.rotation = VideoQuarterTurn::DEG_90; }},
      {"warp",
       [](auto& p, auto&) { p.semantic.warp = VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL; }},
      {"semantic-identity", [](auto& p, auto&) { ++p.semantic.identity.value; }},
      {"viewport", [](auto& p, auto&) { p.semantic.view.x2 = 1800.0; }},
      {"extent", [](auto&, auto& r) { r.targetExtent.width = 1280; }},
      {"coverage", [](auto&, auto& r) { r.coverage.right = 1800; }},
      {"visibility", [](auto&, auto& r) { r.visible = false; }},
      {"surface", [](auto&, auto& r) { r.targetIdentity.surface.generation = 6; }},
      {"drawable", [](auto&, auto& r) { r.targetIdentity.drawable.value = 5; }},
      {"target", [](auto&, auto& r) { r.targetGeneration.value = 6; }},
      {"runtime-owner", [](auto&, auto&) {}},
  };
  for (const auto& [name, mutate] : changes)
  {
    auto changedPublication = publication;
    auto changedResolved = resolved;
    mutate(changedPublication, changedResolved);
    std::optional<KODI::UTILS::VideoGeometryDiagnosticKey> previousKey{first};
    const uint64_t changedOwner = std::string_view{name} == "runtime-owner" ? 12 : 11;
    const auto changed = KODI::UTILS::MakeVideoGeometryDiagnosticKey(
        changedOwner, 12, changedPublication, changedResolved);
    EXPECT_TRUE(KODI::UTILS::ShouldEmitImageQualityDiagnostic(previousKey, changed)) << name;
  }
}

TEST(VideoDiagnosticControlTest, Hdr10ConfigurationKeyIgnoresTargetButTracksConfiguration)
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
  std::optional<Hdr10ContainmentConfigurationKey> previous;
  ASSERT_TRUE(ShouldEmitImageQualityDiagnostic(previous, first));
  values.targetGeneration = 11;
  EXPECT_FALSE(
      ShouldEmitImageQualityDiagnostic(previous, MakeHdr10ContainmentConfigurationKey(values)));

  using Mutation =
      std::pair<const char*, std::function<void(Hdr10ContainmentConfigurationValues&)>>;
  const std::vector<Mutation> changes{
      {"one-to-one", [](auto& v) { v.oneToOneFullFrame = false; }},
      {"candidate", [](auto& v) { v.containmentCandidate = false; }},
      {"configured", [](auto& v) { v.containmentConfigured = false; }},
      {"hook-count", [](auto& v) { v.hookCount = 2; }},
      {"hook-stages", [](auto& v) { v.hookStages = 1; }},
      {"hook-signature", [](auto& v) { v.hookSignature++; }},
      {"execution", [](auto& v) { v.execution++; }},
      {"disposition", [](auto& v) { v.disposition++; }},
      {"fallback", [](auto& v) { v.safeFallbackExecution++; }},
      {"path", [](auto& v) { v.processingPath++; }},
      {"reshape", [](auto& v) { v.reshape++; }},
      {"tone-map", [](auto& v) { v.toneMap++; }},
      {"dynamic-metadata", [](auto& v) { v.dynamicMetadata++; }},
      {"color-map", [](auto& v) { v.colorMapMode++; }},
      {"encoding", [](auto& v) { v.outputEncoding++; }},
      {"mode", [](auto& v) { v.outputMode++; }},
      {"api-version", [](auto& v) { v.libplaceboApiVersion++; }},
      {"renderer-generation", [](auto& v) { v.rendererGeneration++; }},
      {"execution-generation", [](auto& v) { v.executionGeneration++; }},
      {"display-generation", [](auto& v) { v.displayGeneration++; }},
      {"settings-generation", [](auto& v) { v.settingsGeneration++; }},
  };
  for (const auto& [name, mutate] : changes)
  {
    auto changedValues = values;
    changedValues.targetGeneration = 10;
    mutate(changedValues);
    std::optional<Hdr10ContainmentConfigurationKey> previousKey{first};
    EXPECT_TRUE(ShouldEmitImageQualityDiagnostic(
        previousKey, MakeHdr10ContainmentConfigurationKey(changedValues)))
        << name;
  }
}

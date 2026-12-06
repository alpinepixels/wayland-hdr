/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/GUIDialogPlayerProcessInfo.h"

#include <algorithm>
#include <string>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

class PlayerInfoVideoRefreshStateTestAccess
{
public:
  static void Refresh(CGUIDialogPlayerProcessInfo& dialog, VideoPresentationInfo presentation)
  {
    dialog.RefreshVideoState(std::move(presentation));
  }

  static bool ShouldRefresh(CGUIDialogPlayerProcessInfo& dialog,
                            const VideoPresentationInfo& presentation,
                            int focus,
                            std::chrono::steady_clock::time_point now,
                            bool felCaptureActive = false,
                            bool opportunistic = false)
  {
    return dialog.ShouldRefreshPresentationRows(presentation, focus, now, felCaptureActive,
                                                opportunistic);
  }

  static void ResetBindings(CGUIDialogPlayerProcessInfo& dialog)
  {
    dialog.ResetPresentationBindingFingerprints();
  }

  static const PlayerInfoVideoSnapshot& Snapshot(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return dialog.m_videoRefresh.snapshot;
  }

  static const PlayerInfoVideoViewModel& ViewModel(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return dialog.m_videoRefresh.viewModel;
  }
};

namespace
{
VideoPresentationInfo CurrentPresentation(uint64_t sequence, std::string codec)
{
  VideoPresentationInfo presentation;
  presentation.valid = true;
  presentation.current = true;
  presentation.identity = {1, sequence, 1};
  presentation.handle = {1, sequence};
  presentation.source.coded.codec = {std::move(codec), VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  return presentation;
}

const PlayerInfoVideoRow* FindRow(const std::vector<PlayerInfoVideoRow>& rows,
                                  PlayerInfoVideoField field)
{
  const auto it = std::find_if(rows.begin(), rows.end(),
                               [field](const auto& candidate) { return candidate.field == field; });
  return it == rows.end() ? nullptr : &*it;
}
} // unnamed namespace

TEST(TestPlayerInfoVideoRefreshState, CurrentPresentationBuildsOneCoherentState)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, CurrentPresentation(2, "hevc"));

  const auto& snapshot = PlayerInfoVideoRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_TRUE(snapshot.IsCurrent());
  EXPECT_EQ(snapshot.Presentation().identity.sequence, 2U);
  const auto* codec = FindRow(viewModel.normalSource, PlayerInfoVideoField::CODEC);
  ASSERT_NE(codec, nullptr);
  EXPECT_EQ(codec->value, "H.265 (HEVC)");
}

TEST(TestPlayerInfoVideoRefreshState, NonCurrentPresentationClearsPriorState)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, CurrentPresentation(2, "hevc"));
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, {});

  const auto& snapshot = PlayerInfoVideoRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_FALSE(snapshot.IsCurrent());
  EXPECT_TRUE(viewModel.normalSource.empty());
  EXPECT_TRUE(viewModel.normalOutput.empty());
  EXPECT_TRUE(viewModel.technical.empty());
}

TEST(TestPlayerInfoVideoRefreshState, SuccessivePresentationsReplaceTogether)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, CurrentPresentation(2, "hevc"));
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, CurrentPresentation(3, "av1"));

  const auto& snapshot = PlayerInfoVideoRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_EQ(snapshot.Presentation().identity.sequence, 3U);
  const auto* codec = FindRow(viewModel.normalSource, PlayerInfoVideoField::CODEC);
  ASSERT_NE(codec, nullptr);
  EXPECT_EQ(codec->value, "AV1");
}

TEST(TestPlayerInfoVideoRefreshState, RendererDecoderDescriptionDoesNotSurvivePlaybackChange)
{
  CGUIDialogPlayerProcessInfo dialog;
  auto first = CurrentPresentation(2, "hevc");
  first.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  first.rendererCapabilities.rendererExecutionGeneration = 7;
  first.rendererCapabilities.selectedRendererId = "vulkan-native";
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, first);

  const auto& firstView = PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog);
  const auto* firstPipeline = FindRow(firstView.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(firstPipeline, nullptr);
  EXPECT_EQ(firstPipeline->value, "Vulkan / Vulkan Video · configured");

  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, {});
  EXPECT_TRUE(PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog).normalOutput.empty());

  auto next = CurrentPresentation(3, "hevc");
  next.decoderRoute = VideoDecoderRoute::SOFTWARE;
  next.rendererCapabilities.rendererExecutionGeneration = 8;
  next.rendererCapabilities.selectedRendererId = "standalone-libplacebo";
  PlayerInfoVideoRefreshStateTestAccess::Refresh(dialog, next);
  const auto& nextView = PlayerInfoVideoRefreshStateTestAccess::ViewModel(dialog);
  const auto* nextPipeline = FindRow(nextView.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(nextPipeline, nullptr);
  EXPECT_EQ(nextPipeline->value, "OpenGL / Software · configured");
}

TEST(TestPlayerInfoVideoRefreshState, DescriptiveRowsUseBoundedMonotonicCadence)
{
  using Access = PlayerInfoVideoRefreshStateTestAccess;
  using namespace std::chrono_literals;
  CGUIDialogPlayerProcessInfo dialog;
  const auto now = std::chrono::steady_clock::time_point{};
  const auto first = CurrentPresentation(2, "hevc");
  const auto next = CurrentPresentation(3, "hevc");
  ASSERT_TRUE(Access::ShouldRefresh(dialog, first, 5561, now));
  Access::Refresh(dialog, first);
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 99ms));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5561, now + 100ms));
  Access::Refresh(dialog, next);
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 101ms));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5561, now + 10s));
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 10s + 1ms));
}

TEST(TestPlayerInfoVideoRefreshState, DescriptiveRowsPreserveImmediateAuthorityAndFocusChanges)
{
  using Access = PlayerInfoVideoRefreshStateTestAccess;
  using namespace std::chrono_literals;
  CGUIDialogPlayerProcessInfo dialog;
  const auto now = std::chrono::steady_clock::time_point{};
  auto presentation = CurrentPresentation(2, "hevc");
  ASSERT_TRUE(Access::ShouldRefresh(dialog, presentation, 5561, now));
  Access::Refresh(dialog, presentation);
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 1ms));
  EXPECT_FALSE(Access::ShouldRefresh(dialog, presentation, 5565, now + 2ms));
  ++presentation.identity.timelineGeneration;
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 3ms));
  Access::Refresh(dialog, presentation);
  ++presentation.rendererCapabilities.rendererExecutionGeneration;
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 4ms));
  Access::Refresh(dialog, presentation);
  presentation.decoderRoute = VideoDecoderRoute::SOFTWARE;
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 5ms));
  Access::Refresh(dialog, presentation);
  ++presentation.colorPolicy.displayGeneration;
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 6ms));
  Access::Refresh(dialog, presentation);
  presentation.targetUse = PresentationTargetUseCorrelation{};
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 7ms));
  Access::Refresh(dialog, presentation);
  EXPECT_TRUE(Access::ShouldRefresh(dialog, {}, 5565, now + 8ms));
  Access::Refresh(dialog, {});
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5565, now + 9ms));
}

TEST(TestPlayerInfoVideoRefreshState, DescriptiveRowsNeverThrottleFelOrReopening)
{
  using Access = PlayerInfoVideoRefreshStateTestAccess;
  using namespace std::chrono_literals;
  CGUIDialogPlayerProcessInfo dialog;
  const auto now = std::chrono::steady_clock::time_point{};
  const auto presentation = CurrentPresentation(2, "hevc");
  ASSERT_TRUE(Access::ShouldRefresh(dialog, presentation, 5561, now));
  Access::Refresh(dialog, presentation);
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5561, now + 1ms, true));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5561, now + 2ms, true));
  EXPECT_FALSE(Access::ShouldRefresh(dialog, presentation, 5561, now + 3ms));
  Access::ResetBindings(dialog);
  EXPECT_TRUE(Access::ShouldRefresh(dialog, presentation, 5561, now + 4ms));
}

TEST(TestPlayerInfoVideoRefreshState, DescriptiveRowsShareExistingNativeOwnerOpportunity)
{
  using Access = PlayerInfoVideoRefreshStateTestAccess;
  using namespace std::chrono_literals;
  CGUIDialogPlayerProcessInfo dialog;
  const auto now = std::chrono::steady_clock::time_point{};
  const auto first = CurrentPresentation(2, "hevc");
  const auto next = CurrentPresentation(3, "hevc");
  ASSERT_TRUE(Access::ShouldRefresh(dialog, first, 5561, now, false, true));
  Access::Refresh(dialog, first);
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 79ms, false, true));
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 80ms));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5561, now + 80ms, false, true))
      << "PPI_EXISTING_OWNER_OPPORTUNITY";
  Access::Refresh(dialog, next);
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 100ms, false, true));
  EXPECT_FALSE(Access::ShouldRefresh(dialog, next, 5561, now + 179ms));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5561, now + 180ms));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5565, now + 181ms, false, true));
  EXPECT_TRUE(Access::ShouldRefresh(dialog, next, 5565, now + 182ms, true, true));
}

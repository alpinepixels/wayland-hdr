/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/GUIDialogPlayerProcessInfo.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::AUDIO;

class PlayerInfoAudioRefreshStateTestAccess
{
public:
  static void Refresh(CGUIDialogPlayerProcessInfo& dialog,
                      std::optional<AudioPresentationInfo> presentation)
  {
    dialog.RefreshAudioState(std::move(presentation));
  }

  static const PlayerInfoAudioSnapshot& Snapshot(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return dialog.m_audioRefresh.snapshot;
  }

  static const PlayerInfoAudioViewModel& ViewModel(const CGUIDialogPlayerProcessInfo& dialog)
  {
    return dialog.m_audioRefresh.viewModel;
  }
};

namespace
{
AudioPresentationInfo Presentation(double pts)
{
  AudioPresentationInfo presentation;
  presentation.presentationHeadPtsMs = pts;
  return presentation;
}

AudioSourceDescriptor Source(std::int32_t codec)
{
  AudioSourceDescriptor source;
  source.selectedStream = {1, 1};
  source.codec = codec;
  return source;
}

AudioOutputDescriptor Output(AudioOutputRoute route)
{
  AudioOutputDescriptor output;
  output.route = route;
  output.sinkDataFormat =
      route == AudioOutputRoute::PCM ? AudioOutputDataFormat::FLOAT : AudioOutputDataFormat::RAW;
  output.sinkSampleRate = 48000;
  output.sinkChannelCount = 2;
  if (route != AudioOutputRoute::PCM)
  {
    output.encodedStreamType = AudioOutputStreamType::AC3;
    output.encodedSampleRate = 48000;
    output.encodedChannelCount = 2;
  }
  return output;
}

const PlayerInfoAudioRow* FindRow(const std::vector<PlayerInfoAudioRow>& rows,
                                  PlayerInfoAudioField field)
{
  const auto it = std::find_if(rows.begin(), rows.end(),
                               [field](const auto& row) { return row.field == field; });
  return it == rows.end() ? nullptr : &*it;
}
} // unnamed namespace

TEST(TestPlayerInfoAudioRefreshState, DefaultStateIsEmpty)
{
  CGUIDialogPlayerProcessInfo dialog;
  const auto& snapshot = PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_FALSE(snapshot.IsValid());
  EXPECT_TRUE(viewModel.normalSource.empty());
  EXPECT_TRUE(viewModel.normalOutput.empty());
  EXPECT_TRUE(viewModel.technical.empty());
}

TEST(TestPlayerInfoAudioRefreshState, PresentExactAudioBuildsOneCoherentState)
{
  auto presentation = Presentation(1234.5);
  presentation.source = Source(86019);
  presentation.output = Output(AudioOutputRoute::PCM);
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, presentation);

  const auto& snapshot = PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_TRUE(snapshot.IsValid());
  EXPECT_DOUBLE_EQ(snapshot.Presentation().presentationHeadPtsMs, 1234.5);
  EXPECT_EQ(snapshot.Presentation().source, presentation.source);
  EXPECT_EQ(snapshot.Presentation().output, presentation.output);
  EXPECT_NE(FindRow(viewModel.normalSource, PlayerInfoAudioField::FORMAT), nullptr);
  EXPECT_EQ(FindRow(viewModel.normalOutput, PlayerInfoAudioField::FORMAT)->value, "PCM");
}

TEST(TestPlayerInfoAudioRefreshState, TimingOnlySuccessRemainsValid)
{
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, Presentation(1.0));

  const auto& snapshot = PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_TRUE(snapshot.IsValid());
  EXPECT_FALSE(snapshot.Presentation().source);
  EXPECT_FALSE(snapshot.Presentation().output);
  EXPECT_TRUE(viewModel.normalSource.empty());
  EXPECT_TRUE(viewModel.normalOutput.empty());
  EXPECT_TRUE(viewModel.technical.empty());
}

TEST(TestPlayerInfoAudioRefreshState, GetterFailureClearsPriorState)
{
  auto presentation = Presentation(1.0);
  presentation.source = Source(86018);
  presentation.output = Output(AudioOutputRoute::PCM);
  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, presentation);
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, std::nullopt);

  const auto& snapshot = PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_FALSE(snapshot.IsValid());
  EXPECT_TRUE(viewModel.normalSource.empty());
  EXPECT_TRUE(viewModel.normalOutput.empty());
  EXPECT_TRUE(viewModel.technical.empty());
}

TEST(TestPlayerInfoAudioRefreshState, SuccessivePresentationsReplaceTogether)
{
  auto first = Presentation(1.0);
  first.source = Source(86018);
  first.output = Output(AudioOutputRoute::PCM);
  auto second = Presentation(2.0);
  second.source = Source(86019);
  second.output = Output(AudioOutputRoute::RAW);

  CGUIDialogPlayerProcessInfo dialog;
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, first);
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, second);

  const auto& snapshot = PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog);
  const auto& viewModel = PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog);
  EXPECT_DOUBLE_EQ(snapshot.Presentation().presentationHeadPtsMs, 2.0);
  EXPECT_EQ(snapshot.Presentation().source, second.source);
  EXPECT_EQ(snapshot.Presentation().output, second.output);
  EXPECT_EQ(FindRow(viewModel.normalOutput, PlayerInfoAudioField::FORMAT)->value, "AC-3");
  EXPECT_EQ(FindRow(viewModel.normalOutput, PlayerInfoAudioField::ROUTE)->value, "RAW");
}

TEST(TestPlayerInfoAudioRefreshState, SourceAndOutputOptionalityIsPreserved)
{
  CGUIDialogPlayerProcessInfo dialog;
  auto sourceOnly = Presentation(1.0);
  sourceOnly.source = Source(86018);
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, sourceOnly);
  EXPECT_TRUE(PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog).IsValid());
  EXPECT_FALSE(PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog).normalSource.empty());
  EXPECT_TRUE(PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog).normalOutput.empty());

  auto outputOnly = Presentation(2.0);
  outputOnly.output = Output(AudioOutputRoute::PCM);
  PlayerInfoAudioRefreshStateTestAccess::Refresh(dialog, outputOnly);
  EXPECT_TRUE(PlayerInfoAudioRefreshStateTestAccess::Snapshot(dialog).IsValid());
  EXPECT_TRUE(PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog).normalSource.empty());
  EXPECT_FALSE(PlayerInfoAudioRefreshStateTestAccess::ViewModel(dialog).normalOutput.empty());
}

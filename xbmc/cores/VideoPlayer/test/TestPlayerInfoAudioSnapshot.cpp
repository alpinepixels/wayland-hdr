/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/PlayerInfoAudioSnapshot.h"

#include <gtest/gtest.h>

using namespace KODI::AUDIO;

namespace
{
AudioPresentationInfo Presentation()
{
  AudioPresentationInfo presentation;
  presentation.presentationHeadPtsMs = 1234.5;
  return presentation;
}
} // unnamed namespace

TEST(TestPlayerInfoAudioSnapshot, DefaultSnapshotIsInvalid)
{
  const PlayerInfoAudioSnapshot snapshot;
  EXPECT_FALSE(snapshot.IsValid());
}

TEST(TestPlayerInfoAudioSnapshot, ConstructedSnapshotIsValid)
{
  const PlayerInfoAudioSnapshot snapshot{Presentation()};
  EXPECT_TRUE(snapshot.IsValid());
}

TEST(TestPlayerInfoAudioSnapshot, CompletePresentationIsPreserved)
{
  auto presentation = Presentation();
  AudioSourceDescriptor source;
  source.codec = 123;
  AudioOutputDescriptor output;
  output.route = AudioOutputRoute::PCM;
  output.backend = "backend";
  presentation.source = source;
  presentation.output = output;

  const PlayerInfoAudioSnapshot snapshot{presentation};
  EXPECT_EQ(snapshot.Presentation().source, presentation.source);
  EXPECT_EQ(snapshot.Presentation().output, presentation.output);
  EXPECT_DOUBLE_EQ(snapshot.Presentation().presentationHeadPtsMs, 1234.5);
}

TEST(TestPlayerInfoAudioSnapshot, TimingOnlyPresentationIsValid)
{
  const PlayerInfoAudioSnapshot snapshot{Presentation()};
  EXPECT_TRUE(snapshot.IsValid());
  EXPECT_FALSE(snapshot.Presentation().source);
  EXPECT_FALSE(snapshot.Presentation().output);
}

TEST(TestPlayerInfoAudioSnapshot, SourceAndOutputAbsenceIsPreserved)
{
  const auto presentation = Presentation();
  const PlayerInfoAudioSnapshot snapshot{presentation};
  EXPECT_FALSE(snapshot.Presentation().source);
  EXPECT_FALSE(snapshot.Presentation().output);
  EXPECT_DOUBLE_EQ(snapshot.Presentation().presentationHeadPtsMs, 1234.5);
}

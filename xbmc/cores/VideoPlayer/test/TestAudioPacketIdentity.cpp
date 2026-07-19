/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Audio/AudioPacketIdentity.h"
#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodec.h"

#include <gtest/gtest.h>

TEST(TestAudioPacketIdentity, DefaultIsInvalid)
{
  const AudioPacketIdentity identity;

  EXPECT_FALSE(identity.IsValid());
  EXPECT_EQ(identity.packetSequence, 0U);
  EXPECT_EQ(identity.timelineGeneration, 0U);
}

TEST(TestAudioPacketIdentity, RequiresBothFields)
{
  EXPECT_FALSE((AudioPacketIdentity{1, 0}.IsValid()));
  EXPECT_FALSE((AudioPacketIdentity{0, 1}.IsValid()));
  EXPECT_TRUE((AudioPacketIdentity{1, 1}.IsValid()));
}

TEST(TestAudioPacketIdentity, ResetClearsBothFields)
{
  AudioPacketIdentity identity{7, 9};

  identity.Reset();

  EXPECT_FALSE(identity.IsValid());
  EXPECT_EQ(identity.packetSequence, 0U);
  EXPECT_EQ(identity.timelineGeneration, 0U);
}

TEST(TestAudioPacketIdentity, EqualityUsesBothFields)
{
  EXPECT_EQ((AudioPacketIdentity{7, 9}), (AudioPacketIdentity{7, 9}));
  EXPECT_NE((AudioPacketIdentity{7, 9}), (AudioPacketIdentity{8, 9}));
  EXPECT_NE((AudioPacketIdentity{7, 9}), (AudioPacketIdentity{7, 10}));
}

TEST(TestAudioPacketIdentity, DVDAudioFrameOwnsIdentity)
{
  DVDAudioFrame frame{};

  EXPECT_FALSE(frame.packetIdentity.IsValid());

  frame.packetIdentity = {11, 13};

  EXPECT_EQ(frame.packetIdentity, (AudioPacketIdentity{11, 13}));
}

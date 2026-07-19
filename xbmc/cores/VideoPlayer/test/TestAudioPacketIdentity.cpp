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

TEST(TestDVDAudioFrame, DefaultIdentityIsInvalid)
{
  const DVDAudioFrame frame{};

  EXPECT_FALSE(frame.packetIdentity.IsValid());
}

TEST(TestDVDAudioFrame, ResetPacketIdentityClearsBothFields)
{
  DVDAudioFrame frame{};
  frame.packetIdentity = {11, 13};

  frame.ResetPacketIdentity();

  EXPECT_EQ(frame.packetIdentity.packetSequence, 0U);
  EXPECT_EQ(frame.packetIdentity.timelineGeneration, 0U);
}

TEST(TestDVDAudioFrame, ResetPacketIdentityPreservesAudioData)
{
  uint8_t sample{42};
  DVDAudioFrame frame{};
  frame.data[0] = &sample;
  frame.pts = 17.0;
  frame.nb_frames = 19;
  frame.framesOut = 3;
  frame.packetIdentity = {11, 13};

  frame.ResetPacketIdentity();

  EXPECT_EQ(frame.data[0], &sample);
  EXPECT_EQ(frame.pts, 17.0);
  EXPECT_EQ(frame.nb_frames, 19U);
  EXPECT_EQ(frame.framesOut, 3U);
}

TEST(TestDVDAudioFrame, ReuseCannotRetainPreviousIdentity)
{
  DVDAudioFrame frame{};
  frame.packetIdentity = {11, 13};

  frame.ResetPacketIdentity();
  frame.packetIdentity = {17, 19};

  EXPECT_EQ(frame.packetIdentity, (AudioPacketIdentity{17, 19}));
  EXPECT_NE(frame.packetIdentity, (AudioPacketIdentity{11, 13}));
}

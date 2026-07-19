/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoPlayerAudio.h"

#include <gtest/gtest.h>

namespace
{
using Capability = CDVDAudioCodec::AudioPacketIdentityCapability;

VideoPlayerAudioFrameAdmissionResult Classify(const AudioPacketIdentity& identity,
                                               uint64_t activeTimelineGeneration,
                                               Capability capability)
{
  return GetVideoPlayerAudioFrameAdmissionResult(
      GetAudioFrameAdmissionResult(identity, activeTimelineGeneration), capability);
}
}

TEST(TestVideoPlayerAudioTimelineAdmission, CapableCodecCurrentIdentityIsAdmitted)
{
  EXPECT_EQ(Classify({11, 13}, 13, Capability::AVAILABLE),
            VideoPlayerAudioFrameAdmissionResult::ADMITTED);
}

TEST(TestVideoPlayerAudioTimelineAdmission, CapableCodecInvalidIdentityIsRejected)
{
  EXPECT_EQ(Classify({}, 13, Capability::AVAILABLE),
            VideoPlayerAudioFrameAdmissionResult::INVALID_IDENTITY);
}

TEST(TestVideoPlayerAudioTimelineAdmission, CapableCodecStaleIdentityIsRejected)
{
  EXPECT_EQ(Classify({11, 12}, 13, Capability::AVAILABLE),
            VideoPlayerAudioFrameAdmissionResult::STALE_TIMELINE);
}

TEST(TestVideoPlayerAudioTimelineAdmission, UnavailableCodecInvalidIdentityUsesLegacyPath)
{
  EXPECT_EQ(Classify({}, 13, Capability::UNAVAILABLE),
            VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED);
}

TEST(TestVideoPlayerAudioTimelineAdmission, StaleAndInvalidRemainSeparate)
{
  EXPECT_NE(Classify({}, 13, Capability::AVAILABLE),
            Classify({11, 12}, 13, Capability::AVAILABLE));
}

TEST(TestVideoPlayerAudioTimelineAdmission, RejectedFrameIsEmptiedAndIdentityReset)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;
  audioframe.packetIdentity = {11, 12};

  DiscardInadmissibleDecodedAudioFrame(audioframe);

  EXPECT_EQ(audioframe.nb_frames, 0U);
  EXPECT_EQ(audioframe.framesOut, 0U);
  EXPECT_FALSE(audioframe.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, CompatibilityAdmissionDoesNotFabricateIdentity)
{
  DVDAudioFrame audioframe{};

  EXPECT_EQ(Classify(audioframe.packetIdentity, 13, Capability::UNAVAILABLE),
            VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED);
  EXPECT_FALSE(audioframe.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, CurrentPartiallyWrittenFrameContinues)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;
  audioframe.packetIdentity = {11, 13};

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::AVAILABLE);

  EXPECT_TRUE(IsPendingDecodedAudioFrame(audioframe));
  EXPECT_TRUE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
}

TEST(TestVideoPlayerAudioTimelineAdmission, StalePartiallyWrittenFrameIsDiscarded)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;
  audioframe.packetIdentity = {11, 12};

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::AVAILABLE);

  EXPECT_FALSE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
}

TEST(TestVideoPlayerAudioTimelineAdmission, InvalidCapablePartialFrameIsDiscarded)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::AVAILABLE);

  EXPECT_FALSE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
}

TEST(TestVideoPlayerAudioTimelineAdmission, InvalidUnavailablePartialFrameUsesLegacyCompatibility)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::UNAVAILABLE);

  EXPECT_TRUE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
  EXPECT_EQ(result, VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED);
  EXPECT_FALSE(audioframe.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, ValidContinuationPreservesFramesOutAndIdentity)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;
  audioframe.packetIdentity = {11, 13};

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::AVAILABLE);

  ASSERT_TRUE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
  EXPECT_EQ(audioframe.framesOut, 3U);
  EXPECT_EQ(audioframe.packetIdentity, (AudioPacketIdentity{11, 13}));
}

TEST(TestVideoPlayerAudioTimelineAdmission, StaleDiscardResetsFrameAndIdentity)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;
  audioframe.packetIdentity = {11, 12};

  const auto result = Classify(audioframe.packetIdentity, 13, Capability::AVAILABLE);

  ASSERT_FALSE(ApplyDecodedAudioFrameAdmissionResult(audioframe, result));
  EXPECT_EQ(audioframe.nb_frames, 0U);
  EXPECT_EQ(audioframe.framesOut, 0U);
  EXPECT_FALSE(audioframe.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, PartialContinuationDoesNotRequestNewFrameSetup)
{
  DVDAudioFrame audioframe{};
  audioframe.nb_frames = 17;
  audioframe.framesOut = 3;

  EXPECT_TRUE(IsPendingDecodedAudioFrame(audioframe));
}

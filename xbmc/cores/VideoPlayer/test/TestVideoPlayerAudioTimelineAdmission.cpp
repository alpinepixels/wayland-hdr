/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoPlayerAudio.h"
#include "cores/VideoPlayer/PlaybackOutputAdmission.h"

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

TEST(TestVideoPlayerAudioTimelineAdmission, TimelineAdvanceRejectsOldOutputBeforeSideEffects)
{
  uint64_t activeTimelineGeneration{29};
  DVDAudioFrame oldPendingFrame{};
  oldPendingFrame.nb_frames = 17;
  oldPendingFrame.framesOut = 3;
  oldPendingFrame.packetIdentity = {201, activeTimelineGeneration};
  ASSERT_TRUE(ApplyDecodedAudioFrameAdmissionResult(
      oldPendingFrame,
      Classify(oldPendingFrame.packetIdentity, activeTimelineGeneration, Capability::AVAILABLE)));

  ++activeTimelineGeneration;
  unsigned int sinkSubmissions{0};
  unsigned int syncTransitions{0};
  double errorAdjustment{7.5};

  ASSERT_FALSE(ApplyDecodedAudioFrameAdmissionResult(
      oldPendingFrame,
      Classify(oldPendingFrame.packetIdentity, activeTimelineGeneration, Capability::AVAILABLE)));
  EXPECT_EQ(oldPendingFrame.nb_frames, 0u);
  EXPECT_EQ(oldPendingFrame.framesOut, 0u);
  EXPECT_FALSE(oldPendingFrame.packetIdentity.IsValid());
  EXPECT_EQ(sinkSubmissions, 0u);
  EXPECT_EQ(syncTransitions, 0u);
  EXPECT_DOUBLE_EQ(errorAdjustment, 7.5);

  DVDAudioFrame currentFrame{};
  currentFrame.nb_frames = 19;
  currentFrame.packetIdentity = {202, activeTimelineGeneration};
  ASSERT_TRUE(ApplyDecodedAudioFrameAdmissionResult(
      currentFrame,
      Classify(currentFrame.packetIdentity, activeTimelineGeneration, Capability::AVAILABLE)));

  ++sinkSubmissions;
  ++syncTransitions;
  errorAdjustment = 0.0;
  EXPECT_EQ(sinkSubmissions, 1u);
  EXPECT_EQ(syncTransitions, 1u);
  EXPECT_DOUBLE_EQ(errorAdjustment, 0.0);
  EXPECT_EQ(currentFrame.packetIdentity,
            (AudioPacketIdentity{202, activeTimelineGeneration}));
}

TEST(TestVideoPlayerAudioTimelineAdmission, ShutdownRejectsDecodedFrameBeforeSideEffects)
{
  CPlaybackOutputAdmission admission;
  admission.Open();

  DVDAudioFrame frame{};
  frame.nb_frames = 19;
  frame.packetIdentity = {301, 41};
  admission.Close();

  unsigned int sinkSubmissions{0};
  unsigned int syncAdjustments{0};
  auto guard = admission.TryAdmit();
  if (ApplyPlaybackOutputAdmission(guard, frame))
  {
    ++sinkSubmissions;
    ++syncAdjustments;
  }

  EXPECT_EQ(sinkSubmissions, 0u);
  EXPECT_EQ(syncAdjustments, 0u);
  EXPECT_EQ(frame.nb_frames, 0u);
  EXPECT_EQ(frame.framesOut, 0u);
  EXPECT_FALSE(frame.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, ShutdownDiscardsPartialFrameWithoutContinuation)
{
  CPlaybackOutputAdmission admission;
  admission.Open();
  DVDAudioFrame frame{};
  frame.nb_frames = 19;
  frame.framesOut = 7;
  frame.packetIdentity = {302, 41};

  admission.Close();
  auto guard = admission.TryAdmit();
  ASSERT_FALSE(ApplyPlaybackOutputAdmission(guard, frame));

  EXPECT_EQ(frame.nb_frames, 0u);
  EXPECT_EQ(frame.framesOut, 0u);
  EXPECT_FALSE(frame.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, ShutdownRejectsDelayedDrainOutput)
{
  CPlaybackOutputAdmission admission;
  admission.Open();
  admission.Close();

  DVDAudioFrame delayedFrame{};
  delayedFrame.nb_frames = 11;
  delayedFrame.packetIdentity = {303, 41};
  auto guard = admission.TryAdmit();
  ASSERT_FALSE(ApplyPlaybackOutputAdmission(guard, delayedFrame));

  EXPECT_EQ(delayedFrame.nb_frames, 0u);
  EXPECT_FALSE(delayedFrame.packetIdentity.IsValid());
}

TEST(TestVideoPlayerAudioTimelineAdmission, NewPlaybackExplicitlyReopensOutputAdmission)
{
  CPlaybackOutputAdmission admission;
  EXPECT_FALSE(admission.TryAdmit());
  admission.Open();
  EXPECT_TRUE(admission.TryAdmit());
  admission.Close();
  EXPECT_FALSE(admission.TryAdmit());
  admission.Open();
  EXPECT_TRUE(admission.TryAdmit());
}

TEST(TestVideoPlayerAudioTimelineAdmission, MovingAdmissionInvalidatesSourceGuard)
{
  CPlaybackOutputAdmission admission;
  admission.Open();
  auto original = admission.TryAdmit();
  auto moved = std::move(original);

  EXPECT_FALSE(original);
  EXPECT_TRUE(moved);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/AudioTransport.h"
#include "cores/VideoPlayer/VideoPlayerAudio.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioTransport.h"

#include <gtest/gtest.h>

TEST(TestAudioTransport, FullImmediateAcceptanceIsAccepted)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::ACCEPTED,
      256};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          false,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::ACCEPTED);

  EXPECT_EQ(
      result.acceptedFrames,
      256u);
}

TEST(TestAudioTransport, ImmediatePartialProgressIsPartial)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::WOULD_BLOCK,
      128};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          false,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::PARTIAL);

  EXPECT_EQ(
      result.acceptedFrames,
      128u);
}

TEST(TestAudioTransport, NoImmediateCapacityIsWouldBlock)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::WOULD_BLOCK,
      0};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          false,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::WOULD_BLOCK);

  EXPECT_EQ(
      result.acceptedFrames,
      0u);
}

TEST(TestAudioTransport, ActiveAEProtocolFailureIsNotBackpressure)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::ERROR,
      0};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          false,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::ERROR);
}

TEST(TestAudioTransport, ErrorPreservesPhysicalProgress)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::ERROR,
      64};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          false,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::ERROR);

  EXPECT_EQ(
      result.acceptedFrames,
      64u);
}

TEST(TestAudioTransport, RevocationOverridesTransportDisposition)
{
  const IAEStream::DataResult ae{
      IAEStream::DataStatus::ACCEPTED,
      256};

  const AudioTransportResult result =
      ClassifyAudioTransportResult(
          true,
          256,
          ae);

  EXPECT_EQ(
      result.status,
      AudioTransportStatus::REVOKED);

  // Physical handoff that already occurred remains observable.
  EXPECT_EQ(
      result.acceptedFrames,
      256u);
}

TEST(TestAudioTransport, SourceOrdinalSpanIsIndependentOfTransportSequence)
{
  const ActiveAE::AudioSourceOrdinalSpan sourceSpan{7, 3, 40, 42};
  ASSERT_TRUE(sourceSpan.IsValid());
  EXPECT_EQ(sourceSpan.firstOrdinal, 40U);
  EXPECT_EQ(sourceSpan.lastOrdinal, 42U);

  constexpr std::uint64_t transportSequence = 9001;
  EXPECT_NE(transportSequence, sourceSpan.firstOrdinal);
}

TEST(TestAudioTransport, SourceOrdinalSpanRejectsZeroStreamDomain)
{
  const ActiveAE::AudioSourceOrdinalSpan invalid{0, 3, 40, 42};
  EXPECT_FALSE(invalid.IsValid());
}

TEST(TestAudioTransport, VideoPlayerSchedulesBackpressureSeparatelyFromProgress)
{
  EXPECT_EQ(
      GetVideoPlayerAudioOutputResult(
          AudioTransportStatus::ACCEPTED),
      VideoPlayerAudioOutputResult::PROGRESS);

  EXPECT_EQ(
      GetVideoPlayerAudioOutputResult(
          AudioTransportStatus::PARTIAL),
      VideoPlayerAudioOutputResult::BACKPRESSURE);

  EXPECT_EQ(
      GetVideoPlayerAudioOutputResult(
          AudioTransportStatus::WOULD_BLOCK),
      VideoPlayerAudioOutputResult::BACKPRESSURE);

  EXPECT_EQ(
      GetVideoPlayerAudioOutputResult(
          AudioTransportStatus::ERROR),
      VideoPlayerAudioOutputResult::IDLE);

  EXPECT_EQ(
      GetVideoPlayerAudioOutputResult(
          AudioTransportStatus::REVOKED),
      VideoPlayerAudioOutputResult::IDLE);
}

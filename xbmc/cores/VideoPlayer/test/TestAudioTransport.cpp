/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/AudioTransport.h"
#include "cores/VideoPlayer/VideoPlayerAudio.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioTransport.h"

#include <cstdint>

#include <gtest/gtest.h>

namespace
{
KODI::AUDIO::AudioSourceDescriptor Descriptor(
    std::uint64_t streamId,
    std::int32_t codec)
{
  KODI::AUDIO::AudioSourceDescriptor descriptor;
  descriptor.selectedStream = {3, static_cast<std::int64_t>(streamId)};
  descriptor.codec = codec;
  return descriptor;
}

void Record(ActiveAE::AudioSubmissionAuthority& authority,
            std::uint64_t sourceOrdinal,
            const KODI::AUDIO::AudioSourceDescriptor& descriptor,
            std::uint64_t streamId = 3,
            std::uint64_t submissionGeneration = 1)
{
  authority.RecordSourceDescriptor(
      streamId, submissionGeneration, sourceOrdinal, descriptor);
}
} // unnamed namespace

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

TEST(TestAudioTransport, SourceHistoryRecordsOneQualifiedOrdinal)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);

  const auto result = authority.ResolveSource({3, 1, 9, 9});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->coverage.firstOrdinal, 9U);
  EXPECT_EQ(result->coverage.lastOrdinal, 9U);
  EXPECT_EQ(result->descriptor, descriptor);
}

TEST(TestAudioTransport, SourceHandoffRetainsFreshAllocatedOrdinal)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  const auto sourceOrdinal = authority.AllocateSourceOrdinal();

  Record(authority, sourceOrdinal, descriptor);

  const auto result = authority.ResolveSource({3, 1, sourceOrdinal, sourceOrdinal});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->coverage.firstOrdinal, sourceOrdinal);
  EXPECT_EQ(result->coverage.lastOrdinal, sourceOrdinal);
  EXPECT_EQ(result->descriptor, descriptor);
}

TEST(TestAudioTransport, SourceHistoryCoalescesAdjacentEqualDescriptors)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);
  Record(authority, 10, descriptor);

  const auto result = authority.ResolveSource({3, 1, 9, 10});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->coverage.firstOrdinal, 9U);
  EXPECT_EQ(result->coverage.lastOrdinal, 10U);
}

TEST(TestAudioTransport, SourceHistorySplitsDescriptorChanges)
{
  ActiveAE::AudioSubmissionAuthority authority;
  Record(authority, 9, Descriptor(17, 1));
  Record(authority, 10, Descriptor(17, 2));

  EXPECT_TRUE(authority.ResolveSource({3, 1, 9, 9}).has_value());
  EXPECT_TRUE(authority.ResolveSource({3, 1, 10, 10}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 10}).has_value());
}

TEST(TestAudioTransport, SourceDescriptorEqualityIncludesSelectedStreamIdentity)
{
  ActiveAE::AudioSubmissionAuthority authority;
  auto first = Descriptor(17, 1);
  auto second = first;
  second.selectedStream.demuxerId = 4;

  Record(authority, 9, first);
  Record(authority, 10, second);

  EXPECT_TRUE(authority.ResolveSource({3, 1, 9, 9}).has_value());
  EXPECT_TRUE(authority.ResolveSource({3, 1, 10, 10}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 10}).has_value());
}

TEST(TestAudioTransport, SourceHistoryNeverCoalescesAcrossGeneration)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);
  Record(authority, 10, descriptor, 3, 2);

  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 10}).has_value());
  EXPECT_TRUE(authority.ResolveSource({3, 2, 10, 10}).has_value());
}

TEST(TestAudioTransport, SourceHistoryNeverCoalescesAcrossStream)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);
  Record(authority, 10, descriptor, 4);

  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 10}).has_value());
  EXPECT_TRUE(authority.ResolveSource({4, 1, 10, 10}).has_value());
}

TEST(TestAudioTransport, SourceHistoryLeavesHoleForUnknownOrdinal)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);
  // Ordinal 10 has no descriptor and is intentionally not recorded.
  Record(authority, 11, descriptor);

  EXPECT_TRUE(authority.ResolveSource({3, 1, 9, 9}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 11}).has_value());
  EXPECT_TRUE(authority.ResolveSource({3, 1, 11, 11}).has_value());
}

TEST(TestAudioTransport, SourceHistoryRequiresFullContainment)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 9, descriptor);
  Record(authority, 10, descriptor);

  EXPECT_TRUE(authority.ResolveSource({3, 1, 9, 9}).has_value());
  EXPECT_TRUE(authority.ResolveSource({3, 1, 10, 10}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 1, 8, 9}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 1, 10, 11}).has_value());
}

TEST(TestAudioTransport, SourceHistoryRejectsCrossEntryRequest)
{
  ActiveAE::AudioSubmissionAuthority authority;
  Record(authority, 9, Descriptor(17, 1));
  Record(authority, 10, Descriptor(17, 1));
  Record(authority, 11, Descriptor(17, 2));
  Record(authority, 12, Descriptor(17, 2));

  EXPECT_FALSE(authority.ResolveSource({3, 1, 10, 11}).has_value());
}

TEST(TestAudioTransport, SourceHistoryRejectsWrongIdentity)
{
  ActiveAE::AudioSubmissionAuthority authority;
  Record(authority, 9, Descriptor(17, 1));
  Record(authority, 10, Descriptor(17, 1));

  EXPECT_FALSE(authority.ResolveSource({4, 1, 9, 10}).has_value());
  EXPECT_FALSE(authority.ResolveSource({3, 2, 9, 10}).has_value());
}

TEST(TestAudioTransport, SourceHistoryIgnoresTransportSequence)
{
  ActiveAE::AudioSubmissionAuthority authority;
  Record(authority, 9, Descriptor(17, 1));
  Record(authority, 10, Descriptor(17, 1));

  const auto result = authority.ResolveSource({3, 1, 9, 10});
  ASSERT_TRUE(result.has_value());
  authority.nextSequence.store(9001);
  EXPECT_TRUE(authority.ResolveSource({3, 1, 9, 10}).has_value());
}

TEST(TestAudioTransport, SourceHistorySupportsWidenedPcmSpan)
{
  ActiveAE::AudioSubmissionAuthority authority;
  const auto descriptor = Descriptor(17, 1);
  Record(authority, 40, descriptor);
  Record(authority, 41, descriptor);
  Record(authority, 42, descriptor);

  const auto result = authority.ResolveSource({3, 1, 41, 42});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->coverage.firstOrdinal, 40U);
  EXPECT_EQ(result->coverage.lastOrdinal, 42U);
  EXPECT_FALSE(authority.ResolveSource({3, 1, 39, 42}).has_value());
}

TEST(TestAudioTransport, SourceHistorySupportsPassthroughOrdinal)
{
  ActiveAE::AudioSubmissionAuthority authority;
  Record(authority, 50, Descriptor(17, 1));

  EXPECT_TRUE(authority.ResolveSource({3, 1, 50, 50}).has_value());
}

TEST(TestAudioTransport, MissingSourceDescriptorDoesNotAffectTransportAuthority)
{
  ActiveAE::AudioSubmissionAuthority authority;
  EXPECT_FALSE(authority.ResolveSource({3, 1, 9, 9}).has_value());
  EXPECT_EQ(authority.AllocateSourceOrdinal(), 1U);
  EXPECT_EQ(authority.AllocateSequence(), 1U);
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

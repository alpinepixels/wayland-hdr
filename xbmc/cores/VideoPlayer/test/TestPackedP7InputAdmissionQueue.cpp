/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/PackedP7InputAdmissionQueue.h"

#include <array>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/bsf.h>
#include <libavutil/opt.h>
}

namespace
{
OwnedFFmpegVideoPacket MakePacket(uint64_t sequence, uint64_t timeline)
{
  std::array<uint8_t, 1> payload{0x01};
  DemuxPacket source;
  source.pData = payload.data();
  source.iSize = payload.size();
  source.m_packetSequence = sequence;
  source.m_timelineGeneration = timeline;

  auto result = MakeOwnedFFmpegVideoPacket(source, 2);
  EXPECT_TRUE(result.IsSuccess());
  return std::move(result.packet);
}

PackedP7InputAdmissionQueue::SourcePacketFacts Facts(uint64_t sequence)
{
  return {static_cast<double>(sequence), static_cast<double>(sequence), false};
}

std::vector<std::pair<int, int>> AnnexBHeaders(const AVPacket& packet)
{
  std::vector<std::pair<int, int>> headers;
  const uint8_t* cursor = packet.data;
  const uint8_t* const end = packet.data + packet.size;
  while (cursor && cursor + 3 < end)
  {
    while (cursor + 3 < end &&
           !(cursor[0] == 0 && cursor[1] == 0 &&
             (cursor[2] == 1 || (cursor + 3 < end && cursor[2] == 0 && cursor[3] == 1))))
      ++cursor;
    if (cursor + 3 >= end)
      break;
    cursor += cursor[2] == 1 ? 3 : 4;
    if (cursor + 1 >= end)
      break;
    const int type = (cursor[0] >> 1) & 0x3f;
    const int layerId = ((cursor[0] & 0x01) << 5) | ((cursor[1] >> 3) & 0x1f);
    headers.emplace_back(type, layerId);
  }
  return headers;
}
} // unnamed namespace

TEST(TestPackedP7InputAdmissionQueue, SecondaryCanAdvanceWhileOldestPrimaryIsBackPressured)
{
  constexpr uint64_t TIMELINE = 4;
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(8);

  // Primary 143 remains at the primary decoder boundary. Later source AUs
  // must still be individually admitted to the secondary branch so that its
  // independent HEVC reorder can produce contributor 143.
  ASSERT_EQ(queue.Admit(MakePacket(143, TIMELINE), Facts(143)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
  ASSERT_TRUE(queue.MarkSecondaryConsumed({143, TIMELINE}));
  for (uint64_t sequence = 144; sequence <= 149; ++sequence)
  {
    ASSERT_EQ(queue.Admit(MakePacket(sequence, TIMELINE), Facts(sequence)),
              PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
    EXPECT_TRUE(queue.MarkSecondaryConsumed({sequence, TIMELINE}));
  }

  ASSERT_EQ(queue.Size(), 7U);
  EXPECT_TRUE(queue.Find({143, TIMELINE})->secondaryConsumed);
  EXPECT_TRUE(queue.Find({149, TIMELINE})->secondaryConsumed);

  // A VideoPlayer retry is an internal primary retry only; it cannot cause a
  // second secondary submission for source AU 149.
  EXPECT_EQ(queue.Admit(MakePacket(149, TIMELINE), Facts(149)),
            PackedP7InputAdmissionQueue::AdmitResult::RETRY_EXISTING);
  EXPECT_EQ(queue.Size(), 7U);
  EXPECT_TRUE(queue.Find({149, TIMELINE})->secondaryConsumed);
}

TEST(TestPackedP7InputAdmissionQueue, PrimaryPacketsCommitOnlyInOriginalSourceOrder)
{
  constexpr uint64_t TIMELINE = 4;
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(4);
  for (uint64_t sequence = 143; sequence <= 146; ++sequence)
  {
    ASSERT_EQ(queue.Admit(MakePacket(sequence, TIMELINE), Facts(sequence)),
              PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
    ASSERT_TRUE(queue.MarkSecondaryConsumed({sequence, TIMELINE}));
  }

  // Even if later EL output has completed first, primary source admission is
  // FIFO. This keeps primary decoded-picture order authoritative.
  EXPECT_EQ(queue.CommitOldestPrimary({145, TIMELINE}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::NOT_OLDEST);
  EXPECT_EQ(queue.CommitOldestPrimary({143, TIMELINE}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_EQ(queue.CommitOldestPrimary({144, TIMELINE}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_EQ(queue.CommitOldestPrimary({145, TIMELINE}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_EQ(queue.CommitOldestPrimary({146, TIMELINE}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_TRUE(queue.IsPrimaryConsumed({143, TIMELINE}));
  EXPECT_TRUE(queue.IsPrimaryConsumed({146, TIMELINE}));
}

TEST(TestPackedP7InputAdmissionQueue, CapacityRejectsNewSourceBeforeEitherBranchConsumesIt)
{
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(1);
  ASSERT_EQ(queue.Admit(MakePacket(143, 4), Facts(143)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
  ASSERT_TRUE(queue.MarkSecondaryConsumed({143, 4}));

  EXPECT_EQ(queue.Admit(MakePacket(144, 4), Facts(144)),
            PackedP7InputAdmissionQueue::AdmitResult::CAPACITY_EXHAUSTED);
  EXPECT_EQ(queue.Size(), 1U);
  EXPECT_EQ(queue.Find({144, 4}), nullptr);
}

TEST(TestPackedP7InputAdmissionQueue, LifecycleResetCreatesANewIdentityLifetime)
{
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(2);
  ASSERT_EQ(queue.Admit(MakePacket(143, 4), Facts(143)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
  ASSERT_TRUE(queue.MarkSecondaryConsumed({143, 4}));
  ASSERT_EQ(queue.CommitOldestPrimary({143, 4}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_EQ(queue.Admit(MakePacket(143, 4), Facts(143)),
            PackedP7InputAdmissionQueue::AdmitResult::PRIMARY_ALREADY_CONSUMED);

  queue.Reset();
  EXPECT_EQ(queue.Admit(MakePacket(143, 4), Facts(143)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);
}

TEST(TestPackedP7InputAdmissionQueue, BlRpuSplitterRemovesPackedEnhancementVclAndPreservesIdentity)
{
  const AVBitStreamFilter* filter = av_bsf_get_by_name("dovi_split");
  ASSERT_NE(filter, nullptr);

  AVBSFContext* splitter = nullptr;
  ASSERT_GE(av_bsf_alloc(filter, &splitter), 0);
  ASSERT_NE(splitter, nullptr);
  AVCodecParameters* parameters = avcodec_parameters_alloc();
  ASSERT_NE(parameters, nullptr);
  parameters->codec_id = AV_CODEC_ID_HEVC;
  ASSERT_GE(avcodec_parameters_copy(splitter->par_in, parameters), 0);
  avcodec_parameters_free(&parameters);
  ASSERT_GE(av_opt_set(splitter->priv_data, "mode", "bl_rpu", AV_OPT_SEARCH_CHILDREN), 0);
  ASSERT_GE(av_bsf_init(splitter), 0);

  // BL TRAIL_R (layer 0), UNSPEC63-wrapped EL TRAIL_R (layer 1), and RPU.
  // dovi_split must retain only the BL and RPU for the primary decoder.
  const std::array<uint8_t, 25> payload{
      0, 0, 0, 1, 0x02, 0x01, 0x80,
      0, 0, 0, 1, 0x7e, 0x01, 0x02, 0x09, 0x80,
      0, 0, 0, 1, 0x7c, 0x01, 0x80,
  };
  DemuxPacket source;
  source.pData = const_cast<uint8_t*>(payload.data());
  source.iSize = payload.size();
  source.m_packetSequence = 71;
  source.m_timelineGeneration = 9;
  auto owned = MakeOwnedFFmpegVideoPacket(source, 4);
  ASSERT_TRUE(owned.IsSuccess());

  ASSERT_GE(av_bsf_send_packet(splitter, owned.packet.get()), 0);
  OwnedFFmpegVideoPacket output{av_packet_alloc()};
  ASSERT_NE(output, nullptr);
  ASSERT_GE(av_bsf_receive_packet(splitter, output.get()), 0);

  const auto* provenance = GetFFmpegVideoPacketProvenance(output->opaque_ref);
  ASSERT_NE(provenance, nullptr);
  EXPECT_EQ(provenance->contributor, (SourceContributorIdentity{71, 9}));
  EXPECT_EQ(provenance->decoderEpoch, 4U);

  const auto headers = AnnexBHeaders(*output);
  ASSERT_EQ(headers.size(), 2U);
  EXPECT_EQ(headers[0], (std::pair<int, int>{1, 0}));
  EXPECT_EQ(headers[1], (std::pair<int, int>{62, 0}));
  av_bsf_free(&splitter);
}

TEST(TestPackedP7InputAdmissionQueue, FilteredPrimaryRemainsOwnedAcrossDecoderBackpressure)
{
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(2);
  ASSERT_EQ(queue.Admit(MakePacket(82, 9), Facts(82)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);

  auto* admission = queue.OldestPrimary();
  ASSERT_NE(admission, nullptr);
  // This models the successful packet-local bl_rpu transition. A primary
  // decoder EAGAIN is not a source-AU consumption event: the exact filtered
  // packet stays with the admission until a later send succeeds.
  admission->primaryFilteredPacket = MakePacket(82, 9);
  ASSERT_NE(admission->primaryFilteredPacket, nullptr);
  admission->primaryFilterState =
      PackedP7InputAdmissionQueue::Admission::PrimaryFilterState::FILTERED;

  EXPECT_EQ(queue.Size(), 1U);
  EXPECT_FALSE(queue.IsPrimaryConsumed({82, 9}));
  EXPECT_EQ(GetFFmpegVideoPacketProvenance(admission->primaryFilteredPacket->opaque_ref)
                ->contributor,
            (SourceContributorIdentity{82, 9}));

  // The only primary-consumption authority is the post-send FIFO commit.
  EXPECT_EQ(queue.CommitOldestPrimary({82, 9}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_TRUE(queue.IsPrimaryConsumed({82, 9}));
  EXPECT_NE(queue.Find({82, 9}), nullptr);
  ASSERT_TRUE(queue.MarkSecondaryConsumed({82, 9}));
  queue.PruneCompleted();
  EXPECT_EQ(queue.Size(), 0U);
}

TEST(TestPackedP7InputAdmissionQueue, PrimaryCommitRetainsAdmissionUntilSecondaryConsumption)
{
  PackedP7InputAdmissionQueue queue;
  queue.SetMaximumDepth(2);
  ASSERT_EQ(queue.Admit(MakePacket(91, 10), Facts(91)),
            PackedP7InputAdmissionQueue::AdmitResult::ADMITTED);

  // A downstream secondary-output stall must retain the source admission;
  // otherwise a later primary-only retry would discard the exact secondary
  // opportunity and make the source identity unrecoverable.
  EXPECT_EQ(queue.CommitOldestPrimary({91, 10}),
            PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED);
  EXPECT_TRUE(queue.IsPrimaryConsumed({91, 10}));
  EXPECT_NE(queue.Find({91, 10}), nullptr);
  EXPECT_EQ(queue.OldestPrimary(), nullptr);
  EXPECT_EQ(queue.OldestSecondary()->identity, (SourceContributorIdentity{91, 10}));

  ASSERT_TRUE(queue.MarkSecondaryConsumed({91, 10}));
  queue.PruneCompleted();
  EXPECT_EQ(queue.Find({91, 10}), nullptr);
  EXPECT_EQ(queue.Admit(MakePacket(91, 10), Facts(91)),
            PackedP7InputAdmissionQueue::AdmitResult::PRIMARY_ALREADY_CONSUMED);
}

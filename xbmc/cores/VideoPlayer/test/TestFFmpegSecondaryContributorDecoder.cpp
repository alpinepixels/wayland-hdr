/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/FFmpegSecondaryContributorDecoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <iterator>
#include <vector>

extern "C"
{
#include <libavutil/mem.h>
}

namespace
{
OwnedSecondaryVideoContributorFrame MakeFrame(SourceContributorIdentity identity,
                                              int64_t pts,
                                              uint32_t decoderEpoch = 1)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return frame;
  frame->pts = pts;
  frame->opaque_ref = av_buffer_alloc(sizeof(FFmpegVideoPacketProvenance));
  EXPECT_NE(frame->opaque_ref, nullptr);
  if (frame->opaque_ref)
    *reinterpret_cast<FFmpegVideoPacketProvenance*>(frame->opaque_ref->data) = {
        identity, decoderEpoch, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  return frame;
}

OwnedFFmpegVideoPacket MakePacket(SourceContributorIdentity identity)
{
  OwnedFFmpegVideoPacket packet{av_packet_alloc()};
  EXPECT_NE(packet, nullptr);
  if (!packet || av_new_packet(packet.get(), 1) < 0)
    return nullptr;

  packet->opaque_ref = av_buffer_alloc(sizeof(FFmpegVideoPacketProvenance));
  EXPECT_NE(packet->opaque_ref, nullptr);
  if (packet->opaque_ref)
    *reinterpret_cast<FFmpegVideoPacketProvenance*>(packet->opaque_ref->data) = {
        identity, 1, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  return packet;
}

#if defined(AV_HAVE_LAYERED_VIDEO_RECOVERY)
OwnedFFmpegVideoPacket MakeRecoveryPacket(
    SourceContributorIdentity identity,
    uint32_t decoderEpoch,
    AVLayeredVideoRecoveryQualification qualification,
    uint8_t firstVclNalType)
{
  auto packet = MakePacket(identity);
  if (!packet)
    return packet;

  auto* provenance = GetFFmpegVideoPacketProvenance(packet->opaque_ref);
  EXPECT_NE(provenance, nullptr);
  if (provenance)
    const_cast<FFmpegVideoPacketProvenance*>(provenance)->decoderEpoch = decoderEpoch;

  auto* recovery = reinterpret_cast<AVLayeredVideoRecovery*>(av_packet_new_side_data(
      packet.get(), AV_PKT_DATA_LAYERED_VIDEO_RECOVERY, sizeof(AVLayeredVideoRecovery)));
  EXPECT_NE(recovery, nullptr);
  if (recovery)
  {
    recovery->version = AV_LAYERED_VIDEO_RECOVERY_VERSION;
    recovery->layer = AV_LAYERED_VIDEO_RECOVERY_LAYER_ENHANCEMENT;
    recovery->qualification = qualification;
    recovery->first_vcl_nal_unit_type = firstVclNalType;
    std::fill(std::begin(recovery->reserved), std::end(recovery->reserved), 0);
  }
  return packet;
}
#endif

struct FakeFfmpegState
{
  ~FakeFfmpegState()
  {
    for (auto* packet : splitterOutputs)
      av_packet_free(&packet);
    for (auto* frame : decoderFrames)
      av_frame_free(&frame);
  }

  int splitterSendCount{0};
  bool splitterInputReset{false};
  std::deque<int> splitterSendResults;
  std::deque<AVPacket*> splitterOutputs;
  std::vector<const AVPacket*> decoderPackets;
  std::deque<int> decoderSendResults;
  std::deque<int> decoderReceiveResults;
  std::deque<AVFrame*> decoderFrames;
  bool produceFrameOnSuccessfulSend{false};
  int splitterFlushCount{0};
  int decoderFlushCount{0};
};

FakeFfmpegState* g_fakeFfmpegState{nullptr};

int FakeBsfSendPacket(AVBSFContext*, AVPacket* packet)
{
  ++g_fakeFfmpegState->splitterSendCount;
  if (!g_fakeFfmpegState->splitterSendResults.empty())
  {
    const int result = g_fakeFfmpegState->splitterSendResults.front();
    g_fakeFfmpegState->splitterSendResults.pop_front();
    if (result < 0)
      return result;
  }

  AVPacket* output = av_packet_alloc();
  if (!output || av_packet_ref(output, packet) < 0)
  {
    av_packet_free(&output);
    return AVERROR(ENOMEM);
  }
  av_buffer_unref(&output->opaque_ref);
  output->opaque_ref = av_buffer_ref(packet->opaque_ref);
  if (packet->opaque_ref && !output->opaque_ref)
  {
    av_packet_free(&output);
    return AVERROR(ENOMEM);
  }

  g_fakeFfmpegState->splitterOutputs.emplace_back(output);
  av_packet_unref(packet);
  g_fakeFfmpegState->splitterInputReset =
      packet->data == nullptr && packet->size == 0 && packet->opaque_ref == nullptr;
  return 0;
}

int FakeBsfReceivePacket(AVBSFContext*, AVPacket* packet)
{
  if (g_fakeFfmpegState->splitterOutputs.empty())
    return AVERROR(EAGAIN);

  AVPacket* output = g_fakeFfmpegState->splitterOutputs.front();
  g_fakeFfmpegState->splitterOutputs.pop_front();
  av_packet_move_ref(packet, output);
  av_packet_free(&output);
  return 0;
}

int FakeCodecSendPacket(AVCodecContext*, const AVPacket* packet)
{
  g_fakeFfmpegState->decoderPackets.emplace_back(packet);
  int result = 0;
  if (!g_fakeFfmpegState->decoderSendResults.empty())
  {
    result = g_fakeFfmpegState->decoderSendResults.front();
    g_fakeFfmpegState->decoderSendResults.pop_front();
  }
  if (result >= 0 && g_fakeFfmpegState->produceFrameOnSuccessfulSend)
  {
    AVFrame* frame = av_frame_alloc();
    if (!frame)
      return AVERROR(ENOMEM);
    frame->pts = packet->pts;
    frame->pkt_dts = packet->dts;
    frame->opaque_ref = av_buffer_ref(packet->opaque_ref);
    if (packet->opaque_ref && !frame->opaque_ref)
    {
      av_frame_free(&frame);
      return AVERROR(ENOMEM);
    }
    g_fakeFfmpegState->decoderFrames.emplace_back(frame);
  }
  return result;
}

int FakeCodecReceiveFrame(AVCodecContext*, AVFrame* frame)
{
  if (!g_fakeFfmpegState->decoderReceiveResults.empty())
  {
    const int result = g_fakeFfmpegState->decoderReceiveResults.front();
    g_fakeFfmpegState->decoderReceiveResults.pop_front();
    if (result != 0)
      return result;
  }
  if (!g_fakeFfmpegState->decoderFrames.empty())
  {
    AVFrame* decoded = g_fakeFfmpegState->decoderFrames.front();
    g_fakeFfmpegState->decoderFrames.pop_front();
    av_frame_move_ref(frame, decoded);
    av_frame_free(&decoded);
    return 0;
  }
  return AVERROR(EAGAIN);
}

void FakeBsfFlush(AVBSFContext*)
{
  ++g_fakeFfmpegState->splitterFlushCount;
}

void FakeCodecFlush(AVCodecContext*)
{
  ++g_fakeFfmpegState->decoderFlushCount;
}
} // unnamed namespace

class FFmpegSecondaryContributorDecoderTestAccess
{
public:
  static AVPixelFormat GetVaapiFormat(AVCodecContext* context, const AVPixelFormat* formats)
  {
    return FFmpegSecondaryContributorDecoder::GetVaapiFormat(context, formats);
  }

  static AVPixelFormat GetVulkanFormat(AVCodecContext* context, const AVPixelFormat* formats)
  {
    return FFmpegSecondaryContributorDecoder::GetVulkanFormat(context, formats);
  }

  static bool ConfigureFakeFfmpeg(FFmpegSecondaryContributorDecoder& decoder)
  {
    const AVBitStreamFilter* filter = av_bsf_get_by_name("null");
    if (!filter || av_bsf_alloc(filter, &decoder.m_splitter) < 0)
      return false;

    decoder.m_decoder = avcodec_alloc_context3(nullptr);
    if (!decoder.m_decoder)
    {
      av_bsf_free(&decoder.m_splitter);
      return false;
    }

    decoder.m_operations.bsfSendPacket = FakeBsfSendPacket;
    decoder.m_operations.bsfReceivePacket = FakeBsfReceivePacket;
    decoder.m_operations.codecSendPacket = FakeCodecSendPacket;
    decoder.m_operations.codecReceiveFrame = FakeCodecReceiveFrame;
    decoder.m_operations.bsfFlush = FakeBsfFlush;
    decoder.m_operations.codecFlush = FakeCodecFlush;
    return true;
  }

  static bool SetFilteredHvccFraming(FFmpegSecondaryContributorDecoder& decoder)
  {
    auto* parameters = decoder.m_splitter->par_out;
    parameters->extradata = static_cast<uint8_t*>(av_mallocz(23 + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!parameters->extradata)
      return false;
    parameters->extradata_size = 23;
    parameters->extradata[0] = 1;
    parameters->extradata[21] = 3;
    return true;
  }

  static void RecordLayeredRecovery(FFmpegSecondaryContributorDecoder& decoder,
                                    const AVPacket& packet)
  {
    const auto* provenance = GetFFmpegVideoPacketProvenance(packet.opaque_ref);
    ASSERT_NE(provenance, nullptr);
    if (provenance)
      static_cast<void>(decoder.RecordLayeredRecoveryFact(packet, *provenance));
  }
};

TEST(TestFFmpegSecondaryContributorDecoder, VulkanSelectionPrefersHardwareAndPreservesSoftwareEl)
{
  AVCodecContext* context = avcodec_alloc_context3(nullptr);
  ASSERT_NE(context, nullptr);
  context->hw_device_ctx = av_buffer_alloc(1);
  ASSERT_NE(context->hw_device_ctx, nullptr);
  const AVPixelFormat offered[] = {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE,
                                   AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE};
  const AVPixelFormat fallback[] = {AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE};
  const AVPixelFormat unavailable[] = {AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE};
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVulkanFormat(context, offered),
            AV_PIX_FMT_VULKAN);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVulkanFormat(context, fallback),
            AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVulkanFormat(context, unavailable),
            AV_PIX_FMT_NONE);
  av_buffer_unref(&context->hw_device_ctx);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVulkanFormat(context, offered),
            AV_PIX_FMT_YUV420P10LE);
  avcodec_free_context(&context);
}

TEST(TestFFmpegSecondaryContributorDecoder, VaapiSelectionPrefersHardwareAndPreservesSoftwareEl)
{
  AVCodecContext* context = avcodec_alloc_context3(nullptr);
  ASSERT_NE(context, nullptr);
  context->hw_device_ctx = av_buffer_alloc(1);
  ASSERT_NE(context->hw_device_ctx, nullptr);
  const AVPixelFormat offered[] = {AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P10LE,
                                   AV_PIX_FMT_VAAPI, AV_PIX_FMT_NONE};
  const AVPixelFormat fallback[] = {AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE};
  const AVPixelFormat unavailable[] = {AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE};
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVaapiFormat(context, offered),
            AV_PIX_FMT_VAAPI);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVaapiFormat(context, fallback),
            AV_PIX_FMT_YUV420P10LE);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVaapiFormat(context, unavailable),
            AV_PIX_FMT_NONE);
  av_buffer_unref(&context->hw_device_ctx);
  EXPECT_EQ(FFmpegSecondaryContributorDecoderTestAccess::GetVaapiFormat(context, offered),
            AV_PIX_FMT_YUV420P10LE);
  avcodec_free_context(&context);
}

TEST(TestFFmpegSecondaryContributorDecoder, CapabilityGateReflectsRuntimeAvailability)
{
  SecondaryVideoContributorMailbox mailbox{1};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  AVCodecParameters parameters{};
  parameters.codec_id = AV_CODEC_ID_HEVC;
  const auto result = decoder.Initialize(parameters, {1, 1000});
  if (FFmpegSecondaryContributorDecoder::IsDoviSplitElAvailable())
    EXPECT_EQ(result, FFmpegSecondaryContributorDecoderStatus::READY);
  else
    EXPECT_EQ(result, FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE);
}

TEST(TestFFmpegSecondaryContributorDecoder, UnsupportedCodecFailsClosed)
{
  SecondaryVideoContributorMailbox mailbox{1};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  AVCodecParameters parameters{};
  parameters.codec_id = AV_CODEC_ID_H264;
  EXPECT_EQ(decoder.Initialize(parameters, {1, 1000}),
            FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE);
}

TEST(TestFFmpegSecondaryContributorDecoder, QualificationStatusesHaveStableDiagnosticNames)
{
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::READY),
               "ready");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::DUPLICATE_SUBMISSION),
               "duplicate-submission");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE),
               "capability-unavailable");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED),
               "initialization-failed");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET),
               "invalid-packet");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE),
               "stale-timeline");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR),
               "decoder-error");
  EXPECT_STREQ(FFmpegSecondaryContributorDecoderStatusName(
                   FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED),
               "output-backpressured");
}

TEST(TestFFmpegSecondaryContributorDecoder, DecodedFramePreservesOpaqueContributorIdentity)
{
  SecondaryVideoContributorMailbox mailbox{7};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({301, 7}, 500)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  auto contributor = decoder.TakeContributor();
  ASSERT_TRUE(contributor.has_value());
  EXPECT_EQ(contributor->GetIdentity(), SourceContributorIdentity({301, 7}));
  EXPECT_DOUBLE_EQ(contributor->GetTimestamps().pts, DVD_NOPTS_VALUE);
}

TEST(TestFFmpegSecondaryContributorDecoder, StaleDecodedFrameIsRejectedBeforeMailboxAdmission)
{
  SecondaryVideoContributorMailbox mailbox{8};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({302, 7}, 500)),
            FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE);
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestFFmpegSecondaryContributorDecoder, MultipleDecodedFramesAreAdmitted)
{
  SecondaryVideoContributorMailbox mailbox{9};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({303, 9}, 500)),
            FFmpegSecondaryContributorDecoderStatus::READY);

  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({304, 9}, 600)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_TRUE(mailbox.HasPendingContributor());
  const auto contributor = mailbox.Take();
  ASSERT_TRUE(contributor);
  EXPECT_EQ(contributor->GetIdentity(), SourceContributorIdentity({303, 9}));
}

TEST(TestFFmpegSecondaryContributorDecoder,
     SubmissionGuardRejectsDuplicateIdentityAndAllowsAfterTimelineReset)
{
  FFmpegSecondaryContributorSubmissionGuard guard;
  const SourceContributorIdentity first{401, 11};
  const SourceContributorIdentity second{402, 11};

  EXPECT_EQ(guard.Record(first), FFmpegSecondaryContributorSubmissionGuard::Result::ACCEPTED);
  EXPECT_EQ(guard.Record(first),
            FFmpegSecondaryContributorSubmissionGuard::Result::DUPLICATE_IDENTITY);
  EXPECT_EQ(guard.Record(second), FFmpegSecondaryContributorSubmissionGuard::Result::ACCEPTED);

  // FFmpegSecondaryContributorDecoder calls this on reset and on an actual
  // timeline-generation transition, before the new lifetime accepts input.
  guard.Reset();
  EXPECT_EQ(guard.Record(first), FFmpegSecondaryContributorSubmissionGuard::Result::ACCEPTED);
}

TEST(TestFFmpegSecondaryContributorDecoder,
     SubmissionGuardReleasesOnlyARejectedSplitterSubmission)
{
  FFmpegSecondaryContributorSubmissionGuard guard;
  const SourceContributorIdentity identity{403, 12};

  // This models av_bsf_send_packet() failure: FFmpeg leaves the input packet
  // untouched, so the reservation must be removed before a retry.
  ASSERT_EQ(guard.Record(identity), FFmpegSecondaryContributorSubmissionGuard::Result::ACCEPTED);
  guard.Forget(identity);
  EXPECT_EQ(guard.Record(identity), FFmpegSecondaryContributorSubmissionGuard::Result::ACCEPTED);
}

TEST(TestFFmpegSecondaryContributorDecoder,
     SplitterFailureReleasesReservationAndAllowsTheSameSourceRetry)
{
  SecondaryVideoContributorMailbox mailbox{12};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));

  FakeFfmpegState state;
  state.splitterSendResults = {AVERROR(EAGAIN), 0};
  g_fakeFfmpegState = &state;

  const SourceContributorIdentity identity{501, 12};
  EXPECT_EQ(decoder.Submit(MakePacket(identity)), FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_EQ(decoder.Submit(MakePacket(identity)), FFmpegSecondaryContributorDecoderStatus::READY);
  EXPECT_EQ(state.splitterSendCount, 2);
  EXPECT_TRUE(state.splitterInputReset);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder,
     DecoderBackpressureRetainsTheExactFilteredPacketWithoutSecondBsfSubmission)
{
  SecondaryVideoContributorMailbox mailbox{13};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));

  FakeFfmpegState state;
  state.decoderSendResults = {AVERROR(EAGAIN), 0};
  g_fakeFfmpegState = &state;

  const SourceContributorIdentity identity{502, 13};
  ASSERT_EQ(decoder.Submit(MakePacket(identity)), FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(state.splitterSendCount, 1);
  EXPECT_TRUE(state.splitterInputReset);
  ASSERT_EQ(state.decoderPackets.size(), 2U);
  EXPECT_EQ(state.decoderPackets[0], state.decoderPackets[1]);

  EXPECT_EQ(decoder.Submit(MakePacket(identity)),
            FFmpegSecondaryContributorDecoderStatus::DUPLICATE_SUBMISSION);
  EXPECT_EQ(state.splitterSendCount, 1);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder,
     DecoderHardFailureFailsClosedUntilLifecycleReset)
{
  SecondaryVideoContributorMailbox mailbox{14};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));

  FakeFfmpegState state;
  state.decoderSendResults = {AVERROR(EINVAL)};
  g_fakeFfmpegState = &state;

  const SourceContributorIdentity identity{503, 14};
  EXPECT_EQ(decoder.Submit(MakePacket(identity)), FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_EQ(state.splitterSendCount, 1);
  EXPECT_EQ(state.splitterFlushCount, 1);
  EXPECT_EQ(state.decoderFlushCount, 1);
  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame(identity, 0)),
            FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_FALSE(mailbox.HasPendingContributor());
  EXPECT_EQ(decoder.Submit(MakePacket({504, 14})),
            FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_EQ(state.splitterSendCount, 1);

  decoder.Reset(14);
  EXPECT_EQ(state.splitterFlushCount, 2);
  EXPECT_EQ(state.decoderFlushCount, 2);
  EXPECT_EQ(decoder.Submit(MakePacket(identity)), FFmpegSecondaryContributorDecoderStatus::READY);
  EXPECT_EQ(state.splitterSendCount, 2);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder,
     MailboxOccupiedAfterSuccessfulDecodeDoesNotFailClosed)
{
  SecondaryVideoContributorMailbox mailbox{20};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({600, 20}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);

  FakeFfmpegState state;
  state.produceFrameOnSuccessfulSend = true;
  g_fakeFfmpegState = &state;

  EXPECT_EQ(decoder.Submit(MakePacket({601, 20})),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  EXPECT_TRUE(decoder.HasPendingDecodedContributor());
  EXPECT_EQ(state.splitterFlushCount, 0);
  EXPECT_EQ(state.decoderFlushCount, 0);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder,
     ConsumedSecondaryInputIsNeverResubmittedOnMailboxBackpressure)
{
  SecondaryVideoContributorMailbox mailbox{21};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({610, 21}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);

  FakeFfmpegState state;
  state.produceFrameOnSuccessfulSend = true;
  g_fakeFfmpegState = &state;

  const SourceContributorIdentity identity{611, 21};
  EXPECT_EQ(decoder.Submit(MakePacket(identity)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  ASSERT_TRUE(decoder.HasReservedSubmission(identity));
  EXPECT_EQ(state.splitterSendCount, 1);
  ASSERT_EQ(state.decoderPackets.size(), 1U);

  EXPECT_EQ(decoder.Submit(MakePacket(identity)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  EXPECT_EQ(state.splitterSendCount, 1);
  EXPECT_EQ(state.decoderPackets.size(), 1U);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder, PendingDecodedContributorRetainsExactIdentity)
{
  SecondaryVideoContributorMailbox mailbox{22};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({620, 22}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({621, 22}, 1)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  ASSERT_TRUE(decoder.HasPendingDecodedContributor());

  auto first = decoder.TakeContributor();
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->GetIdentity(), SourceContributorIdentity({620, 22}));
  EXPECT_FALSE(decoder.HasPendingDecodedContributor());

  auto second = decoder.TakeContributor();
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->GetIdentity(), SourceContributorIdentity({621, 22}));
}

TEST(TestFFmpegSecondaryContributorDecoder,
     PendingContributorAdmitsWhenMailboxCapacityReturns)
{
  SecondaryVideoContributorMailbox mailbox{23};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({630, 23}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({631, 23}, 1)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);

  auto first = mailbox.Take();
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(decoder.RetryPendingContributor(),
            FFmpegSecondaryContributorDecoderStatus::READY);
  EXPECT_FALSE(decoder.HasPendingDecodedContributor());
  ASSERT_TRUE(mailbox.HasExact({631, 23}));
  auto pending = mailbox.TakeExact({631, 23});
  ASSERT_TRUE(pending.has_value());
  EXPECT_EQ(pending->GetIdentity(), SourceContributorIdentity({631, 23}));
}

TEST(TestFFmpegSecondaryContributorDecoder, RepeatedMailboxBackpressureRemainsBounded)
{
  SecondaryVideoContributorMailbox mailbox{24};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({640, 24}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({641, 24}, 1)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);

  for (uint64_t sequence = 642; sequence < 742; ++sequence)
  {
    EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({sequence, 24}, sequence)),
              FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
    EXPECT_EQ(mailbox.Size(), 1U);
    EXPECT_TRUE(decoder.HasPendingDecodedContributor());
  }
}

TEST(TestFFmpegSecondaryContributorDecoder,
     PendingDecodedContributorIsReleasedByResetAndTimelineInvalidation)
{
  SecondaryVideoContributorMailbox mailbox{25};
  mailbox.SetMaximumDepth(1);
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({650, 25}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({651, 25}, 1)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  ASSERT_TRUE(decoder.HasPendingDecodedContributor());

  decoder.Reset(26);
  EXPECT_FALSE(decoder.HasPendingDecodedContributor());
  EXPECT_FALSE(mailbox.HasPendingContributor());

  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({652, 26}, 0)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({653, 26}, 1)),
            FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED);
  decoder.SetActiveTimeline(27);
  EXPECT_FALSE(decoder.HasPendingDecodedContributor());
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestFFmpegSecondaryContributorDecoder, DecoderHardReceiveFailureFailsClosed)
{
  SecondaryVideoContributorMailbox mailbox{28};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));

  FakeFfmpegState state;
  state.decoderReceiveResults = {AVERROR(EINVAL)};
  g_fakeFfmpegState = &state;

  EXPECT_EQ(decoder.Submit(MakePacket({660, 28})),
            FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_EQ(state.splitterFlushCount, 1);
  EXPECT_EQ(state.decoderFlushCount, 1);
  EXPECT_EQ(decoder.Submit(MakePacket({661, 28})),
            FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  EXPECT_EQ(state.splitterSendCount, 1);

  g_fakeFfmpegState = nullptr;
}

TEST(TestFFmpegSecondaryContributorDecoder, ResetInvalidatesPendingContributor)
{
  SecondaryVideoContributorMailbox mailbox{9};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({305, 9}, 500)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_TRUE(mailbox.HasPendingContributor());

  decoder.Reset(10);
  EXPECT_EQ(mailbox.GetActiveTimelineGeneration(), 10U);
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestFFmpegSecondaryContributorDecoder,
     FilteredPacketRecoverySideDataSurvivesExactIdentityTransportAndInvalidates)
{
#if !defined(AV_HAVE_LAYERED_VIDEO_RECOVERY)
  GTEST_SKIP() << "FFmpeg layered recovery packet API is unavailable";
#else
  SecondaryVideoContributorMailbox mailbox{4};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  decoder.SetActiveDecoderEpoch(2);
  const SourceContributorIdentity identity{219, 4};
  auto packet = MakeRecoveryPacket(identity, 2,
                                   AV_LAYERED_VIDEO_RECOVERY_NOT_RECOVERY_ELIGIBLE,
                                   0 /* HEVC TRAIL_N */);
  ASSERT_TRUE(packet);
  FFmpegSecondaryContributorDecoderTestAccess::RecordLayeredRecovery(decoder, *packet);

  const auto fact = decoder.GetLayeredRecoveryFact(identity, 2);
  ASSERT_TRUE(fact.has_value());
  EXPECT_EQ(fact->qualification, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE);
  EXPECT_EQ(fact->firstVclNalType, 0U);
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame(identity, 0, 2)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  // The decoded contributor is stronger than the fact for association, but
  // its VCL class remains needed when this FIFO head is consumed.
  EXPECT_TRUE(decoder.GetLayeredRecoveryFact(identity, 2).has_value());

  decoder.Reset(5);
  EXPECT_FALSE(decoder.GetLayeredRecoveryFact(identity, 2).has_value());

  decoder.SetActiveDecoderEpoch(3);
  auto current = MakeRecoveryPacket({220, 5}, 3,
                                    AV_LAYERED_VIDEO_RECOVERY_RECOVERY_ELIGIBLE,
                                    19 /* HEVC IDR_W_RADL */);
  ASSERT_TRUE(current);
  FFmpegSecondaryContributorDecoderTestAccess::RecordLayeredRecovery(decoder, *current);
  EXPECT_TRUE(decoder.GetLayeredRecoveryFact({220, 5}, 3).has_value());
  decoder.SetActiveDecoderEpoch(4);
  EXPECT_FALSE(decoder.GetLayeredRecoveryFact({220, 5}, 3).has_value());

  auto timelineBound = MakeRecoveryPacket({221, 5}, 4,
                                          AV_LAYERED_VIDEO_RECOVERY_NOT_RECOVERY_ELIGIBLE,
                                          0 /* HEVC TRAIL_N */);
  ASSERT_TRUE(timelineBound);
  FFmpegSecondaryContributorDecoderTestAccess::RecordLayeredRecovery(decoder, *timelineBound);
  EXPECT_TRUE(decoder.GetLayeredRecoveryFact({221, 5}, 4).has_value());
  decoder.SetActiveTimeline(6);
  EXPECT_FALSE(decoder.GetLayeredRecoveryFact({221, 5}, 4).has_value());
#endif
}


TEST(TestFFmpegSecondaryContributorDecoder, StockFfmpegUsesFilteredOutputFramingAndExactEpoch)
{
#if defined(AV_HAVE_LAYERED_VIDEO_RECOVERY)
  GTEST_SKIP() << "Stock FFmpeg fallback is not selected";
#else
  SecondaryVideoContributorMailbox mailbox{4};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::ConfigureFakeFfmpeg(decoder));
  ASSERT_TRUE(FFmpegSecondaryContributorDecoderTestAccess::SetFilteredHvccFraming(decoder));
  decoder.SetActiveDecoderEpoch(1);
  const SourceContributorIdentity identity{194, 4};
  auto packet = MakePacket(identity);
  ASSERT_TRUE(packet);
  const uint8_t trail[]{0, 0, 0, 3, 2, 1, 0x80};
  ASSERT_GE(av_grow_packet(packet.get(), sizeof(trail) - 1), 0);
  std::copy(std::begin(trail), std::end(trail), packet->data);
  packet->flags |= AV_PKT_FLAG_KEY; // Packed-source key flag is not EL recovery authority.
  FFmpegSecondaryContributorDecoderTestAccess::RecordLayeredRecovery(decoder, *packet);
  const auto fact = decoder.GetLayeredRecoveryFact(identity, 1);
  ASSERT_TRUE(fact);
  EXPECT_EQ(fact->firstVclNalType, 1);
  EXPECT_EQ(fact->qualification, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE);
  EXPECT_FALSE(decoder.GetLayeredRecoveryFact(identity, 2));
  decoder.SetActiveDecoderEpoch(2);
  EXPECT_FALSE(decoder.GetLayeredRecoveryFact(identity, 1));
#endif
}

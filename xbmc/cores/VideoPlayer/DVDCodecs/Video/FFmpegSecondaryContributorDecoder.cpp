/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FFmpegSecondaryContributorDecoder.h"

#include "FFmpegVideoPacketProvenance.h"

extern "C"
{
#include <libavutil/opt.h>
}

FFmpegSecondaryContributorDecoder::~FFmpegSecondaryContributorDecoder()
{
  avcodec_free_context(&m_decoder);
  av_bsf_free(&m_splitter);
}

bool FFmpegSecondaryContributorDecoder::IsDoviSplitElAvailable() noexcept
{
  return av_bsf_get_by_name("dovi_split") != nullptr;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::Initialize(
    const AVCodecParameters& input,
    AVRational timeBase)
{
  if (input.codec_id != AV_CODEC_ID_HEVC || !IsDoviSplitElAvailable())
    return FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE;

  const AVBitStreamFilter* filter = av_bsf_get_by_name("dovi_split");
  if (!filter || av_bsf_alloc(filter, &m_splitter) < 0)
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;

  if (avcodec_parameters_copy(m_splitter->par_in, &input) < 0 ||
      av_opt_set_int(m_splitter->priv_data, "mode", 2, AV_OPT_SEARCH_CHILDREN) < 0)
  {
    av_bsf_free(&m_splitter);
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
  }
  m_splitter->time_base_in = timeBase;
  if (av_bsf_init(m_splitter) < 0)
  {
    av_bsf_free(&m_splitter);
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
  }

  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
  if (!codec || !(m_decoder = avcodec_alloc_context3(codec)) ||
      avcodec_parameters_to_context(m_decoder, m_splitter->par_out) < 0)
  {
    avcodec_free_context(&m_decoder);
    av_bsf_free(&m_splitter);
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
  }
#if LIBAVCODEC_VERSION_MAJOR >= 60
  m_decoder->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
#endif
  if (avcodec_open2(m_decoder, codec, nullptr) < 0)
  {
    avcodec_free_context(&m_decoder);
    av_bsf_free(&m_splitter);
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
  }

  m_timeBase = m_splitter->time_base_out.num != 0 ? m_splitter->time_base_out : timeBase;
  return FFmpegSecondaryContributorDecoderStatus::READY;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::EnsureTimeline(
    const SourceContributorIdentity& identity)
{
  if (!identity.IsValid())
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  if (m_mailbox.GetActiveTimelineGeneration() != identity.timelineGeneration)
    return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;
  return FFmpegSecondaryContributorDecoderStatus::READY;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::Submit(
    OwnedFFmpegVideoPacket packet)
{
  if (!m_splitter || !m_decoder || !packet)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  const auto* provenance = GetFFmpegVideoPacketProvenance(packet->opaque_ref);
  if (!provenance)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  if (EnsureTimeline(provenance->contributor) != FFmpegSecondaryContributorDecoderStatus::READY)
    return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;

  const int sent = av_bsf_send_packet(m_splitter, packet.get());
  if (sent < 0)
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  packet.release();
  return Drain();
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::Drain()
{
  OwnedFFmpegVideoPacket packet{av_packet_alloc()};
  if (!packet)
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  for (;;)
  {
    const int splitResult = av_bsf_receive_packet(m_splitter, packet.get());
    if (splitResult == AVERROR(EAGAIN) || splitResult == AVERROR_EOF)
      break;
    if (splitResult < 0)
      return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;

    if (avcodec_send_packet(m_decoder, packet.get()) < 0)
      return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
    av_packet_unref(packet.get());

    for (;;)
    {
      OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
      if (!frame)
        return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
      const int received = avcodec_receive_frame(m_decoder, frame.get());
      if (received == AVERROR(EAGAIN) || received == AVERROR_EOF)
        break;
      if (received < 0)
        return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
      const auto result = AdmitDecodedFrame(std::move(frame));
      if (result != FFmpegSecondaryContributorDecoderStatus::READY)
        return result;
    }
  }
  return FFmpegSecondaryContributorDecoderStatus::READY;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::AdmitDecodedFrame(
    OwnedSecondaryVideoContributorFrame frame)
{
  const auto* provenance = frame ? GetFFmpegVideoPacketProvenance(frame->opaque_ref) : nullptr;
  if (!provenance)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  if (provenance->contributor.timelineGeneration != m_mailbox.GetActiveTimelineGeneration())
    return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;

  const double pts = frame->pts == AV_NOPTS_VALUE || m_timeBase.num == 0
                         ? DVD_NOPTS_VALUE
                         : frame->pts * av_q2d(m_timeBase);
  const double dts = frame->pkt_dts == AV_NOPTS_VALUE || m_timeBase.num == 0
                         ? DVD_NOPTS_VALUE
                         : frame->pkt_dts * av_q2d(m_timeBase);
  auto contributor = SecondaryVideoContributorFrame::Create(
      provenance->contributor, std::move(frame), {pts, dts}, std::nullopt);
  if (!contributor.IsCreated())
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  const auto offered = m_mailbox.Offer(std::move(*contributor.contributor));
  return offered == SecondaryVideoContributorMailboxOfferResult::ACCEPTED
             ? FFmpegSecondaryContributorDecoderStatus::READY
             : FFmpegSecondaryContributorDecoderStatus::MAILBOX_REJECTED;
}

std::optional<SecondaryVideoContributorFrame>
FFmpegSecondaryContributorDecoder::TakeContributor()
{
  return m_mailbox.Take();
}

void FFmpegSecondaryContributorDecoder::Reset(uint64_t activeTimelineGeneration) noexcept
{
  const uint64_t invalidationTimeline = activeTimelineGeneration != 0
                                            ? activeTimelineGeneration
                                            : m_mailbox.GetActiveTimelineGeneration();
  if (invalidationTimeline != 0)
    static_cast<void>(m_mailbox.SetActiveTimelineGeneration(invalidationTimeline));
  if (m_splitter)
    av_bsf_flush(m_splitter);
  if (m_decoder)
    avcodec_flush_buffers(m_decoder);
}

void FFmpegSecondaryContributorDecoder::SetActiveTimeline(uint64_t activeTimelineGeneration) noexcept
{
  if (activeTimelineGeneration == 0 ||
      activeTimelineGeneration == m_mailbox.GetActiveTimelineGeneration())
    return;
  static_cast<void>(m_mailbox.SetActiveTimelineGeneration(activeTimelineGeneration));
  if (m_splitter)
    av_bsf_flush(m_splitter);
  if (m_decoder)
    avcodec_flush_buffers(m_decoder);
}

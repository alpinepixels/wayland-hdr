/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FFmpegSecondaryContributorDecoder.h"

#include "FFmpegVideoPacketProvenance.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdlib>

extern "C"
{
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

namespace
{
[[nodiscard]] bool PackedP7PacketDiagnosticsEnabled()
{
  return false;
}

void LogSecondaryPacketNals(const AVPacket& packet,
                            int nalLengthSize,
                            const SourceContributorIdentity& identity)
{
  if (!PackedP7PacketDiagnosticsEnabled())
    return;

  const auto firstVcl =
      FindFirstHevcVcl(packet.data, packet.size > 0 ? static_cast<size_t>(packet.size) : 0,
                       nalLengthSize);
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG, "PLAYBACK-P7 secondary-au identity={}:{} size={} firstVclType={} firstVclLayer={}",
      identity.packetSequence, identity.timelineGeneration, packet.size,
      firstVcl ? static_cast<int>(firstVcl->nalType) : -1,
      firstVcl ? static_cast<int>(firstVcl->layerId) : -1);
}
} // unnamed namespace

FFmpegSecondaryContributorDecoder::~FFmpegSecondaryContributorDecoder()
{
  ReleaseInFlightPacket();
  avcodec_free_context(&m_decoder);
  av_bsf_free(&m_splitter);
}

bool FFmpegSecondaryContributorDecoder::IsDoviSplitElAvailable() noexcept
{
  return av_bsf_get_by_name("dovi_split") != nullptr;
}

void FFmpegSecondaryContributorDecoder::InvalidateLayeredRecoveryFacts() noexcept
{
  m_layeredRecoveryFacts.clear();
  m_layeredRecoveryState = LayeredRecoveryState::UNRESOLVED;
}

void FFmpegSecondaryContributorDecoder::SetActiveDecoderEpoch(uint32_t activeDecoderEpoch) noexcept
{
  if (m_activeDecoderEpoch != activeDecoderEpoch)
  {
    InvalidateLayeredRecoveryFacts();
    const auto changed = m_displayAssociation.OnEpochChanged(activeDecoderEpoch);
    if (!AcceptDisplayAssociationOutcome(changed.outcome, changed.reason, {}, "decoder-epoch"))
      static_cast<void>(FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR));
  }
  m_activeDecoderEpoch = activeDecoderEpoch;
}

bool FFmpegSecondaryContributorDecoder::AcceptDisplayAssociationOutcome(
    LayeredDisplayAssociation::Outcome outcome,
    LayeredDisplayAssociation::Reason reason,
    const SourceContributorIdentity& identity,
    const char* boundary) noexcept
{
  switch (outcome)
  {
    case LayeredDisplayAssociation::Outcome::PASS_THROUGH:
    case LayeredDisplayAssociation::Outcome::TRACKED:
      return true;
    case LayeredDisplayAssociation::Outcome::DISENGAGED:
      // Nothing differed from source-packet association yet, so continuing
      // with it is exact.
      CLog::Log(LOGDEBUG,
                "ENHANCED-CONTRIBUTOR display-association outcome=SOURCE_PACKET_ASSOCIATION "
                "boundary={} reason={} identity={}:{}",
                boundary, LayeredDisplayAssociation::ReasonName(reason), identity.packetSequence,
                identity.timelineGeneration);
      return true;
    case LayeredDisplayAssociation::Outcome::INTEGRITY_LOST:
      CLog::Log(LOGWARNING,
                "ENHANCED-CONTRIBUTOR display-association outcome=INTEGRITY_LOST boundary={} "
                "reason={} identity={}:{} action=FAIL_CLOSED layer structure is neither aligned "
                "nor base-layer-display-ordered; later decoder lifetimes of this stream use "
                "source-packet association",
                boundary, LayeredDisplayAssociation::ReasonName(reason), identity.packetSequence,
                identity.timelineGeneration);
      return false;
  }
  return true;
}

LayeredRecoveryFact FFmpegSecondaryContributorDecoder::RecordLayeredRecoveryFact(
    const AVPacket& packet,
    const FFmpegVideoPacketProvenance& provenance)
{
  LayeredRecoveryFact fact{provenance.contributor, provenance.decoderEpoch,
                            LayeredRecoveryQualification::UNKNOWN, 0xff};

  // The splitter output carries only enhancement-layer NAL units, so its first
  // VCL NAL unit is the enhancement picture this access unit decodes.
  if (const auto firstVcl = FindFirstHevcVcl(
          packet.data, packet.size > 0 ? static_cast<size_t>(packet.size) : 0,
          m_enhancementNalLengthSize))
  {
    fact.firstVclNalType = firstVcl->nalType;
    fact.qualification =
        ClassifyEnhancementLayerRecovery(firstVcl->nalType, m_enhancementConfigurationUsable);
  }

  m_layeredRecoveryFacts.insert_or_assign(fact.identity, fact);
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL layered recovery identity={}:{} decoderEpoch={} elVclNalType={} "
      "qualification={}",
      fact.identity.packetSequence, fact.identity.timelineGeneration, fact.decoderEpoch,
      fact.firstVclNalType, LayeredRecoveryQualificationName(fact.qualification));
  return fact;
}

std::optional<LayeredRecoveryFact> FFmpegSecondaryContributorDecoder::GetLayeredRecoveryFact(
    const SourceContributorIdentity& identity,
    uint32_t decoderEpoch) const noexcept
{
  if (m_displayAssociation.IsDiverged())
  {
    // The caller asks about a base-layer access unit. Under display-position
    // association the picture it waits for was decoded from a different
    // access unit, so that unit's packet fact does not answer the question.
    // The only authoritative statement is that no enhancement picture exists
    // for this position.
    if (identity.timelineGeneration != m_mailbox.GetActiveTimelineGeneration() ||
        decoderEpoch != m_activeDecoderEpoch ||
        !m_displayAssociation.IsPositionUnavailable(identity))
    {
      return std::nullopt;
    }
    return LayeredRecoveryFact{identity, decoderEpoch,
                               LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE, 0xff};
  }

  const auto it = m_layeredRecoveryFacts.find(identity);
  if (it == m_layeredRecoveryFacts.end() || !it->second.IsValidFor(identity, decoderEpoch) ||
      identity.timelineGeneration != m_mailbox.GetActiveTimelineGeneration())
  {
    return std::nullopt;
  }
  return it->second;
}

void FFmpegSecondaryContributorDecoder::AdvanceLayeredRecoveryState(
    const SourceContributorIdentity& identity,
    uint32_t decoderEpoch,
    const std::optional<LayeredRecoveryFact>& fact) noexcept
{
  if (!identity.IsValid() || identity.timelineGeneration != m_mailbox.GetActiveTimelineGeneration() ||
      decoderEpoch != m_activeDecoderEpoch)
  {
    return;
  }

  if (!fact || !fact->IsValidFor(identity, decoderEpoch))
    return;

  const LayeredRecoveryState previous = m_layeredRecoveryState;
  m_layeredRecoveryState = ::AdvanceLayeredRecoveryState(m_layeredRecoveryState, *fact);
  if (previous != m_layeredRecoveryState)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-FEL layered recovery transition identity={}:{} decoderEpoch={} "
        "elVclNalType={} qualification={} oldState={} newState={}",
        identity.packetSequence, identity.timelineGeneration, decoderEpoch, fact->firstVclNalType,
        LayeredRecoveryQualificationName(fact->qualification), LayeredRecoveryStateName(previous),
        LayeredRecoveryStateName(m_layeredRecoveryState));
  }
}

void FFmpegSecondaryContributorDecoder::ForgetLayeredRecoveryFact(
    const SourceContributorIdentity& identity,
    uint32_t decoderEpoch) noexcept
{
  const auto it = m_layeredRecoveryFacts.find(identity);
  if (it != m_layeredRecoveryFacts.end() && it->second.IsValidFor(identity, decoderEpoch))
    m_layeredRecoveryFacts.erase(it);
  m_displayAssociation.ForgetPosition(identity);
}

namespace
{
AVPixelFormat SelectSecondaryHardwareFormat(AVCodecContext* context,
                                            const AVPixelFormat* formats,
                                            AVPixelFormat desired,
                                            const char* backend)
{
  // FFmpeg may call again without the requested format if hardware initialization failed.
  // Keep the full EL in that case, selecting only an offered software format.
  if (context->hw_device_ctx)
  {
    for (auto format = formats; *format != AV_PIX_FMT_NONE; ++format)
    {
      if (*format == desired)
      {
        CLog::Log(LOGINFO, "ENHANCED-CONTRIBUTOR decoder selected={} format={}",
                  backend, av_get_pix_fmt_name(desired));
        return *format;
      }
    }
  }
  for (auto format = formats; *format != AV_PIX_FMT_NONE; ++format)
  {
    const auto* descriptor = av_pix_fmt_desc_get(*format);
    if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL))
    {
      CLog::Log(LOGWARNING, "ENHANCED-CONTRIBUTOR decoder selected=SOFTWARE fallback format={}",
                descriptor->name);
      return *format;
    }
  }
  return AV_PIX_FMT_NONE;
}

} // namespace

AVPixelFormat FFmpegSecondaryContributorDecoder::GetVulkanFormat(
    AVCodecContext* context, const AVPixelFormat* formats)
{
  return SelectSecondaryHardwareFormat(context, formats, AV_PIX_FMT_VULKAN, "VULKAN");
}

AVPixelFormat FFmpegSecondaryContributorDecoder::GetVaapiFormat(
    AVCodecContext* context, const AVPixelFormat* formats)
{
  return SelectSecondaryHardwareFormat(context, formats, AV_PIX_FMT_VAAPI, "VAAPI");
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::Initialize(
    const AVCodecParameters& input,
    AVRational timeBase,
    AVBufferRef* hardwareDevice)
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

  // dovi_split gives the enhancement decoder the stream's enhancement-layer
  // configuration record when the source carries one. Without it, an IDR is
  // not proven to restart the enhancement decoder on its own.
  const AVPacketSideData* enhancementConfiguration = av_packet_side_data_get(
      input.coded_side_data, input.nb_coded_side_data, AV_PKT_DATA_HEVC_CONF);
  m_enhancementConfigurationUsable =
      enhancementConfiguration && enhancementConfiguration->size >= 23;
  m_enhancementNalLengthSize = HevcConfigurationNalLengthSize(
      m_splitter->par_out->extradata,
      m_splitter->par_out->extradata_size > 0
          ? static_cast<size_t>(m_splitter->par_out->extradata_size)
          : 0);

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
  if (hardwareDevice)
  {
    const auto* device = hardwareDevice->size >= sizeof(AVHWDeviceContext)
                             ? reinterpret_cast<const AVHWDeviceContext*>(hardwareDevice->data)
                             : nullptr;
    const auto type = device ? device->type : AV_HWDEVICE_TYPE_NONE;
    const auto desired = type == AV_HWDEVICE_TYPE_VULKAN ? AV_PIX_FMT_VULKAN
                         : type == AV_HWDEVICE_TYPE_VAAPI ? AV_PIX_FMT_VAAPI
                                                         : AV_PIX_FMT_NONE;
    bool supported = false;
    for (int index = 0; const auto* config = avcodec_get_hw_config(codec, index); ++index)
    {
      if (config->pix_fmt == desired && config->device_type == type &&
          (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
      {
        supported = true;
        break;
      }
    }
    if (!device || desired == AV_PIX_FMT_NONE || !supported ||
        !(m_decoder->hw_device_ctx = av_buffer_ref(hardwareDevice)))
    {
      avcodec_free_context(&m_decoder);
      av_bsf_free(&m_splitter);
      return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
    }
    // Independent codec/DPB. Vulkan retains the BL device; VAAPI retains its own display.
    m_decoder->get_format = desired == AV_PIX_FMT_VULKAN ? GetVulkanFormat : GetVaapiFormat;
  }
  if (avcodec_open2(m_decoder, codec, nullptr) < 0)
  {
    avcodec_free_context(&m_decoder);
    av_bsf_free(&m_splitter);
    return FFmpegSecondaryContributorDecoderStatus::INITIALIZATION_FAILED;
  }

  m_timeBase = m_splitter->time_base_out.num != 0 ? m_splitter->time_base_out : timeBase;
  m_inputsSinceReset = 0;
  LogDecoderCapacity(KODI::VIDEO::VideoLifecycleTransitionReason::OPEN);
  return FFmpegSecondaryContributorDecoderStatus::READY;
}

void FFmpegSecondaryContributorDecoder::LogDecoderCapacity(
    KODI::VIDEO::VideoLifecycleTransitionReason reason) const
{
  if (!m_decoder)
    return;

  // AVCodecContext::delay is libavcodec's additional decoded-output delay;
  // has_b_frames is the codec's standard display reorder. Their sum is a
  // diagnostic decoder-output lead, not an assertion about a source-AU queue
  // capacity. Frame threading is reported independently because FFmpeg notes
  // that it increases decode delay.
  const int refs = std::max(m_decoder->refs, 0);
  const int hasBFrames = std::max(m_decoder->has_b_frames, 0);
  const int delay = std::max(m_decoder->delay, 0);
  const int threadCount = std::max(m_decoder->thread_count, 0);
  const int derivedInputLeadBound = hasBFrames + delay;
  const int codecCapabilities = m_decoder->codec ? m_decoder->codec->capabilities : 0;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL secondary decoder capacity reason={} codec={} refs={} hasBFrames={} "
      "delay={} threadCount={} activeThreadType={} codecCapabilities={} "
      "derivedInputLeadBound={}",
      KODI::VIDEO::VideoLifecycleTransitionReasonName(reason),
      m_decoder->codec && m_decoder->codec->name ? m_decoder->codec->name : "unknown", refs,
      hasBFrames, delay, threadCount, m_decoder->active_thread_type, codecCapabilities,
      derivedInputLeadBound);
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
  if (m_failedClosed)
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  if (!m_splitter || !m_decoder || !packet)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  // Input after the end of the stream belongs to a new stream, which starts
  // only with a lifecycle reset.
  if (m_splitterEndSignalled)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  const auto* provenance = GetFFmpegVideoPacketProvenance(packet->opaque_ref);
  if (!provenance)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;
  if (EnsureTimeline(provenance->contributor) != FFmpegSecondaryContributorDecoderStatus::READY)
    return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;

  if (m_submissionGuard.Record(provenance->contributor) ==
      FFmpegSecondaryContributorSubmissionGuard::Result::DUPLICATE_IDENTITY)
  {
    // A primary retry must not resubmit this source packet. It may, however,
    // resume secondary decoder work that was blocked after the BSF consumed it.
    if (m_pendingContributor)
      return FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED;
    const auto resumed = Drain();
    if (resumed != FFmpegSecondaryContributorDecoderStatus::READY)
      return resumed;
    return FFmpegSecondaryContributorDecoderStatus::DUPLICATE_SUBMISSION;
  }

  // FFmpeg requires every previously accepted BSF input to be drained before
  // another source packet is sent. This can also resume an in-flight filtered
  // packet without replaying its source packet.
  const auto drained = Drain();
  if (drained != FFmpegSecondaryContributorDecoderStatus::READY)
  {
    m_submissionGuard.Forget(provenance->contributor);
    return drained;
  }

  const int sent = m_operations.bsfSendPacket(m_splitter, packet.get());
  if (sent < 0)
  {
    // The splitter did not consume the packet, so a later retry remains valid.
    m_submissionGuard.Forget(provenance->contributor);
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  }
  // av_bsf_send_packet() moves packet references into the BSF and resets the
  // caller's AVPacket. The OwnedFFmpegVideoPacket still owns that now-empty
  // AVPacket structure and destroys it on scope exit.
  m_bsfInputPending = true;
  ++m_inputsSinceReset;
  return Drain();
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::Drain()
{
  for (;;)
  {
    if (m_inFlightPacket)
    {
      const auto submitted = SubmitInFlightFilteredPacket();
      if (submitted != FFmpegSecondaryContributorDecoderStatus::READY)
        return submitted;
      continue;
    }

    OwnedFFmpegVideoPacket packet{av_packet_alloc()};
    if (!packet)
    {
      return m_bsfInputPending ? FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR)
                               : FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
    }

    const int splitResult = m_operations.bsfReceivePacket(m_splitter, packet.get());
    if (splitResult == AVERROR(EAGAIN) || splitResult == AVERROR_EOF)
    {
      m_bsfInputPending = false;
      break;
    }
    if (splitResult < 0)
    {
      return m_bsfInputPending ? FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR)
                               : FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
    }

    const auto* provenance = GetFFmpegVideoPacketProvenance(packet->opaque_ref);
    if (!provenance ||
        provenance->contributor.timelineGeneration != m_mailbox.GetActiveTimelineGeneration())
    {
      return FailClosed(FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE);
    }

    LogSecondaryPacketNals(*packet, m_enhancementNalLengthSize, provenance->contributor);
    const LayeredRecoveryFact fact = RecordLayeredRecoveryFact(*packet, *provenance);

    // The splitter copies the access unit's packet properties, so this is the
    // base-layer presentation time. It is consumed as an ordering fact only.
    const auto tracked = m_displayAssociation.OnSubmitted(
        provenance->contributor, provenance->decoderEpoch, packet->pts != AV_NOPTS_VALUE,
        packet->pts, fact);
    if (!AcceptDisplayAssociationOutcome(tracked.outcome, tracked.reason, provenance->contributor,
                                         "submission"))
    {
      return FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
    }
    if (tracked.divergedNow)
    {
      CLog::Log(LOGINFO,
                "ENHANCED-CONTRIBUTOR display-association outcome=ENGAGED boundary=submission "
                "identity={}:{} decoderEpoch={} enhancement layer order differs from base layer",
                provenance->contributor.packetSequence, provenance->contributor.timelineGeneration,
                provenance->decoderEpoch);
    }
    if (tracked.unavailablePosition.IsValid())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "PLAYBACK-FEL display association position={}:{} enhancement=UNAVAILABLE "
          "sourcePacket={}:{} elVclNalType={} state={}",
          tracked.unavailablePosition.packetSequence,
          tracked.unavailablePosition.timelineGeneration, provenance->contributor.packetSequence,
          provenance->contributor.timelineGeneration, fact.firstVclNalType,
          LayeredDisplayAssociation::StateName(m_displayAssociation.GetState()));
    }

    m_inFlightPacket.emplace(
        InFlightFilteredPacket{std::move(packet), provenance->contributor, provenance->decoderEpoch});
  }
  return FFmpegSecondaryContributorDecoderStatus::READY;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::DrainDecodedFrames()
{
  if (m_pendingContributor)
    return FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED;

  for (;;)
  {
    OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
    if (!frame)
      return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;

    const int received = m_operations.codecReceiveFrame(m_decoder, frame.get());
    if (received == AVERROR_EOF)
    {
      // Only the decoder's own end report proves that no decoded picture
      // remains. EAGAIN means more input is needed and is never an end.
      if (m_decoderEndSignalled)
        m_streamEnded = true;
      return FFmpegSecondaryContributorDecoderStatus::READY;
    }
    if (received == AVERROR(EAGAIN))
      return FFmpegSecondaryContributorDecoderStatus::READY;
    if (received < 0)
      return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;

    if (frame->format != m_lastOutputFormat)
    {
      m_lastOutputFormat = frame->format;
      const char* format = av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format));
      CLog::Log(LOGINFO, "ENHANCED-CONTRIBUTOR decoded output format={} extent={}x{} hwFrames={}",
                format ? format : "unknown", frame->width, frame->height,
                frame->hw_frames_ctx != nullptr);
    }
    const auto result = AdmitDecodedFrame(std::move(frame));
    if (result != FFmpegSecondaryContributorDecoderStatus::READY)
      return result;
  }
}

FFmpegSecondaryContributorDecoderStatus
FFmpegSecondaryContributorDecoder::SubmitInFlightFilteredPacket()
{
  if (!m_inFlightPacket)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;

  const auto* provenance = GetFFmpegVideoPacketProvenance(m_inFlightPacket->packet->opaque_ref);
  if (!provenance || provenance->contributor != m_inFlightPacket->contributor ||
      provenance->decoderEpoch != m_inFlightPacket->decoderEpoch ||
      provenance->contributor.timelineGeneration != m_mailbox.GetActiveTimelineGeneration())
  {
    return FailClosed(FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE);
  }

  KODI::VIDEO::FelVideoCapture::GetInstance().ObservePacket(
      -1, *m_inFlightPacket->packet, provenance->contributor, provenance->decoderEpoch,
      KODI::VIDEO::FelCapturePacketStage::EL_ACCESS_UNIT);

  for (;;)
  {
    const int sent =
        m_operations.codecSendPacket(m_decoder, m_inFlightPacket->packet.get());
    if (sent == AVERROR(EAGAIN))
    {
      m_inFlightPacket->state =
          InFlightFilteredPacket::SubmissionState::DECODER_BACKPRESSURE;
      const auto drained = DrainDecodedFrames();
      if (drained != FFmpegSecondaryContributorDecoderStatus::READY &&
          drained != FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
        return FailClosed(drained);
      if (drained == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
        return drained;
      continue;
    }
    if (sent < 0)
      return FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);

    // FFmpeg accepted this exact filtered packet. It may retain a reference to
    // its data, so the owned AVPacket can now be released; decoded AVFrames
    // retain their opaque provenance independently.
    ReleaseInFlightPacket();
    const auto drained = DrainDecodedFrames();
    if (drained == FFmpegSecondaryContributorDecoderStatus::READY ||
        drained == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
      return drained;
    return FailClosed(drained);
  }
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::FailClosed(
    FFmpegSecondaryContributorDecoderStatus status) noexcept
{
  ReleaseInFlightPacket();
  m_pendingContributor.reset();
  m_failedClosed = true;
  InvalidateLayeredRecoveryFacts();
  m_displayAssociation.Restart();
  m_bsfInputPending = false;
  if (m_splitter)
    m_operations.bsfFlush(m_splitter);
  if (m_decoder)
    m_operations.codecFlush(m_decoder);
  return status;
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::AdmitDecodedFrame(
    OwnedSecondaryVideoContributorFrame frame)
{
  if (m_failedClosed)
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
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
  // The decoder emits in display order while each frame keeps the identity of
  // the access unit it was decoded from. When the layers are ordered
  // differently that access unit holds a base-layer picture from another
  // display position; the association is then the base-layer access unit at
  // this picture's display position.
  const auto displayed = m_displayAssociation.OnOutput(
      provenance->contributor, provenance->decoderEpoch, GetOutputLeadBound());
  if (!AcceptDisplayAssociationOutcome(displayed.outcome, displayed.reason,
                                       provenance->contributor, "decoder-output"))
  {
    return FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
  }
  const SourceContributorIdentity association = displayed.association;
  if (displayed.divergedNow)
  {
    CLog::Log(LOGINFO,
              "ENHANCED-CONTRIBUTOR display-association outcome=ENGAGED boundary=decoder-output "
              "identity={}:{} decoderEpoch={} enhancement layer order differs from base layer",
              provenance->contributor.packetSequence, provenance->contributor.timelineGeneration,
              provenance->decoderEpoch);
  }
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL secondary output-order identity={}:{} decoderEpoch={} pts={:.3f} "
      "dts={:.3f} pictType={} associationSequence={} displayAssociation={}",
      provenance->contributor.packetSequence, provenance->contributor.timelineGeneration,
      provenance->decoderEpoch, pts, dts, static_cast<int>(frame->pict_type),
      association.packetSequence,
      LayeredDisplayAssociation::StateName(m_displayAssociation.GetState()));
  auto contributor = SecondaryVideoContributorFrame::Create(
      association, std::move(frame), {pts, dts}, std::nullopt, provenance->decoderEpoch,
      provenance->contributor);
  if (!contributor.IsCreated())
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;

  const auto pending = DeliverPendingContributor();
  if (pending != FFmpegSecondaryContributorDecoderStatus::READY)
    return pending;

  const auto offered = m_mailbox.Offer(std::move(*contributor.contributor));
  switch (offered)
  {
    case SecondaryVideoContributorMailboxOfferResult::ACCEPTED:
      ++m_contributorsDelivered;
      return FFmpegSecondaryContributorDecoderStatus::READY;
    case SecondaryVideoContributorMailboxOfferResult::OCCUPIED:
      m_pendingContributor.emplace(std::move(*contributor.contributor));
      CLog::Log(LOGDEBUG,
                "ENHANCED-CONTRIBUTOR output-backpressure identity={}:{} decoderEpoch={} "
                "mailboxDepth={} mailboxCapacity={} pendingDepth=1 action=HOLD_DECODED_OUTPUT",
                association.packetSequence, association.timelineGeneration,
                provenance->decoderEpoch, m_mailbox.Size(), m_mailbox.MaximumDepth());
      return FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED;
    case SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE:
      return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;
    case SecondaryVideoContributorMailboxOfferResult::INVALID_CONTRIBUTOR:
      return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  }
  return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
}

FFmpegSecondaryContributorDecoderStatus
FFmpegSecondaryContributorDecoder::DeliverPendingContributor() noexcept
{
  if (!m_pendingContributor)
    return FFmpegSecondaryContributorDecoderStatus::READY;

  if (m_pendingContributor->GetIdentity().timelineGeneration !=
      m_mailbox.GetActiveTimelineGeneration())
  {
    m_pendingContributor.reset();
    return FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE;
  }

  const auto identity = m_pendingContributor->GetIdentity();
  const auto offered = m_mailbox.Offer(std::move(*m_pendingContributor));
  if (offered == SecondaryVideoContributorMailboxOfferResult::ACCEPTED)
  {
    ++m_contributorsDelivered;
    CLog::Log(LOGDEBUG,
              "ENHANCED-CONTRIBUTOR output-backpressure-resume identity={}:{} "
              "mailboxDepth={} mailboxCapacity={} pendingDepth=0 action=DELIVERED",
              identity.packetSequence, identity.timelineGeneration, m_mailbox.Size(),
              m_mailbox.MaximumDepth());
    m_pendingContributor.reset();
    return FFmpegSecondaryContributorDecoderStatus::READY;
  }
  if (offered == SecondaryVideoContributorMailboxOfferResult::OCCUPIED)
    return FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED;

  m_pendingContributor.reset();
  return offered == SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE
             ? FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE
             : FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
}

FFmpegSecondaryContributorDecoderStatus
FFmpegSecondaryContributorDecoder::RetryPendingContributor() noexcept
{
  const auto delivered = DeliverPendingContributor();
  if (delivered != FFmpegSecondaryContributorDecoderStatus::READY)
    return delivered;
  if (!m_splitter || !m_decoder)
    return FFmpegSecondaryContributorDecoderStatus::READY;
  const auto drained = Drain();
  if (drained != FFmpegSecondaryContributorDecoderStatus::READY)
    return drained;
  return DrainDecodedFrames();
}

FFmpegSecondaryContributorDecoderStatus FFmpegSecondaryContributorDecoder::FinishStream() noexcept
{
  if (m_failedClosed)
    return FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  if (m_streamEnded)
    return FFmpegSecondaryContributorDecoderStatus::READY;
  if (!m_splitter || !m_decoder)
    return FFmpegSecondaryContributorDecoderStatus::INVALID_PACKET;

  const auto delivered = DeliverPendingContributor();
  if (delivered != FFmpegSecondaryContributorDecoderStatus::READY)
    return delivered == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED
               ? delivered
               : FailClosed(delivered);

  // Every filtered packet the splitter already holds reaches the decoder
  // before the splitter is told that its input has ended.
  auto drained = Drain();
  if (drained != FFmpegSecondaryContributorDecoderStatus::READY)
    return drained;

  if (!m_splitterEndSignalled)
  {
    const int sent = m_operations.bsfSendPacket(m_splitter, nullptr);
    if (sent < 0 && sent != AVERROR_EOF)
      return FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
    m_splitterEndSignalled = true;
    m_bsfInputPending = true;
    drained = Drain();
    if (drained != FFmpegSecondaryContributorDecoderStatus::READY)
      return drained;
  }

  if (!m_decoderEndSignalled)
  {
    // A decoder that is still full drains its decoded output first; the
    // end signal is retried on the next call.
    for (;;)
    {
      const int sent = m_operations.codecSendPacket(m_decoder, nullptr);
      if (sent >= 0 || sent == AVERROR_EOF)
        break;
      if (sent != AVERROR(EAGAIN))
        return FailClosed(FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR);
      const auto output = DrainDecodedFrames();
      if (output == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
        return output;
      if (output != FFmpegSecondaryContributorDecoderStatus::READY)
        return FailClosed(output);
    }
    m_decoderEndSignalled = true;
  }

  const auto output = DrainDecodedFrames();
  if (output == FFmpegSecondaryContributorDecoderStatus::READY ||
      output == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
    return output;
  return FailClosed(output);
}

void FFmpegSecondaryContributorDecoder::ClearEndOfStream() noexcept
{
  m_splitterEndSignalled = false;
  m_decoderEndSignalled = false;
  m_streamEnded = false;
}

std::optional<SecondaryVideoContributorFrame>
FFmpegSecondaryContributorDecoder::TakeContributor()
{
  auto contributor = m_mailbox.Take();
  static_cast<void>(DeliverPendingContributor());
  return contributor;
}

void FFmpegSecondaryContributorDecoder::Reset(uint64_t activeTimelineGeneration) noexcept
{
  ReleaseInFlightPacket();
  m_pendingContributor.reset();
  m_submissionGuard.Reset();
  m_inputsSinceReset = 0;
  m_bsfInputPending = false;
  m_failedClosed = false;
  ClearEndOfStream();
  InvalidateLayeredRecoveryFacts();
  m_displayAssociation.Restart();
  const uint64_t invalidationTimeline = activeTimelineGeneration != 0
                                            ? activeTimelineGeneration
                                            : m_mailbox.GetActiveTimelineGeneration();
  if (invalidationTimeline != 0)
    static_cast<void>(m_mailbox.SetActiveTimelineGeneration(invalidationTimeline));
  if (m_splitter)
    m_operations.bsfFlush(m_splitter);
  if (m_decoder)
    m_operations.codecFlush(m_decoder);
}

void FFmpegSecondaryContributorDecoder::SetActiveTimeline(uint64_t activeTimelineGeneration) noexcept
{
  if (activeTimelineGeneration == 0 ||
      activeTimelineGeneration == m_mailbox.GetActiveTimelineGeneration())
    return;
  ReleaseInFlightPacket();
  m_pendingContributor.reset();
  m_submissionGuard.Reset();
  m_inputsSinceReset = 0;
  m_bsfInputPending = false;
  m_failedClosed = false;
  ClearEndOfStream();
  InvalidateLayeredRecoveryFacts();
  m_displayAssociation.Restart();
  static_cast<void>(m_mailbox.SetActiveTimelineGeneration(activeTimelineGeneration));
  if (m_splitter)
    m_operations.bsfFlush(m_splitter);
  if (m_decoder)
    m_operations.codecFlush(m_decoder);
}

/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEStream.h"
#include "threads/Event.h"

#include "ActiveAE.h"
#include "AudioDiagnostics.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "utils/log.h"

#include <atomic>
#include <algorithm>
#include <mutex>

using namespace ActiveAE;
using namespace std::chrono_literals;

namespace
{
// A6.6_R1C_STREAM_PROCESS_DIAG
// Diagnostic-only boundary logs are capped independently so one busy boundary
// cannot consume the budget needed to inspect another boundary.
std::atomic<std::uint64_t> g_a66ProcessDiagResampleIn{0};
std::atomic<std::uint64_t> g_a66ProcessDiagResampleOut{0};
std::atomic<std::uint64_t> g_a66ProcessDiagAtempoOut{0};

void LogA66ProcessBoundary(const char* boundary,
                           const CSampleBuffer& buffer,
                           std::atomic<std::uint64_t>& carrierOrdinal)
{
  if (!IsAudioForensicTraceEnabled())
    return;

  const std::uint64_t carrier =
      carrierOrdinal.fetch_add(1, std::memory_order_relaxed) + 1;

  CLog::Log(
      LOGDEBUG,
      "A66PROC {} carrier={} exact={} pcmState={} class={} generation={} sequence={} "
      "sourceOrdinal={} pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} "
      "pcmStart={:.6f} pcmEnd={:.6f} samples={}",
      boundary, carrier, buffer.HasExactPcmPresentationInterval(),
      static_cast<unsigned int>(buffer.pcmPresentationIntervalState),
      static_cast<unsigned int>(buffer.audioSubmissionClass),
      buffer.audioSubmissionGeneration, buffer.audioSubmissionSequence,
      buffer.audioSourceOrdinal, buffer.pcmPresentationFirstSourceOrdinal,
      buffer.pcmPresentationLastSourceOrdinal, buffer.pcmPresentationStartPtsMs,
      buffer.pcmPresentationEndPtsMs, buffer.pkt ? buffer.pkt->nb_samples : 0);
}
} // unnamed namespace

CActiveAEStream::CActiveAEStream(AEAudioFormat* format, unsigned int streamid, CActiveAE* ae)
  : m_format(*format)
{
  m_activeAE = ae;
  m_id = streamid;
  m_bufferedTime = 0;
  m_currentBuffer = NULL;
  m_drain = false;
  m_paused = false;
  m_rgain = 1.0;
  m_volume = 1.0;
  SetVolume(1.0);
  m_amplify = 1.0;
  m_streamSpace = m_format.m_frameSize * m_format.m_frames;
  m_streamDraining = false;
  m_streamDrained = false;
  m_streamFading = false;
  m_streamFreeBuffers = 0;
  m_streamIsBuffering = false;
  m_streamIsFlushed = false;
  m_streamSlave = NULL;
  m_leftoverBytes = 0;
  m_forceResampler = false;
  m_streamResampleRatio = 1.0;
  m_streamResampleMode = 0;
  m_profile = 0;
  m_matrixEncoding = AV_MATRIX_ENCODING_NONE;
  m_audioServiceType = AV_AUDIO_SERVICE_TYPE_MAIN;
  m_pClock = NULL;
  m_lastPts = 0;
  m_lastPtsJump = 0;
  m_clockSpeed = 1.0;
}

CActiveAEStream::~CActiveAEStream()
{
  if (m_dataReadiness)
    m_dataReadiness->Invalidate();
}


void CActiveAEStream::IncFreeBuffers()
{
  std::unique_lock lock(m_streamLock);
  m_streamFreeBuffers++;
}

void CActiveAEStream::DecFreeBuffers()
{
  std::unique_lock lock(m_streamLock);
  m_streamFreeBuffers--;
}

void CActiveAEStream::ResetFreeBuffers()
{
  std::unique_lock lock(m_streamLock);
  m_streamFreeBuffers = 0;
}

void CActiveAEStream::NotifyDataReadiness()
{
  if (m_dataReadiness)
    m_dataReadiness->Notify();
}


void CActiveAEStream::InitRemapper()
{
  // check if input format follows ffmpeg channel mask
  bool needRemap = false;
  unsigned int avLast, avCur = 0;
  for(unsigned int i=0; i<m_format.m_channelLayout.Count(); i++)
  {
    avLast = avCur;
    avCur = CAEUtil::GetAVChannelMask(m_format.m_channelLayout[i]);
    if(avCur < avLast)
    {
      needRemap = true;
      break;
    }
  }

  if(needRemap)
  {
    CLog::Log(LOGDEBUG, "CActiveAEStream::{} - initialize remapper", __FUNCTION__);

    m_remapper = CAEResampleFactory::Create();
    uint64_t avLayout = CAEUtil::GetAVChannelLayout(m_format.m_channelLayout);

    // build layout according to ffmpeg channel order
    // we need this for reference
    CAEChannelInfo ffmpegLayout;
    ffmpegLayout.Reset();
    int idx = 0;
    for(unsigned int i=0; i<m_format.m_channelLayout.Count(); i++)
    {
      for(unsigned int j=0; j<m_format.m_channelLayout.Count(); j++)
      {
        idx = CAEUtil::GetAVChannelIndex(m_format.m_channelLayout[j], avLayout);
        if (idx == (int)i)
        {
          ffmpegLayout += m_format.m_channelLayout[j];
          break;
        }
      }
    }

    // build remap layout we can pass to resampler as destination layout
    CAEChannelInfo remapLayout;
    remapLayout.Reset();
    for(unsigned int i=0; i<m_format.m_channelLayout.Count(); i++)
    {
      for(unsigned int j=0; j<m_format.m_channelLayout.Count(); j++)
      {
        idx = CAEUtil::GetAVChannelIndex(m_format.m_channelLayout[j], avLayout);
        if (idx == (int)i)
        {
          remapLayout += ffmpegLayout[j];
          break;
        }
      }
    }

    // initialize resampler for only doing remapping
    SampleConfig dstConfig, srcConfig;
    dstConfig.channel_layout = avLayout;
    dstConfig.channels = m_format.m_channelLayout.Count();
    dstConfig.sample_rate = m_format.m_sampleRate;
    dstConfig.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
    dstConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
    dstConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);

    srcConfig.channel_layout = avLayout;
    srcConfig.channels = m_format.m_channelLayout.Count();
    srcConfig.sample_rate = m_format.m_sampleRate;
    srcConfig.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
    srcConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
    srcConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);

    m_remapper->Init(dstConfig, srcConfig, false, false, M_SQRT1_2, &remapLayout,
                     AE_QUALITY_LOW, // not used for remapping
                     false, 0.0f);

    // extra sound packet, we can't resample to the same buffer
    m_remapBuffer =
        std::make_unique<CSoundPacket>(m_inputBuffers->m_allSamples[0]->pkt->config,
                                       m_inputBuffers->m_allSamples[0]->pkt->max_nb_samples);
  }
}

void CActiveAEStream::RemapBuffer()
{
  if(m_remapper)
  {
    int samples = m_remapper->Resample(m_remapBuffer->data, m_remapBuffer->max_nb_samples,
                                       m_currentBuffer->pkt->data, m_currentBuffer->pkt->nb_samples,
                                       1.0);

    if (samples != m_currentBuffer->pkt->nb_samples)
    {
      CLog::Log(LOGERROR, "CActiveAEStream::{} - error remapping", __FUNCTION__);
    }

    // swap sound packets
    std::swap(m_currentBuffer->pkt, m_remapBuffer);
  }
}

double CActiveAEStream::CalcResampleRatio(double error)
{
  //reset the integral on big errors, failsafe
  if (fabs(error) > 1000)
    m_resampleIntegral = 0;
  else if (fabs(error) > 5)
  {
    // Limit the correction sum to +/-0.04 to prevent over-correction during large fixes
    // This stops the system from swinging too far the other way after a big sync gap.
    constexpr double MAX_RESAMPLE_INTEGRAL = 0.04;
    m_resampleIntegral = std::clamp(m_resampleIntegral + error / 1000 / 50, -MAX_RESAMPLE_INTEGRAL,
                                    MAX_RESAMPLE_INTEGRAL);
  }

  double proportional = 0.0;

  double proportionaldiv = 2.0;
  proportional = error / GetErrorInterval().count() / proportionaldiv;

  double clockspeed = 1.0;
  if (m_pClock)
  {
    clockspeed = m_pClock->GetClockSpeed();
    if (m_clockSpeed != clockspeed)
      m_resampleIntegral = 0;
    m_clockSpeed = clockspeed;
  }

  double ret = 1.0 / clockspeed + proportional + m_resampleIntegral;
  //CLog::Log(LOGINFO,"----- error: {:f}, rr: {:f}, prop: {:f}, int: {:f}",
  //                    error, ret, proportional, m_resampleIntegral);
  return ret;
}

std::chrono::milliseconds CActiveAEStream::GetErrorInterval()
{
  std::chrono::milliseconds ret = m_errorInterval;

  // If atempo is active, we don't want to slow down the sync checks.
  // The normal 3x wait is meant to keep standard resampling smooth,
  // but for Atempo it just makes sync recovery take too long.
  if (m_processingBuffers->IsAtempoActive())
    return ret;

  const double rr = m_processingBuffers->GetRR();
  if (rr > 1.02 || rr < 0.98)
    ret *= 3;

  return ret;
}

unsigned int CActiveAEStream::GetSpace()
{
  std::unique_lock lock(m_streamLock);
  if (m_format.m_dataFormat == AE_FMT_RAW)
    return m_streamFreeBuffers;
  else
    return m_streamFreeBuffers * m_streamSpace;
}

unsigned int CActiveAEStream::AddData(const uint8_t* const *data,
                                      unsigned int offset,
                                      unsigned int frames,
                                      ExtData *extData)
{
  return AddDataInternal(data, offset, frames, extData, true).frames;
}

IAEStream::DataResult CActiveAEStream::TryAddData(const uint8_t* const* data,
                                                  unsigned int offset,
                                                  unsigned int frames,
                                                  ExtData* extData)
{
  const auto readinessGeneration =
      m_dataReadiness ? m_dataReadiness->Capture() : 0;

  auto result =
      AddDataInternal(
          data,
          offset,
          frames,
          extData,
          false);

  result.readinessGeneration =
      readinessGeneration;

  return result;
}

IAEStream::DataReadinessHandle CActiveAEStream::GetDataReadiness()
{
  return m_dataReadiness;
}

IAEStream::DataResult CActiveAEStream::AddDataInternal(
    const uint8_t* const* data,
    unsigned int offset,
    unsigned int frames,
    ExtData* extData,
    bool waitForBuffer)
{
  Message *msg;
  unsigned int copied = 0;
  bool error = false;
  int sourceFrames = frames;
  const uint8_t* const *buf = data;
  double pts = 0;

  if (extData)
  {
    pts = extData->pts;
  }

  m_streamIsFlushed = false;

  while(copied < frames)
  {
    sourceFrames = frames - copied;

    if (m_currentBuffer)
    {
      int start = m_currentBuffer->pkt->nb_samples *
                  m_currentBuffer->pkt->bytes_per_sample *
                  m_currentBuffer->pkt->config.channels /
                  m_currentBuffer->pkt->planes;

      int freeSpace = m_currentBuffer->pkt->max_nb_samples - m_currentBuffer->pkt->nb_samples;
      int minFrames = std::min(freeSpace, sourceFrames);
      int planes = m_currentBuffer->pkt->planes;
      int bufOffset = (offset + copied)*m_format.m_frameSize/planes;

      if (!copied)
      {
        if (pts < m_lastPts)
        {
          if (m_lastPtsJump != 0)
          {
            auto diff = std::chrono::milliseconds(static_cast<int>(pts - m_lastPtsJump));
            if (diff > m_errorInterval)
            {
              diff += 1s;
              diff = std::min(diff, 6000ms);
              CLog::Log(LOGINFO,
                        "CActiveAEStream::AddData - messy timestamps, increasing interval for "
                        "measuring average error to {} ms",
                        diff.count());
              m_errorInterval = diff;
            }
          }
          m_lastPtsJump = pts;
        }
        m_lastPts = pts;
        m_currentBuffer->timestamp = pts;
        m_currentBuffer->pkt_start_offset = m_currentBuffer->pkt->nb_samples;
      }

      // A bounded PCM call may fill more than one allocation. Each fresh
      // working buffer owns a distinct slice, even after copied becomes nonzero.
      if (!copied || (!waitForBuffer && m_format.m_dataFormat != AE_FMT_RAW))
      {
        // A6_AUDIO_SUBMISSION_HANDLE
        //
        // Allocate transport identity exactly when this working buffer first
        // acquires sample ownership. Do not overwrite an existing owner if a
        // later AddData operation appends to the same buffer.
        if (m_currentBuffer->audioSubmissionGeneration == 0)
        {
          // A6_AUDIO_SUBMISSION_CLASS
          // A6_BACKEND_REVOCATION_AUTHORITY
          m_currentBuffer->audioSubmissionAuthority =
              m_audioSubmissionAuthority;
          m_currentBuffer->audioSubmissionStreamId = m_id;
          m_currentBuffer->audioSubmissionGeneration =
              m_audioSubmissionAuthority->generation.load(
                  std::memory_order_acquire);
          m_currentBuffer->audioSubmissionSequence =
              m_audioSubmissionAuthority->AllocateSequence();
          m_currentBuffer->audioSourceOrdinal =
              m_audioSubmissionAuthority->AllocateSourceOrdinal();
          m_currentBuffer->audioSubmissionClass = 1; // MEDIA

          if (extData && extData->sourceDescriptor)
          {
            m_audioSubmissionAuthority->RecordSourceDescriptor(
                m_currentBuffer->audioSubmissionStreamId,
                m_currentBuffer->audioSubmissionGeneration,
                m_currentBuffer->audioSourceOrdinal,
                *extData->sourceDescriptor);
          }

          // A6_C1_PRESENTATION_SOURCE_STAMP
          //
          // This source contract belongs to the exact submission handle.
          // A later append may never overwrite the original owner.
          m_currentBuffer->audioPresentationHasPts =
              extData && extData->hasPresentationPts;

          m_currentBuffer->audioPresentationStartPtsMs =
              m_currentBuffer->audioPresentationHasPts
                  ? extData->presentationPtsMs
                  : 0.0;

          m_currentBuffer->audioPresentationDurationMs =
              extData
                  ? extData->presentationDurationMs
                  : 0.0;

          const bool boundedPcm = !waitForBuffer && m_format.m_dataFormat != AE_FMT_RAW;
          const bool validPcmOffset =
              extData && extData->presentationSourceOffset == offset &&
              offset <= extData->presentationSourceFrames &&
              copied <= extData->presentationSourceFrames - offset;
          m_currentBuffer->audioPresentationSourceOffset =
              extData ? (boundedPcm && validPcmOffset ? offset + copied
                                                      : extData->presentationSourceOffset)
                      : 0;

          m_currentBuffer->audioPresentationSourceFrames =
              extData
                  ? extData->presentationSourceFrames
                  : 0;

          m_currentBuffer->audioPresentationOwnedFrames =
              static_cast<unsigned int>(minFrames);

          // A6.6_01A_PCM_PROVENANCE_HYGIENE
          //
          // Source-complete means that this exact working-buffer owner received
          // the complete logical source submission from offset zero.
          //
          // RAW still requires this strict whole-submission rule because
          // encoded bytes have no linear time meaning.
          //
          // Keep this whole-source witness strict for both formats. The PCM
          // slice has a separate interval qualification below.
          m_currentBuffer->audioPresentationSourceComplete =
              extData &&
              m_currentBuffer->audioPresentationSourceOffset == 0 &&
              extData->presentationSourceFrames > 0 &&
              static_cast<unsigned int>(minFrames) ==
                  extData->presentationSourceFrames;

          // A6.6_01B1_PCM_INTERVAL_PROVENANCE
          //
          // Establish an exact linear PCM presentation interval at source
          // ingress. This interval can later span several source MEDIA ordinals
          // without pretending they are one transport identity.
          if (m_format.m_dataFormat != AE_FMT_RAW)
          {
            const bool pcmIntervalSeeded =
                boundedPcm
                    ? validPcmOffset && m_currentBuffer->pkt->nb_samples == 0 &&
                          m_currentBuffer->SeedPcmPresentationIntervalFromOwnedSlice(
                              m_currentBuffer->pkt->config.sample_rate)
                    : m_currentBuffer->SeedPcmPresentationIntervalFromSubmission();

            // Temporary A6.6 runtime qualification. Keep through the first
            // source-lineage post-fix playback.
            LogAudioForensic(
                "A66PCM ingress seeded={} exact={} state={} class={} stream={} "
                "generation={} sequence={} sourceOrdinal={} "
                "pcmFirstSourceOrdinal={} pcmLastSourceOrdinal={} hasPts={} "
                "sourceComplete={} durationMs={:.6f} sourceOffset={} "
                "sourceFrames={} ownedFrames={} minFrames={} existingSamples={}",
                pcmIntervalSeeded,
                m_currentBuffer->HasExactPcmPresentationInterval(),
                static_cast<unsigned int>(m_currentBuffer->pcmPresentationIntervalState),
                static_cast<unsigned int>(m_currentBuffer->audioSubmissionClass),
                m_currentBuffer->audioSubmissionStreamId,
                m_currentBuffer->audioSubmissionGeneration,
                m_currentBuffer->audioSubmissionSequence,
                m_currentBuffer->audioSourceOrdinal,
                m_currentBuffer->pcmPresentationFirstSourceOrdinal,
                m_currentBuffer->pcmPresentationLastSourceOrdinal,
                m_currentBuffer->audioPresentationHasPts,
                m_currentBuffer->audioPresentationSourceComplete,
                m_currentBuffer->audioPresentationDurationMs,
                m_currentBuffer->audioPresentationSourceOffset,
                m_currentBuffer->audioPresentationSourceFrames,
                m_currentBuffer->audioPresentationOwnedFrames,
                minFrames,
                m_currentBuffer->pkt->nb_samples);
          }
        }
      }

      for (int i=0; i<planes; i++)
      {
        memcpy(m_currentBuffer->pkt->data[i]+start, buf[i]+bufOffset, minFrames*m_format.m_frameSize/planes);
      }
      copied += minFrames;

      if (extData && extData->hasDownmix)
        m_currentBuffer->centerMixLevel = extData->centerMixLevel;

      bool rawPktComplete = false;
      {
        std::unique_lock lock(m_statsLock);
        if (m_format.m_dataFormat != AE_FMT_RAW)
        {
          m_currentBuffer->pkt->nb_samples += minFrames;
          m_bufferedTime +=
              static_cast<float>(minFrames) / m_currentBuffer->pkt->config.sample_rate;
        }
        else
        {
          m_bufferedTime += static_cast<float>(m_format.m_streamInfo.GetDuration()) / 1000;
          m_currentBuffer->pkt->nb_samples += minFrames;
          rawPktComplete = true;
        }
      }

      if (m_currentBuffer->pkt->nb_samples == m_currentBuffer->pkt->max_nb_samples || rawPktComplete)
      {
        MsgStreamSample msgData;
        msgData.buffer = m_currentBuffer;
        msgData.stream = this;
        RemapBuffer();
        m_streamPort->SendOutMessage(CActiveAEDataProtocol::STREAMSAMPLE, &msgData, sizeof(MsgStreamSample));
        m_currentBuffer = nullptr;
      }
      continue;
    }
    else if (m_streamPort->ReceiveInMessage(&msg))
    {
      if (msg->signal == CActiveAEDataProtocol::STREAMBUFFER)
      {
        m_currentBuffer = *((CSampleBuffer**)msg->data);
        m_currentBuffer->timestamp = 0;

        // A6_AUDIO_SUBMISSION_HANDLE
        // Free buffers carry no presentation authority.
        m_currentBuffer->audioSubmissionAuthority.reset();
        m_currentBuffer->audioSubmissionStreamId = 0;
        m_currentBuffer->audioSubmissionGeneration = 0;
        m_currentBuffer->audioSubmissionSequence = 0;
        m_currentBuffer->audioSourceOrdinal = 0;
        m_currentBuffer->audioSubmissionClass = 0; // NONE

        // A6_C1_PRESENTATION_SOURCE_CLEAR
        m_currentBuffer->audioPresentationHasPts = false;
        m_currentBuffer->audioPresentationStartPtsMs = 0.0;
        m_currentBuffer->audioPresentationDurationMs = 0.0;
        m_currentBuffer->audioPresentationSourceOffset = 0;
        m_currentBuffer->audioPresentationSourceFrames = 0;
        m_currentBuffer->audioPresentationOwnedFrames = 0;
        m_currentBuffer->audioPresentationSourceComplete = false;

        m_currentBuffer->pkt->nb_samples = 0;
        m_currentBuffer->pkt->pause_burst_ms = 0;
        msg->Release();
        DecFreeBuffers();
        continue;
      }
      else
      {
        CLog::Log(LOGERROR, "CActiveAEStream::AddData - unknown signal");
        error = true;
        msg->Release();
        break;
      }
    }
    if (!waitForBuffer)
      break;

    if (!m_inMsgEvent.Wait(200ms))
      break;
  }
  // A6_BOUNDED_PARTIAL_HANDOFF
  //
  // TryAddData is a bounded ownership handoff, not a batching request.
  // Do not retain accepted PCM merely to fill the allocation-sized
  // m_currentBuffer. Publish the partial buffer immediately.
  //
  // RAW already publishes on rawPktComplete above.
  if (!waitForBuffer &&
      copied > 0 &&
      m_currentBuffer)
  {
    MsgStreamSample msgData;
    msgData.buffer = m_currentBuffer;
    msgData.stream = this;

    RemapBuffer();

    m_streamPort->SendOutMessage(
        CActiveAEDataProtocol::STREAMSAMPLE,
        &msgData,
        sizeof(MsgStreamSample));

    m_currentBuffer = nullptr;
  }

  if (error)
    return {IAEStream::DataStatus::ERROR, copied};

  if (copied == frames)
    return {IAEStream::DataStatus::ACCEPTED, copied};

  return {IAEStream::DataStatus::WOULD_BLOCK, copied};
}

double CActiveAEStream::GetDelay()
{
  AEDelayStatus status;
  m_activeAE->GetDelay(status, this);
  return status.GetDelay();
}

CAESyncInfo CActiveAEStream::GetSyncInfo()
{
  CAESyncInfo info;
  m_activeAE->GetSyncInfo(info, this);
  return info;
}

bool CActiveAEStream::IsBuffering()
{
  std::unique_lock lock(m_streamLock);
  return m_streamIsBuffering;
}

double CActiveAEStream::GetCacheTime()
{
  return static_cast<double>(m_activeAE->GetCacheTime(this));
}

double CActiveAEStream::GetCacheTotal()
{
  return static_cast<double>(m_activeAE->GetCacheTotal());
}

double CActiveAEStream::GetMaxDelay()
{
  return static_cast<double>(m_activeAE->GetMaxDelay());
}

void CActiveAEStream::Pause()
{
  m_activeAE->PauseStream(this, true);
}

void CActiveAEStream::Resume()
{
  m_activeAE->PauseStream(this, false);
}

void CActiveAEStream::Drain(bool wait)
{
  Message* msg = nullptr;
  CActiveAEStream* stream = this;

  m_streamDraining = true;
  m_streamDrained = false;

  auto lifecycleRequest = m_lifecycleRequest;

  const auto lifecycleRevoked =
      [&lifecycleRequest]
      {
        return lifecycleRequest.IsValid() &&
               lifecycleRequest.IsRevoked();
      };

  bool drainAccepted = false;

  if (lifecycleRequest.IsValid())
  {
    Message* reply = nullptr;

    const auto waitResult =
        m_streamPort->SendOutMessageSyncInterruptible(
            CActiveAEDataProtocol::DRAINSTREAM,
            &reply,
            2s,
            lifecycleRequest.Event(),
            lifecycleRevoked,
            &stream,
            sizeof(CActiveAEStream*));

    if (waitResult == Actor::SyncWaitResult::REPLIED)
    {
      drainAccepted =
          reply && reply->signal == CActiveAEDataProtocol::ACC;

      if (reply)
        reply->Release();
    }
    else if (waitResult == Actor::SyncWaitResult::INTERRUPTED)
    {
      CLog::Log(
          LOGDEBUG,
          "CActiveAEStream::Drain - lifecycle revoked before "
          "drain acknowledgement");
      return;
    }
    else
    {
      CLog::Log(
          LOGERROR,
          "CActiveAEStream::Drain - timeout waiting for drain "
          "acknowledgement");
      return;
    }
  }
  else
  {
    Message* reply = nullptr;

    if (m_streamPort->SendOutMessageSync(
            CActiveAEDataProtocol::DRAINSTREAM,
            &reply,
            2s,
            &stream,
            sizeof(CActiveAEStream*)))
    {
      drainAccepted =
          reply->signal == CActiveAEDataProtocol::ACC;

      reply->Release();
    }
  }

  if (!drainAccepted)
  {
    CLog::Log(LOGERROR, "CActiveAEStream::Drain - no acc");
    return;
  }

  /*
   * A published ACC wins the ActorProtocol reply/revoke race, but RESET
   * authority can still arrive immediately afterwards. Do not submit any
   * additional local tail once the lifecycle generation is obsolete.
   */
  if (lifecycleRevoked())
    return;

  if (m_currentBuffer)
  {
    MsgStreamSample msgData;
    msgData.buffer = m_currentBuffer;
    msgData.stream = this;

    RemapBuffer();

    m_streamPort->SendOutMessage(
        CActiveAEDataProtocol::STREAMSAMPLE,
        &msgData,
        sizeof(MsgStreamSample));

    m_currentBuffer = nullptr;
  }

  if (wait)
    Resume();

  XbmcThreads::EndTime<> timer(2000ms);

  if (lifecycleRequest.IsValid())
  {
    /*
     * Both events outlive this local EventGroup:
     *
     *   m_inMsgEvent            -> member of this stream
     *   lifecycle cancellation -> shared request state
     *
     * The group is destroyed before Drain returns.
     */
    XbmcThreads::CEventGroup activity{
        &m_inMsgEvent,
        &lifecycleRequest.Event()};

    while (!timer.IsTimePast())
    {
      if (lifecycleRevoked())
      {
        CLog::Log(
            LOGDEBUG,
            "CActiveAEStream::Drain - lifecycle revoked while "
            "waiting for physical drain");
        return;
      }

      if (m_streamPort->ReceiveInMessage(&msg))
      {
        if (msg->signal == CActiveAEDataProtocol::STREAMBUFFER)
        {
          MsgStreamSample msgData;
          msgData.stream = this;
          msgData.buffer =
              *reinterpret_cast<CSampleBuffer**>(msg->data);

          msg->Reply(
              CActiveAEDataProtocol::STREAMSAMPLE,
              &msgData,
              sizeof(MsgStreamSample));

          DecFreeBuffers();
          continue;
        }

        if (msg->signal == CActiveAEDataProtocol::STREAMDRAINED)
        {
          msg->Release();
          return;
        }
      }
      else if (!wait)
      {
        return;
      }

      // Wake edge is not authority. The generation predicate above is.
      activity.wait(timer.GetTimeLeft());
    }
  }
  else
  {
    // Compatibility path for non-qualified streams.
    while (!timer.IsTimePast())
    {
      if (m_streamPort->ReceiveInMessage(&msg))
      {
        if (msg->signal == CActiveAEDataProtocol::STREAMBUFFER)
        {
          MsgStreamSample msgData;
          msgData.stream = this;
          msgData.buffer =
              *reinterpret_cast<CSampleBuffer**>(msg->data);

          msg->Reply(
              CActiveAEDataProtocol::STREAMSAMPLE,
              &msgData,
              sizeof(MsgStreamSample));

          DecFreeBuffers();
          continue;
        }

        if (msg->signal == CActiveAEDataProtocol::STREAMDRAINED)
        {
          msg->Release();
          return;
        }
      }
      else if (!wait)
      {
        return;
      }

      m_inMsgEvent.Wait(timer.GetTimeLeft());
    }
  }

  CLog::Log(LOGERROR, "CActiveAEStream::Drain - timeout out");
}

bool CActiveAEStream::IsDraining()
{
  std::unique_lock lock(m_streamLock);
  return m_streamDraining;
}

bool CActiveAEStream::IsDrained()
{
  std::unique_lock lock(m_streamLock);
  return m_streamDrained;
}

void CActiveAEStream::Flush()
{
  if (!m_streamIsFlushed)
  {
    m_currentBuffer = NULL;
    m_leftoverBytes = 0;
    m_activeAE->FlushStream(this);
    m_streamIsFlushed = true;
  }
  NotifyDataReadiness();
}

float CActiveAEStream::GetAmplification()
{
  return m_streamAmplify;
}

void CActiveAEStream::SetAmplification(float amplify)
{
  m_streamAmplify = amplify;
  m_activeAE->SetStreamAmplification(this, m_streamAmplify);
}

float CActiveAEStream::GetReplayGain()
{
  return m_streamRgain;
}

void CActiveAEStream::SetReplayGain(float factor)
{
  m_streamRgain = std::max( 0.0f, factor);
  m_activeAE->SetStreamReplaygain(this, m_streamRgain);
}

float CActiveAEStream::GetVolume()
{
  return m_streamVolume;
}

void CActiveAEStream::SetVolume(float volume)
{
  m_streamVolume = std::max( 0.0f, std::min(1.0f, volume));
  m_activeAE->SetStreamVolume(this, m_streamVolume);
}

double CActiveAEStream::GetResampleRatio()
{
  return m_streamResampleRatio;
}

void CActiveAEStream::SetResampleRatio(double ratio)
{
  if (ratio != m_streamResampleRatio)
    m_activeAE->SetStreamResampleRatio(this, ratio);
  m_streamResampleRatio = ratio;
}

void CActiveAEStream::SetResampleMode(int mode)
{
  if (mode != m_streamResampleMode)
    m_activeAE->SetStreamResampleMode(this, mode);
  m_streamResampleMode = mode;
}

void CActiveAEStream::SetFFmpegInfo(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type)
{
  m_activeAE->SetStreamFFmpegInfo(this, profile, matrix_encoding, audio_service_type);
}

void CActiveAEStream::FadeVolume(float from, float target, unsigned int time)
{
  if (time == 0 || (m_format.m_dataFormat == AE_FMT_RAW))
    return;

  m_streamFading = true;
  m_activeAE->SetStreamFade(this, from, target, time);
}

bool CActiveAEStream::IsFading()
{
  std::unique_lock lock(m_streamLock);
  return m_streamFading;
}

unsigned int CActiveAEStream::GetFrameSize() const
{
  return m_format.m_frameSize;
}

unsigned int CActiveAEStream::GetChannelCount() const
{
  return m_format.m_channelLayout.Count();
}

unsigned int CActiveAEStream::GetSampleRate() const
{
  return m_format.m_sampleRate;
}

enum AEDataFormat CActiveAEStream::GetDataFormat() const
{
  return m_format.m_dataFormat;
}

void CActiveAEStream::RegisterAudioCallback(IAudioCallback* pCallback)
{
}

void CActiveAEStream::UnRegisterAudioCallback()
{
}

void CActiveAEStream::RegisterSlave(IAEStream *slave)
{
  std::unique_lock lock(m_streamLock);
  m_streamSlave = slave;
}

//------------------------------------------------------------------------------
// CActiveAEStreamBuffers
//------------------------------------------------------------------------------

CActiveAEStreamBuffers::CActiveAEStreamBuffers(const AEAudioFormat& inputFormat,
                                               const AEAudioFormat& outputFormat,
                                               AEQuality quality)
  : m_inputFormat(inputFormat),
    m_resampleBuffers(
        std::make_unique<CActiveAEBufferPoolResample>(inputFormat, outputFormat, quality)),
    m_atempoBuffers(std::make_unique<CActiveAEBufferPoolAtempo>(outputFormat))
{
}

CActiveAEStreamBuffers::~CActiveAEStreamBuffers()
{
}

bool CActiveAEStreamBuffers::HasInputLevel(int level)
{
  if ((m_inputSamples.size() + m_resampleBuffers->m_inputSamples.size()) >
      (m_resampleBuffers->m_allSamples.size() * level / 100))
    return true;
  else
    return false;
}

bool CActiveAEStreamBuffers::Create(
    unsigned int totaltime, bool remap, bool upmix, bool normalize, float sublevel)
{
  if (!m_resampleBuffers->Create(totaltime, remap, upmix, normalize, sublevel))
    return false;

  if (!m_atempoBuffers->Create(totaltime))
    return false;

  return true;
}

void CActiveAEStreamBuffers::SetExtraData(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type)
{
  /*! @todo Implement set dsp config with new AudioDSP buffer implementation */
}

bool CActiveAEStreamBuffers::ProcessBuffers()
{
  bool busy = false;
  CSampleBuffer *buf;

  while (!m_inputSamples.empty())
  {
    buf = m_inputSamples.front();
    m_inputSamples.pop_front();
    // A6.6_R1C_STREAM_PROCESS_DIAG
    LogA66ProcessBoundary("resample-in", *buf, g_a66ProcessDiagResampleIn);
    m_resampleBuffers->m_inputSamples.push_back(buf);
    busy = true;
  }

  busy |= m_resampleBuffers->ResampleBuffers();

  while (!m_resampleBuffers->m_outputSamples.empty())
  {
    buf = m_resampleBuffers->m_outputSamples.front();
    m_resampleBuffers->m_outputSamples.pop_front();
    // A6.6_R1C_STREAM_PROCESS_DIAG
    LogA66ProcessBoundary("resample-out", *buf, g_a66ProcessDiagResampleOut);
    m_atempoBuffers->m_inputSamples.push_back(buf);
    busy = true;
  }

  busy |= m_atempoBuffers->ProcessBuffers();

  while (!m_atempoBuffers->m_outputSamples.empty())
  {
    buf = m_atempoBuffers->m_outputSamples.front();
    m_atempoBuffers->m_outputSamples.pop_front();
    // A6.6_R1C_STREAM_PROCESS_DIAG
    LogA66ProcessBoundary("atempo-out", *buf, g_a66ProcessDiagAtempoOut);
    m_outputSamples.push_back(buf);
    busy = true;
  }

  return busy;
}

void CActiveAEStreamBuffers::ConfigureResampler(bool normalizelevels,
                                                bool stereoupmix,
                                                AEQuality quality,
                                                float sublevel)
{
  m_resampleBuffers->ConfigureResampler(normalizelevels, stereoupmix, quality, sublevel);
}

float CActiveAEStreamBuffers::GetDelay()
{
  float delay = 0;

  for (auto &buf : m_inputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  delay += m_resampleBuffers->GetDelay();
  delay += m_atempoBuffers->GetDelay();

  for (auto &buf : m_outputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  return delay;
}

void CActiveAEStreamBuffers::Flush()
{
  m_resampleBuffers->Flush();
  m_atempoBuffers->Flush();

  while (!m_inputSamples.empty())
  {
    m_inputSamples.front()->Return();
    m_inputSamples.pop_front();
  }
  while (!m_outputSamples.empty())
  {
    m_outputSamples.front()->Return();
    m_outputSamples.pop_front();
  }
}

void CActiveAEStreamBuffers::SetDrain(bool drain)
{
  m_resampleBuffers->SetDrain(drain);
  m_atempoBuffers->SetDrain(drain);
}

bool CActiveAEStreamBuffers::IsDrained()
{
  if (m_resampleBuffers->m_inputSamples.empty() &&
      m_resampleBuffers->m_outputSamples.empty() &&
      m_atempoBuffers->m_inputSamples.empty() &&
      m_atempoBuffers->m_outputSamples.empty() &&
      m_inputSamples.empty() &&
      m_outputSamples.empty())
    return true;
  else
    return false;
}

void CActiveAEStreamBuffers::SetRR(double rr, double atempoThreshold)
{
  if (fabs(rr - 1.0) < atempoThreshold)
  {
    m_resampleBuffers->SetRR(rr);
    m_atempoBuffers->SetTempo(1.0);
  }
  else
  {
    m_resampleBuffers->SetRR(1.0);
    m_atempoBuffers->SetTempo(1.0/rr);
  }
}

double CActiveAEStreamBuffers::GetRR()
{
  double tempo = m_resampleBuffers->GetRR();
  tempo /= static_cast<double>(m_atempoBuffers->GetTempo());
  return tempo;
}

void CActiveAEStreamBuffers::FillBuffer()
{
  m_resampleBuffers->FillBuffer();
  m_atempoBuffers->FillBuffer();
}

bool CActiveAEStreamBuffers::DoesNormalize()
{
  return m_resampleBuffers->DoesNormalize();
}

void CActiveAEStreamBuffers::ForceResampler(bool force)
{
  m_resampleBuffers->ForceResampler(force);
}

std::unique_ptr<CActiveAEBufferPool> CActiveAEStreamBuffers::GetResampleBuffers()
{
  return std::move(m_resampleBuffers);
}

std::unique_ptr<CActiveAEBufferPool> CActiveAEStreamBuffers::GetAtempoBuffers()
{
  return std::move(m_atempoBuffers);
}

bool CActiveAEStreamBuffers::HasWork()
{
  if (!m_inputSamples.empty())
    return true;
  if (!m_outputSamples.empty())
    return true;
  if (!m_resampleBuffers->m_inputSamples.empty())
    return true;
  if (!m_resampleBuffers->m_outputSamples.empty())
    return true;
  if (!m_atempoBuffers->m_inputSamples.empty())
    return true;
  if (!m_atempoBuffers->m_outputSamples.empty())
    return true;

  return false;
}

bool CActiveAEStreamBuffers::IsAtempoActive() const
{
  return m_atempoBuffers && m_atempoBuffers->GetTempo() != 1.0f;
}

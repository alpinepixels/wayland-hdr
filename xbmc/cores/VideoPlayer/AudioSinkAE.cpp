/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AudioSinkAE.h"

#include "DVDClock.h"
#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioDiagnostics.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "utils/FlightRecorder.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <mutex>
#include <bit>
#include <utility>

extern "C"
{
#include <libavcodec/defs.h>
}

using namespace std::chrono_literals;

CAudioSinkAE::CAudioSinkAE(CDVDClock *clock) : m_pClock(clock)
{
  m_bPassthrough = false;
  m_iBitsPerSample = 0;
  m_sampleRate = 0;
  m_bPaused = true;
  m_playingPts = DVD_NOPTS_VALUE; //silence coverity uninitialized warning, is set elsewhere
  m_timeOfPts = 0.0; //silence coverity uninitialized warning, is set elsewhere
  m_syncError = 0.0;
  m_syncErrorTime = 0;
}

CAudioSinkAE::~CAudioSinkAE()
{
  std::unique_lock lock(m_critSection);
}

bool CAudioSinkAE::Create(const DVDAudioFrame &audioframe, AVCodecID codec, bool needresampler)
{
  CLog::Log(LOGINFO, "Creating audio stream (codec: {}, channels: {}, sample rate: {}, {})",
            avcodec_get_name(codec), audioframe.format.m_channelLayout.Count(),
            audioframe.format.m_sampleRate,
            audioframe.passthrough ? "pass-through" : "no pass-through");

  // if passthrough isset do something else
  std::unique_lock lock(m_critSection);
  unsigned int options = needresampler && !audioframe.passthrough ? AESTREAM_FORCE_RESAMPLE : 0;
  options |= AESTREAM_PAUSED;

  // Capture authority BEFORE entering the still-legacy NEWSTREAM wait.
  // A4.2b2 will make creation itself revocable. Capturing now prevents an
  // abort during MakeStream from rebasing the resulting stream onto a newer
  // lifecycle generation.
  const AEStreamLifecycleRequest lifecycleRequest =
      m_lifecycleAuthority.BeginRequest();

  AEAudioFormat format = audioframe.format;
  m_pAudioStream =
      CServiceBroker::GetActiveAE()->MakeStreamWithLifecycle(
          format,
          options,
          this,
          lifecycleRequest);
  if (!m_pAudioStream)
    return false;

  /*
   * Final ownership boundary before the new physical stream becomes current
   * in CAudioSinkAE.
   */
  if (lifecycleRequest.IsRevoked())
  {
    m_pAudioStream.reset();

    return false;
  }

  m_pAudioStream->SetLifecycleRequest(
      lifecycleRequest);

  m_dataFormat = audioframe.format.m_dataFormat;
  m_sampleRate = audioframe.format.m_sampleRate;
  m_iBitsPerSample = audioframe.bits_per_sample;
  m_bPassthrough = audioframe.passthrough;
  m_channelLayout = audioframe.format.m_channelLayout;
  m_dataType = audioframe.format.m_streamInfo.m_type;

  return true;
}

void CAudioSinkAE::Destroy(bool finish)
{
  std::unique_lock lock(m_critSection);

  if (m_pAudioStream)
  {
    m_pAudioStream.get_deleter().setFinish(finish);
    m_pAudioStream.reset();
  }

  m_pAudioStream = NULL;
  m_sampleRate = 0;
  m_iBitsPerSample = 0;
  m_bPassthrough = false;
  m_bPaused = true;
  m_playingPts = DVD_NOPTS_VALUE;
}

AudioTransportResult CAudioSinkAE::SubmitPackets(
    const DVDAudioFrame& audioframe,
    const CPlaybackOutputAdmission::Admission& outputAdmission,
    AudioTransportWaitState* waitState,
    std::shared_ptr<const KODI::AUDIO::AudioSourceDescriptor> sourceDescriptor)
{
  if (waitState)
    waitState->Reset();

  const auto cancellationGeneration =
      m_transportCancellation.Capture();

  std::unique_lock lock(m_critSection);

  if (!m_pAudioStream)
    return {AudioTransportStatus::SINK_UNAVAILABLE, 0};

  const auto outputCancelled = [&]() noexcept
  {
    return !outputAdmission ||
           m_transportCancellation.IsCancelled(cancellationGeneration);
  };

  if (outputCancelled())
    return {AudioTransportStatus::REVOKED, 0};

  /*
   * Keep sync observation outside the transport disposition itself, but do
   * not commit newly observed sync state after playback authority is gone.
   */
  CAESyncInfo info = m_pAudioStream->GetSyncInfo();

  if (outputCancelled())
    return {AudioTransportStatus::REVOKED, 0};

  if (info.state == CAESyncInfo::SYNC_INSYNC)
  {
    unsigned int newTime = info.errortime;

    if (newTime != m_syncErrorTime)
    {
      m_syncErrorTime = info.errortime;
      m_syncError = info.error / 1000 * DVD_TIME_BASE;
      m_resampleRatio = info.rr;
    }
  }
  else
  {
    m_syncErrorTime = 0;
    m_syncError = 0.0;
  }

  const unsigned int requested =
      audioframe.nb_frames - audioframe.framesOut;

  if (requested == 0)
    return {AudioTransportStatus::ACCEPTED, 0};

  IAEStream::ExtData ext;

  if (audioframe.framesOut == 0)
    ext.pts = audioframe.pts / DVD_TIME_BASE * 1000;

  // A6_C1_PRESENTATION_SOURCE_HANDOFF
  //
  // hasTimestamp distinguishes a real codec/demux timeline anchor from
  // VideoPlayer's synthesized m_audioClock fallback.
  //
  // Carry the original logical frame geometry on every bounded attempt.
  // For RAW passthrough nb_frames/framesOut are encoded-byte ownership
  // units; their ratio is NEVER used as presentation time.
  ext.hasPresentationPts = audioframe.hasTimestamp;

  if (ext.hasPresentationPts)
    ext.presentationPtsMs =
        audioframe.pts / DVD_TIME_BASE * 1000.0;

  ext.presentationDurationMs =
      audioframe.duration / DVD_TIME_BASE * 1000.0;

  ext.presentationSourceOffset =
      audioframe.framesOut;

  ext.presentationSourceFrames =
      audioframe.nb_frames;

  ext.sourceDescriptor =
      std::move(sourceDescriptor);

  if (audioframe.hasDownmix)
  {
    ext.hasDownmix = true;
    ext.centerMixLevel = audioframe.centerMixLevel;
  }

  /*
   * Bullet-train boundary:
   *
   * exactly one non-waiting ActiveAE submission attempt.
   *
   * TryAddData may consume buffers that are already available, but it may
   * not wait for a future STREAMBUFFER notification.
   */
  const auto readiness =
      m_pAudioStream->GetDataReadiness();

  const IAEStream::DataResult aeResult =
      m_pAudioStream->TryAddData(
          audioframe.data,
          audioframe.framesOut,
          requested,
          &ext);

  const bool cancelled = outputCancelled();

  AudioTransportResult result =
      ClassifyAudioTransportResult(
          cancelled,
          requested,
          aeResult);

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::AUDIO_CLOCK,
      result.status == AudioTransportStatus::ACCEPTED ||
              result.status == AudioTransportStatus::PARTIAL
          ? KODI::UTILS::FlightEvent::SUBMIT
          : result.status == AudioTransportStatus::WOULD_BLOCK
                ? KODI::UTILS::FlightEvent::DEFER
                : result.status == AudioTransportStatus::REVOKED
                      ? KODI::UTILS::FlightEvent::REVOKE
                      : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result.status),
      static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_ACTIVEAE_SUBMISSION),
      {audioframe.packetIdentity.timelineGeneration,
       audioframe.packetIdentity.packetSequence,
       audioframe.nb_frames, audioframe.framesOut, requested,
       result.acceptedFrames, static_cast<uint64_t>(aeResult.status),
       static_cast<uint64_t>(static_cast<bool>(readiness)),
       std::bit_cast<uint64_t>(static_cast<double>(audioframe.pts)),
       static_cast<uint64_t>(audioframe.passthrough),
       static_cast<uint64_t>(audioframe.hasTimestamp), cancellationGeneration});

  if ((result.status == AudioTransportStatus::PARTIAL ||
       result.status == AudioTransportStatus::WOULD_BLOCK) &&
      !readiness)
  {
    CLog::Log(
        LOGERROR,
        "AUDIOTRANSPORT sequence={} generation={} status={} "
        "action=contain reason=missing-readiness",
        audioframe.packetIdentity.packetSequence,
        audioframe.packetIdentity.timelineGeneration,
        AudioTransportStatusName(result.status));

    result.status = AudioTransportStatus::ERROR;
  }

  if (waitState &&
      (result.status == AudioTransportStatus::PARTIAL ||
       result.status == AudioTransportStatus::WOULD_BLOCK))
  {
    waitState->readiness = readiness;
    waitState->readinessGeneration =
        aeResult.readinessGeneration;
    waitState->cancellationGeneration =
        cancellationGeneration;
  }

  ActiveAE::LogAudioForensic(
      "AUDIOTRANSPORT sequence={} generation={} requested={} accepted={} "
      "status={} aeStatus={} framesOut={} passthrough={} delay={:f} cache={:f}",
      audioframe.packetIdentity.packetSequence,
      audioframe.packetIdentity.timelineGeneration,
      requested,
      result.acceptedFrames,
      AudioTransportStatusName(result.status),
      static_cast<int>(aeResult.status),
      audioframe.framesOut,
      audioframe.passthrough,
      m_pAudioStream->GetDelay(),
      m_pAudioStream->GetCacheTime());

  /*
   * Physical handoff already performed by TryAddData is real.
   *
   * Do not advance sink-local logical timing if authority was revoked before
   * the result returned to VideoPlayer.
   */
  if (result.acceptedFrames > 0 &&
      result.status != AudioTransportStatus::REVOKED)
  {
    const unsigned int cumulativeAccepted =
        audioframe.framesOut +
        result.acceptedFrames;

    const double acceptedDuration =
        audioframe.duration *
        static_cast<double>(cumulativeAccepted) /
        audioframe.nb_frames;

    m_playingPts =
        audioframe.pts +
        acceptedDuration -
        GetDelay();

    m_timeOfPts =
        m_pClock->GetAbsoluteClock();
  }

  return result;
}

void CAudioSinkAE::DrainForPlaybackBoundary()
{
  std::unique_lock lock(m_critSection);

  if (m_pAudioStream)
    m_pAudioStream->Drain(true);
}

void CAudioSinkAE::SetVolume(float volume)
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->SetVolume(volume);
}

void CAudioSinkAE::SetDynamicRangeCompression(long drc)
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->SetAmplification(powf(10.0f, (float)drc / 2000.0f));
}

void CAudioSinkAE::Pause()
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->Pause();
  CLog::Log(LOGDEBUG,"CDVDAudio::Pause - pausing audio stream");
  m_playingPts = DVD_NOPTS_VALUE;
}

void CAudioSinkAE::Resume()
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->Resume();
  CLog::Log(LOGDEBUG,"CDVDAudio::Resume - resume audio stream");
}

double CAudioSinkAE::GetDelay()
{
  std::unique_lock lock(m_critSection);

  double delay = 0.3;
  if(m_pAudioStream)
    delay = m_pAudioStream->GetDelay();

  return delay * DVD_TIME_BASE;
}

void CAudioSinkAE::Reset()
{
  // Reset revokes any writer/readiness ticket belonging to the previous
  // transport generation before dropping lower buffered audio.
  AbortOutput();

  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
  {
    m_pAudioStream->Flush();
    CLog::Log(LOGDEBUG, "CDVDAudio::Reset - reset audio stream");
  }

  m_playingPts = DVD_NOPTS_VALUE;
  m_syncError = 0.0;
  m_syncErrorTime = 0;
}

void CAudioSinkAE::AbortAddPackets()
{
  m_transportCancellation.Cancel();
}

void CAudioSinkAE::AbortOutput()
{
  // Both revocations are independent of m_critSection. A control thread can
  // therefore interrupt lifecycle work even while the audio worker owns the
  // sink lock.
  AbortAddPackets();
  m_lifecycleAuthority.Revoke();
}

bool CAudioSinkAE::IsValidFormat(const DVDAudioFrame &audioframe)
{
  if (!m_pAudioStream)
    return false;

  if (audioframe.passthrough != m_bPassthrough)
    return false;

  if (m_dataFormat != audioframe.format.m_dataFormat ||
      m_sampleRate != audioframe.format.m_sampleRate ||
      m_iBitsPerSample != audioframe.bits_per_sample ||
      m_channelLayout != audioframe.format.m_channelLayout)
    return false;

  if (m_bPassthrough &&
      m_dataType != audioframe.format.m_streamInfo.m_type)
    return false;

  return true;
}

double CAudioSinkAE::GetCacheTime()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;

  return m_pAudioStream->GetCacheTime();
}

double CAudioSinkAE::GetCacheTotal()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;
  return m_pAudioStream->GetCacheTotal();
}

double CAudioSinkAE::GetMaxDelay()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;
  return m_pAudioStream->GetMaxDelay();
}

double CAudioSinkAE::GetPlayingPts()
{
  if (m_playingPts == DVD_NOPTS_VALUE)
    return 0.0;

  double now = m_pClock->GetAbsoluteClock();
  double diff = now - m_timeOfPts;
  double cache = GetCacheTime();
  double played = 0.0;

  if (diff < cache)
    played = diff;
  else
    played = cache;

  m_timeOfPts = now;
  m_playingPts += played;
  return m_playingPts;
}

double CAudioSinkAE::GetSyncError()
{
  return m_syncError;
}

void CAudioSinkAE::SetSyncErrorCorrection(double correction)
{
  m_syncError += correction;
}

double CAudioSinkAE::GetResampleRatio()
{
  return m_resampleRatio;
}

void CAudioSinkAE::SetResampleMode(int mode)
{
  std::unique_lock lock(m_critSection);
  if(m_pAudioStream)
  {
    m_pAudioStream->SetResampleMode(mode);
  }
}

double CAudioSinkAE::GetClock()
{
  if (m_pClock)
    return m_pClock->GetClockWithVsyncAdjust() / DVD_TIME_BASE * 1000;
  else
    return 0.0;
}

double CAudioSinkAE::GetClockSpeed()
{
  if (m_pClock)
    return m_pClock->GetClockSpeed();
  else
    return 1.0;
}

std::uint64_t CAudioSinkAE::GetClockTimelineGeneration() const
{
  return m_pClock ? m_pClock->GetTimelineGeneration() : 0;
}

CAEStreamInfo::DataType CAudioSinkAE::GetPassthroughStreamType(AVCodecID codecId,
                                                               int samplerate,
                                                               int profile,
                                                               AERawCapability* capability)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_sampleRate = samplerate;
  format.m_streamInfo.m_type = CAEStreamInfo::DataType::STREAM_TYPE_NULL;
  switch (codecId)
  {
    case AV_CODEC_ID_AC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_EAC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_DTS:
      if (profile == AV_PROFILE_DTS_HD_HRA)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
      else if (profile == AV_PROFILE_DTS_HD_MA || profile == AV_PROFILE_DTS_HD_MA_X ||
               profile == AV_PROFILE_DTS_HD_MA_X_IMAX)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
      else
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_TRUEHD:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    default:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_NULL;
  }

  AERawCapability rawCapability = CServiceBroker::GetActiveAE()->GetRawCapability(format);
  if (capability)
    *capability = rawCapability;

  if (rawCapability.state == AERawCapabilityState::NON_CURRENT)
    return CAEStreamInfo::DataType::STREAM_TYPE_NULL;

  bool supports = rawCapability.state == AERawCapabilityState::CURRENT_SUPPORTED;

  if (!supports && codecId == AV_CODEC_ID_DTS &&
      format.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_DTSHD_CORE &&
      CServiceBroker::GetActiveAE()->UsesDtsCoreFallback())
  {
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
    rawCapability = CServiceBroker::GetActiveAE()->GetRawCapability(format);
    if (capability)
      *capability = rawCapability;
    if (rawCapability.state == AERawCapabilityState::NON_CURRENT)
      return CAEStreamInfo::DataType::STREAM_TYPE_NULL;
    supports = rawCapability.state == AERawCapabilityState::CURRENT_SUPPORTED;
  }

  if (supports)
    return format.m_streamInfo.m_type;
  else
    return CAEStreamInfo::DataType::STREAM_TYPE_NULL;
}

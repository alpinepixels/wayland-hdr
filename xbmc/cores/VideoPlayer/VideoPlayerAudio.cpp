/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerAudio.h"

#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/AudioDiagnostics.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AudioSourceDescriptor.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FlightRecorder.h"
#include "utils/MathUtils.h"
#include "utils/log.h"

#include <bit>
#include <cstdint>
#include <memory>
#include <mutex>

#ifdef TARGET_RASPBERRY_PI
#include "platform/linux/RBP.h"
#endif

#include <iomanip>
#include <math.h>
#include <sstream>

using namespace std::chrono_literals;

namespace
{
std::shared_ptr<const KODI::AUDIO::AudioSourceDescriptor> MakeAudioSourceDescriptor(
    const CDVDStreamInfo& streamInfo)
{
  if (streamInfo.demuxerId < 0 || streamInfo.uniqueId <= 0 || streamInfo.codec == AV_CODEC_ID_NONE)
    return {};

  auto descriptor = std::make_shared<KODI::AUDIO::AudioSourceDescriptor>();
  descriptor->selectedStream = {static_cast<std::int64_t>(streamInfo.demuxerId),
                                static_cast<std::int64_t>(streamInfo.uniqueId)};
  descriptor->codec = static_cast<std::int32_t>(streamInfo.codec);

  if (streamInfo.profile != AV_PROFILE_UNKNOWN)
    descriptor->profile = streamInfo.profile;
  if (streamInfo.channels > 0)
    descriptor->channels = streamInfo.channels;
  if (streamInfo.channellayout != 0)
    descriptor->channelLayout = streamInfo.channellayout;
  if (streamInfo.samplerate > 0)
    descriptor->sampleRate = streamInfo.samplerate;
  if (streamInfo.bitspersample > 0)
    descriptor->bitDepth = streamInfo.bitspersample;
  if (streamInfo.bitrate > 0)
    descriptor->bitrate = streamInfo.bitrate;

  return descriptor;
}
} // unnamed namespace

class CDVDMsgAudioCodecChange : public CDVDMsg
{
public:
  CDVDMsgAudioCodecChange(const CDVDStreamInfo& hints, std::unique_ptr<CDVDAudioCodec> codec)
    : CDVDMsg(GENERAL_STREAMCHANGE),
      m_codec(std::move(codec)),
      m_hints(hints)
  {
  }
  ~CDVDMsgAudioCodecChange() override = default;

  std::unique_ptr<CDVDAudioCodec> m_codec;
  CDVDStreamInfo m_hints;
};

CVideoPlayerAudio::CVideoPlayerAudio(CDVDClock* pClock,
                                     CDVDMessageQueue& parent,
                                     CProcessInfo& processInfo,
                                     double messageQueueTimeSize,
                                     CPlaybackOutputAdmission& outputAdmission)
  : CThread("VideoPlayerAudio"),
    IDVDStreamPlayerAudio(processInfo),
    m_messageQueue("audio"),
    m_messageParent(parent),
    m_outputAdmission(outputAdmission),
    m_audioSink(pClock)
{
  m_pClock = pClock;
  m_audioClock = 0;
  m_speed = DVD_PLAYSPEED_NORMAL;
  m_stalled = true;
  m_paused = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_synctype = SYNC_DISCON;
  m_prevsynctype = -1;
  m_prevskipped = false;
  m_maxspeedadjust = 0.0;

  // allows max bitrate of 18 Mbit/s (TrueHD max peak) during m_messageQueueTimeSize seconds
  m_messageQueue.SetMaxDataSize(18 * messageQueueTimeSize / 8 * 1024 * 1024);
  m_messageQueue.SetMaxTimeSize(messageQueueTimeSize);

  m_disconAdjustTimeMs = processInfo.GetMaxPassthroughOffSyncDuration();
}

CVideoPlayerAudio::~CVideoPlayerAudio()
{
  StopThread();

  // close the stream, and don't wait for the audio to be finished
  // CloseStream(true);
}

bool CVideoPlayerAudio::OpenStream(CDVDStreamInfo hints)
{
  CLog::Log(LOGINFO, "Finding audio codec for: {}", hints.codec);
  bool allowpassthrough = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  if (m_processInfo.IsRealtimeStream())
    allowpassthrough = false;

  CAEStreamInfo::DataType streamType =
      m_audioSink.GetPassthroughStreamType(hints.codec, hints.samplerate, hints.profile);
  std::unique_ptr<CDVDAudioCodec> codec = CDVDFactoryCodec::CreateAudioCodec(
      hints, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);

  if (codec)
  {
    CLog::Log(
        LOGWARNING, "AUDIOCODEC selected name={} passthrough={} streamType={} allowPassthrough={}",
        codec->GetName(), codec->NeedPassthrough(), static_cast<int>(streamType), allowpassthrough);
  }

  if (!codec)
  {
    CLog::Log(LOGERROR, "Unsupported audio codec");
    return false;
  }

  if (m_messageQueue.IsInited())
    m_messageQueue.Put(std::make_shared<CDVDMsgAudioCodecChange>(hints, std::move(codec)), 0);
  else
  {
    OpenStream(hints, std::move(codec));
    m_messageQueue.Init();
    CLog::Log(LOGINFO, "Creating audio thread");
    Create();
  }
  return true;
}

void CVideoPlayerAudio::OpenStream(CDVDStreamInfo& hints, std::unique_ptr<CDVDAudioCodec> codec)
{
  m_pAudioCodec = std::move(codec);
  m_pendingAudioOutputReevaluationGeneration.reset();
  ResetAudioFrameAdmissionDiagnostics();

  m_processInfo.ResetAudioCodecInfo();

  /* store our stream hints */
  m_streaminfo = hints;

  /* update codec information from what codec gave out, if any */
  int channelsFromCodec = m_pAudioCodec->GetFormat().m_channelLayout.Count();
  int samplerateFromCodec = m_pAudioCodec->GetFormat().m_sampleRate;

  if (channelsFromCodec > 0)
    m_streaminfo.channels = channelsFromCodec;
  if (samplerateFromCodec > 0)
    m_streaminfo.samplerate = samplerateFromCodec;

  /* check if we only just got sample rate, in which case the previous call
   * to CreateAudioCodec() couldn't have started passthrough */
  if (hints.samplerate != m_streaminfo.samplerate)
    SwitchCodecIfNeeded();

  m_audioClock = 0;
  m_stalled = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0;

  m_prevsynctype = -1;
  m_synctype = SYNC_DISCON;
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK))
    m_synctype = SYNC_RESAMPLE;
  else if (m_processInfo.IsRealtimeStream())
    m_synctype = SYNC_RESAMPLE;

  if (m_synctype == SYNC_DISCON)
    CLog::LogF(LOGINFO, "Allowing max Out-Of-Sync Value of {} ms", m_disconAdjustTimeMs);

  m_prevskipped = false;

  m_maxspeedadjust = 5.0;

  m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
}

void CVideoPlayerAudio::CloseStream(bool bWaitForBuffers)
{
  bool bWait = bWaitForBuffers && m_speed > 0 && !CServiceBroker::GetActiveAE()->IsSuspended();

  if (!bWait)
    AbortOutput();

  // wait until buffers are empty
  if (bWait)
    m_messageQueue.WaitUntilEmpty();

  // send abort message to the audio queue
  m_messageQueue.Abort();

  CLog::Log(LOGINFO, "Waiting for audio thread to exit");

  // shut down the adio_decode thread and wait for it
  StopThread(); // will set this->m_bStop to true

  // destroy audio device
  CLog::Log(LOGINFO, "Closing audio device");
  if (bWait)
  {
    /*
     * Deliberate playback-boundary drain.
     *
     * Natural EOF and explicit next-stream boundaries may request that
     * already-authorized tail audio finish before the stream is destroyed.
     * Terminal CloseFile/Stop forces bWait=false before reaching here.
     */
    m_bStop = false;
    m_audioSink.DrainForPlaybackBoundary();
    m_bStop = true;
  }
  else
  {
    // RESET: old buffered output is no longer authoritative.
    m_audioSink.Reset();
  }

  m_audioSink.Destroy(true);

  // uninit queue
  m_messageQueue.End();

  CLog::Log(LOGINFO, "Deleting audio codec");
  if (m_pAudioCodec)
  {
    m_pAudioCodec->Dispose();
    m_pAudioCodec.reset();
  }
}

void CVideoPlayerAudio::OnStartup()
{
}

void CVideoPlayerAudio::UpdatePlayerInfo()
{
  std::ostringstream s;
  s << "aq:" << std::setw(2) << std::min(99, m_messageQueue.GetLevel());
  s << "% " << std::fixed << std::setprecision(3) << m_messageQueue.GetTimeSize();
  s << "s, Kb/s:" << std::fixed << std::setprecision(2) << m_audioStats.GetBitrate() / 1024.0;

  // print a/v discontinuity adjustments counter when audio is not resampled (passthrough mode)
  if (m_synctype == SYNC_DISCON)
    s << ", a/v corrections (" << m_disconAdjustTimeMs << "ms): " << m_disconAdjustCounter;

  //print the inverse of the resample ratio, since that makes more sense
  //if the resample ratio is 0.5, then we're playing twice as fast
  else if (m_synctype == SYNC_RESAMPLE)
    s << ", rr:" << std::fixed << std::setprecision(5) << 1.0 / m_audioSink.GetResampleRatio();

  SInfo info;
  info.info = s.str();
  info.pts = m_audioSink.GetPlayingPts();
  info.passthrough = m_pAudioCodec && m_pAudioCodec->NeedPassthrough();

  {
    std::unique_lock lock(m_info_section);
    m_info = info;
  }

  m_processInfo.SetAudioLiveBitRate(m_audioStats.GetBitrate());
  m_processInfo.SetAudioQueueLevel(std::min(99, m_messageQueue.GetLevel()));
  m_processInfo.SetAudioQueueDataLevel(std::min(99, m_messageQueue.GetLevel(true)));
}

void CVideoPlayerAudio::Process()
{
  CLog::Log(LOGINFO, "running thread: CVideoPlayerAudio::Process()");

  DVDAudioFrame audioframe;
  audioframe.nb_frames = 0;
  audioframe.framesOut = 0;
  audioframe.ResetPacketIdentity();
  m_audioStats.Start();
  m_disconAdjustCounter = 0;

  bool onlyPrioMsgs = false;
  AudioTransportWaitState transportWaitState;

  const auto discardPendingTransportFrame = [&audioframe, &transportWaitState]()
  {
    audioframe.nb_frames = 0;
    audioframe.framesOut = 0;
    audioframe.ResetPacketIdentity();
    transportWaitState.Reset();
  };

  while (!m_bStop)
  {
    if (transportWaitState &&
        (audioframe.nb_frames == 0 || audioframe.framesOut >= audioframe.nb_frames))
    {
      transportWaitState.Reset();
    }

    /*
     * A3 readiness wait occurs outside PlaybackOutputAdmission.
     *
     * Wake:
     *   priority/control queue work
     *   ActiveAE capacity readiness
     *   transport cancellation
     *   queue abort
     */
    if (transportWaitState)
    {
      for (;;)
      {
        if (m_audioSink.IsTransportCancelled(transportWaitState.cancellationGeneration))
        {
          CLog::Log(LOGDEBUG,
                    "AUDIOTRANSPORT wait sequence={} generation={} "
                    "action=discard reason=cancelled",
                    audioframe.packetIdentity.packetSequence,
                    audioframe.packetIdentity.timelineGeneration);

          discardPendingTransportFrame();
          break;
        }

        if (!transportWaitState.readiness->IsValid())
        {
          CLog::Log(LOGDEBUG,
                    "AUDIOTRANSPORT wait sequence={} generation={} "
                    "action=discard reason=readiness-invalid",
                    audioframe.packetIdentity.packetSequence,
                    audioframe.packetIdentity.timelineGeneration);

          discardPendingTransportFrame();
          break;
        }

        /*
         * Generation closes the TryAddData -> waiter-registration race.
         */
        if (transportWaitState.readiness->Changed(transportWaitState.readinessGeneration))
        {
          transportWaitState.readiness->Event().Wait(std::chrono::milliseconds::zero());

          ActiveAE::LogAudioForensic("AUDIOTRANSPORT wait sequence={} generation={} "
                                     "action=retry reason=readiness-generation old={} new={}",
                                     audioframe.packetIdentity.packetSequence,
                                     audioframe.packetIdentity.timelineGeneration,
                                     transportWaitState.readinessGeneration,
                                     transportWaitState.readiness->Capture());

          onlyPrioMsgs = true;
          break;
        }

        /*
         * Consume an old persistent readiness edge, then re-check its
         * generation so a concurrent Notify cannot be lost.
         */
        if (transportWaitState.readiness->Event().Wait(std::chrono::milliseconds::zero()) &&
            transportWaitState.readiness->Changed(transportWaitState.readinessGeneration))
        {
          onlyPrioMsgs = true;
          break;
        }

        const MsgQueueActivityResult activity = m_messageQueue.WaitForActivity(
            1, transportWaitState.readiness->Event(), m_audioSink.GetTransportCancellationEvent());

        if (activity == MsgQueueActivityResult::ABORT ||
            activity == MsgQueueActivityResult::NOT_INITIALIZED)
        {
          return;
        }

        if (activity == MsgQueueActivityResult::MESSAGE)
        {
          onlyPrioMsgs = true;
          break;
        }

        if (activity == MsgQueueActivityResult::EXTERNAL_EVENT_2)
        {
          if (m_audioSink.IsTransportCancelled(transportWaitState.cancellationGeneration))
          {
            discardPendingTransportFrame();
            break;
          }

          // A stale event from an older cancellation generation is only wake.
          continue;
        }

        if (activity == MsgQueueActivityResult::EXTERNAL_EVENT_1)
        {
          if (!transportWaitState.readiness->IsValid())
          {
            discardPendingTransportFrame();
            break;
          }

          onlyPrioMsgs = true;
          break;
        }
      }
    }

    std::shared_ptr<CDVDMsg> pMsg;
    auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double, std::ratio<1>>(m_audioSink.GetCacheTime()));

    // read next packet and return -1 on error
    int priority = 1;
    //Do we want a new audio frame?
    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING || /* when not started */
        m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) ||
        m_speed < DVD_PLAYSPEED_PAUSE || /* when rewinding */
        (m_speed > DVD_PLAYSPEED_NORMAL &&
         m_audioClock < m_pClock->GetClock())) /* when behind clock in ff */
      priority = 0;

    if (m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
      priority = 1;

    if (m_paused)
      priority = 1;

    if (onlyPrioMsgs)
    {
      priority = 1;

      // Event-driven readiness selected the retry. Give an already queued
      // lifecycle/control message one non-blocking first opportunity.
      timeout = 0ms;
    }

    MsgQueueReturnCode ret = m_messageQueue.Get(pMsg, timeout, priority);

    onlyPrioMsgs = false;

    if (MSGQ_IS_ERROR(ret))
    {
      if (!m_messageQueue.ReceivedAbortRequest())
        CLog::Log(LOGERROR, "MSGQ_IS_ERROR returned true ({})", ret);

      break;
    }
    else if (ret == MSGQ_TIMEOUT)
    {
      const VideoPlayerAudioOutputResult outputResult =
          ProcessDecoderOutput(audioframe, &transportWaitState);

      if (outputResult != VideoPlayerAudioOutputResult::IDLE)
      {
        onlyPrioMsgs = true;
        continue;
      }

      // if we only wanted priority messages, this isn't a stall
      if (priority)
        continue;

      if (m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) &&
          !m_stalled && m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      {
        // while AE sync is active, we still have time to fill buffers
        if (m_syncTimer.IsTimePast())
        {
          CLog::Log(LOGINFO, "CVideoPlayerAudio::Process - stream stalled");
          m_stalled = true;
        }
      }
      if (timeout == 0ms)
        CThread::Sleep(10ms);

      continue;
    }

    // handle messages
    if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      const auto synchronize = std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg);
      CDVDMsgGeneralSynchronize::WaitSnapshot waitSnapshot;
      if (synchronize->Wait(100ms, SYNCSOURCE_AUDIO, &waitSnapshot))
        CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_SYNCHRONIZE");
      else
      {
        m_messageQueue.Put(pMsg, 1); // push back as prio message, to process other prio messages
        synchronize->RecordWaitDisposition(
            waitSnapshot, CDVDMsgGeneralSynchronize::WaitDisposition::MESSAGE_REQUEUED);
      }
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESYNC))
    { //player asked us to set internal clock
      double pts = std::static_pointer_cast<CDVDMsgDouble>(pMsg)->m_value;
      CLog::Log(LOGDEBUG,
                "CVideoPlayerAudio - CDVDMsg::GENERAL_RESYNC({:f}), level: {}, cache: {:f}", pts,
                m_messageQueue.GetLevel(), m_audioSink.GetDelay());

      double delay = m_audioSink.GetDelay();
      const double resetThreshold = m_audioClock - delay + 0.5 * DVD_TIME_BASE;
      const bool resetSink = pts > resetThreshold;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::STATE,
          resetSink ? 1 : 0,
          static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_RESYNC_DECISION),
          {m_pClock->GetTimelineGeneration(), std::bit_cast<uint64_t>(pts),
           std::bit_cast<uint64_t>(m_audioClock), std::bit_cast<uint64_t>(delay),
           std::bit_cast<uint64_t>(resetThreshold), static_cast<uint64_t>(resetSink),
           static_cast<uint64_t>(m_messageQueue.GetLevel()), static_cast<uint64_t>(m_syncState),
           static_cast<uint64_t>(m_speed), 0, 0, 0});
      if (resetSink)
      {
        m_audioSink.Reset();
      }
      m_audioClock = pts + delay;
      if (m_speed != DVD_PLAYSPEED_PAUSE)
        m_audioSink.Resume();
      m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_syncTimer.Set(3000ms);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESET))
    {
      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
      m_audioSink.Reset();
      m_stalled = true;
      m_audioClock = 0;
      audioframe.nb_frames = 0;
      audioframe.ResetPacketIdentity();
      m_syncState = IDVDStreamPlayer::SYNC_STARTING;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH))
    {
      bool sync = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      m_audioSink.Reset();
      m_stalled = true;
      m_audioClock = 0;
      audioframe.nb_frames = 0;
      audioframe.ResetPacketIdentity();

      if (sync)
      {
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        m_audioSink.Pause();
      }

      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_EOF))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_EOF");
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      double speed = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;

      if (m_processInfo.IsTempoAllowed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL))
      {
        if (speed != m_speed)
        {
          if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
          {
            m_audioSink.Resume();
            m_stalled = false;
          }
        }
      }
      else
      {
        m_audioSink.Pause();
      }
      m_speed = (int)speed;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_STREAMCHANGE))
    {
      auto msg = std::static_pointer_cast<CDVDMsgAudioCodecChange>(pMsg);
      OpenStream(msg->m_hints, std::move(msg->m_codec));
      msg->m_codec = NULL;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_PAUSE))
    {
      m_paused = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_PAUSE: {}", m_paused);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
    {
      SStateMsg msg;
      msg.player = VideoPlayer_AUDIO;
      msg.syncState = m_syncState;
      m_messageParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      if (RetryPendingAudioOutputReevaluation())
      {
        m_messageQueue.PutBack(pMsg);
        onlyPrioMsgs = true;
        continue;
      }

      DemuxPacket* pPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacket();
      bool bPacketDrop = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacketDrop();

      ActiveAE::LogAudioForensic(
          "AUDIOPACKET receive sequence={} generation={} stream={} demuxer={} "
          "sourcePts={:f} sourceDts={:f} pts={:f} dts={:f} drop={}",
          pPacket->m_packetSequence, pPacket->m_timelineGeneration, pPacket->iStreamId,
          pPacket->demuxerId, pPacket->m_sourcePts, pPacket->m_sourceDts, pPacket->pts,
          pPacket->dts, bPacketDrop);

      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::AUDIO_CLOCK,
          bPacketDrop ? KODI::UTILS::FlightEvent::REJECT : KODI::UTILS::FlightEvent::ADMIT,
          static_cast<uint16_t>(bPacketDrop),
          static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_DEMUX_PACKET),
          {pPacket->m_timelineGeneration, pPacket->m_packetSequence,
           static_cast<uint64_t>(pPacket->iStreamId), static_cast<uint64_t>(pPacket->demuxerId),
           std::bit_cast<uint64_t>(static_cast<double>(pPacket->pts)),
           std::bit_cast<uint64_t>(static_cast<double>(pPacket->dts)),
           static_cast<uint64_t>(pPacket->iSize), static_cast<uint64_t>(bPacketDrop),
           static_cast<uint64_t>(m_syncState), static_cast<uint64_t>(m_messageQueue.GetLevel()), 0,
           0});

      if (bPacketDrop)
      {
        if (m_syncState != IDVDStreamPlayer::SYNC_STARTING)
        {
          /*
             * Deliberate transition boundary, not generic reset.
             *
             * drop=true is used for scene-skip and EDL mute ranges. Finish
             * valid audio already queued before the boundary, then reset so
             * dropped packets cannot leak through it.
             */
          m_audioSink.DrainForPlaybackBoundary();
          m_audioSink.Reset();

          audioframe.nb_frames = 0;
          audioframe.ResetPacketIdentity();
        }
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        continue;
      }

      if (!m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) &&
          m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      {
        continue;
      }

      if (!m_pAudioCodec->AddData(*pPacket))
      {
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::DEFER, 0,
            static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_CODEC_INPUT),
            {pPacket->m_timelineGeneration, pPacket->m_packetSequence,
             static_cast<uint64_t>(pPacket->iStreamId), static_cast<uint64_t>(pPacket->demuxerId),
             static_cast<uint64_t>(pPacket->iSize), static_cast<uint64_t>(m_syncState),
             static_cast<uint64_t>(m_messageQueue.GetLevel()), 0, 0, 0, 0, 0});
        ActiveAE::LogAudioForensic(
            "AUDIOPACKET codec-input sequence={} generation={} action=put-back",
            pPacket->m_packetSequence, pPacket->m_timelineGeneration);

        m_messageQueue.PutBack(pMsg);
        onlyPrioMsgs = true;
        continue;
      }

      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::ADMIT, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_CODEC_INPUT),
          {pPacket->m_timelineGeneration, pPacket->m_packetSequence,
           static_cast<uint64_t>(pPacket->iStreamId), static_cast<uint64_t>(pPacket->demuxerId),
           static_cast<uint64_t>(pPacket->iSize), static_cast<uint64_t>(m_syncState),
           static_cast<uint64_t>(m_messageQueue.GetLevel()), 0, 0, 0, 0, 0});

      ActiveAE::LogAudioForensic(
          "AUDIOPACKET codec-input sequence={} generation={} action=accepted",
          pPacket->m_packetSequence, pPacket->m_timelineGeneration);

      m_audioStats.AddSampleBytes(pPacket->iSize);
      UpdatePlayerInfo();

      const VideoPlayerAudioOutputResult outputResult =
          ProcessDecoderOutput(audioframe, &transportWaitState);

      if (outputResult != VideoPlayerAudioOutputResult::IDLE)
        onlyPrioMsgs = true;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_DISPLAY_RESET))
    {
      m_displayReset = true;
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_AUDIO_OUTPUT_CHANGED))
    {
      const uint64_t requestedGeneration = std::static_pointer_cast<CDVDMsgUInt64>(pMsg)->m_value;
      if (!m_pendingAudioOutputReevaluationGeneration ||
          requestedGeneration > *m_pendingAudioOutputReevaluationGeneration)
      {
        m_pendingAudioOutputReevaluationGeneration = requestedGeneration;
      }
      if (SwitchCodecIfNeeded())
        DiscardInadmissibleDecodedAudioFrame(audioframe);
    }
  }
}

VideoPlayerAudioOutputResult CVideoPlayerAudio::ProcessDecoderOutput(
    DVDAudioFrame& audioframe, AudioTransportWaitState* transportWaitState)
{
  if (transportWaitState)
    transportWaitState->Reset();

  const bool preparingNewFrame = !IsPendingDecodedAudioFrame(audioframe);
  bool reconfigureOutput = false;

  {
    /*
     * A4.2b2b SOURCE admission.
     *
     * This admission protects decoder/source qualification only. It ends
     * before any potentially blocking AudioEngine lifecycle transaction.
     */
    auto sourceAdmission = m_outputAdmission.TryAdmit();
    if (!ApplyPlaybackOutputAdmission(sourceAdmission, audioframe))
      return VideoPlayerAudioOutputResult::IDLE;

    if (preparingNewFrame)
    {
      audioframe.hasDownmix = false;
      audioframe.ResetPacketIdentity();

      m_pAudioCodec->GetData(audioframe);

      if (audioframe.nb_frames == 0)
      {
        return VideoPlayerAudioOutputResult::IDLE;
      }

      if (!AdmitDecodedAudioFrame(audioframe))
        return VideoPlayerAudioOutputResult::IDLE;

      ActiveAE::LogAudioForensic(
          "AUDIOFRAME decoded sequence={} generation={} pts={:f} frames={} framesOut={}",
          audioframe.packetIdentity.packetSequence, audioframe.packetIdentity.timelineGeneration,
          audioframe.pts, audioframe.nb_frames, audioframe.framesOut);

      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::ADMIT, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_CODEC_OUTPUT),
          {audioframe.packetIdentity.timelineGeneration, audioframe.packetIdentity.packetSequence,
           std::bit_cast<uint64_t>(static_cast<double>(audioframe.pts)), audioframe.nb_frames,
           audioframe.framesOut, static_cast<uint64_t>(audioframe.format.m_sampleRate),
           static_cast<uint64_t>(audioframe.format.m_channelLayout.Count()),
           static_cast<uint64_t>(audioframe.passthrough),
           static_cast<uint64_t>(audioframe.hasTimestamp), static_cast<uint64_t>(m_syncState), 0,
           0});

      audioframe.hasTimestamp = true;
      if (audioframe.pts == DVD_NOPTS_VALUE)
      {
        audioframe.pts = m_audioClock;
        audioframe.hasTimestamp = false;
      }
      else
      {
        m_audioClock = audioframe.pts;
      }

      if (audioframe.format.m_sampleRate &&
          m_streaminfo.samplerate != (int)audioframe.format.m_sampleRate)
      {
        // The sample rate has changed or we just got it for the first time
        // for this stream. See if we should enable/disable passthrough due
        // to it.
        m_streaminfo.samplerate = audioframe.format.m_sampleRate;
        if (SwitchCodecIfNeeded())
        {
          audioframe.nb_frames = 0;
          audioframe.ResetPacketIdentity();
          return VideoPlayerAudioOutputResult::IDLE;
        }
      }

      // if stream switches to realtime, disable pass through
      // or switch to resample
      if (m_processInfo.IsRealtimeStream() && m_synctype != SYNC_RESAMPLE)
      {
        m_synctype = SYNC_RESAMPLE;
        if (SwitchCodecIfNeeded())
        {
          audioframe.nb_frames = 0;
          audioframe.ResetPacketIdentity();
          return VideoPlayerAudioOutputResult::IDLE;
        }
      }

      // Display reset event has occurred
      // See if we should enable passthrough
      if (m_displayReset)
      {
        if (SwitchCodecIfNeeded())
        {
          audioframe.nb_frames = 0;
          audioframe.ResetPacketIdentity();
          return VideoPlayerAudioOutputResult::IDLE;
        }
      }

      // demuxer reads metatags that influence channel layout
      if (m_streaminfo.codec == AV_CODEC_ID_FLAC && m_streaminfo.channellayout)
        audioframe.format.m_channelLayout = CAEUtil::GetAEChannelLayout(m_streaminfo.channellayout);

      // we have successfully decoded an audio frame, setup renderer to match
      reconfigureOutput = !m_audioSink.IsValidFormat(audioframe);
    }
    else if (!RevalidatePendingDecodedAudioFrame(audioframe))
    {
      return VideoPlayerAudioOutputResult::IDLE;
    }
  }

  // A4.2b2b: source admission released before lifecycle work.

  if (reconfigureOutput)
  {
    /*
     * RECONFIGURE.
     *
     * A4.2b2b deliberately executes the physical lifecycle transaction
     * without ordinary PlaybackOutputAdmission ownership. DRAIN,
     * FREESTREAM, NEWSTREAM and nested CONFIGURE are revocable by the
     * lifecycle authority established in A4.2a/b1/b2a.
     *
     * Valid already-authorized old-format audio is still allowed to finish
     * only under the existing advancing-playback boundary policy.
     */
    if (m_speed)
      m_audioSink.DrainForPlaybackBoundary();

    /*
     * Revoke the old transport generation before releasing the old stream.
     * A later writer captures the new cancellation generation after the
     * new output contract has been established.
     */
    AbortOutput();

    m_audioSink.Destroy(false);

    if (!m_audioSink.Create(audioframe, m_streaminfo.codec, m_synctype == SYNC_RESAMPLE))
    {
      CLog::Log(LOGERROR, "{} - failed to create audio renderer", __FUNCTION__);
      if (audioframe.passthrough && SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        audioframe.ResetPacketIdentity();
      }
      return VideoPlayerAudioOutputResult::IDLE;
    }

    m_prevsynctype = -1;

    if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      m_audioSink.Resume();
  }

  /*
   * A4.2b2b OUTPUT admission.
   *
   * Lifecycle completion does not authorize this decoded frame. Acquire a
   * fresh output lease first, then revalidate the exact immutable packet
   * identity against the current timeline while that lease is held.
   */
  auto outputAdmission = m_outputAdmission.TryAdmit();
  if (!ApplyPlaybackOutputAdmission(outputAdmission, audioframe))
    return VideoPlayerAudioOutputResult::IDLE;

  if (!RevalidatePendingDecodedAudioFrame(audioframe))
    return VideoPlayerAudioOutputResult::IDLE;

  if (preparingNewFrame)
  {
    m_audioSink.SetDynamicRangeCompression(
        static_cast<long>(m_processInfo.GetVideoSettings().m_VolumeAmplification * 100));

    SetSyncType(audioframe.passthrough);

    // downmix
    double clev = audioframe.hasDownmix ? audioframe.centerMixLevel : M_SQRT1_2;
    double curDB = 20 * log10(clev);
    audioframe.centerMixLevel =
        pow(10, (curDB + m_processInfo.GetVideoSettings().m_CenterMixLevel) / 20);
    audioframe.hasDownmix = true;
  }

  if (m_synctype == SYNC_DISCON)
  {
    double syncerror = m_audioSink.GetSyncError();

    if (std::abs(syncerror) > DVD_MSEC_TO_TIME(m_disconAdjustTimeMs))
    {
      CLog::Log(LOGINFO,
                "CLOCKOWNER request reason=audio-error-adjust error={} thresholdMs={} "
                "timeline={}",
                syncerror, m_disconAdjustTimeMs, m_pClock->GetTimelineGeneration());

      double correction = m_pClock->ErrorAdjust(syncerror, "CVideoPlayerAudio::OutputPacket");

      CLog::Log(LOGINFO, "CLOCKOWNER result reason=audio-error-adjust correction={} timeline={}",
                correction, m_pClock->GetTimelineGeneration());

      if (correction != 0)
      {
        m_audioSink.SetSyncErrorCorrection(-correction);
        m_disconAdjustCounter++;
      }
    }
  }

  const AudioTransportResult transport = m_audioSink.SubmitPackets(
      audioframe, outputAdmission, transportWaitState, MakeAudioSourceDescriptor(m_streaminfo));

  /*
   * Close() may publish CLOSED while the lower transport operation is
   * executing. Revalidate after the physical handoff boundary before any
   * player clock, startup, or continuation state is committed.
   */
  if (transport.status == AudioTransportStatus::REVOKED ||
      !ApplyPlaybackOutputAdmission(outputAdmission, audioframe))
  {
    return VideoPlayerAudioOutputResult::IDLE;
  }

  if (transport.status == AudioTransportStatus::SINK_UNAVAILABLE)
  {
    CLog::Log(LOGWARNING,
              "AUDIOTRANSPORT sequence={} generation={} status=sink-unavailable action=discard",
              audioframe.packetIdentity.packetSequence,
              audioframe.packetIdentity.timelineGeneration);

    DiscardInadmissibleDecodedAudioFrame(audioframe);
    return VideoPlayerAudioOutputResult::IDLE;
  }

  const unsigned int framesOutput = transport.acceptedFrames;

  /*
   * framesOut is transport ownership progress.
   *
   * Partial acceptance never fabricates a new packet identity. The exact
   * same DVDAudioFrame remains pending and is revalidated before its next
   * bounded submission attempt.
   */
  if (framesOutput > 0)
  {
    m_audioClock +=
        audioframe.duration * (static_cast<double>(framesOutput) / audioframe.nb_frames);

    audioframe.framesOut += framesOutput;
  }

  /*
   * ERROR is a transport fault, not temporary capacity pressure.
   *
   * Any frames reported as accepted have already crossed the physical
   * ActiveAE handoff and remain accounted for above. The unaccepted
   * remainder is contained here and is never retried as WOULD_BLOCK.
   */
  if (transport.status == AudioTransportStatus::ERROR)
  {
    const unsigned int remaining = audioframe.nb_frames - audioframe.framesOut;

    CLog::Log(LOGERROR,
              "AUDIOTRANSPORT sequence={} generation={} status=error "
              "accepted={} remaining={} action=contain",
              audioframe.packetIdentity.packetSequence,
              audioframe.packetIdentity.timelineGeneration, framesOutput, remaining);

    DiscardInadmissibleDecodedAudioFrame(audioframe);

    return VideoPlayerAudioOutputResult::IDLE;
  }

  // A6_ZERO_DELAY_PRESENTATION_POLICY
  //
  // The first authorised bounded transport progress is sufficient for
  // audio to report readiness to the parent.
  //
  // This does NOT directly start physical presentation:
  //
  //   SYNC_WAITSYNC
  //       -> VideoPlayer A/V rendezvous
  //       -> GENERAL_RESYNC
  //       -> Resume()
  //
  if (m_syncState == IDVDStreamPlayer::SYNC_STARTING && framesOutput > 0)
  {
    m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;

    m_stalled = false;

    SStartMsg msg;
    msg.player = VideoPlayer_AUDIO;

    // Compatibility/diagnostic maximum only.
    // It is no longer a startup target.
    msg.cachetotal = m_audioSink.GetMaxDelay() * DVD_TIME_BASE;

    // Report actual presentation depth.
    msg.cachetime = m_audioSink.GetDelay();

    msg.timestamp = audioframe.hasTimestamp ? audioframe.pts : DVD_NOPTS_VALUE;

    m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_STARTED),
        {audioframe.packetIdentity.timelineGeneration, audioframe.packetIdentity.packetSequence,
         audioframe.framesOut, std::bit_cast<uint64_t>(static_cast<double>(msg.timestamp)),
         std::bit_cast<uint64_t>(static_cast<double>(msg.cachetime)),
         std::bit_cast<uint64_t>(static_cast<double>(msg.cachetotal)),
         static_cast<uint64_t>(m_syncState), 0, 0, 0, 0, 0});

    CLog::Log(LOGDEBUG,
              "AUDIOBUFFER startup-authorized "
              "sequence={} generation={} "
              "accepted={} actualDelay={:.6f} "
              "capacity={:.6f}",
              audioframe.packetIdentity.packetSequence,
              audioframe.packetIdentity.timelineGeneration, framesOutput, m_audioSink.GetDelay(),
              m_audioSink.GetMaxDelay());

    m_streaminfo.channels = audioframe.format.m_channelLayout.Count();

    m_processInfo.SetAudioChannels(audioframe.format.m_channelLayout);

    m_processInfo.SetAudioSampleRate(audioframe.format.m_sampleRate);

    m_processInfo.SetAudioBitsPerSample(audioframe.bits_per_sample);

    m_processInfo.SetAudioDecoderName(m_pAudioCodec->GetName());

    m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  }

  return GetVideoPlayerAudioOutputResult(transport.status);
}

bool CVideoPlayerAudio::AdmitDecodedAudioFrame(DVDAudioFrame& audioframe)
{
  const uint64_t activeTimelineGeneration = m_pClock->GetTimelineGeneration();
  const auto capability = m_pAudioCodec->GetPacketIdentityCapability();
  const auto identityResult =
      GetAudioFrameAdmissionResult(audioframe.packetIdentity, activeTimelineGeneration);
  const auto admissionResult = GetVideoPlayerAudioFrameAdmissionResult(identityResult, capability);

  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::ADMITTED)
    return true;

  const uint64_t packetSequence = audioframe.packetIdentity.packetSequence;
  const uint64_t frameTimelineGeneration = audioframe.packetIdentity.timelineGeneration;
  const double pts = audioframe.pts;
  const unsigned int frameCount = audioframe.nb_frames;
  const unsigned int framesOut = audioframe.framesOut;
  const std::string codecName = m_pAudioCodec->GetName();
  const char* capabilityName =
      capability == CDVDAudioCodec::AudioPacketIdentityCapability::AVAILABLE ? "available"
                                                                             : "unavailable";

  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED)
  {
    if (++m_audioFrameAdmissionDiagnostics.legacyUnqualifiedAdmissions == 1)
    {
      CLog::Log(LOGWARNING,
                "AUDIOFRAME admission reason=legacy-unqualified packetSequence={} "
                "frameTimeline={} activeTimeline={} pts={:f} codec={} capability={} frames={} "
                "framesOut={}",
                packetSequence, frameTimelineGeneration, activeTimelineGeneration, pts, codecName,
                capabilityName, frameCount, framesOut);
    }
    return true;
  }

  const char* reason;
  uint64_t* count;
  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::INVALID_IDENTITY)
  {
    reason = "invalid-identity-discard";
    count = &m_audioFrameAdmissionDiagnostics.invalidIdentityDiscards;
  }
  else
  {
    reason = "stale-timeline-discard";
    count = &m_audioFrameAdmissionDiagnostics.staleTimelineDiscards;
  }

  if (++(*count) == 1)
  {
    CLog::Log(LOGWARNING,
              "AUDIOFRAME admission reason={} packetSequence={} frameTimeline={} activeTimeline={} "
              "pts={:f} codec={} capability={} frames={} framesOut={}",
              reason, packetSequence, frameTimelineGeneration, activeTimelineGeneration, pts,
              codecName, capabilityName, frameCount, framesOut);
  }

  return ApplyDecodedAudioFrameAdmissionResult(audioframe, admissionResult);
}

bool CVideoPlayerAudio::RevalidatePendingDecodedAudioFrame(DVDAudioFrame& audioframe)
{
  const uint64_t activeTimelineGeneration = m_pClock->GetTimelineGeneration();
  const auto capability = m_pAudioCodec->GetPacketIdentityCapability();
  const auto identityResult =
      GetAudioFrameAdmissionResult(audioframe.packetIdentity, activeTimelineGeneration);
  const auto admissionResult = GetVideoPlayerAudioFrameAdmissionResult(identityResult, capability);

  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::ADMITTED ||
      admissionResult == VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED)
  {
    return true;
  }

  const uint64_t packetSequence = audioframe.packetIdentity.packetSequence;
  const uint64_t frameTimelineGeneration = audioframe.packetIdentity.timelineGeneration;
  const double pts = audioframe.pts;
  const unsigned int frameCount = audioframe.nb_frames;
  const unsigned int framesOut = audioframe.framesOut;
  const std::string codecName = m_pAudioCodec->GetName();
  const char* capabilityName =
      capability == CDVDAudioCodec::AudioPacketIdentityCapability::AVAILABLE ? "available"
                                                                             : "unavailable";

  const char* reason;
  uint64_t* count;
  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::INVALID_IDENTITY)
  {
    reason = "invalid-identity-discard";
    count = &m_audioFrameAdmissionDiagnostics.pendingInvalidIdentityDiscards;
  }
  else
  {
    reason = "stale-timeline-discard";
    count = &m_audioFrameAdmissionDiagnostics.pendingStaleTimelineDiscards;
  }

  if (++(*count) == 1)
  {
    CLog::Log(LOGWARNING,
              "AUDIOFRAME admission reason={} packetSequence={} frameTimeline={} activeTimeline={} "
              "pts={:f} codec={} capability={} nb_frames={} framesOut={} partial=true",
              reason, packetSequence, frameTimelineGeneration, activeTimelineGeneration, pts,
              codecName, capabilityName, frameCount, framesOut);
  }

  return ApplyDecodedAudioFrameAdmissionResult(audioframe, admissionResult);
}

void CVideoPlayerAudio::ResetAudioFrameAdmissionDiagnostics() noexcept
{
  m_audioFrameAdmissionDiagnostics = {};
}

void CVideoPlayerAudio::SetSyncType(bool passthrough)
{
  if (passthrough && m_synctype == SYNC_RESAMPLE)
    m_synctype = SYNC_DISCON;

  //if SetMaxSpeedAdjust returns false, it means no video is played and we need to use clock feedback
  double maxspeedadjust = 0.0;
  if (m_synctype == SYNC_RESAMPLE)
    maxspeedadjust = m_maxspeedadjust;

  m_pClock->SetMaxSpeedAdjust(maxspeedadjust);

  if (m_synctype != m_prevsynctype)
  {
    const char* synctypes[] = {"clock feedback", "resample", "invalid"};
    int synctype = (m_synctype >= 0 && m_synctype <= 1) ? m_synctype : 2;
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio:: synctype set to {}: {}", m_synctype,
              synctypes[synctype]);
    m_prevsynctype = m_synctype;
    if (m_synctype == SYNC_RESAMPLE)
      m_audioSink.SetResampleMode(1);
    else
      m_audioSink.SetResampleMode(0);
  }
}

void CVideoPlayerAudio::OnExit()
{
#ifdef TARGET_WINDOWS
  CoUninitialize();
#endif

  CLog::Log(LOGINFO, "thread end: CVideoPlayerAudio::OnExit()");
}

void CVideoPlayerAudio::SetSpeed(int speed)
{
  if (m_messageQueue.IsInited())
    m_messageQueue.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SETSPEED, speed), 1);
  else
    m_speed = speed;
}

void CVideoPlayerAudio::AbortOutput()
{
  m_audioSink.AbortOutput();
}

void CVideoPlayerAudio::Flush(bool sync)
{
  m_messageQueue.Flush();
  m_messageQueue.Put(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_FLUSH, sync), 1);

  AbortOutput();
}

bool CVideoPlayerAudio::AcceptsData() const
{
  bool full = m_messageQueue.IsFull();
  return !full;
}

bool CVideoPlayerAudio::RetryPendingAudioOutputReevaluation()
{
  if (!m_pendingAudioOutputReevaluationGeneration)
    return false;

  AERawCapability capability;
  m_audioSink.GetPassthroughStreamType(m_streaminfo.codec, m_streaminfo.samplerate,
                                       m_streaminfo.profile, &capability);
  if (!IsAERawCapabilityAuthoritative(capability, *m_pendingAudioOutputReevaluationGeneration))
    return false;

  const auto required = *m_pendingAudioOutputReevaluationGeneration;
  m_pendingAudioOutputReevaluationGeneration.reset();
  CLog::Log(LOGDEBUG, "A7AUDIO reevaluate required={} published={} state={}", required,
            capability.generation,
            capability.state == AERawCapabilityState::CURRENT_SUPPORTED ? "supported"
                                                                        : "unsupported");
  return SwitchCodecIfNeeded();
}

bool CVideoPlayerAudio::SwitchCodecIfNeeded()
{
  if (m_displayReset)
    CLog::Log(LOGINFO, "CVideoPlayerAudio: display reset occurred, checking for passthrough");
  else
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio: stream props changed, checking for passthrough");

  m_displayReset = false;

  bool allowpassthrough = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  if (m_processInfo.IsRealtimeStream() || m_synctype == SYNC_RESAMPLE)
    allowpassthrough = false;

  AERawCapability capability;
  CAEStreamInfo::DataType streamType = m_audioSink.GetPassthroughStreamType(
      m_streaminfo.codec, m_streaminfo.samplerate, m_streaminfo.profile, &capability);
  if (capability.state == AERawCapabilityState::NON_CURRENT)
  {
    if (!m_pendingAudioOutputReevaluationGeneration)
      m_pendingAudioOutputReevaluationGeneration = capability.generation;
    CLog::Log(LOGDEBUG, "A7AUDIO reevaluate required={} published={} state=deferred",
              *m_pendingAudioOutputReevaluationGeneration, capability.generation);
    return false;
  }

  if (m_pendingAudioOutputReevaluationGeneration &&
      !IsAERawCapabilityAuthoritative(capability, *m_pendingAudioOutputReevaluationGeneration))
  {
    CLog::Log(LOGDEBUG, "A7AUDIO reevaluate required={} published={} state=deferred",
              *m_pendingAudioOutputReevaluationGeneration, capability.generation);
    return false;
  }

  if (m_pendingAudioOutputReevaluationGeneration)
  {
    CLog::Log(LOGDEBUG, "A7AUDIO reevaluate required={} published={} state={}",
              *m_pendingAudioOutputReevaluationGeneration, capability.generation,
              capability.state == AERawCapabilityState::CURRENT_SUPPORTED ? "supported"
                                                                          : "unsupported");
    m_pendingAudioOutputReevaluationGeneration.reset();
  }

  std::unique_ptr<CDVDAudioCodec> codec = CDVDFactoryCodec::CreateAudioCodec(
      m_streaminfo, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);

  if (!codec)
    return false;

  const bool currentPassthrough = m_pAudioCodec->NeedPassthrough();
  const bool candidatePassthrough = codec->NeedPassthrough();
  const auto currentStreamType = m_pAudioCodec->GetFormat().m_streamInfo.m_type;
  const auto candidateStreamType = codec->GetFormat().m_streamInfo.m_type;

  if (candidatePassthrough == currentPassthrough &&
      (!candidatePassthrough || candidateStreamType == currentStreamType))
  {
    // Neither the decoded/passthrough mode nor the passthrough subtype changed.
    return false;
  }

  CLog::Log(LOGDEBUG, "A7AUDIO codec-switch currentPassthrough={} candidatePassthrough={}",
            currentPassthrough, candidatePassthrough);

  m_pAudioCodec = std::move(codec);
  ResetAudioFrameAdmissionDiagnostics();

  return true;
}

std::string CVideoPlayerAudio::GetPlayerInfo()
{
  std::unique_lock lock(m_info_section);
  return m_info.info;
}

int CVideoPlayerAudio::GetAudioChannels()
{
  return m_streaminfo.channels;
}

bool CVideoPlayerAudio::IsPassthrough() const
{
  std::unique_lock lock(m_info_section);
  return m_info.passthrough;
}

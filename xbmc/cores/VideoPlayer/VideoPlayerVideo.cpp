/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerVideo.h"

#include "DVDCodecs/DVDCodecUtils.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "ServiceBroker.h"
#include "VideoOutputWaitPolicy.h"
#include "VideoRenderers/RendererFallbackPolicy.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FlightRecorder.h"
#include "utils/MathUtils.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <bit>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iterator>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>

using namespace std::chrono_literals;

class CDVDMsgVideoCodecChange : public CDVDMsg
{
public:
  CDVDMsgVideoCodecChange(const CDVDStreamInfo& hints, std::unique_ptr<CDVDVideoCodec> codec)
    : CDVDMsg(GENERAL_STREAMCHANGE),
      m_codec(std::move(codec)),
      m_hints(hints)
  {
  }
  ~CDVDMsgVideoCodecChange() override = default;

  std::unique_ptr<CDVDVideoCodec> m_codec;
  CDVDStreamInfo m_hints;
};

CVideoPlayerVideo::CVideoPlayerVideo(CDVDClock* pClock,
                                     CDVDOverlayContainer* pOverlayContainer,
                                     CDVDMessageQueue& parent,
                                     CRenderManager& renderManager,
                                     CProcessInfo& processInfo,
                                     double messageQueueTimeSize,
                                     CPlaybackOutputAdmission& outputAdmission)
  : CThread("VideoPlayerVideo"),
    IDVDStreamPlayerVideo(processInfo),
    m_messageQueue("video"),
    m_messageParent(parent),
    m_renderManager(renderManager),
    m_outputAdmission(outputAdmission)
{
  m_pClock = pClock;
  m_pOverlayContainer = pOverlayContainer;
  m_speed = DVD_PLAYSPEED_NORMAL;

  m_bRenderSubs = false;
  m_paused = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_iSubtitleDelay = 0;
  m_iLateFrames = 0;
  m_iDroppedRequest = 0;
  m_fForcedAspectRatio = 0;

  const int sizeMB = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUEDATASIZE);

  m_messageQueue.SetMaxDataSize(sizeMB * 1024 * 1024);
  m_messageQueue.SetMaxTimeSize(messageQueueTimeSize);

  m_iDroppedFrames = 0;
  m_fFrameRate = 25;
  m_fStableFrameRate = 0.0;
  m_iFrameRateCount = 0;
  m_bAllowDrop = false;
  m_iFrameRateErr = 0;
  m_iFrameRateLength = 0;
  m_bFpsInvalid = false;
}

CVideoPlayerVideo::~CVideoPlayerVideo()
{
  AbortOutput();
  StopThread();
}

double CVideoPlayerVideo::GetOutputDelay()
{
  double time = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET);
  if (m_fFrameRate)
    time = (time * DVD_TIME_BASE) / m_fFrameRate;
  else
    time = 0.0;

  if (m_speed != 0)
    time = time * DVD_PLAYSPEED_NORMAL / abs(m_speed);

  return time;
}

bool CVideoPlayerVideo::OpenStream(CDVDStreamInfo hint)
{
  if (hint.flags & AV_DISPOSITION_ATTACHED_PIC)
    return false;
  if (!hint.extradata)
  {
    // codecs which require extradata
    // clang-format off
    if (hint.codec == AV_CODEC_ID_NONE ||
        hint.codec == AV_CODEC_ID_MPEG1VIDEO ||
        hint.codec == AV_CODEC_ID_MPEG2VIDEO ||
        (hint.codec == AV_CODEC_ID_H264 && (hint.codec_tag == 0 || hint.codec_tag == MKTAG('a','v','c','1') || hint.codec_tag == MKTAG('a','v','c','2'))) ||
        hint.codec == AV_CODEC_ID_HEVC ||
        hint.codec == AV_CODEC_ID_MPEG4 ||
        hint.codec == AV_CODEC_ID_WMV3 ||
        hint.codec == AV_CODEC_ID_VC1)
    {
      CLog::LogF(LOGERROR, "Codec id {} require extradata.", hint.codec);
      return false;
    }
    // clang-format on
  }

  CLog::Log(LOGINFO, "Creating video codec: {}", avcodec_get_name(hint.codec));

  if (m_messageQueue.IsInited())
  {
    if (m_pVideoCodec && !m_processInfo.IsVideoHwDecoder())
    {
      hint.codecOptions |= CODEC_ALLOW_FALLBACK;
    }

    std::unique_ptr<CDVDVideoCodec> codec = CDVDFactoryCodec::CreateVideoCodec(
        hint, m_processInfo, VideoCodecCreationUse::PLAYBACK);
    if (!codec)
    {
      CLog::Log(LOGINFO, "CVideoPlayerVideo::OpenStream - could not open video codec");
    }

    SendMessage(std::make_shared<CDVDMsgVideoCodecChange>(hint, std::move(codec)), 0);
  }
  else
  {
    m_processInfo.ResetVideoCodecInfo();
    hint.codecOptions |= CODEC_ALLOW_FALLBACK;

    std::unique_ptr<CDVDVideoCodec> codec = CDVDFactoryCodec::CreateVideoCodec(
        hint, m_processInfo, VideoCodecCreationUse::PLAYBACK);
    if (!codec)
    {
      CLog::Log(LOGERROR, "CVideoPlayerVideo::OpenStream - could not open video codec");
      return false;
    }

    OpenStream(hint, std::move(codec), DecoderGenerationReason::STARTUP);
    CLog::Log(LOGINFO, "Creating video thread");
    m_messageQueue.Init();
    m_processInfo.SetLevelVQ(0);
    Create();
  }
  return true;
}

void CVideoPlayerVideo::OpenStream(CDVDStreamInfo& hint,
                                   std::unique_ptr<CDVDVideoCodec> codec,
                                   DecoderGenerationReason reason)
{
  CLog::Log(LOGDEBUG, "CVideoPlayerVideo::OpenStream - open stream with codec: {}",
            avcodec_get_name(hint.codec));

  // A new or replacement codec cannot inherit presentation ownership.
  StartNewDecoderGeneration(reason, LastFramePolicy::INVALIDATE);

  m_processInfo.GetVideoBufferManager().ReleasePools();

  //reported fps is usually not completely correct
  if (hint.fpsrate && hint.fpsscale)
  {
    m_fFrameRate = DVD_TIME_BASE / CDVDCodecUtils::NormalizeFrameduration(
                                       (double)DVD_TIME_BASE * hint.fpsscale / hint.fpsrate);

    m_bFpsInvalid = false;
    m_processInfo.SetVideoFps(static_cast<float>(m_fFrameRate));
  }
  else
  {
    m_fFrameRate = 25;
    m_bFpsInvalid = true;
    m_processInfo.SetVideoFps(0);
  }

  m_ptsTracker.ResetVFRDetection();
  ResetFrameRateCalc();

  m_iDroppedRequest = 0;
  m_iLateFrames = 0;

  if (m_fFrameRate > 120 || m_fFrameRate < 5)
  {
    CLog::Log(LOGERROR,
              "CVideoPlayerVideo::OpenStream - Invalid framerate {}, using forced 25fps and just "
              "trust timestamps",
              (int)m_fFrameRate);
    m_fFrameRate = 25;
  }

  // use aspect in stream if available
  if (hint.forced_aspect)
    m_fForcedAspectRatio = static_cast<float>(hint.aspect);
  else
    m_fForcedAspectRatio = 0.0f;

  if (m_pVideoCodec && m_pVideoCodec->Reconfigure(hint))
  {
    // reuse old decoder
    codec = std::move(m_pVideoCodec);
  }

  if (m_pVideoCodec)
    m_pVideoCodec->SetPictureEpoch(m_pictureEpoch, m_contributorLifecycleReason);
  m_pVideoCodec.reset();

  if (!codec)
  {
    CLog::Log(LOGINFO, "Creating video codec: {}", avcodec_get_name(hint.codec));
    hint.codecOptions |= CODEC_ALLOW_FALLBACK;
    codec = CDVDFactoryCodec::CreateVideoCodec(hint, m_processInfo,
                                               VideoCodecCreationUse::PLAYBACK);
    if (!codec)
    {
      CLog::Log(LOGERROR, "CVideoPlayerVideo::OpenStream - could not open video codec");
      m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
      StopThread();
    }
  }

  m_pVideoCodec = std::move(codec);
  m_hints = hint;
  m_lastDecodedAdaptationEvidence.reset();
  m_stalled = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0;
  m_rewindStalled = false;
  CLog::Log(LOGDEBUG, "RECOVERYSTATE owner-event=OpenStream epoch={}", m_pictureEpoch);
  m_recovery.Reset();
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_renderManager.ShowVideo(false);
}

void CVideoPlayerVideo::CloseStream(bool bWaitForBuffers)
{
  // wait until buffers are empty
  if (bWaitForBuffers && m_speed > 0)
  {
    SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN), 0);
    m_messageQueue.WaitUntilEmpty();
  }

  m_messageQueue.Abort();

  // wait for decode_video thread to end
  CLog::Log(LOGINFO, "waiting for video thread to exit");

  AbortOutput();
  StopThread();

  m_messageQueue.End();

  CLog::Log(LOGINFO, "deleting video codec");
  if (m_pVideoCodec)
  {
    m_pVideoCodec->SetPictureEpoch(m_pictureEpoch,
                                   KODI::VIDEO::VideoLifecycleTransitionReason::SHUTDOWN);
  }
  m_pVideoCodec.reset();

  if (m_picture.videoBuffer)
  {
    m_picture.videoBuffer->Release();
    m_picture.videoBuffer = nullptr;
  }
}

bool CVideoPlayerVideo::AcceptsData() const
{
  bool full = m_messageQueue.IsFull();
  return !full;
}

bool CVideoPlayerVideo::HasData() const
{
  return m_messageQueue.GetDataSize() > 0;
}

bool CVideoPlayerVideo::IsInited() const
{
  return m_messageQueue.IsInited();
}

inline void CVideoPlayerVideo::AbortOutput()
{
  m_bAbortOutput = true;
  m_renderManager.NotifyWaitForBuffer();
}

inline void CVideoPlayerVideo::SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority)
{
  const MsgQueueReturnCode result = m_messageQueue.Put(pMsg, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());

  if (result == MSGQ_OK && priority > 0)
    m_renderManager.NotifyWaitForBuffer();
}

inline void CVideoPlayerVideo::SendMessageBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  const MsgQueueReturnCode result = m_messageQueue.PutBack(pMsg, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());

  if (result == MSGQ_OK && priority > 0)
    m_renderManager.NotifyWaitForBuffer();
}

inline void CVideoPlayerVideo::FlushMessages()
{
  m_messageQueue.Flush();
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
}

inline MsgQueueReturnCode CVideoPlayerVideo::GetMessage(std::shared_ptr<CDVDMsg>& pMsg,
                                                        std::chrono::milliseconds timeout,
                                                        int& priority)
{
  MsgQueueReturnCode ret = m_messageQueue.Get(pMsg, timeout, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
  return ret;
}

void CVideoPlayerVideo::Process()
{
  CLog::Log(LOGINFO, "running thread: video_thread");

  double pts = 0;
  double frametime = (double)DVD_TIME_BASE / m_fFrameRate;

  bool bRequestDrop = false;
  int iDropDirective;
  bool onlyPrioMsgs = false;

  m_videoStats.Start();
  m_droppingStats.Reset();
  m_iDroppedFrames = 0;
  m_rewindStalled = false;
  m_outputSate = OUTPUT_NORMAL;

  const auto retainedPictureAwaitingOutput = [this]()
  {
    return ShouldPrioritizeRetainedPicture(
        m_picture.videoBuffer != nullptr,
        m_outputSate == OUTPUT_AGAIN || m_outputSate == OUTPUT_RUNTIME_PENDING ||
            m_outputSate == OUTPUT_RUNTIME_PREPARATION_PENDING);
  };

  while (!m_bStop)
  {
    // A priority message may be serviced while a retained picture is waiting for an
    // output/runtime transition. Re-establish priority-only intake from the retained
    // picture state on every loop turn so a normal demux packet cannot replace it.
    onlyPrioMsgs = onlyPrioMsgs || retainedPictureAwaitingOutput();
    auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double, std::micro>(m_stalled ? frametime : frametime * 10));
    int iPriority = 0;

    if (m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
      iPriority = 1;

    if (m_paused)
      iPriority = 1;

    if (onlyPrioMsgs)
    {
      iPriority = 1;
      timeout = RetainedPictureRetryTimeout(
          m_outputSate == OUTPUT_RUNTIME_PENDING ||
              m_outputSate == OUTPUT_RUNTIME_PREPARATION_PENDING,
          std::chrono::duration<double, std::micro>(frametime));
    }

    std::shared_ptr<CDVDMsg> pMsg;
    MsgQueueReturnCode ret = GetMessage(pMsg, timeout, iPriority);

    onlyPrioMsgs = false;

    if (MSGQ_IS_ERROR(ret))
    {
      if (!m_messageQueue.ReceivedAbortRequest())
        CLog::Log(LOGERROR, "MSGQ_IS_ERROR returned true ({})", ret);

      break;
    }
    else if (ret == MSGQ_TIMEOUT)
    {
      if (retainedPictureAwaitingOutput())
      {
        m_outputSate = OutputPicture(&m_picture);
        if (m_outputSate == OUTPUT_AGAIN || m_outputSate == OUTPUT_RUNTIME_PENDING ||
            m_outputSate == OUTPUT_RUNTIME_PREPARATION_PENDING)
        {
          onlyPrioMsgs = true;
          continue;
        }
        if (m_outputSate != OUTPUT_ABORT)
          CompletePictureOutput();
        else
          m_pendingVideoStartTimestamp.reset();
      }
      // don't ask for a new frame if we can't deliver it to renderer
      else if (ShouldPollDecoderOutput(m_speed, m_paused, m_processInfo.IsFrameAdvance(),
                                       m_syncState == IDVDStreamPlayer::SYNC_INSYNC,
                                       m_forceNextPicture))
      {
        if (ProcessDecoderOutput(frametime, pts))
        {
          onlyPrioMsgs = true;
          continue;
        }
      }

      // if we only wanted priority messages, this isn't a stall
      if (iPriority)
        continue;

      //Okey, start rendering at stream fps now instead, we are likely in a stillframe
      if (!m_stalled)
      {
        // squeeze pictures out
        while (!m_bStop && m_pVideoCodec)
        {
          m_pVideoCodec->SetCodecControl(DVD_CODEC_CTRL_DRAIN);
          if (!ProcessDecoderOutput(frametime, pts))
            break;
          if (retainedPictureAwaitingOutput())
          {
            onlyPrioMsgs = true;
            break;
          }
        }

        if (retainedPictureAwaitingOutput())
          continue;

        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - Stillframe detected, switching to forced {:f} fps",
                  m_fFrameRate);
        m_stalled = true;
        pts += frametime * 4;
      }

      // Waiting timed out, output last picture
      if (m_picture.videoBuffer)
      {
        m_picture.pts = pts;
        m_outputSate = OutputPicture(&m_picture);
        pts += frametime;
      }

      continue;
    }

    if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      const auto synchronize = std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg);
      CDVDMsgGeneralSynchronize::WaitSnapshot waitSnapshot;
      if (synchronize->Wait(100ms, SYNCSOURCE_VIDEO, &waitSnapshot))
      {
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_SYNCHRONIZE");
      }
      else
      {
        SendMessage(pMsg, 1); /* push back as prio message, to process other prio messages */
        synchronize->RecordWaitDisposition(
            waitSnapshot, CDVDMsgGeneralSynchronize::WaitDisposition::MESSAGE_REQUEUED);
      }
      m_droppingStats.Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESYNC))
    {
      pts = std::static_pointer_cast<CDVDMsgDouble>(pMsg)->m_value;

      m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_droppingStats.Reset();
      m_rewindStalled = false;
      m_renderManager.ShowVideo(true);

      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_RESYNC({:f})", pts);
    }
    else if (pMsg->IsType(CDVDMsg::VIDEO_SET_ASPECT))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::VIDEO_SET_ASPECT");
      m_fForcedAspectRatio = static_cast<float>(*std::static_pointer_cast<CDVDMsgDouble>(pMsg));
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESET))
    {
      if (m_pVideoCodec)
      {
        m_pVideoCodec->SetPictureEpoch(m_pictureEpoch,
                                       KODI::VIDEO::VideoLifecycleTransitionReason::DECODER_RESET);
        m_pVideoCodec->Reset();
      }

      StartNewDecoderGeneration(DecoderGenerationReason::RESET, LastFramePolicy::INVALIDATE);

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }
      m_outputSate = OUTPUT_NORMAL;
      m_pendingVideoStartTimestamp.reset();
      m_unpublishedRuntimePreparationRetries = 0;

      CLog::Log(LOGDEBUG, "RECOVERYSTATE owner-event=GENERAL_RESET epoch={}", m_pictureEpoch);
      m_recovery.Reset();
      m_droppingStats.Reset();
      m_syncState = IDVDStreamPlayer::SYNC_STARTING;
      m_renderManager.ShowVideo(false);
      m_rewindStalled = false;
    }

    else if (pMsg->IsType(
                 CDVDMsg::GENERAL_FLUSH)) // private message sent by (CVideoPlayerVideo::Flush())
    {
      const SVideoFlushMsg flush =
          std::static_pointer_cast<CDVDMsgType<SVideoFlushMsg>>(pMsg)->m_value;
      const bool sync = flush.sync;
      m_recoveryBoundaryPts = flush.boundaryPts;

      if (m_pVideoCodec)
      {
        m_pVideoCodec->SetPictureEpoch(m_pictureEpoch,
                                       KODI::VIDEO::VideoLifecycleTransitionReason::FLUSH);
        m_pVideoCodec->Reset();
      }

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }

      m_outputSate = OUTPUT_NORMAL;
      m_pendingVideoStartTimestamp.reset();
      m_unpublishedRuntimePreparationRetries = 0;
      StartNewDecoderGeneration(DecoderGenerationReason::FLUSH,
                                flush.policy == VideoFlushPolicy::PRESERVE
                                    ? LastFramePolicy::PRESERVE
                                    : LastFramePolicy::INVALIDATE);

      CLog::Log(LOGDEBUG,
                "RECOVERYSTATE owner-event=GENERAL_FLUSH epoch={} policy={} "
                "packets={} hasBoundary={}",
                m_pictureEpoch,
                flush.policy == VideoFlushPolicy::PRESERVE ? "preserve" : "invalidate",
                m_recovery.PacketCount(), m_recovery.HasRecoveryBoundary());

      if (flush.policy == VideoFlushPolicy::INVALIDATE)
      {
        m_recovery.Reset();
        if (ShouldBeginBoundaryWaitAfterFlush(sync, flush.policy))
          m_recovery.BeginWaitingForBoundary();
      }

      pts = 0;
      m_rewindStalled = false;

      m_ptsTracker.Flush();
      //we need to recalculate the framerate
      //! @todo this needs to be set on a streamchange instead
      ResetFrameRateCalc();
      m_droppingStats.Reset();

      m_stalled = true;
      if (sync)
      {
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        RequestPresentationRecovery();
        m_renderManager.ShowVideo(false);
      }

      FlushMessages();
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      m_speed = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;
      if (m_pVideoCodec)
        m_pVideoCodec->SetSpeed(m_speed);

      m_droppingStats.Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_STREAMCHANGE))
    {
      auto msg = std::static_pointer_cast<CDVDMsgVideoCodecChange>(pMsg);

      while (!m_bStop && m_pVideoCodec)
      {
        m_pVideoCodec->SetCodecControl(DVD_CODEC_CTRL_DRAIN);
        bool cont = ProcessDecoderOutput(frametime, pts);

        if (!cont)
          break;
        if (retainedPictureAwaitingOutput())
          break; // A stream change below cancels this old-stream picture explicitly.
      }

      OpenStream(msg->m_hints, std::move(msg->m_codec), DecoderGenerationReason::STREAM_CHANGE);
      msg->m_codec = NULL;

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }
      m_outputSate = OUTPUT_NORMAL;
      m_pendingVideoStartTimestamp.reset();
      m_unpublishedRuntimePreparationRetries = 0;
    }
    else if (pMsg->IsType(CDVDMsg::VIDEO_DISPLAY_ADAPTATION_CONTEXT))
    {
      // Only used by the parent for an unchanged stream. Stream replacements carry the
      // context in their own ordered codec-change envelope, after the previous decoder drains.
      m_hints.displayAdaptationContent =
          std::static_pointer_cast<CDVDMsgType<KODI::WINDOWING::PlaybackDisplayContentIdentity>>(
              pMsg)->m_value;
      m_lastDecodedAdaptationEvidence.reset();
    }
    else if (pMsg->IsType(CDVDMsg::VIDEO_DRAIN))
    {
      bool deferredDrain = false;
      while (!m_bStop && m_pVideoCodec)
      {
        m_pVideoCodec->SetCodecControl(DVD_CODEC_CTRL_DRAIN);
        if (!ProcessDecoderOutput(frametime, pts))
          break;
        if (retainedPictureAwaitingOutput())
        {
          deferredDrain = true;
          break;
        }
      }
      // Drain is a normal-queue operation. Requeue it behind the retained picture so the
      // picture can retry first and the remaining decoder output is drained afterward.
      if (deferredDrain)
        SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN), 0);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_PAUSE))
    {
      m_paused = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_PAUSE: {}", m_paused);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
    {
      SStateMsg msg;
      msg.player = VideoPlayer_VIDEO;
      msg.syncState = m_syncState;
      m_messageParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* pPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacket();
      bool bPacketDrop = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacketDrop();

      CLog::Log(LOGDEBUG,
                "VIDEOPACKET receive sequence={} generation={} pictureEpoch={} stream={} "
                "demuxer={} pts={:f} dts={:f} boundary={} replay={} drop={}",
                pPacket->m_packetSequence, pPacket->m_timelineGeneration, m_pictureEpoch,
                pPacket->iStreamId, pPacket->demuxerId, pPacket->pts, pPacket->dts,
                pPacket->m_recoveryBoundary, pPacket->m_recoveryReplay, bPacketDrop);

      if (m_recovery.IsWaitingForBoundary())
      {
        if (!pPacket->m_recoveryBoundaryClassified)
        {
          // This packet's source does not classify boundaries (inputstream add-ons deliver
          // packets without keyframe information), so no packet from it will ever satisfy the
          // wait: discarding until one does dropped every packet and froze the picture after a
          // seek. Such a source resumes at its own sync point after a seek, so converge from
          // this packet, as decoding did before boundary recovery existed.
          CLog::Log(LOGWARNING,
                    "VIDEORECOVERY boundary unavailable epoch={} discardedPackets={} pts={:.3f} "
                    "reason=SOURCE_UNCLASSIFIED",
                    m_pictureEpoch, m_recovery.DiscardedPacketCount(), pPacket->pts);

          m_recovery.BeginConvergence();
        }
        else if (!pPacket->m_recoveryBoundary)
        {
          m_recovery.DiscardDependentPacket();
          continue;
        }
        else
        {
          CLog::Log(LOGDEBUG,
                    "VIDEORECOVERY boundary acquired epoch={} discardedPackets={} pts={:.3f}",
                    m_pictureEpoch, m_recovery.DiscardedPacketCount(), pPacket->pts);

          m_recovery.BeginConvergence();
        }
      }

      if (m_stalled)
      {
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - Stillframe left, switching to normal playback");
        m_stalled = false;
      }

      bRequestDrop = false;
      iDropDirective = CalcDropRequirement(pts);

      // Framerate calibration exists to avoid dropping frames during normal playback before we're
      // confident what the real framerate is. That doesn't apply during trick-play and
      // DROP_VERYlATE must not be silently disabled.
      if ((iDropDirective & DROP_VERYLATE) && (m_bAllowDrop || m_speed > DVD_PLAYSPEED_NORMAL) &&
          !bPacketDrop)
      {
        bRequestDrop = true;
      }
      if (iDropDirective & DROP_DROPPED)
      {
        m_iDroppedFrames++;
        m_ptsTracker.Flush();
      }
      if (m_messageQueue.GetDataSize() == 0 || m_speed < 0)
      {
        bRequestDrop = false;
        m_iDroppedRequest = 0;
        m_iLateFrames = 0;
      }

      int codecControl = 0;
      if (iDropDirective & DROP_BUFFER_LEVEL)
        codecControl |= DVD_CODEC_CTRL_HURRY;
      if (m_speed > DVD_PLAYSPEED_NORMAL)
        codecControl |= DVD_CODEC_CTRL_NO_POSTPROC;
      if (bPacketDrop)
        codecControl |= DVD_CODEC_CTRL_DROP;
      if (bRequestDrop)
        codecControl |= DVD_CODEC_CTRL_DROP_ANY;
      if (!m_renderManager.Supports(RENDERFEATURE_ROTATION))
        codecControl |= DVD_CODEC_CTRL_ROTATE;
      m_pVideoCodec->SetCodecControl(codecControl);
      m_pVideoCodec->SetPictureEpoch(m_pictureEpoch, m_contributorLifecycleReason);
      m_pVideoCodec->SetSourceContributorTimeline(pPacket->m_timelineGeneration,
                                                  m_contributorLifecycleReason);

      if (pPacket->m_recoveryReplay)
      {
        CLog::Log(LOGWARNING,
                  "RECOVERYINPUT attempt epoch={} sequence={} pts={:.3f} boundary={} "
                  "recoveryPoint={}",
                  m_pictureEpoch, pPacket->m_recoveryReplaySequence, pPacket->pts,
                  pPacket->m_recoveryBoundary, pPacket->recoveryPoint);
      }

      const bool packetInputAccepted = m_pVideoCodec->AddData(*pPacket);

      if (packetInputAccepted)
      {
        if (pPacket->m_recoveryReplay)
        {
          CLog::Log(LOGWARNING, "RECOVERYINPUT accepted epoch={} sequence={} pts={:.3f}",
                    m_pictureEpoch, pPacket->m_recoveryReplaySequence, pPacket->pts);
        }

        // Retain decoder input from the latest known random-access boundary.
        m_recovery.RetainPacket(pMsg, pPacket->m_recoveryBoundary,
                                m_pVideoCodec->GetConvergeCount(), frametime);

        m_videoStats.AddSampleBytes(pPacket->iSize);
        UpdatePlayerInfo();

        if (ProcessDecoderOutput(frametime, pts))
        {
          onlyPrioMsgs = true;
        }
      }
      else
      {
        if (pPacket->m_recoveryReplay)
        {
          CLog::Log(LOGWARNING, "RECOVERYINPUT deferred epoch={} sequence={} pts={:.3f}",
                    m_pictureEpoch, pPacket->m_recoveryReplaySequence, pPacket->pts);
        }

        SendMessageBack(pMsg);
        onlyPrioMsgs = true;
      }
    }
  }
}

void CVideoPlayerVideo::UpdatePlayerInfo()
{
  m_processInfo.SetVideoLiveBitRate(GetVideoBitrate());
  m_processInfo.SetVideoQueueLevel(std::min(99, m_messageQueue.GetLevel()));
  m_processInfo.SetVideoQueueDataLevel(std::min(99, m_messageQueue.GetLevel(true)));
}

bool CVideoPlayerVideo::StartNewDecoderGeneration(DecoderGenerationReason reason,
                                                  LastFramePolicy lastFramePolicy)
{
  if (lastFramePolicy == LastFramePolicy::INVALIDATE && reason == DecoderGenerationReason::FLUSH &&
      !m_renderManager.PrepareRendererFlushForAsyncExecution(
          {RenderFlushReason::TIMELINE_INVALIDATION}))
  {
    return false;
  }

  const uint32_t previousEpoch = m_pictureEpoch;
  uint32_t nextEpoch = previousEpoch + 1;
  if (nextEpoch == 0)
    ++nextEpoch;

  if (lastFramePolicy == LastFramePolicy::INVALIDATE)
  {
    m_renderManager.UpdateSourceLifetimeEpoch(
        nextEpoch, reason == DecoderGenerationReason::FLUSH ? "FLUSH" : "DECODER_GENERATION");
  }

  m_pictureEpoch = nextEpoch;

  // Sequence numbers are scoped to an epoch. Resetting here makes the
  // generation boundary the sole authority for decoded picture identity.
  m_pictureSequence = 0;

  if (lastFramePolicy == LastFramePolicy::INVALIDATE)
  {
    if (reason != DecoderGenerationReason::FLUSH)
      m_renderManager.ResetPresentation();
  }
  else
    m_renderManager.DiscardBuffer(CRenderManager::RenderDiscardReason::PRESERVE_FLUSH);

  m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::UNKNOWN;
  switch (reason)
  {
    case DecoderGenerationReason::STARTUP:
      m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::OPEN;
      break;
    case DecoderGenerationReason::RESET:
      m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::DECODER_RESET;
      break;
    case DecoderGenerationReason::FLUSH:
      m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::FLUSH;
      break;
    case DecoderGenerationReason::STREAM_CHANGE:
      m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::FORMAT_CHANGE;
      break;
    case DecoderGenerationReason::DECODER_FLUSH:
      m_contributorLifecycleReason = KODI::VIDEO::VideoLifecycleTransitionReason::DECODER_RESET;
      break;
    case DecoderGenerationReason::DECODER_REOPEN:
      m_contributorLifecycleReason =
          KODI::VIDEO::VideoLifecycleTransitionReason::STREAM_RECONFIGURE;
      break;
  }

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "DECODERGEN transition oldTimeline={} newTimeline={} oldEpoch={} newEpoch={} reason={} "
      "lastFramePolicy={}",
      m_pClock ? m_pClock->GetTimelineGeneration() : 0,
      m_pClock ? m_pClock->GetTimelineGeneration() : 0, previousEpoch, m_pictureEpoch,
      KODI::VIDEO::VideoLifecycleTransitionReasonName(m_contributorLifecycleReason),
      lastFramePolicy == LastFramePolicy::INVALIDATE ? "invalidate" : "preserve");
  return true;
}

void CVideoPlayerVideo::RequestPresentationRecovery()
{
  m_forceNextPicture = true;
}

CVideoPlayerVideo::RendererFallbackExecutionResult CVideoPlayerVideo::
    ConsumeRendererFallbackObservation()
{
  if (!m_pClock || !m_pVideoCodec)
    return RendererFallbackExecutionResult::NONE;

  const uint64_t currentTimelineGeneration = m_pClock->GetTimelineGeneration();

  const auto observation = m_renderManager.GetFrameRealizationFailureObservation(
      currentTimelineGeneration, m_lastRendererFallbackObservationSerial);

  if (!observation)
    return RendererFallbackExecutionResult::NONE;

  // Mark the exact event observed before classification or any side effect.
  // Re-entry cannot consume this same realization-failure event again.
  m_lastRendererFallbackObservationSerial = observation->serial;

  const RendererFallbackPolicyInput input{observation->routeFailure, observation->routeKind,
                                          observation->resourceRole, observation->sourceLayoutKind,
                                          observation->resourceRequirement};

  const RendererFallbackPolicyAction action = ClassifyRendererFallbackPolicy(input);

  CLog::Log(LOGWARNING,
            "RENDERER-FALLBACK observed serial={} timeline={} "
            "identity={}:{}:{} routeFailure={} routeKind={} "
            "resourceRole={} sourceLayout={} requirement={} action={}",
            observation->serial, currentTimelineGeneration, observation->identity.epoch,
            observation->identity.sequence, observation->identity.timelineGeneration,
            static_cast<int>(observation->routeFailure), static_cast<int>(observation->routeKind),
            static_cast<int>(observation->resourceRole),
            static_cast<int>(observation->sourceLayoutKind),
            static_cast<int>(observation->resourceRequirement), static_cast<int>(action));

  // B3-D wires only the first execution path proven by the audit:
  //
  //   REQUEST_LOWER_DECODE_RESOURCE
  //       -> generic codec preparation request
  //       -> existing VideoPlayer decoder-reopen/replay lifecycle.
  //
  // Other B3-C actions remain observable but deliberately unwired until
  // their ownership-safe execution mechanisms are separately proven.
  if (action != RendererFallbackPolicyAction::REQUEST_LOWER_DECODE_RESOURCE)
  {
    CLog::Log(LOGDEBUG, "RENDERER-FALLBACK execution deferred serial={} action={}",
              observation->serial, static_cast<int>(action));

    return RendererFallbackExecutionResult::NONE;
  }

  if (!m_pVideoCodec->RequestLowerResourceDecodeRoute())
  {
    CLog::Log(LOGERROR,
              "RENDERER-FALLBACK lower-resource request rejected "
              "serial={} timeline={} identity={}:{}:{}; "
              "containing playback rather than reusing failed route",
              observation->serial, currentTimelineGeneration, observation->identity.epoch,
              observation->identity.sequence, observation->identity.timelineGeneration);

    // Existing VideoPlayer fail-closed authority. Do not keep decoding
    // through the route that the classifier already rejected.
    m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
    StopThread();

    return RendererFallbackExecutionResult::CONTAINED;
  }

  CLog::Log(LOGWARNING,
            "RENDERER-FALLBACK lower-resource request accepted "
            "serial={} timeline={} identity={}:{}:{} "
            "action=decoder-reopen",
            observation->serial, currentTimelineGeneration, observation->identity.epoch,
            observation->identity.sequence, observation->identity.timelineGeneration);

  return RendererFallbackExecutionResult::DECODER_REOPEN;
}

bool CVideoPlayerVideo::ProcessDecoderOutput(double& frametime, double& pts)
{
  // A realization failure belongs to a previously submitted presentation.
  // Consume its exact policy evidence on the VideoPlayer video thread before
  // asking the current decoded-resource route for another picture.
  const RendererFallbackExecutionResult rendererFallbackResult =
      ConsumeRendererFallbackObservation();

  if (rendererFallbackResult == RendererFallbackExecutionResult::CONTAINED)
  {
    m_decodePicture.Reset();
    return false;
  }

  const bool rendererFallbackRequestsDecoderReopen =
      rendererFallbackResult == RendererFallbackExecutionResult::DECODER_REOPEN;

  // Decode into a fresh production object. m_picture remains the retained
  // presentation candidate while OutputPicture retries or repeats a still frame.
  m_decodePicture.Reset();

  CDVDVideoCodec::VCReturn decoderState{CDVDVideoCodec::VC_NONE};

  if (!rendererFallbackRequestsDecoderReopen)
  {
    decoderState = m_pVideoCodec->GetPicture(&m_decodePicture);
  }

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::DECODER, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(decoderState), rendererFallbackRequestsDecoderReopen ? 1 : 0,
      {m_decodePicture.sourcePacketSequence, std::bit_cast<uint64_t>(m_decodePicture.pts),
       m_decodePicture.sourceColorState.layout.decodedWidth,
       m_decodePicture.sourceColorState.layout.decodedHeight,
       static_cast<uint64_t>(m_decodePicture.sourceColorState.layout.pixelFormat),
       m_decodePicture.vulkanDecodedPicture ? 1ULL : 0ULL, 0, 0, 0, 0, 0, 0});

  if (decoderState == CDVDVideoCodec::VC_BUFFER)
  {
    return false;
  }

  // if decoder was flushed, restore from an owned recovery segment or wait for one
  if (decoderState == CDVDVideoCodec::VC_FLUSHED)
  {
    const bool hasRecoveryBoundary = m_recovery.HasRecoveryBoundary();

    CLog::Log(LOGWARNING,
              "VIDEORECOVERY begin VC_FLUSHED epoch={} replayPackets={} recoveryBoundary={}",
              m_pictureEpoch, m_recovery.PacketCount(), hasRecoveryBoundary);

    if (hasRecoveryBoundary)
    {
      auto replayPackets = m_recovery.BeginReplay();
      uint64_t replaySequence = 0;

      for (auto it = replayPackets.rbegin(); it != replayPackets.rend(); ++it)
      {
        auto msg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(it->message);
        DemuxPacket* replayPacket = msg->GetPacket();

        replayPacket->m_recoveryReplay = true;
        replayPacket->m_recoveryReplaySequence = replaySequence++;

        CLog::Log(LOGWARNING,
                  "RECOVERYQUEUE type=flush sequence={} pts={:.3f} boundary={} recoveryPoint={}",
                  replayPacket->m_recoveryReplaySequence, replayPacket->pts,
                  replayPacket->m_recoveryBoundary, replayPacket->recoveryPoint);

        SendMessage(msg, 10);
      }
    }

    m_pVideoCodec->SetPictureEpoch(m_pictureEpoch,
                                   KODI::VIDEO::VideoLifecycleTransitionReason::DECODER_RESET);
    m_pVideoCodec->Reset();
    StartNewDecoderGeneration(DecoderGenerationReason::DECODER_FLUSH, LastFramePolicy::INVALIDATE);

    if (hasRecoveryBoundary)
      m_recovery.BeginConvergence();
    else
      m_recovery.BeginWaitingForBoundary();

    //picture.iFlags &= ~DVP_FLAG_ALLOCATED;

    CLog::Log(LOGWARNING, "VIDEORECOVERY VC_FLUSHED ready epoch={} waitingForBoundary={}",
              m_pictureEpoch, m_recovery.IsWaitingForBoundary());

    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_REOPEN || rendererFallbackRequestsDecoderReopen)
  {
    const bool hasRecoveryBoundary = m_recovery.HasRecoveryBoundary();

    CLog::Log(LOGWARNING,
              "VIDEORECOVERY begin decoder-reopen trigger={} "
              "epoch={} replayPackets={} recoveryBoundary={}",
              rendererFallbackRequestsDecoderReopen ? "renderer-fallback" : "codec", m_pictureEpoch,
              m_recovery.PacketCount(), hasRecoveryBoundary);

    if (hasRecoveryBoundary)
    {
      auto replayPackets = m_recovery.BeginReplay();
      uint64_t replaySequence = 0;

      for (auto it = replayPackets.rbegin(); it != replayPackets.rend(); ++it)
      {
        auto msg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(it->message);
        DemuxPacket* replayPacket = msg->GetPacket();

        replayPacket->m_recoveryReplay = true;
        replayPacket->m_recoveryReplaySequence = replaySequence++;

        CLog::Log(LOGWARNING,
                  "RECOVERYQUEUE type=reopen sequence={} pts={:.3f} boundary={} recoveryPoint={}",
                  replayPacket->m_recoveryReplaySequence, replayPacket->pts,
                  replayPacket->m_recoveryBoundary, replayPacket->recoveryPoint);

        SendMessage(msg, 10);
      }

      CLog::Log(LOGWARNING, "VIDEORECOVERY packets requeued epoch={}", m_pictureEpoch);
    }

    m_recovery.BeginReopen();
    m_pVideoCodec->SetPictureEpoch(m_pictureEpoch,
                                   KODI::VIDEO::VideoLifecycleTransitionReason::STREAM_RECONFIGURE);
    m_pVideoCodec->Reopen();

    StartNewDecoderGeneration(DecoderGenerationReason::DECODER_REOPEN, LastFramePolicy::INVALIDATE);
    RequestPresentationRecovery();

    CLog::Log(LOGWARNING, "VIDEORECOVERY codec reopened epoch={}", m_pictureEpoch);

    if (ShouldWaitForDecoderRecoveryBoundary(hasRecoveryBoundary,
                                             m_syncState == IDVDStreamPlayer::SYNC_STARTING))
    {
      // Mid-playback recovery without an owned random-access boundary must
      // wait until the demuxer supplies one.
      m_recovery.BeginWaitingForBoundary();
    }
    else
    {
      // A startup decoder fallback has no prior decoding segment against
      // which it must converge. Let the reopened decoder consume the normal
      // incoming stream and make its first valid picture the recovery
      // candidate.
      m_recovery.BeginConvergence();
    }

    CLog::Log(LOGWARNING, "VIDEORECOVERY render buffer discarded epoch={} waitingForBoundary={}",
              m_pictureEpoch, m_recovery.IsWaitingForBoundary());

    return false;
  }

  // if decoder had an error, tell it to reset to avoid more problems
  if (decoderState == CDVDVideoCodec::VC_ERROR)
  {
    CLog::Log(LOGDEBUG, "CVideoPlayerVideo - video decoder returned error");
    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_FATAL)
  {
    CLog::Log(LOGERROR, "CVideoPlayerVideo - video decoder reported a terminal failure");
    m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
    StopThread();
    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_EOF)
  {
    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING)
    {
      SStartMsg msg;
      msg.player = VideoPlayer_VIDEO;
      msg.cachetime = DVD_MSEC_TO_TIME(50);
      msg.cachetotal = DVD_MSEC_TO_TIME(100);
      msg.timestamp = DVD_NOPTS_VALUE;
      msg.timestampPending = true;
      m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
    }
    return false;
  }

  // check for a new picture
  if (decoderState == CDVDVideoCodec::VC_PICTURE)
  {
    // Publish a complete, freshly reset decoder result atomically to the
    // presentation path. CopyRef retains the decoder buffer for m_picture.
    m_picture.CopyRef(m_decodePicture);
    m_decodePicture.Reset();
    m_picture.sourceCodedFormat = m_hints.sourceCodedFormat;

    if (!AssignDecodedPictureIdentity(m_picture.identity, m_pictureEpoch,
                                      m_pClock->GetTimelineGeneration(), m_pictureSequence))
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::DECODER, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(decoderState), 1,
          {m_picture.sourcePacketSequence, m_pictureEpoch, m_pClock->GetTimelineGeneration(), 0, 0,
           0, 0, 0, 0, 0, 0, 0});
      // Expected after a seek or flush: the picture belongs to the discarded epoch.
      CLog::Log(LOGDEBUG,
                "CVideoPlayerVideo - dropping stale decoder picture epoch={} "
                "sequence={} timeline={} currentEpoch={}",
                m_picture.identity.epoch, m_picture.identity.sequence,
                m_picture.identity.timelineGeneration, m_pictureEpoch);

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }

      return true;
    }

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::DECODER, KODI::UTILS::FlightEvent::ADMIT, 1, 0,
        {m_picture.identity.epoch, m_picture.identity.sequence,
         m_picture.identity.timelineGeneration, m_picture.sourcePacketSequence,
         std::bit_cast<uint64_t>(m_picture.pts), m_picture.sourceColorState.layout.decodedWidth,
         m_picture.sourceColorState.layout.decodedHeight,
         static_cast<uint64_t>(m_picture.sourceColorState.layout.pixelFormat),
         m_picture.vulkanDecodedPicture ? 1ULL : 0ULL, 0, 0, 0});

    CLog::Log(LOGDEBUG,
              "VIDEOPACKET player-picture packetSequence={} decodedSequence={} "
              "generation={} pictureEpoch={}",
              m_picture.sourcePacketSequence, m_picture.identity.sequence,
              m_picture.identity.timelineGeneration, m_picture.identity.epoch);

    m_recovery.CompleteConvergence();

    bool hasTimestamp = true;

    m_picture.iDuration = frametime;

    // validate picture timing,
    // if both dts/pts invalid, use pts calculated from picture.iDuration
    // if pts invalid use dts, else use picture.pts as passed
    if (m_picture.dts == DVD_NOPTS_VALUE && m_picture.pts == DVD_NOPTS_VALUE)
    {
      m_picture.pts = pts;
      hasTimestamp = false;
    }
    else if (m_picture.pts == DVD_NOPTS_VALUE)
      m_picture.pts = m_picture.dts;

    // use forced aspect if any
    if (m_fForcedAspectRatio != 0.0f)
    {
      m_picture.iDisplayWidth = (int)(m_picture.iDisplayHeight * m_fForcedAspectRatio);
      if (m_picture.iDisplayWidth > m_picture.iWidth)
      {
        m_picture.iDisplayWidth = m_picture.iWidth;
        m_picture.iDisplayHeight = (int)(m_picture.iDisplayWidth / m_fForcedAspectRatio);
      }
    }

    // set stereo mode if not set by decoder
    if (m_picture.stereoMode.empty())
    {
      std::string stereoMode;
      switch (static_cast<RenderStereoMode>(m_processInfo.GetVideoSettings().m_StereoMode))
      {
        case RenderStereoMode::SPLIT_VERTICAL:
          stereoMode = "left_right";
          if (m_processInfo.GetVideoSettings().m_StereoInvert)
            stereoMode = "right_left";
          break;
        case RenderStereoMode::SPLIT_HORIZONTAL:
          stereoMode = "top_bottom";
          if (m_processInfo.GetVideoSettings().m_StereoInvert)
            stereoMode = "bottom_top";
          break;
        default:
          stereoMode = m_hints.stereo_mode;
          break;
      }
      if (!stereoMode.empty() && stereoMode != "mono")
      {
        m_picture.stereoMode = stereoMode;
      }
    }

    // if frame has a pts (usually originating from demux packet), use that
    if (m_picture.pts != DVD_NOPTS_VALUE)
    {
      pts = m_picture.pts;
    }

    double extraDelay = 0.0;
    if (m_picture.iRepeatPicture)
    {
      extraDelay = m_picture.iRepeatPicture * m_picture.iDuration;
      m_picture.iDuration += extraDelay;
    }

    m_picture.pts = pts + extraDelay;

    if (m_forceNextPicture)
    {
      const double clock = m_pClock->GetClock();
      CLog::Log(LOGDEBUG,
                "VIDEOTIMING recovered decoder frame={}:{} timeline={} pts={:.3f} "
                "clock={:.3f} diffMs={:.3f}",
                m_picture.identity.epoch, m_picture.identity.sequence,
                m_picture.identity.timelineGeneration, m_picture.pts, clock,
                static_cast<double>(DVD_TIME_TO_MSEC(m_picture.pts - clock)));
    }

    // guess next frame pts. iDuration is always valid
    if (m_speed != 0)
      pts += m_picture.iDuration * m_speed / abs(m_speed);

    m_pendingVideoStartTimestamp =
        hasTimestamp ? std::optional<double>{VideoStartTimestamp(
                           true, pts, m_renderManager.GetDelay())}
                     : std::nullopt;
    m_outputSate = OutputPicture(&m_picture);

    if (m_outputSate == OUTPUT_AGAIN || m_outputSate == OUTPUT_RUNTIME_PENDING ||
        m_outputSate == OUTPUT_RUNTIME_PREPARATION_PENDING)
    {
      return true;
    }
    else if (m_outputSate == OUTPUT_ABORT)
    {
      m_pendingVideoStartTimestamp.reset();
      return false;
    }
    else
      CompletePictureOutput();

    frametime = (double)DVD_TIME_BASE / m_fFrameRate;
  }

  return true;
}

void CVideoPlayerVideo::CompletePictureOutput()
{
  if (m_outputSate == OUTPUT_DROPPED && !(m_picture.iFlags & DVP_FLAG_DROPPED))
  {
    m_iDroppedFrames++;
    m_ptsTracker.Flush();
  }

  if (m_syncState == IDVDStreamPlayer::SYNC_STARTING && m_outputSate != OUTPUT_DROPPED &&
      m_outputSate != OUTPUT_ABORT && !(m_picture.iFlags & DVP_FLAG_DROPPED))
  {
    m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
    SStartMsg msg;
    msg.player = VideoPlayer_VIDEO;
    msg.cachetime = DVD_MSEC_TO_TIME(50); //! @todo implement
    msg.cachetotal = DVD_MSEC_TO_TIME(100); //! @todo implement
    msg.timestamp = m_pendingVideoStartTimestamp.value_or(DVD_NOPTS_VALUE);
    m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
  }
  m_pendingVideoStartTimestamp.reset();
  m_unpublishedRuntimePreparationRetries = 0;
}

void CVideoPlayerVideo::OnExit()
{
  m_pendingVideoStartTimestamp.reset();
  m_unpublishedRuntimePreparationRetries = 0;
  CLog::Log(LOGINFO, "thread end: video_thread");
}

void CVideoPlayerVideo::SetSpeed(int speed)
{
  if (m_messageQueue.IsInited())
    SendMessage(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SETSPEED, speed), 1);
  else
    m_speed = speed;
}

void CVideoPlayerVideo::Flush(bool sync, VideoFlushPolicy policy, double boundaryPts)
{
  /* flush using message as this gets called from VideoPlayer thread */
  /* and any demux packet that has been taken out of queue need to */
  /* be disposed of before we flush */
  SendMessage(std::make_shared<CDVDMsgType<SVideoFlushMsg>>(
                  CDVDMsg::GENERAL_FLUSH, SVideoFlushMsg{sync, policy, boundaryPts}),
              1);
  AbortOutput();
}

void CVideoPlayerVideo::ProcessOverlays(const VideoPicture* pSource,
                                        double pts,
                                        const CRenderManager::PresentationReservation& reservation)
{
  // remove any overlays that are out of time
  if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
    m_pOverlayContainer->CleanUp(pts - m_iSubtitleDelay);

  VecOverlays overlays;

  {
    std::unique_lock lock(*m_pOverlayContainer);

    VecOverlays* pVecOverlays = m_pOverlayContainer->GetOverlays();
    auto it = pVecOverlays->begin();

    //Check all overlays and render those that should be rendered, based on time and forced
    //Both forced and subs should check timing
    while (it != pVecOverlays->end())
    {
      std::shared_ptr<CDVDOverlay>& pOverlay = *it++;
      if (!pOverlay->bForced && !m_bRenderSubs)
        continue;

      double pts2 = pOverlay->bForced ? pts : pts - m_iSubtitleDelay;

      if ((pOverlay->iPTSStartTime <= pts2 &&
           (pOverlay->iPTSStopTime > pts2 || pOverlay->iPTSStopTime == 0LL)))
      {
        if (pOverlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
          overlays.insert(overlays.end(),
                          static_cast<CDVDOverlayGroup&>(*pOverlay).m_overlays.begin(),
                          static_cast<CDVDOverlayGroup&>(*pOverlay).m_overlays.end());
        else
          overlays.push_back(pOverlay);
      }
    }

    for (it = overlays.begin(); it != overlays.end(); ++it)
    {
      double pts2 = (*it)->bForced ? pts : pts - m_iSubtitleDelay;
      m_renderManager.AddOverlay(*it, pts2, reservation);
    }

    // Subtitle diagnostic category: log each change in what this frame hands to the renderer.
    if (::KODI::UTILS::VideoDiagnosticControl::IsEnabled(
            ::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE))
    {
      static bool s_lastRenderSubs{};
      static size_t s_lastContainer{SIZE_MAX};
      static size_t s_lastMatched{SIZE_MAX};
      static int s_lastSync{-1};
      const size_t containerSize = pVecOverlays->size();
      if (s_lastRenderSubs != m_bRenderSubs || s_lastContainer != containerSize ||
          s_lastMatched != overlays.size() || s_lastSync != static_cast<int>(m_syncState))
      {
        s_lastRenderSubs = m_bRenderSubs;
        s_lastContainer = containerSize;
        s_lastMatched = overlays.size();
        s_lastSync = static_cast<int>(m_syncState);
        const auto& first = pVecOverlays->empty() ? nullptr : pVecOverlays->front();
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            ::KODI::UTILS::VideoDiagnosticCategory::SUBTITLE, LOGDEBUG,
            "SUBTITLE-DIAG process pts={:.3f} renderSubs={} sync={} delay={:.3f} "
            "container={} matched={} firstType={} firstForced={} firstStart={:.3f} "
            "firstStop={:.3f} handle={}",
            pts / DVD_TIME_BASE, m_bRenderSubs, static_cast<int>(m_syncState),
            m_iSubtitleDelay / DVD_TIME_BASE, containerSize, overlays.size(),
            first ? (first->IsOverlayType(DVDOVERLAY_TYPE_GROUP)   ? 5
                     : first->IsOverlayType(DVDOVERLAY_TYPE_SSA)   ? 4
                     : first->IsOverlayType(DVDOVERLAY_TYPE_IMAGE) ? 3
                     : first->IsOverlayType(DVDOVERLAY_TYPE_TEXT)  ? 2
                     : first->IsOverlayType(DVDOVERLAY_TYPE_SPU)   ? 1
                                                                   : 0)
                  : -1,
            first ? first->bForced : false, first ? first->iPTSStartTime / DVD_TIME_BASE : -1.0,
            first ? first->iPTSStopTime / DVD_TIME_BASE : -1.0, reservation.handle.index);
      }
    }
  }
}

CVideoPlayerVideo::EOutputState CVideoPlayerVideo::OutputPicture(VideoPicture* pPicture)
{
  auto outputAdmission = m_outputAdmission.TryAdmit();
  if (!outputAdmission)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-CODEC-LOOP output-result=OUTPUT_DROPPED waitReason=OUTPUT_ADMISSION_CLOSED "
        "primarySequence={} timeline={} paused={} syncState={}",
        pPicture ? pPicture->sourceContributorIdentity.packetSequence : 0,
        pPicture ? pPicture->sourceContributorIdentity.timelineGeneration : 0, m_paused,
        static_cast<int>(m_syncState));
    pPicture->Reset();
    return OUTPUT_DROPPED;
  }

  m_bAbortOutput = false;
  const bool forceNextPicture = m_forceNextPicture;

  if (IsStaleRecoveryPicture(forceNextPicture, m_recoveryBoundaryPts, pPicture->pts))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VIDEORECOVERY reject stale frame pts={} boundary={} epoch={} sequence={}",
        pPicture->pts, m_recoveryBoundaryPts, pPicture->identity.epoch,
        pPicture->identity.sequence);

    return OUTPUT_DROPPED;
  }

  if (m_processInfo.GetVideoStereoMode() != pPicture->stereoMode)
  {
    m_processInfo.SetVideoStereoMode(pPicture->stereoMode);
    // signal about changes in video parameters
    m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  }

  double config_framerate = m_bFpsInvalid ? 0.0 : m_fFrameRate;
  if (m_processInfo.GetVideoInterlaced())
  {
    if (MathUtils::FloatEquals(config_framerate, 25.0, 0.02))
      config_framerate = 50.0;
    else if (MathUtils::FloatEquals(config_framerate, 29.97, 0.02))
      config_framerate = 59.94;
  }

  int sorient = m_processInfo.GetVideoSettings().m_Orientation;
  int orientation = sorient != 0 ? (sorient + m_hints.orientation) % 360 : m_hints.orientation;

  const int codecReferences = m_pVideoCodec->GetAllowedReferences();
  // Slot zero is reserved, so the renderer needs at least three total
  // slots to provide two usable presentation buffers.
  const int renderReferences = std::min(std::max(codecReferences + 2, 3), 8);

  if (!m_renderManager.Configure(*pPicture, static_cast<float>(config_framerate), orientation,
                                 renderReferences))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-CODEC-LOOP output-result=OUTPUT_ABORT waitReason=RENDER_MANAGER_CONFIGURE_FAILED "
        "primarySequence={} timeline={} paused={} syncState={} renderReferences={}",
        pPicture->sourceContributorIdentity.packetSequence,
        pPicture->sourceContributorIdentity.timelineGeneration, m_paused,
        static_cast<int>(m_syncState), renderReferences);
    CLog::Log(LOGERROR, "{} - failed to configure renderer", __FUNCTION__);
    return OUTPUT_ABORT;
  }

  //try to calculate the framerate
  m_ptsTracker.Add(pPicture->pts);
  if (!m_stalled)
    CalcFrameRate();

  // signal to clock what our framerate is, it may want to adjust it's
  // speed to better match with our video renderer's output speed
  m_pClock->UpdateFramerate(m_fFrameRate);

  // calculate the time we need to delay this picture before displaying
  double iPlayingClock, iCurrentClock;

  iPlayingClock = m_pClock->GetClock(iCurrentClock, false); // snapshot current clock

  // Recovery timing is provisional until the renderer accepts the picture.
  // Schedule the candidate as if its PTS were current without mutating clock ownership.
  if (forceNextPicture)
    iPlayingClock = pPicture->pts;

  if (forceNextPicture)
  {
    CLog::Log(LOGDEBUG,
              "VIDEOTIMING output frame={}:{} timeline={} pts={:.3f} "
              "playingClock={:.3f} currentClock={:.3f} diffMs={:.3f}",
              pPicture->identity.epoch, pPicture->identity.sequence,
              pPicture->identity.timelineGeneration, pPicture->pts, iPlayingClock, iCurrentClock,
              static_cast<double>(DVD_TIME_TO_MSEC(pPicture->pts - iPlayingClock)));
  }

  if (m_speed < 0)
  {
    double renderPts;
    int queued, discard;
    int lateframes;
    double inputPts = m_droppingStats.m_lastPts;
    m_renderManager.GetStats(lateframes, renderPts, queued, discard);
    if (pPicture->pts > renderPts || queued > 0)
    {
      if (inputPts >= renderPts)
      {
        m_rewindStalled = true;
        CThread::Sleep(50ms);
      }
      return OUTPUT_DROPPED;
    }
    else if (pPicture->pts < iPlayingClock)
    {
      return OUTPUT_DROPPED;
    }
  }

  if ((pPicture->iFlags & DVP_FLAG_DROPPED))
  {
    m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
    CLog::Log(LOGDEBUG, "{} - dropped in output", __FUNCTION__);
    return OUTPUT_DROPPED;
  }

  auto timeToDisplay = std::chrono::milliseconds(DVD_TIME_TO_MSEC(pPicture->pts - iPlayingClock));

  // make sure waiting time is not negative
  std::chrono::milliseconds maxWaitTime = std::min(std::max(timeToDisplay + 500ms, 50ms), 500ms);
  // don't wait when going ff
  if (m_speed > DVD_PLAYSPEED_NORMAL)
    maxWaitTime = std::max(timeToDisplay, 0ms);
  const bool frameAdvance = m_processInfo.IsFrameAdvance();
  const CRenderManager::PresentationRequestType presentationRequest =
      forceNextPicture ? CRenderManager::PresentationRequestType::RECOVERY
      : frameAdvance   ? CRenderManager::PresentationRequestType::FRAME_ADVANCE
                       : CRenderManager::PresentationRequestType::NORMAL;

  using namespace KODI::WINDOWING;
  const auto& contentIdentity = m_hints.displayAdaptationContent;
  PlaybackVideoContentEvidence adaptationEvidence;
  if (contentIdentity.IsValid())
  {
    using KODI::VIDEO::VideoSourceScanType;
    const auto qualifiedScan = [](const auto& scan) -> std::optional<VideoScanType>
    {
      if (!scan.IsScanQualified())
        return std::nullopt;
      if (scan.scan == VideoSourceScanType::PROGRESSIVE)
        return VideoScanType::PROGRESSIVE;
      if (scan.scan == VideoSourceScanType::INTERLACED)
        return VideoScanType::INTERLACED;
      return std::nullopt;
    };
    adaptationEvidence = MakePlaybackVideoContentEvidence(
        contentIdentity.session, contentIdentity.revision, pPicture->iWidth, pPicture->iHeight,
        m_hints.fpsrate, m_hints.fpsscale, m_hints.vfr, m_hints.stills, true,
        qualifiedScan(pPicture->sourceScanState), qualifiedScan(pPicture->executionScanState),
        ExactPositiveRationalFromFloat(static_cast<float>(config_framerate)));
  }
  const KODI::VIDEO::VideoColorPolicyResult colorPolicy = m_renderManager.ResolveColorPolicy(
      *pPicture, contentIdentity.IsValid() ? &adaptationEvidence : nullptr);
  // Report the prospective route before actual presentation admission. The parent joins it
  // only with the same playback content and current decoded source lifetime.
  if (adaptationEvidence.IsValid() &&
      (adaptationEvidence.nativeColourRequirement.value || m_lastDecodedAdaptationEvidence) &&
      (!m_lastDecodedAdaptationEvidence ||
       m_lastDecodedAdaptationEvidence->content != adaptationEvidence ||
       VideoSourceLifetimeIdentity::FromPicture(m_lastDecodedAdaptationEvidence->picture) !=
           VideoSourceLifetimeIdentity::FromPicture(pPicture->identity)))
  {
    const DecodedDisplayAdaptationEvidence decoded{pPicture->identity, adaptationEvidence};
    if (m_messageParent.Put(std::make_shared<CDVDMsgType<DecodedDisplayAdaptationEvidence>>(
            CDVDMsg::PLAYER_DECODED_DISPLAY_ADAPTATION_EVIDENCE, decoded)) == MSGQ_OK)
      m_lastDecodedAdaptationEvidence = decoded;
  }
  // Application participation is derived from the first qualified source/output contract, not
  // from player-open callbacks. The RenderManager publishes an immutable identity snapshot to
  // the window-system owner; only that owner mutates application policy/runtime intent.
  m_renderManager.PublishQualifiedRuntimeContentRequirement(*pPicture, colorPolicy);

  m_renderManager.HandleGUIRenderStarvation();
  // Timestamp-qualified ordinary progressive output can shed an expired decoded picture
  // under established backend pressure without dropping compressed reference packets.
  const bool allowBackendPictureDeadline =
      m_syncState == IDVDStreamPlayer::SYNC_INSYNC && m_speed == DVD_PLAYSPEED_NORMAL &&
      !m_paused && !m_stalled && !forceNextPicture && !frameAdvance && !m_bFpsInvalid &&
      !m_hints.vfr && !m_hints.stills && m_pendingVideoStartTimestamp.has_value() &&
      pPicture->sourceScanState.IsScanQualified() &&
      pPicture->sourceScanState.scan == KODI::VIDEO::VideoSourceScanType::PROGRESSIVE &&
      pPicture->iRepeatPicture == 0.0 && m_messageQueue.GetDataSize() > 0;
  const CRenderManager::BufferWaitOutcome waitOutcome = m_renderManager.WaitForBuffer(
      m_bAbortOutput, maxWaitTime, [this]() { return m_messageQueue.HasPriorityMessages(); },
      pPicture->identity, presentationRequest, pPicture, &colorPolicy,
      allowBackendPictureDeadline);
  if (!outputAdmission)
  {
    if (waitOutcome.reservation.IsValid())
      m_renderManager.CancelPresentation(waitOutcome.reservation);
    pPicture->Reset();
    return OUTPUT_DROPPED;
  }

  if (waitOutcome.result == CRenderManager::BufferWaitResult::BACKEND_PICTURE_EXPIRED)
  {
    m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
    return OUTPUT_DROPPED;
  }

  if (ShouldRetryVideoOutput(waitOutcome.result))
  {
    // ALREADY_SATISFIED means the held paused presentation satisfies display
    // output; it does not mean this newly decoded picture was consumed.
    if (waitOutcome.reservation.IsValid())
      m_renderManager.CancelPresentation(waitOutcome.reservation);

    // The render buffer pool can fill up in trick-play FF, with more new pictures decoded than
    // are taken out at the display rate.
    // Drop the picture to let the renderer naturally drain the pool and make room for next iteration.
    // It will receive the most current new picture instead of whatever was decoded first (likely stale)
    if (m_speed > DVD_PLAYSPEED_NORMAL)
    {
      m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
      return OUTPUT_DROPPED;
    }

    if (m_speed != DVD_PLAYSPEED_PAUSE &&
        waitOutcome.result == CRenderManager::BufferWaitResult::TIMEOUT)
      CLog::Log(LOGWARNING, "{} - timeout waiting for buffer", __FUNCTION__);

    return OUTPUT_AGAIN;
  }

  ProcessOverlays(pPicture, pPicture->pts, waitOutcome.reservation);

  const EINTERLACEMETHOD deintMethod = m_processInfo.ResolveVideoDeinterlacingMethod(
      m_processInfo.GetVideoSettings().m_InterlaceMethod);

  const CRenderManager::PictureSubmissionOutcome submission =
      m_renderManager.AddVideoPicture(*pPicture, m_bAbortOutput, deintMethod, presentationRequest,
                                      waitOutcome.reservation, colorPolicy);
  if (!submission.Accepted())
  {
    const bool capacityRetry =
        submission.result == CRenderManager::PictureSubmissionResult::BACKEND_CAPACITY_BLOCKED;
    const bool graphOperationBusy =
        submission.result == CRenderManager::PictureSubmissionResult::GRAPH_OPERATION_BUSY;
    const bool runtimePreparationRetry =
        submission.result == CRenderManager::PictureSubmissionResult::RUNTIME_PREPARATION_PENDING;
    const bool runtimeTransitionRetry =
        submission.result == CRenderManager::PictureSubmissionResult::RUNTIME_TRANSITION_PENDING;
    const bool retryableSubmission = capacityRetry || graphOperationBusy ||
                                     runtimePreparationRetry || runtimeTransitionRetry;
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        retryableSubmission ? LOGDEBUG : LOGWARNING,
        "SUBMISSION-DIAG caller result={} resources=free:{}/reservations:{}/retiring:{} "
        "backendCapacity:{}/producerBlock:{}/admission:{}",
        static_cast<int>(submission.result), submission.resources.logicalFreeSlots,
        submission.resources.reservationSlots, submission.resources.retiringLifetimes,
        static_cast<int>(submission.resources.backendCapacity),
        static_cast<int>(submission.resources.producerBlock), submission.resources.admissionOpen);
    // Existing capacity pressure, CPU graph contention and a matching staged output-runtime
    // transition are retryable: preserve this decoded picture and re-enter the normal
    // output/admission path. Other rejection classes retain their existing terminal behavior.
    if (runtimePreparationRetry)
    {
      if (!CanRetryUnpublishedRuntimePreparation(m_unpublishedRuntimePreparationRetries))
      {
        m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
        return OUTPUT_DROPPED;
      }
      ++m_unpublishedRuntimePreparationRetries;
      return OUTPUT_RUNTIME_PREPARATION_PENDING;
    }
    if (retryableSubmission)
      return runtimeTransitionRetry ? OUTPUT_RUNTIME_PENDING : OUTPUT_AGAIN;
    m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
    return OUTPUT_DROPPED;
  }

  if (frameAdvance)
  {
    // The intent admits one new decoded sequence while paused. Consume it
    // only after renderer submission succeeds so retries retain the intent.
    m_processInfo.SetFrameAdvance(false);
  }

  if (forceNextPicture)
  {
    CLog::Log(LOGINFO,
              "CLOCKOWNER request reason=recovery-picture pts={} timeline={} "
              "epoch={} decodedSequence={} packetSequence={} boundary={}",
              pPicture->pts, m_pClock->GetTimelineGeneration(), pPicture->identity.epoch,
              pPicture->identity.sequence, pPicture->sourcePacketSequence, m_recoveryBoundaryPts);

    m_pClock->Discontinuity(pPicture->pts);
    m_renderManager.ShowVideo(true);
    m_forceNextPicture = false;

    CLog::Log(LOGINFO, "VIDEORECOVERY accepted and committed pts={} epoch={} sequence={}",
              pPicture->pts, pPicture->identity.epoch, pPicture->identity.sequence);
  }

  return OUTPUT_NORMAL;
}

std::string CVideoPlayerVideo::GetPlayerInfo()
{
  std::ostringstream s;
  s << "vq:" << std::setw(2) << std::min(99, m_processInfo.GetLevelVQ());
  s << "% " << std::fixed << std::setprecision(3) << m_messageQueue.GetTimeSize();
  s << "s, Mb/s:" << std::fixed << std::setprecision(2)
    << static_cast<double>(GetVideoBitrate()) / (1024.0 * 1024.0);
  s << ", fr:" << std::fixed << std::setprecision(3) << m_fFrameRate;
  s << ", drop:" << m_iDroppedFrames;
  s << ", skip:" << m_renderManager.GetSkippedFrames();

  int pc = m_ptsTracker.GetPatternLength();
  if (pc > 0)
    s << ", pc:" << pc;
  else
    s << ", pc:none";

  return s.str();
}

int CVideoPlayerVideo::GetVideoBitrate()
{
  return (int)m_videoStats.GetBitrate();
}

void CVideoPlayerVideo::ResetFrameRateCalc()
{
  m_fStableFrameRate = 0.0;
  m_iFrameRateCount = 0;
  m_iFrameRateLength = 1;
  m_iFrameRateErr = 0;
  m_bAllowDrop =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0;
}

void CVideoPlayerVideo::LogPresentationState(const char* reason)
{
  m_renderManager.LogPresentationState(reason);
}

double CVideoPlayerVideo::GetCurrentPts()
{
  double renderPts;
  int sleepTime;
  int queued, discard;

  // get render stats
  m_renderManager.GetStats(sleepTime, renderPts, queued, discard);

  if (renderPts == DVD_NOPTS_VALUE)
    return DVD_NOPTS_VALUE;
  else if (m_stalled)
    return DVD_NOPTS_VALUE;
  else if (m_speed == DVD_PLAYSPEED_NORMAL)
  {
    if (renderPts < 0)
      renderPts = 0;
  }
  return renderPts;
}

#define MAXFRAMERATEDIFF 0.01
#define MAXFRAMESERR 1000

void CVideoPlayerVideo::CalcFrameRate()
{
  if (m_iFrameRateLength >= 128 ||
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0)
    return; //don't calculate the fps

  if (!m_ptsTracker.HasFullBuffer())
    return; //we can only calculate the frameduration if m_pullupCorrection has a full buffer

  //see if m_pullupCorrection was able to detect a pattern in the timestamps
  //and is able to calculate the correct frame duration from it
  double frameduration = m_ptsTracker.GetFrameDuration();
  if (m_ptsTracker.VFRDetection())
    frameduration = m_ptsTracker.GetMinFrameDuration();

  if ((frameduration == DVD_NOPTS_VALUE) ||
      ((CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 1) &&
       ((m_ptsTracker.GetPatternLength() > 1) && !m_ptsTracker.VFRDetection())))
  {
    //reset the stored framerates if no good framerate was detected
    m_fStableFrameRate = 0.0;
    m_iFrameRateCount = 0;
    m_iFrameRateErr++;

    if (m_iFrameRateErr == MAXFRAMESERR && m_iFrameRateLength == 1)
    {
      CLog::Log(LOGDEBUG,
                "{} counted {} frames without being able to calculate the framerate, giving up",
                __FUNCTION__, m_iFrameRateErr);
      m_bAllowDrop = true;
      m_iFrameRateLength = 128;
    }
    return;
  }

  double framerate = DVD_TIME_BASE / frameduration;

  //store the current calculated framerate if we don't have any yet
  if (m_iFrameRateCount == 0)
  {
    m_fStableFrameRate = framerate;
    m_iFrameRateCount++;
  }
  //check if the current detected framerate matches with the stored ones
  else if (fabs(m_fStableFrameRate / m_iFrameRateCount - framerate) <= MAXFRAMERATEDIFF)
  {
    m_fStableFrameRate += framerate; //store the calculated framerate
    m_iFrameRateCount++;

    //if we've measured m_iFrameRateLength seconds of framerates,
    if (m_iFrameRateCount >= MathUtils::round_int(framerate) * m_iFrameRateLength)
    {
      //store the calculated framerate if it differs too much from m_fFrameRate
      if (fabs(m_fFrameRate - (m_fStableFrameRate / m_iFrameRateCount)) > MAXFRAMERATEDIFF ||
          m_bFpsInvalid)
      {
        CLog::Log(LOGDEBUG, "{} framerate was:{:f} calculated:{:f}", __FUNCTION__, m_fFrameRate,
                  m_fStableFrameRate / m_iFrameRateCount);
        m_fFrameRate = m_fStableFrameRate / m_iFrameRateCount;
        m_bFpsInvalid = false;
        m_processInfo.SetVideoFps(static_cast<float>(m_fFrameRate));
      }

      //reset the stored framerates
      m_fStableFrameRate = 0.0;
      m_iFrameRateCount = 0;
      m_iFrameRateLength *= 2; //double the length we should measure framerates

      //we're allowed to drop frames because we calculated a good framerate
      m_bAllowDrop = true;
    }
  }
  else //the calculated framerate didn't match, reset the stored ones
  {
    m_fStableFrameRate = 0.0;
    m_iFrameRateCount = 0;
  }
}

int CVideoPlayerVideo::CalcDropRequirement(double pts)
{
  int result = 0;
  int lateframes;
  double iDecoderPts, iRenderPts;
  int iSkippedPicture = -1;
  int iDroppedFrames = -1;
  int iBufferLevel;
  int queued, discard;

  m_droppingStats.m_lastPts = pts;

  // get decoder stats
  if (!m_pVideoCodec->GetCodecStats(iDecoderPts, iDroppedFrames, iSkippedPicture))
    iDecoderPts = pts;
  if (iDecoderPts == DVD_NOPTS_VALUE)
    iDecoderPts = pts;

  // get render stats
  m_renderManager.GetStats(lateframes, iRenderPts, queued, discard);
  iBufferLevel = queued + discard;

  if (iBufferLevel < 0)
    result |= DROP_BUFFER_LEVEL;
  else if (iBufferLevel < 2)
  {
    result |= DROP_BUFFER_LEVEL;
    CLog::Log(LOGDEBUG, LOGVIDEO, "CVideoPlayerVideo::CalcDropRequirement - hurry: {}",
              iBufferLevel);
  }

  if (m_bAllowDrop)
  {
    if (iSkippedPicture > 0)
    {
      CDroppingStats::CGain gain;
      gain.frames = iSkippedPicture;
      gain.pts = iDecoderPts;
      m_droppingStats.m_gain.push_back(gain);
      m_droppingStats.m_totalGain += gain.frames;
      result |= DROP_DROPPED;
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CVideoPlayerVideo::CalcDropRequirement - dropped pictures, lateframes: {}, "
                "Bufferlevel: {}, dropped: {}",
                lateframes, iBufferLevel, iSkippedPicture);
    }
    if (iDroppedFrames > 0)
    {
      CDroppingStats::CGain gain;
      gain.frames = iDroppedFrames;
      gain.pts = iDecoderPts;
      m_droppingStats.m_gain.push_back(gain);
      m_droppingStats.m_totalGain += iDroppedFrames;
      result |= DROP_DROPPED;
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CVideoPlayerVideo::CalcDropRequirement - dropped in decoder, lateframes: {}, "
                "Bufferlevel: {}, dropped: {}",
                lateframes, iBufferLevel, iDroppedFrames);
    }
  }

  // subtract gains
  while (!m_droppingStats.m_gain.empty() && iRenderPts >= m_droppingStats.m_gain.front().pts)
  {
    m_droppingStats.m_totalGain -= m_droppingStats.m_gain.front().frames;
    m_droppingStats.m_gain.pop_front();
  }

  // calculate lateness
  int lateness = lateframes - m_droppingStats.m_totalGain;

  if (lateness > 0 && m_speed)
  {
    result |= DROP_VERYLATE;
  }
  return result;
}

void CDroppingStats::Reset()
{
  m_gain.clear();
  m_totalGain = 0;
}

void CDroppingStats::AddOutputDropGain(double pts, int frames)
{
  CDroppingStats::CGain gain;
  gain.frames = frames;
  gain.pts = pts;
  m_gain.push_back(gain);
  m_totalGain += frames;
}

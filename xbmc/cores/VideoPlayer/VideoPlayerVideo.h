/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDClock.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDMessageQueue.h"
#include "DVDOverlayContainer.h"
#include "DVDStreamInfo.h"
#include "IVideoPlayer.h"
#include "PTSTracker.h"
#include "PlaybackOutputAdmission.h"
#include "VideoLifecycleTransitionReason.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>

#define DROP_DROPPED 1
#define DROP_VERYLATE 2
#define DROP_BUFFER_LEVEL 4

constexpr bool IsStaleRecoveryPicture(bool forceNextPicture,
                                      double recoveryBoundaryPts,
                                      double picturePts)
{
  return forceNextPicture && recoveryBoundaryPts != DVD_NOPTS_VALUE &&
         picturePts < recoveryBoundaryPts;
}

constexpr bool ShouldWaitForDecoderRecoveryBoundary(bool hasRecoveryBoundary,
                                                    bool playbackStarting)
{
  return !hasRecoveryBoundary && !playbackStarting;
}

constexpr double VideoStartTimestamp(bool hasTimestamp, double nextPts, double renderDelay)
{
  return hasTimestamp ? nextPts + renderDelay * 1000.0 : DVD_NOPTS_VALUE;
}

constexpr bool ShouldBeginBoundaryWaitAfterFlush(bool sync, VideoFlushPolicy policy)
{
  return sync && policy == VideoFlushPolicy::INVALIDATE;
}

constexpr bool ShouldPollDecoderOutput(int playbackSpeed,
                                       bool paused,
                                       bool frameAdvance,
                                       bool inSync,
                                       bool recoveryOutstanding)
{
  return recoveryOutstanding ||
         (!paused && (playbackSpeed != DVD_PLAYSPEED_PAUSE || frameAdvance || !inSync));
}

constexpr std::chrono::milliseconds RetainedPictureRetryTimeout(
    bool waitingForRuntimeTransition,
    std::chrono::duration<double, std::micro> frameDuration)
{
  if (!waitingForRuntimeTransition)
    return std::chrono::milliseconds{1};

  // Keep the single retained picture paced at the stream cadence while the matching runtime
  // progresses. The message queue still wakes immediately for priority stop/flush messages.
  return std::max(std::chrono::milliseconds{1},
                  std::chrono::duration_cast<std::chrono::milliseconds>(frameDuration));
}

constexpr unsigned int MAX_UNPUBLISHED_RUNTIME_PREPARATION_RETRIES = 12;

constexpr bool CanRetryUnpublishedRuntimePreparation(unsigned int completedRetries)
{
  return completedRetries < MAX_UNPUBLISHED_RUNTIME_PREPARATION_RETRIES;
}

class CDemuxStreamVideo;

class CDroppingStats
{
public:
  void Reset();
  void AddOutputDropGain(double pts, int frames);
  struct CGain
  {
    int frames;
    double pts;
  };
  std::deque<CGain> m_gain;
  int m_totalGain;
  double m_lastPts;
};

class CDecoderRecoveryState
{
public:
  enum class Phase
  {
    IDLE,
    COLLECTING,
    REPLAYING,
    REOPENING,
    WAITING_FOR_BOUNDARY,
    CONVERGING
  };

  void Reset()
  {
    CLog::Log(LOGDEBUG,
              "RECOVERYSTATE reset packets={} hasBoundary={} phase={}",
              m_packets.size(),
              m_hasRecoveryBoundary,
              static_cast<int>(m_phase));

    m_packets.clear();
    m_hasRecoveryBoundary = false;
    m_discardedPackets = 0;
    m_phase = Phase::IDLE;
  }

  void RetainPacket(const std::shared_ptr<CDVDMsg>& message,
                    bool recoveryBoundary,
                    unsigned int convergeCount,
                    double frametime)
  {
    const std::size_t packetsBefore = m_packets.size();

    if (recoveryBoundary)
    {
      m_packets.clear();
      m_hasRecoveryBoundary = true;
    }

    if (!m_hasRecoveryBoundary && convergeCount == 0)
      return;

    m_packets.emplace_back(message, 0);

    CLog::Log(LOGDEBUG,
              "RECOVERYRETAIN boundary={} packetsBefore={} packetsAfter={} "
              "hasBoundary={} convergeCount={}",
              recoveryBoundary,
              packetsBefore,
              m_packets.size(),
              m_hasRecoveryBoundary,
              convergeCount);

    if (!m_hasRecoveryBoundary &&
        (m_packets.size() > convergeCount ||
         m_packets.size() * frametime > DVD_SEC_TO_TIME(10)))
    {
      m_packets.pop_front();
    }

    if (m_phase == Phase::IDLE)
      m_phase = Phase::COLLECTING;
  }

  std::size_t PacketCount() const
  {
    return m_packets.size();
  }

  bool HasRecoveryBoundary() const
  {
    return m_hasRecoveryBoundary;
  }

  bool IsWaitingForBoundary() const
  {
    return m_phase == Phase::WAITING_FOR_BOUNDARY;
  }

  std::size_t DiscardedPacketCount() const
  {
    return m_discardedPackets;
  }

  std::list<DVDMessageListItem> BeginReplay()
  {
    CLog::Log(LOGDEBUG,
              "RECOVERYSTATE begin-replay packets={} hasBoundary={} phase={}",
              m_packets.size(),
              m_hasRecoveryBoundary,
              static_cast<int>(m_phase));

    m_phase = Phase::REPLAYING;
    m_hasRecoveryBoundary = false;

    m_packets.reverse();

    return std::move(m_packets);
  }

  void BeginReopen()
  {
    m_phase = Phase::REOPENING;
  }

  void BeginWaitingForBoundary()
  {
    CLog::Log(LOGDEBUG,
              "RECOVERYSTATE begin-waiting packets={} hasBoundary={} phase={}",
              m_packets.size(),
              m_hasRecoveryBoundary,
              static_cast<int>(m_phase));

    m_packets.clear();
    m_hasRecoveryBoundary = false;
    m_discardedPackets = 0;
    m_phase = Phase::WAITING_FOR_BOUNDARY;
  }

  void DiscardDependentPacket()
  {
    if (m_phase == Phase::WAITING_FOR_BOUNDARY)
      ++m_discardedPackets;
  }

  void BeginConvergence()
  {
    m_phase = Phase::CONVERGING;
  }

  void CompleteConvergence()
  {
    if (m_phase != Phase::CONVERGING)
      return;

    m_discardedPackets = 0;
    m_phase = m_packets.empty() ? Phase::IDLE : Phase::COLLECTING;
  }

  Phase GetPhase() const
  {
    return m_phase;
  }

private:
  Phase m_phase{Phase::IDLE};
  bool m_hasRecoveryBoundary{false};
  std::size_t m_discardedPackets{0};
  std::list<DVDMessageListItem> m_packets;
};

class CVideoPlayerVideo : public CThread, public IDVDStreamPlayerVideo
{
public:
  CVideoPlayerVideo(CDVDClock* pClock,
                    CDVDOverlayContainer* pOverlayContainer,
                    CDVDMessageQueue& parent,
                    CRenderManager& renderManager,
                    CProcessInfo& processInfo,
                    double messageQueueTimeSize,
                    CPlaybackOutputAdmission& outputAdmission);
  ~CVideoPlayerVideo() override;

  bool OpenStream(CDVDStreamInfo hint) override;
  void CloseStream(bool bWaitForBuffers) override;
  void Flush(bool sync, VideoFlushPolicy policy, double boundaryPts) override;
  bool AcceptsData() const override;
  void SetCapacityObserver(CEvent* event) override { m_messageQueue.SetCapacityObserver(event); }
  bool HasData() const override;
  bool IsInited() const override;
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override;
  void FlushMessages() override;

  void EnableSubtitle(bool bEnable) override { m_bRenderSubs = bEnable; }
  bool IsSubtitleEnabled() override { return m_bRenderSubs; }
  double GetSubtitleDelay() override { return m_iSubtitleDelay; }
  void SetSubtitleDelay(double delay) override { m_iSubtitleDelay = delay; }
  bool IsStalled() const override { return m_stalled; }
  bool IsRewindStalled() const override { return m_rewindStalled; }
  double GetCurrentPts() override;
  void LogPresentationState(const char* reason) override;
  double GetOutputDelay() override; /* returns the expected delay, from that a packet is put in queue */
  std::string GetPlayerInfo() override;
  int GetVideoBitrate() override;
  void SetSpeed(int iSpeed) override;

  // classes
  CDVDOverlayContainer* m_pOverlayContainer;
  CDVDClock* m_pClock;

protected:

  friend class CTestVideoPlayerVideoAccess;

  enum EOutputState
  {
    OUTPUT_NORMAL,
    OUTPUT_ABORT,
    OUTPUT_DROPPED,
    OUTPUT_AGAIN,
    OUTPUT_RUNTIME_PREPARATION_PENDING,
    OUTPUT_RUNTIME_PENDING
  };

  void OnExit() override;
  void Process() override;
  void CompletePictureOutput();

  enum class DecoderGenerationReason
  {
    STARTUP,
    RESET,
    FLUSH,
    STREAM_CHANGE,
    DECODER_FLUSH,
    DECODER_REOPEN,
  };

  enum class LastFramePolicy
  {
    PRESERVE,
    INVALIDATE,
  };

  enum class RendererFallbackExecutionResult
  {
    NONE,
    DECODER_REOPEN,
    CONTAINED,
  };

  bool ProcessDecoderOutput(double &frametime, double &pts);
  bool StartNewDecoderGeneration(DecoderGenerationReason reason, LastFramePolicy lastFramePolicy);
  void RequestPresentationRecovery();
  [[nodiscard]] RendererFallbackExecutionResult
  ConsumeRendererFallbackObservation();
  void UpdatePlayerInfo();
  void AbortOutput();
  void SendMessageBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);
  MsgQueueReturnCode GetMessage(std::shared_ptr<CDVDMsg>& pMsg,
                                std::chrono::milliseconds timeout,
                                int& priority);

  EOutputState OutputPicture(VideoPicture* src);
  void ProcessOverlays(
      const VideoPicture* pSource,
      double pts,
      const CRenderManager::PresentationReservation& reservation);
  void OpenStream(CDVDStreamInfo& hint,
                  std::unique_ptr<CDVDVideoCodec> codec,
                  DecoderGenerationReason reason);

  void ResetFrameRateCalc();
  void CalcFrameRate();
  int CalcDropRequirement(double pts);

  double m_iSubtitleDelay;

  int m_iLateFrames;
  int m_iDroppedFrames;
  int m_iDroppedRequest;

  double m_fFrameRate;       //framerate of the video currently playing
  double m_fStableFrameRate; //place to store calculated framerates
  int m_iFrameRateCount;     //how many calculated framerates we stored in m_fStableFrameRate
  bool m_bAllowDrop;         //we can't drop frames until we've calculated the framerate
  int m_iFrameRateErr;       //how many frames we couldn't calculate the framerate, we give up after a while
  int m_iFrameRateLength;    //how many seconds we should measure the framerate
                             //this is increased exponentially from CVideoPlayerVideo::CalcFrameRate()

  bool m_bFpsInvalid;        // needed to ignore fps (e.g. dvd stills)
  bool m_bRenderSubs;
  float m_fForcedAspectRatio;
  int m_speed;
  std::atomic_bool m_stalled = false;
  std::atomic_bool m_rewindStalled;
  bool m_paused;
  IDVDStreamPlayer::ESyncState m_syncState;
  std::atomic_bool m_bAbortOutput;

  BitstreamStats m_videoStats;

  CDVDMessageQueue m_messageQueue;
  CDVDMessageQueue& m_messageParent;
  CDVDStreamInfo m_hints;
  std::optional<DecodedDisplayAdaptationEvidence> m_lastDecodedAdaptationEvidence;
  std::unique_ptr<CDVDVideoCodec> m_pVideoCodec;
  CPtsTracker m_ptsTracker;
  CDroppingStats m_droppingStats;
  CRenderManager& m_renderManager;
  CPlaybackOutputAdmission& m_outputAdmission;
  // Decoder production is separate from the retained presentation candidate.
  VideoPicture m_decodePicture;
  VideoPicture m_picture;
  // Frozen from the first output attempt so a retained picture publishes the same
  // startup frontier when its retry is eventually accepted.
  std::optional<double> m_pendingVideoStartTimestamp;
  unsigned int m_unpublishedRuntimePreparationRetries{};

  uint64_t m_duplicateSubmissionCount{0};
  CDecoderRecoveryState m_recovery;
  uint32_t m_pictureEpoch{1};
  KODI::VIDEO::VideoLifecycleTransitionReason m_contributorLifecycleReason{
      KODI::VIDEO::VideoLifecycleTransitionReason::UNKNOWN};
  uint64_t m_pictureSequence{0};

  // RenderManager owns a process-lifetime monotonic realization-failure
  // event serial. The consumer watermark stays monotonic as well;
  // timeline validity is independently enforced by the observation getter.
  uint64_t m_lastRendererFallbackObservationSerial{0};

  bool m_forceNextPicture{true};
  double m_recoveryBoundaryPts{DVD_NOPTS_VALUE};


  EOutputState m_outputSate{OUTPUT_NORMAL};
};

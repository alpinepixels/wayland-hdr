/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioSinkAE.h"
#include "DVDClock.h"
#include "DVDCodecs/Audio/AudioFrameAdmission.h"
#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "DVDMessageQueue.h"
#include "DVDStreamInfo.h"
#include "IVideoPlayer.h"
#include "PlaybackOutputAdmission.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <list>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>


class CVideoPlayer;
enum class VideoPlayerAudioFrameAdmissionResult
{
  ADMITTED,
  LEGACY_UNQUALIFIED,
  INVALID_IDENTITY,
  STALE_TIMELINE,
};

enum class VideoPlayerAudioOutputResult
{
  IDLE,
  PROGRESS,
  BACKPRESSURE,
};

[[nodiscard]] constexpr VideoPlayerAudioOutputResult
GetVideoPlayerAudioOutputResult(AudioTransportStatus status) noexcept
{
  switch (status)
  {
    case AudioTransportStatus::ACCEPTED:
      return VideoPlayerAudioOutputResult::PROGRESS;

    case AudioTransportStatus::PARTIAL:
    case AudioTransportStatus::WOULD_BLOCK:
      return VideoPlayerAudioOutputResult::BACKPRESSURE;

    case AudioTransportStatus::ERROR:
    case AudioTransportStatus::REVOKED:
    case AudioTransportStatus::SINK_UNAVAILABLE:
      return VideoPlayerAudioOutputResult::IDLE;
  }

  return VideoPlayerAudioOutputResult::IDLE;
}

[[nodiscard]] constexpr VideoPlayerAudioFrameAdmissionResult
GetVideoPlayerAudioFrameAdmissionResult(
    AudioFrameAdmissionResult identityResult,
    CDVDAudioCodec::AudioPacketIdentityCapability capability) noexcept
{
  if (identityResult == AudioFrameAdmissionResult::ADMITTED)
    return VideoPlayerAudioFrameAdmissionResult::ADMITTED;

  if (identityResult == AudioFrameAdmissionResult::STALE_TIMELINE)
    return VideoPlayerAudioFrameAdmissionResult::STALE_TIMELINE;

  if (capability == CDVDAudioCodec::AudioPacketIdentityCapability::UNAVAILABLE)
    return VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED;

  return VideoPlayerAudioFrameAdmissionResult::INVALID_IDENTITY;
}

inline void DiscardInadmissibleDecodedAudioFrame(DVDAudioFrame& audioframe) noexcept
{
  audioframe.nb_frames = 0;
  audioframe.framesOut = 0;
  audioframe.ResetPacketIdentity();
}

[[nodiscard]] inline bool IsPendingDecodedAudioFrame(const DVDAudioFrame& audioframe) noexcept
{
  return audioframe.framesOut < audioframe.nb_frames;
}

inline bool ApplyDecodedAudioFrameAdmissionResult(
    DVDAudioFrame& audioframe, VideoPlayerAudioFrameAdmissionResult admissionResult) noexcept
{
  if (admissionResult == VideoPlayerAudioFrameAdmissionResult::ADMITTED ||
      admissionResult == VideoPlayerAudioFrameAdmissionResult::LEGACY_UNQUALIFIED)
  {
    return true;
  }

  DiscardInadmissibleDecodedAudioFrame(audioframe);
  return false;
}

inline bool ApplyPlaybackOutputAdmission(
    const CPlaybackOutputAdmission::Admission& admission,
    DVDAudioFrame& audioframe) noexcept
{
  if (admission)
    return true;

  DiscardInadmissibleDecodedAudioFrame(audioframe);
  return false;
}

class CVideoPlayerAudio : public CThread, public IDVDStreamPlayerAudio
{
public:
  CVideoPlayerAudio(CDVDClock* pClock,
                    CDVDMessageQueue& parent,
                    CProcessInfo& processInfo,
                    double messageQueueTimeSize,
                    CPlaybackOutputAdmission& outputAdmission);
  ~CVideoPlayerAudio() override;

  bool OpenStream(CDVDStreamInfo hints) override;
  void CloseStream(bool bWaitForBuffers) override;

  void SetSpeed(int speed) override;
  void Flush(bool sync) override;
  void AbortOutput() override;

  // waits until all available data has been rendered
  bool AcceptsData() const override;
  void SetCapacityObserver(CEvent* event) override { m_messageQueue.SetCapacityObserver(event); }
  bool HasData() const override { return m_messageQueue.GetDataSize() > 0; }
  int  GetLevel() const override { return m_messageQueue.GetLevel(); }
  bool IsInited() const override { return m_messageQueue.IsInited(); }
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override
  {
    m_messageQueue.PutIfInitialized(pMsg, priority);
  }
  void FlushMessages() override { m_messageQueue.Flush(); }

  void SetDynamicRangeCompression(long drc) override { m_audioSink.SetDynamicRangeCompression(drc); }
  float GetDynamicRangeAmplification() const override { return 0.0f; }

  std::string GetPlayerInfo() override;
  int GetAudioChannels() override;

  double GetCurrentPts() override
  {
    std::unique_lock lock(m_info_section);
    return m_info.pts;
  }

  bool IsStalled() const override { return m_stalled;  }
  bool IsPassthrough() const override;

protected:

  void OnStartup() override;
  void OnExit() override;
  void Process() override;

  VideoPlayerAudioOutputResult ProcessDecoderOutput(
      DVDAudioFrame& audioframe,
      AudioTransportWaitState* transportWaitState);
  bool AdmitDecodedAudioFrame(DVDAudioFrame& audioframe);
  bool RevalidatePendingDecodedAudioFrame(DVDAudioFrame& audioframe);
  void ResetAudioFrameAdmissionDiagnostics() noexcept;
  void UpdatePlayerInfo();
  bool RetryPendingAudioOutputReevaluation();
  void OpenStream(CDVDStreamInfo& hints, std::unique_ptr<CDVDAudioCodec> codec);
  //! Switch codec if needed. Called when the sample rate gotten from the
  //! codec changes, in which case we may want to switch passthrough on/off.
  bool SwitchCodecIfNeeded();
  void SetSyncType(bool passthrough);

  CDVDMessageQueue m_messageQueue;
  CDVDMessageQueue& m_messageParent;
  CPlaybackOutputAdmission& m_outputAdmission;

  // holds stream information for current playing stream
  CDVDStreamInfo m_streaminfo;

  double m_audioClock;

  CAudioSinkAE m_audioSink; // audio output device
  CDVDClock* m_pClock; // dvd master clock
  std::unique_ptr<CDVDAudioCodec> m_pAudioCodec; // audio codec
  BitstreamStats m_audioStats;

  int m_speed;
  bool m_stalled;
  bool m_paused;
  IDVDStreamPlayer::ESyncState m_syncState;
  XbmcThreads::EndTime<> m_syncTimer;

  int m_synctype;
  int m_prevsynctype;

  bool   m_prevskipped;
  double m_maxspeedadjust;

  struct SInfo
  {
    std::string      info;
    double           pts = DVD_NOPTS_VALUE;
    bool             passthrough = false;
  };

  mutable CCriticalSection m_info_section;
  SInfo            m_info;

  bool m_displayReset = false;
  std::optional<uint64_t> m_pendingAudioOutputReevaluationGeneration;
  unsigned int m_disconAdjustTimeMs = 50; // maximum sync-off before adjusting
  int m_disconAdjustCounter = 0;

  struct AudioFrameAdmissionDiagnostics
  {
    uint64_t invalidIdentityDiscards{0};
    uint64_t staleTimelineDiscards{0};
    uint64_t legacyUnqualifiedAdmissions{0};
    uint64_t pendingInvalidIdentityDiscards{0};
    uint64_t pendingStaleTimelineDiscards{0};
  } m_audioFrameAdmissionDiagnostics;
};

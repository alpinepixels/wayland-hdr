/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AudioSourceDescriptor.h"
#include "AudioTransport.h"
#include "AudioTransportCancellation.h"
#include "cores/AudioEngine/Interfaces/AEStreamLifecycle.h"
#include "PlaybackOutputAdmission.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <mutex>

#include "PlatformDefs.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

typedef struct stDVDAudioFrame DVDAudioFrame;

class CDVDClock;

class CAudioSinkAE : IAEClockCallback
{
public:
  explicit CAudioSinkAE(CDVDClock *clock);
  ~CAudioSinkAE() override;

  void SetVolume(float fVolume);
  void SetDynamicRangeCompression(long drc);
  void Pause();
  void Resume();
  bool Create(const DVDAudioFrame &audioframe, AVCodecID codec, bool needresampler);
  bool IsValidFormat(const DVDAudioFrame &audioframe);
  void Destroy(bool finish);
  AudioTransportResult SubmitPackets(
      const DVDAudioFrame& audioframe,
      const CPlaybackOutputAdmission::Admission& outputAdmission,
      AudioTransportWaitState* waitState,
      std::shared_ptr<const KODI::AUDIO::AudioSourceDescriptor> sourceDescriptor = {});

  CEvent& GetTransportCancellationEvent() noexcept
  {
    return m_transportCancellation.Event();
  }

  [[nodiscard]] bool IsTransportCancelled(
      CAudioTransportCancellation::Generation generation) const noexcept
  {
    return m_transportCancellation.IsCancelled(generation);
  }
  double GetPlayingPts();
  double GetCacheTime();
  double GetCacheTotal(); // returns total time a stream can buffer
  double GetMaxDelay(); // returns total time of audio in AE for the stream
  double GetDelay(); // returns the time it takes to play a packet if we add one at this time
  double GetSyncError();
  void SetSyncErrorCorrection(double correction);

  /*!
   * \brief Returns the resample ratio, or 0.0 if unknown/invalid
   */
  double GetResampleRatio();

  void SetResampleMode(int mode);

  /*!
   * \brief Revoke current transport and drop buffered sink audio.
   *
   * RESET is for obsolete output: seek/reset/flush/terminal discard.
   * It never intentionally waits for buffered audio to play.
   */
  void Reset();

  /*!
   * \brief Intentionally finish valid audio at a playback boundary.
   *
   * This operation may block while already-authorized audio drains.
   * It must never be used as a generic reset operation.
   */
  void DrainForPlaybackBoundary();

  void AbortAddPackets();

  // Lock-free relative to m_critSection so control authority can revoke a
  // lifecycle operation while Drain/Destroy owns the sink lock.
  void AbortOutput();

  double GetClock() override;
  double GetClockSpeed() override;
  std::uint64_t GetClockTimelineGeneration() const override;

  CAEStreamInfo::DataType GetPassthroughStreamType(AVCodecID codecId,
                                                   int samplerate,
                                                   int profile,
                                                   AERawCapability* capability = nullptr);

protected:
  IAE::StreamPtr m_pAudioStream;
  double m_playingPts;
  double m_timeOfPts;
  double m_syncError;
  unsigned int m_syncErrorTime;
  double m_resampleRatio = 0.0; // invalid
  CCriticalSection m_critSection;

  AEDataFormat m_dataFormat;
  unsigned int m_sampleRate;
  int m_iBitsPerSample;
  bool m_bPassthrough;
  CAEChannelInfo m_channelLayout;
  CAEStreamInfo::DataType m_dataType;
  bool m_bPaused;

  CAudioTransportCancellation m_transportCancellation;
  CAEStreamLifecycleAuthority m_lifecycleAuthority;
  CDVDClock *m_pClock;
};

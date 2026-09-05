/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <cmath>

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AELimiter.h"
#include "threads/Event.h"

#include <atomic>
#include <deque>
#include <memory>

namespace ActiveAE
{
class CActiveAE;

class CSyncError
{
public:
  CSyncError()
  {
    Flush();
  }
  void Add(double error)
  {
    m_buffer += error;
    m_count++;
  }

  void Flush(std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    m_buffer = 0.0;
    m_lastError = 0.0;
    m_count  = 0;
    m_timer.Set(interval);
  }

  void SetErrorInterval(std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    m_buffer = 0.0;
    m_count = 0;
    m_timer.Set(interval);
  }

  bool Get(double& error, std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    if(m_timer.IsTimePast())
    {
      error = Get();
      Flush(interval);
      m_lastError = error;
      return true;
    }
    else
    {
      error = m_lastError;
      return false;
    }
  }

  double GetLastError(unsigned int &time)
  {
    time = m_timer.GetStartTime().time_since_epoch().count();
    return m_lastError;
  }

  void Correction(double correction)
  {
    m_lastError += correction;
  }

protected:
  double Get() const
  {
    if(m_count)
      return m_buffer / m_count;
    else
      return 0.0;
  }
  double m_buffer;
  double m_lastError;
  int m_count;
  XbmcThreads::EndTime<> m_timer;
};


// A6_C2B_FRONTIER_POLICY
//
// Deterministic TrueHD synchronization authority.
//
// NO_FRONTIER:
//   no correction.
//
// ACQUIRING:
//   establish current-generation timeline relationship;
//   no correction.
//
// LOCKED:
//   correct only drift from the acquired relationship.
//
// A discontinuity returns to ACQUIRING instead of becoming a packet shove.
enum class AudioFrontierControlState : std::uint8_t
{
  NO_FRONTIER = 0,
  ACQUIRING = 1,
  LOCKED = 2,
};

enum class AudioFrontierControlTransition : std::uint8_t
{
  NONE = 0,
  NEW_FRONTIER,
  ACQUIRE_RESTART,
  LOCKED,
  DISCONTINUITY,
};

struct AudioFrontierControlDecision
{
  AudioFrontierControlState previousState{
      AudioFrontierControlState::NO_FRONTIER};

  AudioFrontierControlState state{
      AudioFrontierControlState::NO_FRONTIER};

  AudioFrontierControlTransition transition{
      AudioFrontierControlTransition::NONE};

  bool locked{false};

  unsigned int acquireCount{0};

  double baselineMs{0.0};
  double stepMs{0.0};
  double driftMs{0.0};
  double controlErrorMs{0.0};
};

class AudioFrontierControlPolicy
{
public:
  static constexpr unsigned int ACQUIRE_SAMPLES = 4;

  static constexpr double ACQUIRE_MAX_STEP_MS = 8.0;
  static constexpr double LOCK_MAX_STEP_MS = 8.0;
  static constexpr double MAX_CONTINUOUS_DRIFT_MS = 80.0;

  void Reset()
  {
    m_state = AudioFrontierControlState::NO_FRONTIER;

    m_generation = 0;
    m_sequence = 0;

    m_acquireCount = 0;
    m_acquireSumMs = 0.0;

    m_lockBaselineMs = 0.0;

    m_lastErrorMs = 0.0;
    m_haveLastError = false;
  }

  AudioFrontierControlState GetState() const
  {
    return m_state;
  }

  std::uint64_t GetGeneration() const
  {
    return m_generation;
  }

  std::uint64_t GetSequence() const
  {
    return m_sequence;
  }

  unsigned int GetAcquireCount() const
  {
    return m_acquireCount;
  }

  double GetBaselineMs() const
  {
    return m_lockBaselineMs;
  }

  AudioFrontierControlDecision Observe(
      std::uint64_t generation,
      std::uint64_t sequence,
      double frontierErrorMs)
  {
    AudioFrontierControlDecision decision;

    decision.previousState = m_state;

    double stepMs = 0.0;
    double driftMs = 0.0;
    double controlErrorMs = 0.0;


    // ---------------------------------------------------------------
    // NO_FRONTIER / generation change
    // ---------------------------------------------------------------

    if (m_state == AudioFrontierControlState::NO_FRONTIER ||
        m_generation != generation)
    {
      m_state =
          AudioFrontierControlState::ACQUIRING;

      m_generation = generation;
      m_sequence = sequence;

      m_acquireCount = 1;
      m_acquireSumMs = frontierErrorMs;

      m_lockBaselineMs = 0.0;

      m_lastErrorMs = frontierErrorMs;
      m_haveLastError = true;

      decision.transition =
          AudioFrontierControlTransition::NEW_FRONTIER;
    }


    // ---------------------------------------------------------------
    // ACQUIRING
    // ---------------------------------------------------------------

    else if (m_state ==
             AudioFrontierControlState::ACQUIRING)
    {
      if (m_haveLastError)
      {
        stepMs =
            std::abs(
                frontierErrorMs -
                m_lastErrorMs);
      }

      if (!m_haveLastError ||
          stepMs <= ACQUIRE_MAX_STEP_MS)
      {
        ++m_acquireCount;

        m_acquireSumMs +=
            frontierErrorMs;
      }
      else
      {
        m_acquireCount = 1;

        m_acquireSumMs =
            frontierErrorMs;

        decision.transition =
            AudioFrontierControlTransition::ACQUIRE_RESTART;
      }

      m_lastErrorMs =
          frontierErrorMs;

      m_haveLastError =
          true;

      m_sequence =
          sequence;

      if (m_acquireCount >= ACQUIRE_SAMPLES)
      {
        m_lockBaselineMs =
            m_acquireSumMs /
            static_cast<double>(
                m_acquireCount);

        m_state =
            AudioFrontierControlState::LOCKED;

        driftMs =
            frontierErrorMs -
            m_lockBaselineMs;

        controlErrorMs =
            driftMs;

        decision.transition =
            AudioFrontierControlTransition::LOCKED;
      }
    }


    // ---------------------------------------------------------------
    // LOCKED
    // ---------------------------------------------------------------

    else
    {
      stepMs =
          std::abs(
              frontierErrorMs -
              m_lastErrorMs);

      driftMs =
          frontierErrorMs -
          m_lockBaselineMs;

      const bool discontinuity =
          stepMs > LOCK_MAX_STEP_MS ||
          std::abs(driftMs) >
              MAX_CONTINUOUS_DRIFT_MS;

      if (discontinuity)
      {
        m_state =
            AudioFrontierControlState::ACQUIRING;

        m_acquireCount = 1;

        m_acquireSumMs =
            frontierErrorMs;

        m_lockBaselineMs = 0.0;

        m_lastErrorMs =
            frontierErrorMs;

        m_haveLastError =
            true;

        m_sequence =
            sequence;

        controlErrorMs = 0.0;

        decision.transition =
            AudioFrontierControlTransition::DISCONTINUITY;
      }
      else
      {
        controlErrorMs =
            driftMs;

        m_lastErrorMs =
            frontierErrorMs;

        m_sequence =
            sequence;
      }
    }


    decision.state =
        m_state;

    decision.locked =
        m_state ==
        AudioFrontierControlState::LOCKED;

    decision.acquireCount =
        m_acquireCount;

    decision.baselineMs =
        m_lockBaselineMs;

    decision.stepMs =
        stepMs;

    decision.driftMs =
        driftMs;

    // Hard invariant:
    // no correction before LOCKED.
    decision.controlErrorMs =
        decision.locked
            ? controlErrorMs
            : 0.0;

    return decision;
  }

private:
  AudioFrontierControlState m_state{
      AudioFrontierControlState::NO_FRONTIER};

  std::uint64_t m_generation{0};
  std::uint64_t m_sequence{0};

  unsigned int m_acquireCount{0};

  double m_acquireSumMs{0.0};
  double m_lockBaselineMs{0.0};

  double m_lastErrorMs{0.0};

  bool m_haveLastError{false};
};

class CActiveAEStreamBuffers
{
public:
  CActiveAEStreamBuffers(const AEAudioFormat& inputFormat, const AEAudioFormat& outputFormat, AEQuality quality);
  virtual ~CActiveAEStreamBuffers();
  bool Create(
      unsigned int totaltime, bool remap, bool upmix, bool normalize = true, float sublevel = 0.0f);
  void SetExtraData(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type);
  bool ProcessBuffers();
  void ConfigureResampler(bool normalizelevels,
                          bool stereoupmix,
                          AEQuality quality,
                          float sublevel);
  bool HasInputLevel(int level);
  float GetDelay();
  void Flush();
  void SetDrain(bool drain);
  bool IsDrained();
  void SetRR(double rr, double atempoThreshold);
  double GetRR();
  void FillBuffer();
  bool DoesNormalize();
  void ForceResampler(bool force);
  bool HasWork();
  std::unique_ptr<CActiveAEBufferPool> GetResampleBuffers();
  std::unique_ptr<CActiveAEBufferPool> GetAtempoBuffers();

  bool IsAtempoActive() const;

  AEAudioFormat m_inputFormat;
  std::deque<CSampleBuffer*> m_outputSamples;
  std::deque<CSampleBuffer*> m_inputSamples;

protected:
  std::unique_ptr<CActiveAEBufferPoolResample> m_resampleBuffers;
  std::unique_ptr<CActiveAEBufferPoolAtempo> m_atempoBuffers;

private:
  CActiveAEStreamBuffers(const CActiveAEStreamBuffers&) = delete;
  CActiveAEStreamBuffers& operator=(const CActiveAEStreamBuffers&) = delete;
};

class CActiveAEStream : public IAEStream
{
protected:
  friend class CActiveAE;
  friend class CEngineStats;
  CActiveAEStream(AEAudioFormat *format, unsigned int streamid, CActiveAE *ae);
  ~CActiveAEStream() override;
  void FadingFinished();
  void IncFreeBuffers();
  void DecFreeBuffers();
  void ResetFreeBuffers();
  void InitRemapper();
  void RemapBuffer();
  void NotifyDataReadiness();

  IAEStream::DataResult AddDataInternal(const uint8_t* const* data,
                                        unsigned int offset,
                                        unsigned int frames,
                                        ExtData* extData,
                                        bool waitForBuffer);

  double CalcResampleRatio(double error);
  std::chrono::milliseconds GetErrorInterval();

public:
  unsigned int GetSpace() override;
  unsigned int AddData(const uint8_t* const *data,
                       unsigned int offset,
                       unsigned int frames,
                       ExtData *extData) override;
  DataResult TryAddData(const uint8_t* const* data,
                        unsigned int offset,
                        unsigned int frames,
                        ExtData* extData) override;
  DataReadinessHandle GetDataReadiness() override;
  double GetDelay() override;
  CAESyncInfo GetSyncInfo() override;
  bool IsBuffering() override;
  double GetCacheTime() override;
  double GetCacheTotal() override;
  double GetMaxDelay() override;

  void Pause() override;
  void Resume() override;
  void Drain(bool wait) override;

  void SetLifecycleRequest(const AEStreamLifecycleRequest& request) override
  {
    m_lifecycleRequest = request;
  }
  bool IsDraining() override;
  bool IsDrained() override;
  void Flush() override;

  float GetVolume() override;
  float GetReplayGain() override;
  float GetAmplification() override;
  void SetVolume(float volume) override;
  void SetReplayGain(float factor) override;
  void SetAmplification(float amplify) override;
  void SetFFmpegInfo(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type) override;

  unsigned int GetFrameSize() const override;
  unsigned int GetChannelCount() const override;

  unsigned int GetSampleRate() const override ;
  enum AEDataFormat GetDataFormat() const override;

  double GetResampleRatio() override;
  void SetResampleRatio(double ratio) override;
  void SetResampleMode(int mode) override;
  void RegisterAudioCallback(IAudioCallback* pCallback) override;
  void UnRegisterAudioCallback() override;
  void FadeVolume(float from, float to, unsigned int time) override;
  bool IsFading() override;
  void RegisterSlave(IAEStream *stream) override;

protected:

  CActiveAE *m_activeAE;
  unsigned int m_id;
  AEAudioFormat m_format;
  float m_streamVolume;
  float m_streamRgain;
  float m_streamAmplify;
  double m_streamResampleRatio;
  int m_streamResampleMode;
  unsigned int m_streamSpace;
  bool m_streamDraining;
  bool m_streamDrained;
  bool m_streamFading;
  int m_streamFreeBuffers;
  bool m_streamIsBuffering;
  bool m_streamIsFlushed;
  IAEStream *m_streamSlave;
  CCriticalSection m_streamLock;
  CCriticalSection m_statsLock;
  int m_leftoverBytes;
  CSampleBuffer *m_currentBuffer;
  std::unique_ptr<CSoundPacket> m_remapBuffer;
  std::unique_ptr<IAEResample> m_remapper;
  double m_lastPts;
  double m_lastPtsJump;
  std::chrono::milliseconds m_errorInterval{1000};

  // only accessed by engine
  std::unique_ptr<CActiveAEBufferPool> m_inputBuffers;
  std::unique_ptr<CActiveAEStreamBuffers> m_processingBuffers;
  std::deque<CSampleBuffer*> m_processingSamples;
  std::unique_ptr<CActiveAEDataProtocol> m_streamPort;

  // Copied ownership authority for physical DRAIN/FREESTREAM work.
  AEStreamLifecycleRequest m_lifecycleRequest;

  // Shared independently of the stream object's physical lifetime.
  IAEStream::DataReadinessHandle m_dataReadiness{
      std::make_shared<IAEStream::DataReadiness>()};

  // A6_AUDIO_SUBMISSION_HANDLE
  //
  // Independent transport identity.
  //
  // generation:
  //   revocation authority; incremented before flush work.
  //
  // sequence:
  //   exact ActiveAE working-buffer operation within that generation.
  // A6_BACKEND_REVOCATION_AUTHORITY
  std::shared_ptr<AudioSubmissionAuthority> m_audioSubmissionAuthority{
      std::make_shared<AudioSubmissionAuthority>()};

  // Diagnostic suppression only. Engine-thread owned.
  std::uint64_t m_lastLoggedSyncSubmissionGeneration{0};
  std::uint64_t m_lastLoggedSyncSubmissionSequence{0};

  CEvent m_inMsgEvent;
  bool m_drain;
  bool m_paused;
  bool m_started;
  CAELimiter m_limiter;
  float m_volume;
  float m_rgain;
  float m_amplify;
  float m_bufferedTime;
  int m_fadingSamples;
  float m_fadingBase;
  float m_fadingTarget;
  int m_fadingTime;
  int m_profile;
  int m_resampleMode;
  double m_resampleIntegral;
  double m_clockSpeed;
  enum AVMatrixEncoding m_matrixEncoding;
  enum AVAudioServiceType m_audioServiceType;
  bool m_forceResampler;
  IAEClockCallback *m_pClock;
  CSyncError m_syncError;
  double m_lastSyncError;
  CAESyncInfo::AESyncState m_syncState;

  // A6_C2_FRONTIER_CONTROL_STATE
  AudioFrontierControlPolicy m_audioFrontierControl{};


};
}

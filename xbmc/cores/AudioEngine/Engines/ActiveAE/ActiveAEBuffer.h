/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioDiagnostics.h"
#include <source_location>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

#include "cores/AudioEngine/Engines/ActiveAE/AudioTransport.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include <cmath>
#include <deque>
#include <memory>

extern "C" {
#include <libavutil/avutil.h>
#include <libswresample/swresample.h>
}

namespace ActiveAE
{

// FFmpeg exposes best-effort audio PTS at the source stream's native
// timestamp resolution.  Some TrueHD decode streams use a one-millisecond
// timebase while emitting 40-frame (0.833333 ms at 48 kHz) PCM blocks.  A
// source-ordinal-qualified PCM carrier remains continuous across that representable
// timestamp quantisation; it is not a scheduler or synchronisation slack.
inline constexpr double kPcmPresentationTimestampQuantizationToleranceMs = 1.0;

/**
 * the variables here follow ffmpeg naming
 */
class CSoundPacket
{
public:
  CSoundPacket(const SampleConfig& conf, int samples);
  ~CSoundPacket();
  uint8_t **data;                        // array with pointers to planes of data
  SampleConfig config;
  int bytes_per_sample;                  // bytes per sample and per channel
  int linesize;                          // see ffmpeg, required for planar formats
  int planes;                            // 1 for non planar formats, #channels for planar
  int nb_samples;                        // number of frames used
  int max_nb_samples;                    // max number of frames this packet can hold
  int pause_burst_ms;
};

class CActiveAEBufferPool;

// A6_BACKEND_REVOCATION_AUTHORITY
//
// Lifetime-safe authority shared by the ActiveAE producer and any sink
// operation that has already crossed the engine/sink queue boundary.
//
// Revocation is generation advancement. It is intentionally lock-free:
// reset must never wait behind transport capacity or backend submission.
struct AudioSubmissionAuthority
{
  std::atomic<std::uint64_t> generation{1};

  // A6.6_01C_REALISED_PCM_IDENTITY
  //
  // One monotonic submission namespace for every transport operation
  // carrying this authority:
  //
  //   source MEDIA
  //   synthetic/sync transport
  //   realised PCM carrier
  //
  // Generation revokes authority but deliberately does NOT rewind this
  // counter. That prevents a producer racing a generation transition from
  // ever reproducing an earlier sequence in the same authority lifetime.
  std::atomic<std::uint64_t> nextSequence{1};

  std::uint64_t AllocateSequence()
  {
    return nextSequence.fetch_add(
        1,
        std::memory_order_acq_rel);
  }

  // A6.6_SOURCE_LINEAGE_IDENTITY
  //
  // Independent lifetime-monotonic namespace for fresh source MEDIA
  // operations only. Realised PCM carriers and synthetic/sync transport
  // operations never consume this counter. Generation remains the authority
  // qualification and deliberately does not rewind source lineage.
  std::atomic<std::uint64_t> nextSourceOrdinal{1};

  std::uint64_t AllocateSourceOrdinal()
  {
    return nextSourceOrdinal.fetch_add(
        1,
        std::memory_order_acq_rel);
  }

  void RecordSourceDescriptor(
      std::uint64_t streamId,
      std::uint64_t submissionGeneration,
      std::uint64_t sourceOrdinal,
      const KODI::AUDIO::AudioSourceDescriptor& descriptor)
  {
    const AudioSourceOrdinalSpan coverage{
        streamId, submissionGeneration, sourceOrdinal, sourceOrdinal};
    if (!coverage.IsValid() || !descriptor.IsValid())
      return;

    std::lock_guard lock(sourceHistoryMutex);

    if (!sourceHistory.empty())
    {
      auto& previous = sourceHistory.back();
      if (previous.descriptor == descriptor &&
          previous.coverage.streamId == coverage.streamId &&
          previous.coverage.submissionGeneration ==
              coverage.submissionGeneration &&
          previous.coverage.lastOrdinal + 1 == coverage.firstOrdinal)
      {
        previous.coverage.lastOrdinal = coverage.lastOrdinal;
        return;
      }
    }

    sourceHistory.push_back({coverage, descriptor});
  }

  std::optional<QualifiedAudioSource> ResolveSource(
      const AudioSourceOrdinalSpan& requested) const
  {
    if (!requested.IsValid())
      return std::nullopt;

    std::lock_guard lock(sourceHistoryMutex);

    for (const auto& source : sourceHistory)
    {
      if (source.coverage.streamId != requested.streamId ||
          source.coverage.submissionGeneration !=
              requested.submissionGeneration ||
          source.coverage.firstOrdinal > requested.firstOrdinal ||
          source.coverage.lastOrdinal < requested.lastOrdinal)
      {
        continue;
      }

      return source;
    }

    return std::nullopt;
  }

private:
  mutable std::mutex sourceHistoryMutex;
  std::vector<QualifiedAudioSource> sourceHistory;
};

class CSampleBuffer
{
public:
  CSampleBuffer() = default;
  ~CSampleBuffer() = default;
  CSampleBuffer *Acquire();
  void Return();
  std::unique_ptr<CSoundPacket> pkt;
  CActiveAEBufferPool *pool = nullptr;
  int64_t timestamp = 0;
  int pkt_start_offset = 0;

  // A6_AUDIO_SUBMISSION_HANDLE
  //
  // Transport ownership identity. This is intentionally separate from
  // source/decoder packet lineage. A submission handle identifies the exact
  // ActiveAE working-buffer operation that currently owns these samples.
  // A6_AUDIO_SUBMISSION_CLASS
  //
  // 0 = NONE
  // 1 = MEDIA
  // 2 = SYNC_MUTE
  // 3 = SYNC_ADJUST
  //
  // streamId disambiguates independent ActiveAE stream domains.
  //
  // A6_BACKEND_REVOCATION_AUTHORITY
  // Keep the authority alive even after the owning stream has revoked,
  // flushed, or otherwise moved on.
  std::shared_ptr<AudioSubmissionAuthority> audioSubmissionAuthority;
  std::uint64_t audioSubmissionStreamId = 0;
  std::uint64_t audioSubmissionGeneration = 0;
  std::uint64_t audioSubmissionSequence = 0;

  // A6.6_SOURCE_LINEAGE_IDENTITY
  // Source MEDIA lineage only. This is not transport identity and is not
  // presentation authority by itself. It is allocated only when a fresh
  // source MEDIA operation acquires ActiveAE ownership.
  std::uint64_t audioSourceOrdinal = 0;

  std::uint8_t audioSubmissionClass = 0;

  // A6_C1_PRESENTATION_SOURCE_OWNERSHIP
  //
  // Logical-media timing carried by this exact submission operation.
  //
  // Source counts are transport units only.  For RAW passthrough they
  // are encoded bytes, so they are qualification metadata and are never
  // converted proportionally into presentation time.
  bool audioPresentationHasPts = false;
  double audioPresentationStartPtsMs = 0.0;
  double audioPresentationDurationMs = 0.0;

  unsigned int audioPresentationSourceOffset = 0;
  unsigned int audioPresentationSourceFrames = 0;
  unsigned int audioPresentationOwnedFrames = 0;

  // True only when this working buffer owns the entire logical source
  // submission beginning at source offset zero.
  bool audioPresentationSourceComplete = false;

  // A6.6_01B1_PCM_INTERVAL_PROVENANCE
  //
  // Decoded PCM can remain an exact presentation interval even when a
  // processing operation spans several consecutive source submissions.
  //
  // This interval is deliberately separate from audioSubmissionSequence:
  //
  //   audioSubmissionSequence
  //       = identity of one concrete transport operation
  //
  //   pcmPresentationFirst/LastSourceOrdinal
  //       = exact source-MEDIA lineage interval covered by a PCM transform
  //
  // A future realised PCM carrier will receive its own transport identity.
  //
  // State:
  //   0 = NONE / not authoritative
  //   1 = EXACT same-stream, same-generation linear interval
  std::uint8_t pcmPresentationIntervalState = 0;

  std::shared_ptr<AudioSubmissionAuthority>
      pcmPresentationAuthority;

  std::uint64_t pcmPresentationStreamId = 0;
  std::uint64_t pcmPresentationGeneration = 0;

  std::uint64_t pcmPresentationFirstSourceOrdinal = 0;
  std::uint64_t pcmPresentationLastSourceOrdinal = 0;

  double pcmPresentationStartPtsMs = 0.0;
  double pcmPresentationEndPtsMs = 0.0;

  void ClearPcmPresentationInterval(
      const std::source_location& location =
          std::source_location::current())
  {
    if (HasExactPcmPresentationInterval())
    {
      LogAudioForensic(
          "PCMTRACE clear file={} line={} function={} "
          "buffer={} state={} stream={} generation={} "
          "firstOrdinal={} lastOrdinal={} "
          "startMs={:.6f} endMs={:.6f}",
          location.file_name(),
          location.line(),
          location.function_name(),
          static_cast<const void*>(this),
          static_cast<unsigned int>(pcmPresentationIntervalState),
          pcmPresentationStreamId,
          pcmPresentationGeneration,
          pcmPresentationFirstSourceOrdinal,
          pcmPresentationLastSourceOrdinal,
          pcmPresentationStartPtsMs,
          pcmPresentationEndPtsMs);
    }

    pcmPresentationIntervalState = 0;

    pcmPresentationAuthority.reset();

    pcmPresentationStreamId = 0;
    pcmPresentationGeneration = 0;

    pcmPresentationFirstSourceOrdinal = 0;
    pcmPresentationLastSourceOrdinal = 0;

    pcmPresentationStartPtsMs = 0.0;
    pcmPresentationEndPtsMs = 0.0;
  }

  bool HasExactPcmPresentationInterval() const
  {
    return
           (pcmPresentationIntervalState == 1 ||
            pcmPresentationIntervalState == 2) &&
           pcmPresentationAuthority &&
           pcmPresentationGeneration != 0 &&
           pcmPresentationFirstSourceOrdinal != 0 &&
           pcmPresentationLastSourceOrdinal >=
               pcmPresentationFirstSourceOrdinal &&
           pcmPresentationEndPtsMs >
               pcmPresentationStartPtsMs;
  }

  bool SeedPcmPresentationIntervalFromSubmission()
  {
    if (!audioPresentationSourceComplete)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    return SeedPcmPresentationInterval(audioPresentationStartPtsMs,
                                       audioPresentationStartPtsMs + audioPresentationDurationMs);
  }

  // Only decoded PCM with independently known frame geometry can project a
  // bounded ownership slice of a logical source. RAW counts are encoded bytes.
  bool HasPcmSourceSliceGeometry(unsigned int sampleRate) const
  {
    if (sampleRate == 0 || audioPresentationSourceFrames == 0 ||
        audioPresentationOwnedFrames == 0 ||
        audioPresentationSourceOffset >= audioPresentationSourceFrames ||
        audioPresentationOwnedFrames >
            audioPresentationSourceFrames - audioPresentationSourceOffset ||
        !std::isfinite(audioPresentationDurationMs))
      return false;

    const double sourceDuration =
        1000.0 * audioPresentationSourceFrames / sampleRate;
    return std::abs(audioPresentationDurationMs - sourceDuration) <= 0.000001;
  }

  bool SeedPcmPresentationIntervalFromOwnedSlice(unsigned int sampleRate)
  {
    if (!HasPcmSourceSliceGeometry(sampleRate) || !audioSubmissionAuthority ||
        audioSubmissionAuthority->generation.load(std::memory_order_acquire) !=
            audioSubmissionGeneration)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    const double start = audioPresentationStartPtsMs +
                         1000.0 * audioPresentationSourceOffset / sampleRate;
    const double end = audioPresentationStartPtsMs +
                       1000.0 * (audioPresentationSourceOffset + audioPresentationOwnedFrames) /
                           sampleRate;
    return SeedPcmPresentationInterval(start, end);
  }

private:
  bool SeedPcmPresentationInterval(double start, double end)
  {
    ClearPcmPresentationInterval();

    if (audioSubmissionClass != 1 ||
        !audioSubmissionAuthority ||
        audioSubmissionGeneration == 0 ||
        audioSubmissionSequence == 0 ||
        audioSourceOrdinal == 0 ||
        !audioPresentationHasPts ||
        !std::isfinite(start) || !std::isfinite(end) || end <= start)
    {
      return false;
    }

    pcmPresentationIntervalState = 1;

    pcmPresentationAuthority =
        audioSubmissionAuthority;

    pcmPresentationStreamId =
        audioSubmissionStreamId;

    pcmPresentationGeneration =
        audioSubmissionGeneration;

    pcmPresentationFirstSourceOrdinal =
        audioSourceOrdinal;

    pcmPresentationLastSourceOrdinal =
        audioSourceOrdinal;

    pcmPresentationStartPtsMs = start;
    pcmPresentationEndPtsMs = end;

    return true;
  }

public:
  bool CopyExactPcmPresentationIntervalFrom(
      const CSampleBuffer& source)
  {
    ClearPcmPresentationInterval();

    if (!source.HasExactPcmPresentationInterval())
      return false;

    pcmPresentationIntervalState =
        source.pcmPresentationIntervalState;

    pcmPresentationAuthority =
        source.pcmPresentationAuthority;

    pcmPresentationStreamId =
        source.pcmPresentationStreamId;

    pcmPresentationGeneration =
        source.pcmPresentationGeneration;

    pcmPresentationFirstSourceOrdinal =
        source.pcmPresentationFirstSourceOrdinal;

    pcmPresentationLastSourceOrdinal =
        source.pcmPresentationLastSourceOrdinal;

    pcmPresentationStartPtsMs =
        source.pcmPresentationStartPtsMs;

    pcmPresentationEndPtsMs =
        source.pcmPresentationEndPtsMs;

    return true;
  }

  bool MergeExactPcmPresentationIntervalFrom(
      const CSampleBuffer& next,
      double continuityToleranceMs)
  {
    if (!HasExactPcmPresentationInterval() ||
        !next.HasExactPcmPresentationInterval() ||
        continuityToleranceMs < 0.0)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    const bool sameDomain =
        pcmPresentationAuthority ==
            next.pcmPresentationAuthority &&
        pcmPresentationStreamId ==
            next.pcmPresentationStreamId &&
        pcmPresentationGeneration ==
            next.pcmPresentationGeneration;

    const bool exactSourceOrdinalContinuation =
        pcmPresentationLastSourceOrdinal !=
            UINT64_MAX &&
        next.pcmPresentationFirstSourceOrdinal ==
            pcmPresentationLastSourceOrdinal + 1;

    const double ptsDelta =
        next.pcmPresentationStartPtsMs -
        pcmPresentationEndPtsMs;

    const double absolutePtsDelta =
        ptsDelta < 0.0
            ? -ptsDelta
            : ptsDelta;

    const bool temporallyContiguous =
        absolutePtsDelta <=
            continuityToleranceMs;

    if (!sameDomain ||
        !exactSourceOrdinalContinuation ||
        !temporallyContiguous)
    {
      // Fail closed.
      //
      // Once incompatible source ownership enters one prospective
      // processing interval, singular MEDIA provenance is gone.
      ClearPcmPresentationInterval();
      return false;
    }

    pcmPresentationLastSourceOrdinal =
        next.pcmPresentationLastSourceOrdinal;

    pcmPresentationEndPtsMs =
        next.pcmPresentationEndPtsMs;

    return true;
  }

  // A6.6_01A_PCM_PROVENANCE_HYGIENE
  //
  // A pooled audio buffer owns no submission or presentation authority
  // merely because its storage is being reused.
  //
  // Every fresh acquisition therefore starts provenance-empty. Exact
  // processing stages may deliberately establish new provenance later.
  // A6.6_01C_REALISED_PCM_IDENTITY
  //
  // Clear only the concrete transport/submission operation.
  //
  // The separately proven PCM presentation interval may survive so that
  // final carrier realisation can mint a fresh transport identity.
  void ClearAudioTransportSubmissionIdentity()
  {
    audioSubmissionAuthority.reset();
    audioSubmissionStreamId = 0;
    audioSubmissionGeneration = 0;
    audioSubmissionSequence = 0;
    audioSourceOrdinal = 0;
    audioSubmissionClass = 0; // NONE

    audioPresentationHasPts = false;
    audioPresentationStartPtsMs = 0.0;
    audioPresentationDurationMs = 0.0;
    audioPresentationSourceOffset = 0;
    audioPresentationSourceFrames = 0;
    audioPresentationOwnedFrames = 0;
    audioPresentationSourceComplete = false;
  }

  void ClearAudioSubmissionProvenance(
      const std::source_location& location =
          std::source_location::current())
  {
    ClearPcmPresentationInterval(location);
    ClearAudioTransportSubmissionIdentity();
  }

  // A6.6_01C_REALISED_PCM_IDENTITY
  //
  // Promote an exact processed PCM presentation interval into one fresh
  // realised carrier transport operation.
  //
  // This operation:
  //
  //   - NEVER reuses a concrete source transport sequence;
  //   - NEVER uses source-lineage ordinals as transport identity;
  //   - NEVER allocates a source ordinal for the realised carrier;
  //   - validates generation both before and after sequence allocation;
  //   - leaves composite/tainted/stale PCM completely unowned.
  bool MintRealisedPcmMediaSubmission()
  {
    // A no-op sink path may still carry source transport identity.
    // Strip it unconditionally before deciding whether this final carrier
    // is independently authorisable.
    ClearAudioTransportSubmissionIdentity();

    if (!HasExactPcmPresentationInterval() ||
        !pkt ||
        pkt->nb_samples <= 0 ||
        pkt->config.sample_rate <= 0)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    const auto authority =
        pcmPresentationAuthority;

    const std::uint64_t generation =
        pcmPresentationGeneration;

    if (!authority ||
        authority->generation.load(
            std::memory_order_acquire) != generation)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    const std::uint64_t sequence =
        authority->AllocateSequence();

    // Generation may revoke between the first validation and sequence
    // allocation. Such a carrier is immediately stale and may not cross
    // the engine/sink boundary as owned MEDIA.
    if (authority->generation.load(
            std::memory_order_acquire) != generation)
    {
      ClearPcmPresentationInterval();
      return false;
    }

    audioSubmissionAuthority =
        authority;

    audioSubmissionStreamId =
        pcmPresentationStreamId;

    audioSubmissionGeneration =
        generation;

    audioSubmissionSequence =
        sequence;

    audioSubmissionClass = 1; // MEDIA

    // Project the exact processed MEDIA interval into the generic
    // presentation fields used across the engine/sink ownership boundary.
    //
    // Source frame counts deliberately remain zero: a transformed PCM
    // carrier is not the original decoder source-frame operation.
    audioPresentationHasPts = true;

    audioPresentationStartPtsMs =
        pcmPresentationStartPtsMs;

    audioPresentationDurationMs =
        pcmPresentationEndPtsMs -
        pcmPresentationStartPtsMs;

    audioPresentationSourceOffset = 0;
    audioPresentationSourceFrames = 0;
    audioPresentationOwnedFrames = 0;
    audioPresentationSourceComplete = false;

    return true;
  }

  int refCount = 0;
  double centerMixLevel;
};


// A6.6_01B2_RESAMPLER_PROVENANCE
//
// Exact PCM transformation state owned by one active resampler instance.
//
// Important distinction:
//
//   source interval
//       tells us which MEDIA presentation domain entered the filter.
//
//   realised output cursor
//       tells us the exact presentation interval represented by PCM frames
//       that the filter actually emitted.
//
// The source-ordinal range is ancestry/diagnostic metadata. It is never
// promoted into transport submission identity.
// A6.6_01B2C_TRANSFORM_TIME_MAPPING
//
// One exact PCM processing transform.
//
// MEDIA time and physical PCM time are deliberately separate:
//
//   MEDIA time
//       decoder/source PTS interval
//
//   physical time
//       realised PCM frames / sample rate
//
// One input interval contributes an EXPECTED transformed physical-duration
// budget. Actual emitted PCM consumes that budget FIFO and therefore projects
// the exact corresponding MEDIA interval.
//
// This survives:
//   - buffering
//   - output with no current input
//   - changing RR between consecutive input submissions
//   - an upstream transform whose MEDIA duration differs from its physical
//     frame duration.
//
// It still creates NO transport submission identity.
class PcmTransformPresentationState
{
public:
  void Reset()
  {
    m_sourceInterval.ClearPcmPresentationInterval();
    m_pendingSegments.clear();

    m_tainted = false;
    m_haveInput = false;
    m_allInputsDirectSource = true;

    m_nextOutputPtsMs = 0.0;
    m_havePreviousObservedDirectSourceEnd = false;
    m_previousObservedDirectSourceEndPtsMs = 0.0;
  }

  void Taint()
  {
    m_sourceInterval.ClearPcmPresentationInterval();
    m_pendingSegments.clear();

    m_tainted = true;
    m_haveInput = false;
    m_allInputsDirectSource = false;

    m_nextOutputPtsMs = 0.0;
    m_havePreviousObservedDirectSourceEnd = false;
    m_previousObservedDirectSourceEndPtsMs = 0.0;
  }

  bool IsTainted() const
  {
    return m_tainted;
  }

  bool HasExactSourceDomain() const
  {
    return !m_tainted &&
           m_haveInput &&
           m_sourceInterval.HasExactPcmPresentationInterval();
  }

  double NextOutputPtsMs() const
  {
    return m_nextOutputPtsMs;
  }

  double PendingExpectedPhysicalMsForTest() const
  {
    double total = 0.0;

    for (const auto& segment : m_pendingSegments)
      total += segment.remainingOutputPhysicalMs;

    return total;
  }

  const CSampleBuffer& SourceIntervalForTest() const
  {
    return m_sourceInterval;
  }

  bool Ingest(
      const CSampleBuffer& input,
      double inputPhysicalDurationMs,
      double outputPhysicalScale,
      double continuityToleranceMs)
  {
    if (m_tainted ||
        !std::isfinite(inputPhysicalDurationMs) ||
        !std::isfinite(outputPhysicalScale) ||
        !std::isfinite(continuityToleranceMs) ||
        inputPhysicalDurationMs <= 0.0 ||
        outputPhysicalScale <= 0.0 ||
        continuityToleranceMs < 0.0 ||
        !input.HasExactPcmPresentationInterval())
    {
      Taint();
      return false;
    }

    const double expectedOutputPhysicalMs =
        inputPhysicalDurationMs *
        outputPhysicalScale;

    if (!std::isfinite(expectedOutputPhysicalMs) ||
        expectedOutputPhysicalMs <= 0.0)
    {
      Taint();
      return false;
    }

    // The first exact source interval establishes the timeline anchor. For
    // every later consecutive source operation, canonicalStartPtsMs remains
    // the exact preceding media end. A decoder PTS in a coarse source
    // timebase may differ from that end by source-clock jitter; accepting that
    // quantisation must not also stretch MEDIA duration.
    double canonicalStartPtsMs =
        input.pcmPresentationStartPtsMs;

    double canonicalEndPtsMs =
        input.pcmPresentationEndPtsMs;

    const bool exactDirectSourceGeometry =
        m_allInputsDirectSource &&
        input.pcmPresentationIntervalState == 1 &&
        input.pkt &&
        input.pkt->nb_samples > 0 &&
        input.audioPresentationOwnedFrames ==
            static_cast<unsigned int>(input.pkt->nb_samples) &&
        input.pkt->config.sample_rate > 0 &&
        ((input.audioPresentationSourceComplete &&
          input.audioPresentationSourceFrames == input.audioPresentationOwnedFrames) ||
         input.HasPcmSourceSliceGeometry(input.pkt->config.sample_rate));

    if (exactDirectSourceGeometry)
    {
      // Once the first source PTS anchors the timeline, decoded frame count
      // and sample rate define the exact local MEDIA progression.
      canonicalEndPtsMs =
          canonicalStartPtsMs + inputPhysicalDurationMs;
    }

    if (!m_haveInput)
    {
      if (!m_sourceInterval.CopyExactPcmPresentationIntervalFrom(
              input))
      {
        Taint();
        return false;
      }

      m_haveInput = true;

      m_allInputsDirectSource =
          input.pcmPresentationIntervalState == 1;

      if (exactDirectSourceGeometry)
      {
        m_sourceInterval.pcmPresentationEndPtsMs =
            canonicalEndPtsMs;
      }

      m_nextOutputPtsMs =
          input.pcmPresentationStartPtsMs;
    }
    else
    {
      const bool sameDomain =
          m_sourceInterval.pcmPresentationAuthority ==
              input.pcmPresentationAuthority &&
          m_sourceInterval.pcmPresentationStreamId ==
              input.pcmPresentationStreamId &&
          m_sourceInterval.pcmPresentationGeneration ==
              input.pcmPresentationGeneration;

      const double ptsDelta =
          exactDirectSourceGeometry &&
                  m_havePreviousObservedDirectSourceEnd
              ? input.pcmPresentationStartPtsMs -
                    m_previousObservedDirectSourceEndPtsMs
              : input.pcmPresentationStartPtsMs -
                    m_sourceInterval.pcmPresentationEndPtsMs;

      const double absolutePtsDelta =
          ptsDelta < 0.0
              ? -ptsDelta
              : ptsDelta;

      // Complete consecutive decoded PCM operations have independent
      // source-lineage and physical sample geometry evidence. Their observed
      // start timestamps can contain rounding at both interval boundaries.
      // Admit a bounded two-quantum timestamp discrepancy plus one source
      // sample period, without extending the canonical MEDIA duration.
      // Transformed PCM retains the original continuity tolerance.
      double temporalContinuityToleranceMs =
          continuityToleranceMs;
      if (exactDirectSourceGeometry && continuityToleranceMs > 0.0)
      {
        const double sourceSamplePeriodMs =
            1000.0 /
            static_cast<double>(input.pkt->config.sample_rate);
        temporalContinuityToleranceMs =
            2.0 * continuityToleranceMs +
            sourceSamplePeriodMs;
      }

      const bool temporallyContiguous =
          absolutePtsDelta <=
              temporalContinuityToleranceMs;

      bool sourceOrdinalCompatible = true;

      if (m_allInputsDirectSource &&
          input.pcmPresentationIntervalState == 1)
      {
        sourceOrdinalCompatible =
            m_sourceInterval.pcmPresentationLastSourceOrdinal !=
                UINT64_MAX &&
            input.pcmPresentationFirstSourceOrdinal ==
                m_sourceInterval.pcmPresentationLastSourceOrdinal + 1;
      }

      if (!sameDomain ||
          !temporallyContiguous ||
          !sourceOrdinalCompatible)
      {
        Taint();
        return false;
      }

      canonicalStartPtsMs =
          m_sourceInterval.pcmPresentationEndPtsMs;

      canonicalEndPtsMs =
          canonicalStartPtsMs +
          (exactDirectSourceGeometry
               ? inputPhysicalDurationMs
               : input.pcmPresentationEndPtsMs -
                     input.pcmPresentationStartPtsMs);

      if (canonicalEndPtsMs <= canonicalStartPtsMs)
      {
        Taint();
        return false;
      }

      if (input.pcmPresentationFirstSourceOrdinal <
          m_sourceInterval.pcmPresentationFirstSourceOrdinal)
      {
        m_sourceInterval.pcmPresentationFirstSourceOrdinal =
            input.pcmPresentationFirstSourceOrdinal;
      }

      if (input.pcmPresentationLastSourceOrdinal >
          m_sourceInterval.pcmPresentationLastSourceOrdinal)
      {
        m_sourceInterval.pcmPresentationLastSourceOrdinal =
            input.pcmPresentationLastSourceOrdinal;
      }

      m_sourceInterval.pcmPresentationEndPtsMs =
          canonicalEndPtsMs;

      m_sourceInterval.pcmPresentationIntervalState = 2;

      if (input.pcmPresentationIntervalState != 1)
        m_allInputsDirectSource = false;
    }

    PendingSegment segment{};

    segment.mediaStartPtsMs =
        canonicalStartPtsMs;

    segment.mediaCursorPtsMs =
        canonicalStartPtsMs;

    segment.mediaEndPtsMs =
        canonicalEndPtsMs;

    segment.remainingOutputPhysicalMs =
        expectedOutputPhysicalMs;

    segment.firstSourceOrdinal =
        input.pcmPresentationFirstSourceOrdinal;

    segment.lastSourceOrdinal =
        input.pcmPresentationLastSourceOrdinal;

    m_pendingSegments.push_back(segment);

    if (exactDirectSourceGeometry)
    {
      // Retain the raw source-clock progression separately from the
      // canonical sample-exact MEDIA cursor. This state is diagnostic for
      // continuity qualification only; it never grants authority.
      m_previousObservedDirectSourceEndPtsMs =
          input.pcmPresentationStartPtsMs + inputPhysicalDurationMs;
      m_havePreviousObservedDirectSourceEnd = true;
    }

    return true;
  }

  bool AppendOutput(
      CSampleBuffer& output,
      unsigned int realisedFrames,
      unsigned int realisedRate,
      double continuityToleranceMs)
  {
    if (!HasExactSourceDomain() ||
        realisedFrames == 0 ||
        realisedRate == 0 ||
        continuityToleranceMs < 0.0 ||
        m_pendingSegments.empty())
    {
      return false;
    }

    const double outputPhysicalMs =
        static_cast<double>(realisedFrames) *
        1000.0 /
        static_cast<double>(realisedRate);

    if (outputPhysicalMs <= 0.0)
      return false;

    double availablePhysicalMs = 0.0;

    for (const auto& segment : m_pendingSegments)
      availablePhysicalMs += segment.remainingOutputPhysicalMs;

    // Arithmetic/frame-quantisation tolerance only.
    //
    // Do not authorize a carrier whose physical duration materially exceeds
    // the transformed source budget currently owned by this filter.
    if (outputPhysicalMs >
        availablePhysicalMs + continuityToleranceMs)
    {
      return false;
    }

    const double startPtsMs =
        m_pendingSegments.front().mediaCursorPtsMs;

    if (output.HasExactPcmPresentationInterval())
    {
      const bool sameDomain =
          output.pcmPresentationIntervalState == 2 &&
          output.pcmPresentationAuthority ==
              m_sourceInterval.pcmPresentationAuthority &&
          output.pcmPresentationStreamId ==
              m_sourceInterval.pcmPresentationStreamId &&
          output.pcmPresentationGeneration ==
              m_sourceInterval.pcmPresentationGeneration;

      const double outputDelta =
          startPtsMs -
          output.pcmPresentationEndPtsMs;

      const double absoluteOutputDelta =
          outputDelta < 0.0
              ? -outputDelta
              : outputDelta;

      if (!sameDomain ||
          absoluteOutputDelta >
              continuityToleranceMs)
      {
        return false;
      }
    }

    double physicalToConsume =
        outputPhysicalMs;

    if (physicalToConsume >
        availablePhysicalMs)
    {
      physicalToConsume =
          availablePhysicalMs;
    }

    std::uint64_t firstSourceOrdinal =
        UINT64_MAX;

    std::uint64_t lastSourceOrdinal = 0;

    double endPtsMs =
        startPtsMs;

    constexpr double kTinyMs = 1.0e-9;

    while (physicalToConsume > kTinyMs &&
           !m_pendingSegments.empty())
    {
      PendingSegment& segment =
          m_pendingSegments.front();

      if (segment.remainingOutputPhysicalMs <= kTinyMs)
      {
        segment.mediaCursorPtsMs =
            segment.mediaEndPtsMs;

        m_pendingSegments.pop_front();
        continue;
      }

      const double takePhysicalMs =
          physicalToConsume <
                  segment.remainingOutputPhysicalMs
              ? physicalToConsume
              : segment.remainingOutputPhysicalMs;

      const double mediaRemainingMs =
          segment.mediaEndPtsMs -
          segment.mediaCursorPtsMs;

      double mediaAdvanceMs = 0.0;

      if (takePhysicalMs + kTinyMs >=
          segment.remainingOutputPhysicalMs)
      {
        mediaAdvanceMs =
            mediaRemainingMs;
      }
      else
      {
        mediaAdvanceMs =
            mediaRemainingMs *
            takePhysicalMs /
            segment.remainingOutputPhysicalMs;
      }

      segment.mediaCursorPtsMs +=
          mediaAdvanceMs;

      segment.remainingOutputPhysicalMs -=
          takePhysicalMs;

      if (segment.firstSourceOrdinal <
          firstSourceOrdinal)
      {
        firstSourceOrdinal =
            segment.firstSourceOrdinal;
      }

      if (segment.lastSourceOrdinal >
          lastSourceOrdinal)
      {
        lastSourceOrdinal =
            segment.lastSourceOrdinal;
      }

      endPtsMs =
          segment.mediaCursorPtsMs;

      physicalToConsume -=
          takePhysicalMs;

      if (segment.remainingOutputPhysicalMs <= kTinyMs)
      {
        segment.mediaCursorPtsMs =
            segment.mediaEndPtsMs;

        endPtsMs =
            segment.mediaEndPtsMs;

        m_pendingSegments.pop_front();
      }
    }

    if (firstSourceOrdinal == UINT64_MAX ||
        lastSourceOrdinal == 0 ||
        endPtsMs <= startPtsMs)
    {
      return false;
    }

    if (!output.HasExactPcmPresentationInterval())
    {
      output.ClearPcmPresentationInterval();

      output.pcmPresentationIntervalState = 2;

      output.pcmPresentationAuthority =
          m_sourceInterval.pcmPresentationAuthority;

      output.pcmPresentationStreamId =
          m_sourceInterval.pcmPresentationStreamId;

      output.pcmPresentationGeneration =
          m_sourceInterval.pcmPresentationGeneration;

      output.pcmPresentationFirstSourceOrdinal =
          firstSourceOrdinal;

      output.pcmPresentationLastSourceOrdinal =
          lastSourceOrdinal;

      output.pcmPresentationStartPtsMs =
          startPtsMs;

      output.pcmPresentationEndPtsMs =
          endPtsMs;
    }
    else
    {
      if (firstSourceOrdinal <
          output.pcmPresentationFirstSourceOrdinal)
      {
        output.pcmPresentationFirstSourceOrdinal =
            firstSourceOrdinal;
      }

      if (lastSourceOrdinal >
          output.pcmPresentationLastSourceOrdinal)
      {
        output.pcmPresentationLastSourceOrdinal =
            lastSourceOrdinal;
      }

      output.pcmPresentationEndPtsMs =
          endPtsMs;
    }

    m_nextOutputPtsMs =
        endPtsMs;

    return true;
  }

private:
  struct PendingSegment
  {
    double mediaStartPtsMs{0.0};
    double mediaCursorPtsMs{0.0};
    double mediaEndPtsMs{0.0};

    double remainingOutputPhysicalMs{0.0};

    std::uint64_t firstSourceOrdinal{0};
    std::uint64_t lastSourceOrdinal{0};
  };

  CSampleBuffer m_sourceInterval{};

  std::deque<PendingSegment> m_pendingSegments;

  bool m_tainted{false};
  bool m_haveInput{false};

  // Retain strict source-ordinal checking across the entire run of direct
  // source-submission intervals, even after the aggregate interval itself
  // becomes TRANSFORMED.
  bool m_allInputsDirectSource{true};

  double m_nextOutputPtsMs{0.0};

  // Direct-source timestamp state is intentionally separate from the
  // canonical sample-exact MEDIA interval. It is used only to qualify local
  // source-clock continuity and is cleared on reset or taint.
  bool m_havePreviousObservedDirectSourceEnd{false};
  double m_previousObservedDirectSourceEndPtsMs{0.0};
};

// Existing B2 call sites/tests retain their descriptive type name while B3
// can reuse the generic transform substrate directly.
using PcmResamplerPresentationState =
    PcmTransformPresentationState;

class CActiveAEBufferPool
{
public:
  explicit CActiveAEBufferPool(const AEAudioFormat& format);
  virtual ~CActiveAEBufferPool();
  virtual bool Create(unsigned int totaltime);
  CSampleBuffer *GetFreeBuffer();
  void ReturnBuffer(CSampleBuffer *buffer);
  AEAudioFormat m_format;
  std::deque<CSampleBuffer*> m_allSamples;
  std::deque<CSampleBuffer*> m_freeSamples;
};

class IAEResample;

class CActiveAEBufferPoolResample : public CActiveAEBufferPool
{
public:
  CActiveAEBufferPoolResample(const AEAudioFormat& inputFormat, const AEAudioFormat& outputFormat, AEQuality quality);
  ~CActiveAEBufferPoolResample() override;
  using CActiveAEBufferPool::Create;
  bool Create(
      unsigned int totaltime, bool remap, bool upmix, bool normalize = true, float sublevel = 0.0);
  bool ResampleBuffers(int64_t timestamp = 0);
  void ConfigureResampler(bool normalizelevels,
                          bool stereoupmix,
                          AEQuality quality,
                          float sublevel);
  float GetDelay();
  void Flush();
  void SetDrain(bool drain);
  void SetRR(double rr);
  double GetRR() const;
  void FillBuffer();
  bool DoesNormalize() const;
  void ForceResampler(bool force);
  AEAudioFormat m_inputFormat;
  std::deque<CSampleBuffer*> m_inputSamples;
  std::deque<CSampleBuffer*> m_outputSamples;

protected:
  void ChangeResampler();

  uint8_t *m_planes[16];
  bool m_empty = true;
  bool m_drain = false;
  int64_t m_lastSamplePts = 0;
  bool m_remap = false;
  CSampleBuffer *m_procSample = nullptr;
  std::unique_ptr<IAEResample> m_resampler;
  double m_resampleRatio = 1.0;
  double m_centerMixLevel = M_SQRT1_2;
  bool m_fillPackets = false;
  bool m_normalize = true;
  float m_mixSubLevel = 0.0f;
  bool m_changeResampler = false;
  bool m_forceResampler = false;
  AEQuality m_resampleQuality;
  bool m_stereoUpmix = false;

  // A6.6_01B2_RESAMPLER_PROVENANCE
  //
  // Same lifetime as m_resampler. m_procSample may come and go while
  // buffered filter output remains attributable to the same exact domain.
  PcmResamplerPresentationState m_pcmPresentationState;
};

class CActiveAEFilter;

class CActiveAEBufferPoolAtempo : public CActiveAEBufferPool
{
public:
  explicit CActiveAEBufferPoolAtempo(const AEAudioFormat& format);
  ~CActiveAEBufferPoolAtempo() override;
  bool Create(unsigned int totaltime) override;
  bool ProcessBuffers();
  float GetDelay();
  void Flush();
  void SetTempo(float tempo);
  float GetTempo() const;
  void FillBuffer();
  void SetDrain(bool drain);
  std::deque<CSampleBuffer*> m_inputSamples;
  std::deque<CSampleBuffer*> m_outputSamples;

protected:
  void ChangeFilter();
  std::unique_ptr<CActiveAEFilter> m_pTempoFilter;
  uint8_t *m_planes[16];
  CSampleBuffer *m_procSample;
  bool m_empty;
  bool m_drain;
  bool m_changeFilter;
  float m_tempo;
  int64_t m_lastSamplePts = 0;
  bool m_fillPackets;

  // A6.6_01B3_ATEMPO_PROVENANCE
  //
  // Same lifetime as the active FFmpeg atempo graph.
  //
  // Atempo may consume one source buffer and emit its output over
  // several ProcessBuffers() calls, including calls with in == nullptr.
  PcmTransformPresentationState m_pcmPresentationState;

};

}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "cores/AudioEngine/Interfaces/AudioSourceDescriptor.h"
#include "cores/AudioEngine/Engines/ActiveAE/PhysicalOutputRealization.h"
#include "utils/FlightRecorder.h"

namespace ActiveAE
{

//! Result of one bounded physical sink write attempt.
enum class AudioTransportAttemptStatus
{
  ACCEPTED,
  PARTIAL,
  WOULD_BLOCK,
  SINK_GONE,
  ERROR,
};

struct AudioTransportAttempt
{
  AudioTransportAttemptStatus status{AudioTransportAttemptStatus::ERROR};
  unsigned int acceptedFrames{0};
};


// A6.5_RT02B2B1_PREPARED_SPAN_LEDGER
//
// Immutable ownership/provenance retained after sink PREPARED admission.
//
// PREPARED means only that the sink owns the exact carrier bytes. It is not
// presentation authority.
//
// A later non-RT reconciliation step compares these spans against
// IAESink::GetPhysicalCursor().
//
// The shared generation authority is deliberately retained independently from
// CSampleBuffer lifetime. PipeWire RT code never owns these objects.
struct AudioSubmissionAuthority;

// A6.6_03A2_PRESENTATION_PROJECTION
//
// Defines how a physically crossed realised-carrier PREFIX projects into
// logical MEDIA presentation time.
//
// NONE
//   No MEDIA-time projection is authorized.
//
// PHYSICAL_RATE_LINEAR
//   MEDIA advance follows carrier clock directly:
//
//       acceptedFrames / carrierRate
//
//   This is the already-qualified TrueHD behaviour.
//
// MEDIA_INTERVAL_LINEAR
//   The complete realised carrier represents one exact MEDIA interval.
//   A physically crossed carrier fraction projects the same fraction of
//   that interval:
//
//       presentation.durationMs
//           * acceptedFrames
//           / totalCarrierFrames
//
//   This is required for transformed PCM where MEDIA and physical carrier
//   durations deliberately differ.
enum class AudioPresentationProjection : std::uint8_t
{
  NONE = 0,
  PHYSICAL_RATE_LINEAR = 1,
  MEDIA_INTERVAL_LINEAR = 2,
};

// Immutable source-MEDIA lineage represented by an inclusive ordinal range.
//
// Source ordinals are minted only for fresh source MEDIA by one
// AudioSubmissionAuthority. streamId identifies the stream/authority domain.
// submissionGeneration records the submission/cutover generation in which
// this exact interval is admissible; it is not the ordinal uniqueness domain.
// Transport sequence deliberately remains separate.
// A default value is absent provenance, not a source identity.
struct AudioSourceOrdinalSpan
{
  std::uint64_t streamId{0};
  std::uint64_t submissionGeneration{0};
  std::uint64_t firstOrdinal{0};
  std::uint64_t lastOrdinal{0};

  bool IsValid() const
  {
    return streamId != 0 && submissionGeneration != 0 && firstOrdinal != 0 &&
           lastOrdinal >= firstOrdinal;
  }
};

struct QualifiedAudioSource
{
  AudioSourceOrdinalSpan coverage{};
  KODI::AUDIO::AudioSourceDescriptor descriptor{};

  bool IsValid() const
  {
    return coverage.IsValid() && descriptor.IsValid();
  }
};

struct PreparedAudioPresentationProvenance
{
  bool hasPts{false};
  double startPtsMs{0.0};
  double durationMs{0.0};

  unsigned int sourceOffset{0};
  unsigned int sourceFrames{0};
  unsigned int ownedFrames{0};

  bool sourceComplete{false};
  bool iecPacked{false};

  // Passive source lineage for the exact source MEDIA contributing to this
  // carrier. It grants neither transport ownership nor presentation
  // authority; those remain qualified independently below.
  AudioSourceOrdinalSpan sourceSpan{};

  // A6.6_03A2_PRESENTATION_PROJECTION
  AudioPresentationProjection projection{
      AudioPresentationProjection::NONE};

  // Eligibility only.
  //
  // This does NOT establish presentation authority.
  // Physical receipt and generation revalidation are still required.
  bool presentationCandidate{false};
};

struct PreparedAudioSpan
{
  // Sink preparation / physical-receipt epoch.
  std::uint64_t epoch{0};

  // Absolute carrier coordinates in sink-prepared transport.
  std::uint64_t beginFrame{0};
  std::uint64_t endFrame{0};

  // Exact logical submission owner.
  std::uint64_t streamId{0};
  std::uint64_t generation{0};
  std::uint64_t sequence{0};
  std::uint8_t submissionClass{0};

  // Lifetime-safe revocation authority.
  std::shared_ptr<AudioSubmissionAuthority> authority;

  // Immutable physical output facts captured when this exact carrier enters
  // sink-owned PREPARED transport.
  std::shared_ptr<const PhysicalOutputRealization> outputRealization;

  // Position of this prepared range inside the logical realised carrier.
  unsigned int carrierOffsetFrames{0};
  unsigned int totalCarrierFrames{0};
  unsigned int carrierRate{0};

  PreparedAudioPresentationProvenance presentation{};

  std::uint64_t FrameCount() const
  {
    return endFrame > beginFrame ? endFrame - beginFrame : 0;
  }

  bool IsStreamOwned() const
  {
    return submissionClass >= 1 && submissionClass <= 3;
  }

  bool SameSubmission(const PreparedAudioSpan& other) const
  {
    return streamId == other.streamId &&
           generation == other.generation &&
           sequence == other.sequence &&
           submissionClass == other.submissionClass;
  }

  bool IsValid() const
  {
    if (epoch == 0 ||
        endFrame <= beginFrame ||
        submissionClass > 3 ||
        totalCarrierFrames == 0 ||
        carrierRate == 0)
    {
      return false;
    }

    const std::uint64_t spanFrames = FrameCount();

    if (spanFrames > totalCarrierFrames)
      return false;

    if (carrierOffsetFrames > totalCarrierFrames)
      return false;

    if (spanFrames >
        static_cast<std::uint64_t>(
            totalCarrierFrames - carrierOffsetFrames))
    {
      return false;
    }

    // MEDIA / SYNC_MUTE / SYNC_ADJUST require exact revocable ownership.
    if (IsStreamOwned() &&
        (!authority ||
         generation == 0 ||
         sequence == 0))
    {
      return false;
    }

    // Synthetic NONE output can never qualify as MEDIA presentation.
    if (submissionClass != 1 &&
        presentation.presentationCandidate)
    {
      return false;
    }

    if (static_cast<std::uint8_t>(
            presentation.projection) >
        static_cast<std::uint8_t>(
            AudioPresentationProjection::
                MEDIA_INTERVAL_LINEAR))
    {
      return false;
    }

    return true;
  }
};

struct PresentationHeadProjection
{
  double presentationHeadPtsMs{0.0};
  AudioSourceOrdinalSpan sourceSpan{};
  std::shared_ptr<AudioSubmissionAuthority> sourceAuthority;
  std::shared_ptr<const PhysicalOutputRealization> outputRealization;
  bool iecPacked{false};
};


// A6.5_RT02B2B2_PHYSICAL_RECEIPT_RECONCILIATION
//
// One exact carrier interval which has crossed the sink's physical submission
// boundary.
//
// This is downstream of PREPARED:
//
//   PreparedAudioSpan
//       = sink owns immutable carrier bytes
//
//   PhysicalAudioReceipt
//       = sink reports that this exact absolute prefix was physically submitted
//
// Receipt is still NOT presentation authority. B2B3 performs generation
// qualification and frontier publication on the actor side.
struct PhysicalAudioReceipt
{
  std::uint64_t epoch{0};

  // Absolute sink transport coordinates physically crossed by this receipt.
  std::uint64_t beginFrame{0};
  std::uint64_t endFrame{0};

  // Exact immutable logical owner copied from the PREPARED span.
  std::uint64_t streamId{0};
  std::uint64_t generation{0};
  std::uint64_t sequence{0};
  std::uint8_t submissionClass{0};

  std::shared_ptr<AudioSubmissionAuthority> authority;

  std::shared_ptr<const PhysicalOutputRealization> outputRealization;

  // Logical realised-carrier coordinates for this receipt.
  unsigned int carrierBeginFrame{0};
  unsigned int carrierEndFrame{0};
  unsigned int totalCarrierFrames{0};
  unsigned int carrierRate{0};

  PreparedAudioPresentationProvenance presentation{};

  std::uint64_t FrameCount() const
  {
    return endFrame > beginFrame
               ? endFrame - beginFrame
               : 0;
  }

  bool IsStreamOwned() const
  {
    return submissionClass >= 1 &&
           submissionClass <= 3;
  }

  // A6.5_RT02B2B3_PHYSICAL_FRONTIER
  bool IsMedia() const
  {
    return submissionClass == 1;
  }

  bool MatchesGeneration(std::uint64_t currentGeneration) const
  {
    return !IsStreamOwned() ||
           (currentGeneration != 0 &&
            generation == currentGeneration);
  }

  // A6.6_03A2_PRESENTATION_PROJECTION
  //
  // Physical FIFO duration represented by THIS receipt slice only.
  //
  // This value belongs to backend/FIFO space. It must never be substituted
  // for represented MEDIA time when playback transforms are active.
  double PhysicalReceiptDurationMs() const
  {
    if (carrierRate == 0)
      return 0.0;

    return static_cast<double>(FrameCount()) *
           1000.0 /
           static_cast<double>(carrierRate);
  }

  unsigned int AcceptedCarrierFrames() const
  {
    return carrierEndFrame;
  }

  // A6.6_03A2_PRESENTATION_PROJECTION
  //
  // Logical MEDIA duration represented by the complete carrier prefix
  // physically crossed so far.
  //
  // Note that this is a PREFIX quantity, unlike PhysicalReceiptDurationMs(),
  // which describes only this individual receipt slice.
  double AcceptedMediaDurationMs() const
  {
    if (!presentation.hasPts)
      return 0.0;

    switch (presentation.projection)
    {
      case AudioPresentationProjection::PHYSICAL_RATE_LINEAR:
      {
        if (carrierRate == 0)
          return 0.0;

        return static_cast<double>(
                   AcceptedCarrierFrames()) *
               1000.0 /
               static_cast<double>(
                   carrierRate);
      }

      case AudioPresentationProjection::MEDIA_INTERVAL_LINEAR:
      {
        if (totalCarrierFrames == 0 ||
            presentation.durationMs <= 0.0)
        {
          return 0.0;
        }

        return presentation.durationMs *
               static_cast<double>(
                   AcceptedCarrierFrames()) /
               static_cast<double>(
                   totalCarrierFrames);
      }

      case AudioPresentationProjection::NONE:
      default:
        return 0.0;
    }
  }

  double AcceptedEndPtsMs() const
  {
    if (!presentation.hasPts)
      return 0.0;

    const double acceptedMediaDurationMs =
        AcceptedMediaDurationMs();

    if (acceptedMediaDurationMs <= 0.0)
      return 0.0;

    return presentation.startPtsMs +
           acceptedMediaDurationMs;
  }

  bool OwnsTimingAt(std::uint64_t submittedThroughFrame) const
  {
    return endFrame ==
           submittedThroughFrame;
  }

  bool IsValid() const
  {
    if (epoch == 0 ||
        endFrame <= beginFrame ||
        submissionClass > 3 ||
        totalCarrierFrames == 0 ||
        carrierRate == 0 ||
        carrierEndFrame <= carrierBeginFrame ||
        carrierEndFrame > totalCarrierFrames)
    {
      return false;
    }

    if (FrameCount() !=
        static_cast<std::uint64_t>(
            carrierEndFrame - carrierBeginFrame))
    {
      return false;
    }

    if (IsStreamOwned() &&
        (!authority ||
         generation == 0 ||
         sequence == 0))
    {
      return false;
    }

    if (submissionClass != 1 &&
        presentation.presentationCandidate)
    {
      return false;
    }

    if (static_cast<std::uint8_t>(
            presentation.projection) >
        static_cast<std::uint8_t>(
            AudioPresentationProjection::
                MEDIA_INTERVAL_LINEAR))
    {
      return false;
    }

    return true;
  }
};


// A6.6_03A3A_POST_PHYSICAL_TIMELINE
//
// One immutable slice of MEDIA presentation history which has ALREADY crossed
// the physical submission boundary.
//
// This is deliberately downstream of PreparedAudioSpan:
//
//   PREPARED
//       = sink owns carrier bytes
//
//   PhysicalAudioReceipt
//       = exact carrier interval crossed physical submission
//
//   PostPhysicalPresentationSpan
//       = exact PHYSICAL interval plus its exact MEDIA projection
//
// Keeping this history is required because backend physical delay can extend
// behind the newest logical carrier while adjacent PCM carriers may have
// different MEDIA/physical ratios.
struct PostPhysicalPresentationSpan
{
  std::uint64_t epoch{0};

  // Absolute physical coordinates in the sink submission domain.
  std::uint64_t beginFrame{0};
  std::uint64_t endFrame{0};

  // Exact realised-carrier owner.
  std::uint64_t streamId{0};
  std::uint64_t generation{0};
  std::uint64_t sequence{0};

  std::shared_ptr<AudioSubmissionAuthority> authority;

  std::shared_ptr<const PhysicalOutputRealization> outputRealization;

  // Passive source lineage for the physically submitted slice.
  AudioSourceOrdinalSpan sourceSpan{};

  bool iecPacked{false};

  AudioPresentationProjection projection{
      AudioPresentationProjection::NONE};

  // Duration of this physically submitted receipt slice.
  double physicalDurationMs{0.0};

  // Exact MEDIA interval represented by THIS physical slice.
  double mediaStartPtsMs{0.0};
  double mediaEndPtsMs{0.0};

  bool IsValid() const
  {
    return epoch != 0 &&
           endFrame > beginFrame &&
           generation != 0 &&
           sequence != 0 &&
           authority &&
           projection !=
               AudioPresentationProjection::NONE &&
           physicalDurationMs > 0.0 &&
           mediaEndPtsMs > mediaStartPtsMs;
  }
};


// A6.6_03A3A_POST_PHYSICAL_TIMELINE
//
// Actor-side history required to translate a decaying PHYSICAL backend delay
// into an exact MEDIA presentation head.
//
// The timeline is intentionally independent from PipeWire and performs:
//   - no backend I/O;
//   - no waiting;
//   - no RT work;
//   - no presentation publication.
//
// It merely retains physically proven projection history.
//
// A future authority layer may ask:
//
//     ProjectPresentationHead(physicalDelayMs)
//
// which walks backward from the newest physical tail across exact span
// boundaries. Each span contributes using ITS OWN MEDIA/physical ratio.
class PostPhysicalPresentationTimeline
{
public:
  enum class AppendFailure : std::uint8_t
  {
    NONE,
    INVALID_RECEIPT,
    NOT_MEDIA,
    MISSING_PTS,
    NOT_PRESENTATION_CANDIDATE,
    NO_PROJECTION,
    NON_POSITIVE_PHYSICAL_DURATION,
    NON_POSITIVE_MEDIA_DURATION,
    INVALID_SPAN,
    EPOCH_MISMATCH,
    STREAM_MISMATCH,
    GENERATION_MISMATCH,
    AUTHORITY_MISMATCH,
    PHYSICAL_DISCONTINUITY,
    SEQUENCE_ORDER,
    MEDIA_DISCONTINUITY,
  };

  bool Append(
      const PhysicalAudioReceipt& receipt)
  {
    AppendFailure failure{AppendFailure::NONE};
    auto span = BuildSpan(receipt, failure);
    if (!span)
    {
      Clear();
      return false;
    }

    m_spans.push_back(std::move(*span));

    return true;
  }

  AppendFailure DiagnoseAppend(const PhysicalAudioReceipt& receipt) const
  {
    AppendFailure failure{AppendFailure::NONE};
    BuildSpan(receipt, failure);
    return failure;
  }


  // Translate backend PHYSICAL delay behind the newest physically submitted
  // tail into exact MEDIA presentation-head PTS.
  //
  // The walk is intentionally performed span-by-span rather than multiplying
  // the complete delay by the newest carrier's ratio.
  bool ProjectPresentationHead(
      double physicalDelayMs,
      PresentationHeadProjection& projection) const
  {
    projection = {};

    if (m_spans.empty() ||
        physicalDelayMs < 0.0)
    {
      return false;
    }

    if (physicalDelayMs == 0.0)
    {
      projection.presentationHeadPtsMs =
          m_spans.back().mediaEndPtsMs;
      projection.sourceSpan =
          m_spans.back().sourceSpan;
      projection.sourceAuthority =
          m_spans.back().authority;
      projection.outputRealization =
          m_spans.back().outputRealization;
      projection.iecPacked =
          m_spans.back().iecPacked;

      return true;
    }

    constexpr double kTinyMs =
        1.0e-9;

    double remainingPhysicalMs =
        physicalDelayMs;

    for (std::size_t i = m_spans.size();
         i > 0;
         --i)
    {
      const PostPhysicalPresentationSpan& span =
          m_spans[i - 1];

      if (remainingPhysicalMs <=
          span.physicalDurationMs +
              kTinyMs)
      {
        double physicalInsideSpanMs =
            remainingPhysicalMs;

        if (physicalInsideSpanMs >
            span.physicalDurationMs)
        {
          physicalInsideSpanMs =
              span.physicalDurationMs;
        }

        const double mediaDurationMs =
            span.mediaEndPtsMs -
            span.mediaStartPtsMs;

        const double mediaToRewindMs =
            mediaDurationMs *
            physicalInsideSpanMs /
            span.physicalDurationMs;

        projection.presentationHeadPtsMs =
            span.mediaEndPtsMs -
            mediaToRewindMs;
        projection.sourceSpan =
            span.sourceSpan;
        projection.sourceAuthority =
            span.authority;
        projection.outputRealization =
            span.outputRealization;
        projection.iecPacked =
            span.iecPacked;

        return true;
      }

      remainingPhysicalMs -=
          span.physicalDurationMs;
    }

    // Physical delay reaches behind all exact retained history.
    //
    // Failing closed is mandatory; never extrapolate using one carrier's
    // projection ratio.
    return false;
  }


  // Once a coherent backend observation proves the presentation head is
  // inside a particular span, any complete spans older than that span can
  // never become required again without the physical head moving backwards.
  //
  // Keep the head-containing span itself so later delay changes remain exact.
  bool PrunePlayedPrefix(
      double physicalDelayMs)
  {
    PresentationHeadProjection ignoredProjection;

    if (!ProjectPresentationHead(
            physicalDelayMs,
            ignoredProjection))
    {
      return false;
    }

    if (m_spans.empty())
      return false;

    constexpr double kTinyMs =
        1.0e-9;

    std::size_t keepIndex =
        m_spans.size() - 1;

    if (physicalDelayMs > 0.0)
    {
      double remainingPhysicalMs =
          physicalDelayMs;

      bool found = false;

      for (std::size_t i = m_spans.size();
           i > 0;
           --i)
      {
        const PostPhysicalPresentationSpan& span =
            m_spans[i - 1];

        if (remainingPhysicalMs <=
            span.physicalDurationMs +
                kTinyMs)
        {
          keepIndex = i - 1;
          found = true;
          break;
        }

        remainingPhysicalMs -=
            span.physicalDurationMs;
      }

      if (!found)
        return false;
    }

    while (keepIndex > 0 &&
           !m_spans.empty())
    {
      m_spans.pop_front();
      --keepIndex;
    }

    return true;
  }


  bool Empty() const
  {
    return m_spans.empty();
  }


  std::size_t Size() const
  {
    return m_spans.size();
  }


  double PhysicalCoverageMs() const
  {
    double total = 0.0;

    for (const auto& span : m_spans)
      total += span.physicalDurationMs;

    return total;
  }


  std::uint64_t StreamId() const
  {
    return m_spans.empty()
               ? 0
               : m_spans.back().streamId;
  }


  std::uint64_t Generation() const
  {
    return m_spans.empty()
               ? 0
               : m_spans.back().generation;
  }


  std::uint64_t TailSequence() const
  {
    return m_spans.empty()
               ? 0
               : m_spans.back().sequence;
  }


  std::shared_ptr<AudioSubmissionAuthority>
  Authority() const
  {
    return m_spans.empty()
               ? std::shared_ptr<
                     AudioSubmissionAuthority>{}
               : m_spans.back().authority;
  }

  const PostPhysicalPresentationSpan* Tail() const
  {
    return m_spans.empty() ? nullptr : &m_spans.back();
  }


  void Clear()
  {
    m_spans.clear();
  }


private:
  std::optional<PostPhysicalPresentationSpan> BuildSpan(
      const PhysicalAudioReceipt& receipt,
      AppendFailure& failure) const
  {
    // Anything that cannot provide exact MEDIA projection destroys continuity
    // of the authoritative timeline. Never leave older history silently usable
    // across an unknown physical interval.
    if (!receipt.IsValid())
    {
      failure = AppendFailure::INVALID_RECEIPT;
      return std::nullopt;
    }

    if (receipt.submissionClass != 1)
    {
      failure = AppendFailure::NOT_MEDIA;
      return std::nullopt;
    }

    if (!receipt.presentation.hasPts)
    {
      failure = AppendFailure::MISSING_PTS;
      return std::nullopt;
    }

    if (!receipt.presentation.presentationCandidate)
    {
      failure = AppendFailure::NOT_PRESENTATION_CANDIDATE;
      return std::nullopt;
    }

    if (receipt.presentation.projection == AudioPresentationProjection::NONE)
    {
      failure = AppendFailure::NO_PROJECTION;
      return std::nullopt;
    }

    const double physicalDurationMs = receipt.PhysicalReceiptDurationMs();
    const double mediaBeginOffsetMs =
        ProjectCarrierPrefixMediaMs(receipt, receipt.carrierBeginFrame);
    const double mediaEndOffsetMs =
        ProjectCarrierPrefixMediaMs(receipt, receipt.carrierEndFrame);

    if (physicalDurationMs <= 0.0)
    {
      failure = AppendFailure::NON_POSITIVE_PHYSICAL_DURATION;
      return std::nullopt;
    }

    if (mediaEndOffsetMs <= mediaBeginOffsetMs)
    {
      failure = AppendFailure::NON_POSITIVE_MEDIA_DURATION;
      return std::nullopt;
    }

    PostPhysicalPresentationSpan span;
    span.epoch = receipt.epoch;
    span.beginFrame = receipt.beginFrame;
    span.endFrame = receipt.endFrame;
    span.streamId = receipt.streamId;
    span.generation = receipt.generation;
    span.sequence = receipt.sequence;
    span.authority = receipt.authority;
    span.outputRealization = receipt.outputRealization;
    span.projection = receipt.presentation.projection;
    span.sourceSpan = receipt.presentation.sourceSpan;
    span.iecPacked = receipt.presentation.iecPacked;
    span.physicalDurationMs = physicalDurationMs;
    span.mediaStartPtsMs = receipt.presentation.startPtsMs + mediaBeginOffsetMs;
    span.mediaEndPtsMs = receipt.presentation.startPtsMs + mediaEndOffsetMs;

    if (!span.IsValid())
    {
      failure = AppendFailure::INVALID_SPAN;
      return std::nullopt;
    }

    if (!m_spans.empty())
    {
      const PostPhysicalPresentationSpan& previous = m_spans.back();

      if (span.epoch != previous.epoch)
      {
        failure = AppendFailure::EPOCH_MISMATCH;
        return std::nullopt;
      }

      if (span.streamId != previous.streamId)
      {
        failure = AppendFailure::STREAM_MISMATCH;
        return std::nullopt;
      }

      if (span.generation != previous.generation)
      {
        failure = AppendFailure::GENERATION_MISMATCH;
        return std::nullopt;
      }

      if (span.authority != previous.authority)
      {
        failure = AppendFailure::AUTHORITY_MISMATCH;
        return std::nullopt;
      }

      if (span.beginFrame != previous.endFrame)
      {
        failure = AppendFailure::PHYSICAL_DISCONTINUITY;
        return std::nullopt;
      }

      if (span.sequence < previous.sequence)
      {
        failure = AppendFailure::SEQUENCE_ORDER;
        return std::nullopt;
      }

      double mediaDeltaMs = span.mediaStartPtsMs - previous.mediaEndPtsMs;
      if (mediaDeltaMs < 0.0)
        mediaDeltaMs = -mediaDeltaMs;

      constexpr double kContinuityToleranceMs = 0.25;
      const bool physicalRateContinuation =
          span.projection == AudioPresentationProjection::PHYSICAL_RATE_LINEAR &&
          previous.projection == AudioPresentationProjection::PHYSICAL_RATE_LINEAR;

      if (!physicalRateContinuation && mediaDeltaMs > kContinuityToleranceMs)
      {
        failure = AppendFailure::MEDIA_DISCONTINUITY;
        return std::nullopt;
      }
    }

    return span;
  }

  static double ProjectCarrierPrefixMediaMs(
      const PhysicalAudioReceipt& receipt,
      unsigned int carrierFrame)
  {
    if (!receipt.presentation.hasPts ||
        carrierFrame >
            receipt.totalCarrierFrames)
    {
      return 0.0;
    }

    switch (receipt.presentation.projection)
    {
      case AudioPresentationProjection::
          PHYSICAL_RATE_LINEAR:
      {
        if (receipt.carrierRate == 0)
          return 0.0;

        return static_cast<double>(
                   carrierFrame) *
               1000.0 /
               static_cast<double>(
                   receipt.carrierRate);
      }

      case AudioPresentationProjection::
          MEDIA_INTERVAL_LINEAR:
      {
        if (receipt.totalCarrierFrames == 0 ||
            receipt.presentation.durationMs <=
                0.0)
        {
          return 0.0;
        }

        return receipt.presentation.durationMs *
               static_cast<double>(
                   carrierFrame) /
               static_cast<double>(
                   receipt.totalCarrierFrames);
      }

      case AudioPresentationProjection::NONE:
      default:
        return 0.0;
    }
  }


  std::deque<
      PostPhysicalPresentationSpan>
      m_spans;
};


// Actor-owned ordered PREPARED ledger.
//
// This object:
//   - performs no backend I/O;
//   - performs no waiting;
//   - performs no RT work;
//   - publishes no presentation authority.
//
// RT-02B2B2 will reconcile it against the sink physical cursor.
class PreparedAudioSpanLedger
{
public:
  bool Append(const PreparedAudioSpan& span)
  {
    if (!span.IsValid())
      return false;

    if (!m_hasPreparedTail)
    {
      if (span.carrierOffsetFrames != 0)
        return false;

      m_spans.push_back(span);
      RememberPreparedTail(span);
      return true;
    }

    // Absolute carrier coordinates never regress, even when discard starts a
    // new receipt epoch.
    if (span.epoch < m_tailEpoch ||
        span.beginFrame < m_tailEndFrame)
    {
      return false;
    }

    if (span.epoch == m_tailEpoch)
    {
      // PREPARED transport is contiguous inside one epoch.
      if (span.beginFrame != m_tailEndFrame)
        return false;

      const bool sameSubmission =
          span.streamId == m_tailStreamId &&
          span.generation == m_tailGeneration &&
          span.sequence == m_tailSequence &&
          span.submissionClass == m_tailSubmissionClass;

      // A6.5_SYNTHETIC_PREPARED_CARRIER_BOUNDARY
      //
      // Stream-owned submissions have persistent logical identity, so matching
      // stream/generation/sequence/class means the next span is a continuation
      // of that same realised carrier.
      //
      // Sink-internal NONE transport is intentionally identity-less:
      //
      //   stream/generation/sequence/class == 0/0/0/0
      //
      // Consecutive independent synthetic carriers therefore compare equal by
      // identity. Carrier offset zero distinguishes a new synthetic carrier,
      // but only after the previous synthetic carrier was completely PREPARED.
      //
      // This preserves exact bounded continuation:
      //
      //   incomplete synthetic + offset > 0
      //       => exact continuation required
      //
      //   incomplete synthetic + offset == 0
      //       => rejected
      //
      //   complete synthetic + offset == 0
      //       => new independent carrier
      const bool sinkInternalSynthetic =
          sameSubmission &&
          span.submissionClass == 0;

      const bool previousCarrierFullyPrepared =
          m_tailNextCarrierOffset ==
          m_tailTotalCarrierFrames;

      const bool beginsIndependentSyntheticCarrier =
          sinkInternalSynthetic &&
          previousCarrierFullyPrepared &&
          span.carrierOffsetFrames == 0;

      if (sameSubmission &&
          !beginsIndependentSyntheticCarrier)
      {
        // A logical carrier can be prepared in several bounded pieces.
        //
        // Preparation continuity must survive even when an earlier prepared
        // span has already been physically receipted and removed from m_spans.
        if (span.carrierOffsetFrames !=
                m_tailNextCarrierOffset ||
            span.totalCarrierFrames !=
                m_tailTotalCarrierFrames ||
            span.carrierRate !=
                m_tailCarrierRate)
        {
          return false;
        }
      }
      else
      {
        // A new logical carrier always starts from carrier prefix zero.
        if (span.carrierOffsetFrames != 0)
          return false;
      }
    }
    else
    {
      // Discard created a new epoch. Absolute frame positions continue
      // monotonically, while the new logical carrier starts from zero.
      if (span.carrierOffsetFrames != 0)
        return false;
    }

    m_spans.push_back(span);
    RememberPreparedTail(span);
    return true;
  }

  // Convert monotonic sink physical-cursor progress into exact logical
  // carrier receipt slices.
  //
  // No timing/frontier side effect occurs here.
  std::vector<PhysicalAudioReceipt> ReconcilePhysicalCursor(
      std::uint64_t epoch,
      std::uint64_t submittedThroughFrame)
  {
    std::vector<PhysicalAudioReceipt> receipts;

    if (epoch == 0)
      return receipts;

    // A stale cursor observation must never recreate already-consumed receipt.
    if (m_reconciledEpoch != 0 &&
        epoch < m_reconciledEpoch)
    {
      return receipts;
    }

    if (m_reconciledEpoch != epoch)
    {
      m_reconciledEpoch = epoch;
      m_reconciledThroughFrame = 0;
    }

    // Discard makes every older prepared epoch unreachable.
    while (!m_spans.empty() &&
           m_spans.front().epoch < epoch)
    {
      m_spans.pop_front();
    }

    while (!m_spans.empty())
    {
      const PreparedAudioSpan& span =
          m_spans.front();

      // Cursor cannot receipt a future preparation epoch.
      if (span.epoch > epoch)
        break;

      if (span.epoch < epoch)
      {
        m_spans.pop_front();
        continue;
      }

      std::uint64_t receiptBegin =
          span.beginFrame;

      if (m_reconciledThroughFrame >
          receiptBegin)
      {
        receiptBegin =
            m_reconciledThroughFrame;
      }

      // This span has already been completely reconciled.
      if (receiptBegin >= span.endFrame)
      {
        m_spans.pop_front();
        continue;
      }

      if (submittedThroughFrame <=
          receiptBegin)
      {
        break;
      }

      const std::uint64_t receiptEnd =
          submittedThroughFrame < span.endFrame
              ? submittedThroughFrame
              : span.endFrame;

      if (receiptEnd <= receiptBegin)
        break;

      const std::uint64_t logicalBegin64 =
          static_cast<std::uint64_t>(
              span.carrierOffsetFrames) +
          (receiptBegin - span.beginFrame);

      const std::uint64_t logicalEnd64 =
          logicalBegin64 +
          (receiptEnd - receiptBegin);

      if (logicalEnd64 >
              span.totalCarrierFrames ||
          logicalEnd64 >
              static_cast<std::uint64_t>(
                  UINT32_MAX))
      {
        // The PREPARED ledger was internally inconsistent. Do not manufacture
        // a physical receipt from impossible carrier geometry.
        break;
      }

      PhysicalAudioReceipt receipt;

      receipt.epoch = span.epoch;

      receipt.beginFrame = receiptBegin;
      receipt.endFrame = receiptEnd;

      receipt.streamId = span.streamId;
      receipt.generation = span.generation;
      receipt.sequence = span.sequence;
      receipt.submissionClass =
          span.submissionClass;

      receipt.authority =
          span.authority;

      receipt.outputRealization =
          span.outputRealization;

      receipt.carrierBeginFrame =
          static_cast<unsigned int>(
              logicalBegin64);

      receipt.carrierEndFrame =
          static_cast<unsigned int>(
              logicalEnd64);

      receipt.totalCarrierFrames =
          span.totalCarrierFrames;

      receipt.carrierRate =
          span.carrierRate;

      receipt.presentation =
          span.presentation;

      if (!receipt.IsValid())
        break;

      receipts.push_back(receipt);

      m_reconciledThroughFrame =
          receiptEnd;

      if (receiptEnd >= span.endFrame)
      {
        m_spans.pop_front();
        continue;
      }

      // Partial physical crossing of the current prepared span.
      break;
    }

    return receipts;
  }

  bool Empty() const
  {
    return m_spans.empty();
  }

  std::size_t Size() const
  {
    return m_spans.size();
  }

  const PreparedAudioSpan* Front() const
  {
    return m_spans.empty()
               ? nullptr
               : &m_spans.front();
  }

  const PreparedAudioSpan* Back() const
  {
    return m_spans.empty()
               ? nullptr
               : &m_spans.back();
  }

  void PopFront()
  {
    if (!m_spans.empty())
      m_spans.pop_front();
  }

  std::size_t DropBeforeEpoch(
      std::uint64_t epoch)
  {
    std::size_t dropped = 0;

    while (!m_spans.empty() &&
           m_spans.front().epoch < epoch)
    {
      m_spans.pop_front();
      ++dropped;
    }

    return dropped;
  }

  void Clear()
  {
    m_spans.clear();

    m_hasPreparedTail = false;

    m_tailEpoch = 0;
    m_tailEndFrame = 0;

    m_tailStreamId = 0;
    m_tailGeneration = 0;
    m_tailSequence = 0;
    m_tailSubmissionClass = 0;

    m_tailNextCarrierOffset = 0;
    m_tailTotalCarrierFrames = 0;
    m_tailCarrierRate = 0;

    m_reconciledEpoch = 0;
    m_reconciledThroughFrame = 0;
  }

private:
  void RememberPreparedTail(
      const PreparedAudioSpan& span)
  {
    m_hasPreparedTail = true;

    m_tailEpoch = span.epoch;
    m_tailEndFrame = span.endFrame;

    m_tailStreamId = span.streamId;
    m_tailGeneration = span.generation;
    m_tailSequence = span.sequence;
    m_tailSubmissionClass =
        span.submissionClass;

    m_tailNextCarrierOffset =
        span.carrierOffsetFrames +
        static_cast<unsigned int>(
            span.FrameCount());

    m_tailTotalCarrierFrames =
        span.totalCarrierFrames;

    m_tailCarrierRate =
        span.carrierRate;
  }

  std::deque<PreparedAudioSpan> m_spans;

  // Preparation-tail state is independent of receipt retirement.
  //
  // It allows:
  //
  //   PREPARE prefix
  //   physically receipt that prefix
  //   PREPARE next suffix
  //
  // without losing exact logical-carrier continuity.
  bool m_hasPreparedTail{false};

  std::uint64_t m_tailEpoch{0};
  std::uint64_t m_tailEndFrame{0};

  std::uint64_t m_tailStreamId{0};
  std::uint64_t m_tailGeneration{0};
  std::uint64_t m_tailSequence{0};
  std::uint8_t m_tailSubmissionClass{0};

  unsigned int m_tailNextCarrierOffset{0};
  unsigned int m_tailTotalCarrierFrames{0};
  unsigned int m_tailCarrierRate{0};

  // Last absolute physical boundary consumed from one receipt epoch.
  std::uint64_t m_reconciledEpoch{0};
  std::uint64_t m_reconciledThroughFrame{0};
};

enum class PendingAudioTransportState
{
  PENDING,
  ACCEPTED,
  REVOKED,
  SINK_GONE,
  ERROR,
};

//! The immutable identity and mutable physical prefix of one sink submission.
//!
//! The sink actor owns this record while capacity is unavailable.  Its identity
//! is never recreated on retry; only acceptedPhysicalFrames advances.
struct PendingAudioTransport
{
  std::uint64_t streamId{0};
  std::uint64_t generation{0};
  std::uint64_t sequence{0};
  std::uint8_t submissionClass{0};
  unsigned int totalPhysicalFrames{0};
  unsigned int acceptedPhysicalFrames{0};
  PendingAudioTransportState state{PendingAudioTransportState::PENDING};
  // Topology replacement retires the old physical domain without rewriting
  // the historical transport terminal fact or accepted prefix.
  bool topologyRecoveryRequested{false};

  bool IsTerminal() const
  {
    return state != PendingAudioTransportState::PENDING || topologyRecoveryRequested;
  }
  //! A capacity notification may only retry a currently-authorised suffix.
  bool IsRetryable() const
  {
    return state == PendingAudioTransportState::PENDING && !topologyRecoveryRequested;
  }
  unsigned int RemainingPhysicalFrames() const
  {
    return totalPhysicalFrames - acceptedPhysicalFrames;
  }

  bool AdvanceAcceptedPrefix(unsigned int acceptedFrames)
  {
    if (state != PendingAudioTransportState::PENDING || acceptedFrames == 0 ||
        acceptedFrames > RemainingPhysicalFrames())
      return false;

    const auto previousAccepted = acceptedPhysicalFrames;
    acceptedPhysicalFrames += acceptedFrames;
    if (acceptedPhysicalFrames == totalPhysicalFrames)
      state = PendingAudioTransportState::ACCEPTED;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        state == PendingAudioTransportState::ACCEPTED ? KODI::UTILS::FlightEvent::COMPLETE
                                                       : KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(state), 10,
        {streamId, generation, sequence, submissionClass, totalPhysicalFrames,
         previousAccepted, acceptedFrames, acceptedPhysicalFrames,
         RemainingPhysicalFrames(), topologyRecoveryRequested, 0, 0});
    return true;
  }

  void Terminate(PendingAudioTransportState terminalState)
  {
    if (terminalState != PendingAudioTransportState::PENDING)
    {
      state = terminalState;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::AUDIO_CLOCK,
          terminalState == PendingAudioTransportState::ACCEPTED
              ? KODI::UTILS::FlightEvent::COMPLETE
              : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(terminalState), 11,
          {streamId, generation, sequence, submissionClass, totalPhysicalFrames,
           acceptedPhysicalFrames, RemainingPhysicalFrames(), topologyRecoveryRequested,
           0, 0, 0, 0});
    }
  }

  void RequestTopologyRecovery()
  {
    topologyRecoveryRequested = true;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightEvent::REVOKE,
        static_cast<uint16_t>(state), 12,
        {streamId, generation, sequence, submissionClass, totalPhysicalFrames,
         acceptedPhysicalFrames, RemainingPhysicalFrames(), 1, 0, 0, 0, 0});
  }
};

} // namespace ActiveAE

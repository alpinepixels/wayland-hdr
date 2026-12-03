/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoExecutionScanState.h"
#include "VideoScanPresentationPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

namespace KODI::VIDEO
{

enum class VideoFieldFactsAvailability
{
  NOT_APPLICABLE,
  NOT_PROVIDED,
  PROVIDED,
};

enum class VideoFieldFactsOrigin
{
  NONE,
  SOURCE_SCAN_ORDER,
  FRAME_PTS_AND_FIXED_CADENCE,
};

[[nodiscard]] constexpr bool IsDefinedVideoFieldFactsOrigin(
    VideoFieldFactsOrigin value) noexcept
{
  switch (value)
  {
    case VideoFieldFactsOrigin::NONE:
    case VideoFieldFactsOrigin::SOURCE_SCAN_ORDER:
    case VideoFieldFactsOrigin::FRAME_PTS_AND_FIXED_CADENCE:
      return true;
  }
  return false;
}

enum class VideoFieldOutputCadence
{
  UNKNOWN,
  SOURCE_PICTURE_RATE,
  FIELD_RATE,
  BACKEND_SELECTED,
};

[[nodiscard]] constexpr bool IsDefinedVideoFieldFactsAvailability(
    VideoFieldFactsAvailability value) noexcept
{
  switch (value)
  {
    case VideoFieldFactsAvailability::NOT_APPLICABLE:
    case VideoFieldFactsAvailability::NOT_PROVIDED:
    case VideoFieldFactsAvailability::PROVIDED:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsDefinedVideoFieldOutputCadence(
    VideoFieldOutputCadence value) noexcept
{
  switch (value)
  {
    case VideoFieldOutputCadence::UNKNOWN:
    case VideoFieldOutputCadence::SOURCE_PICTURE_RATE:
    case VideoFieldOutputCadence::FIELD_RATE:
    case VideoFieldOutputCadence::BACKEND_SELECTED:
      return true;
  }
  return false;
}

[[nodiscard]] constexpr bool IsDefinedVideoScanDeinterlaceIntent(
    VideoScanDeinterlaceIntent value) noexcept
{
  switch (value)
  {
    case VideoScanDeinterlaceIntent::NONE:
    case VideoScanDeinterlaceIntent::RENDER_BLEND:
    case VideoScanDeinterlaceIntent::RENDER_BOB:
    case VideoScanDeinterlaceIntent::OTHER:
      return true;
  }
  return false;
}

struct VideoFieldSampleIdentity
{
  VideoPictureIdentity picture;
  uint8_t ordinal{0};

  [[nodiscard]] constexpr bool operator==(const VideoFieldSampleIdentity&) const noexcept = default;

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    return picture.IsValid() && ordinal < 2;
  }
};

struct VideoFieldSequencePair
{
  std::array<VideoFieldSampleIdentity, 2> fields{};

  [[nodiscard]] constexpr bool operator==(const VideoFieldSequencePair&) const noexcept = default;

  [[nodiscard]] static constexpr bool SamePicture(const VideoPictureIdentity& left,
                                                   const VideoPictureIdentity& right) noexcept
  {
    return left.epoch == right.epoch && left.sequence == right.sequence &&
           left.timelineGeneration == right.timelineGeneration;
  }

  [[nodiscard]] bool IsStructurallyValidFor(
      const VideoPictureIdentity& presentation,
      VideoSourceFieldOrder expectedOrder) const noexcept
  {
    const auto& first = fields[0];
    const auto& second = fields[1];
    return first.IsStructurallyValid() && second.IsStructurallyValid() &&
           SamePicture(first.picture, presentation) && SamePicture(second.picture, presentation) &&
           expectedOrder != VideoSourceFieldOrder::UNKNOWN && first.ordinal == 0 &&
           second.ordinal == 1;
  }
};

struct VideoFieldTimestamp
{
  int64_t ticks{0};
  int64_t timeBaseNumerator{0};
  int64_t timeBaseDenominator{0};

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    return timeBaseNumerator > 0 && timeBaseDenominator > 0;
  }

  [[nodiscard]] constexpr bool operator==(const VideoFieldTimestamp&) const noexcept = default;
};

struct VideoFieldTimestampPair
{
  std::array<VideoFieldTimestamp, 2> fields{};

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    return fields[0].IsStructurallyValid() && fields[1].IsStructurallyValid() &&
           fields[0].timeBaseNumerator == fields[1].timeBaseNumerator &&
           fields[0].timeBaseDenominator == fields[1].timeBaseDenominator &&
           fields[0].ticks < fields[1].ticks;
  }

  [[nodiscard]] constexpr bool operator==(const VideoFieldTimestampPair&) const noexcept = default;

  [[nodiscard]] bool MatchesFixedCadence(const VideoSourceTemporalState& temporal) const noexcept
  {
    if (!IsStructurallyValid() || !temporal.HasStableCadence() ||
        temporal.frameRepeatPict != 0 ||
        temporal.nominalRate.rate > std::numeric_limits<int64_t>::max() / 2)
      return false;

    const int64_t doubledRate = temporal.nominalRate.rate * 2;
    if (fields[0].ticks < 0 &&
        fields[1].ticks > std::numeric_limits<int64_t>::max() + fields[0].ticks)
      return false;
    const int64_t delta = fields[1].ticks - fields[0].ticks;
    if (delta <= 0 || fields[0].timeBaseNumerator >
                          std::numeric_limits<int64_t>::max() / delta)
      return false;
    const int64_t deltaNumerator = delta * fields[0].timeBaseNumerator;
    if (deltaNumerator > std::numeric_limits<int64_t>::max() / doubledRate ||
        fields[0].timeBaseDenominator >
            std::numeric_limits<int64_t>::max() / temporal.nominalRate.scale)
      return false;

    return deltaNumerator * doubledRate ==
           fields[0].timeBaseDenominator * temporal.nominalRate.scale;
  }
};

[[nodiscard]] inline bool CheckedMultiplyPositive(int64_t left,
                                                   int64_t right,
                                                   int64_t& result) noexcept;

[[nodiscard]] inline std::optional<VideoFieldTimestampPair> MakeExactBobFieldTimestamps(
    const VideoSourceTemporalState& temporal,
    double framePtsTicks) noexcept
{
  // VideoPicture::pts is in DVD_TIME_BASE units (microseconds). Choose a
  // common rational timebase that exactly represents both that clock and the
  // half-frame cadence. Fractional microsecond PTS values are accepted only
  // when they map unambiguously to this common timebase.
  constexpr int64_t ptsTimebase = 1'000'000;
  constexpr double kInt64LowerBound = -0x1p63;
  constexpr double kInt64UpperBoundExclusive = 0x1p63;
  if (!std::isfinite(framePtsTicks) || !temporal.HasStableCadence() ||
      temporal.frameRepeatPict != 0 ||
      temporal.nominalRate.rate > std::numeric_limits<int64_t>::max() / 2)
    return std::nullopt;

  const int64_t doubledRate = temporal.nominalRate.rate * 2;
  const int64_t divisor = std::gcd(ptsTimebase, doubledRate);
  int64_t commonTimebase{};
  if (!CheckedMultiplyPositive(ptsTimebase / divisor, doubledRate, commonTimebase))
    return std::nullopt;

  const double scaledPts =
      framePtsTicks * (static_cast<double>(commonTimebase) / ptsTimebase);
  if (!std::isfinite(scaledPts) || scaledPts < kInt64LowerBound ||
      scaledPts >= kInt64UpperBoundExclusive)
    return std::nullopt;

  const double roundedPts = std::round(scaledPts);
  const double representationTolerance =
      4.0 * std::numeric_limits<double>::epsilon() * std::max(1.0, std::abs(scaledPts));
  if (roundedPts < kInt64LowerBound || roundedPts >= kInt64UpperBoundExclusive ||
      std::abs(scaledPts - roundedPts) > representationTolerance)
    return std::nullopt;

  int64_t fieldIntervalTicks{};
  if (!CheckedMultiplyPositive(commonTimebase / doubledRate,
                               temporal.nominalRate.scale, fieldIntervalTicks) ||
      fieldIntervalTicks == 0)
    return std::nullopt;

  const int64_t firstTicks = static_cast<int64_t>(roundedPts);
  if (firstTicks > std::numeric_limits<int64_t>::max() - fieldIntervalTicks)
    return std::nullopt;

  return VideoFieldTimestampPair{{VideoFieldTimestamp{firstTicks, 1, commonTimebase},
                                  VideoFieldTimestamp{firstTicks + fieldIntervalTicks, 1,
                                                      commonTimebase}}};
}

struct VideoFieldExecutionSample
{
  VideoFieldSampleIdentity identity;
  VideoSourceFieldOrder sourceOrder{VideoSourceFieldOrder::UNKNOWN};
  VideoFieldTimestamp timestamp;

  [[nodiscard]] constexpr bool operator==(const VideoFieldExecutionSample&) const noexcept = default;

  [[nodiscard]] constexpr bool IsTopField() const noexcept
  {
    return (identity.ordinal == 0 && sourceOrder == VideoSourceFieldOrder::TOP_FIRST) ||
           (identity.ordinal == 1 && sourceOrder == VideoSourceFieldOrder::BOTTOM_FIRST);
  }

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    return identity.IsStructurallyValid() && sourceOrder != VideoSourceFieldOrder::UNKNOWN &&
           timestamp.IsStructurallyValid();
  }
};

/*!
 * Immutable field-processing requirements attached to one canonical video
 * execution request. The scan/cadence values are source facts already owned
 * by the exact VideoPicture. Bob's field pair is derived from its immutable
 * identity and qualified dominance. For fixed-rate sources without repeated
 * pictures, exact field timestamps can be derived from source PTS and the
 * rational cadence. Variable-rate or ambiguous timing remains unavailable.
 */
struct VideoFieldProcessingRequirement
{
  bool supplied{false};
  VideoSourceScanState sourceScan;
  VideoExecutionScanState executionScan;
  VideoSourceTemporalState sourceTemporal;
  VideoScanDeinterlaceIntent deinterlace{VideoScanDeinterlaceIntent::NONE};
  VideoFieldOutputCadence outputCadence{VideoFieldOutputCadence::UNKNOWN};
  bool fieldPairRequired{false};
  VideoFieldFactsAvailability fieldSequenceAvailability{
      VideoFieldFactsAvailability::NOT_PROVIDED};
  VideoFieldFactsOrigin fieldSequenceOrigin{VideoFieldFactsOrigin::NONE};
  std::optional<VideoFieldSequencePair> fieldSequence;
  bool fieldTimestampsRequired{false};
  std::optional<double> sourceFramePtsTicks;
  VideoFieldFactsAvailability fieldTimestampAvailability{
      VideoFieldFactsAvailability::NOT_PROVIDED};
  VideoFieldFactsOrigin fieldTimestampOrigin{VideoFieldFactsOrigin::NONE};
  std::optional<VideoFieldTimestampPair> fieldTimestamps;

  [[nodiscard]] bool operator==(const VideoFieldProcessingRequirement&) const noexcept = default;

  [[nodiscard]] bool IsStructurallyValidFor(const VideoPictureIdentity& identity,
                                             SourceScanMode scanMode) const noexcept
  {
    if (!supplied)
      return scanMode == SourceScanMode::PROGRESSIVE;

    if (!IsDefinedVideoFieldFactsAvailability(fieldSequenceAvailability) ||
        !IsDefinedVideoFieldFactsAvailability(fieldTimestampAvailability) ||
        !IsDefinedVideoFieldFactsOrigin(fieldSequenceOrigin) ||
        !IsDefinedVideoFieldFactsOrigin(fieldTimestampOrigin) ||
        !IsDefinedVideoFieldOutputCadence(outputCadence) ||
        !IsDefinedVideoScanDeinterlaceIntent(deinterlace) || !identity.IsValid() ||
        !sourceScan.IsStructurallyValid() ||
        !executionScan.IsStructurallyValid() || !sourceTemporal.IsStructurallyValid())
      return false;

    const auto resolvedScan = ResolveExecutionSourceScanMode(executionScan);
    if (!resolvedScan || *resolvedScan != scanMode)
      return false;

    const bool sequenceProvided =
        fieldSequenceAvailability == VideoFieldFactsAvailability::PROVIDED;
    const bool timestampProvided =
        fieldTimestampAvailability == VideoFieldFactsAvailability::PROVIDED;
    if (sequenceProvided != fieldSequence.has_value() ||
        timestampProvided != fieldTimestamps.has_value())
      return false;
    if ((sequenceProvided && !fieldPairRequired) ||
        (timestampProvided && !fieldTimestampsRequired))
      return false;
    if (sequenceProvided != (fieldSequenceOrigin != VideoFieldFactsOrigin::NONE) ||
        timestampProvided != (fieldTimestampOrigin != VideoFieldFactsOrigin::NONE))
      return false;

    if (fieldSequenceAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE ||
        fieldTimestampAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE)
    {
      if (sourceScan.scan != VideoSourceScanType::PROGRESSIVE || fieldPairRequired ||
          fieldTimestampsRequired || sequenceProvided || timestampProvided)
        return false;
    }

    if (fieldSequence &&
        (!fieldSequence->IsStructurallyValidFor(identity, sourceScan.fieldOrder) ||
         fieldSequenceOrigin != VideoFieldFactsOrigin::SOURCE_SCAN_ORDER))
      return false;
    if (fieldTimestamps)
    {
      if (!sourceFramePtsTicks ||
          fieldTimestampOrigin != VideoFieldFactsOrigin::FRAME_PTS_AND_FIXED_CADENCE)
        return false;
      const auto expected = MakeExactBobFieldTimestamps(sourceTemporal, *sourceFramePtsTicks);
      if (!expected || *expected != *fieldTimestamps ||
          !fieldTimestamps->MatchesFixedCadence(sourceTemporal))
        return false;
    }
    else if (sourceFramePtsTicks &&
             (!fieldTimestampsRequired || !std::isfinite(*sourceFramePtsTicks)))
      return false;

    if (fieldPairRequired &&
        (fieldSequenceAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE ||
         sourceScan.scan != VideoSourceScanType::INTERLACED))
      return false;
    if (fieldTimestampsRequired &&
        (fieldTimestampAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE ||
         sourceScan.scan != VideoSourceScanType::INTERLACED))
      return false;

    if ((deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB ||
         deinterlace == VideoScanDeinterlaceIntent::RENDER_BLEND) &&
        (sourceScan.scan != VideoSourceScanType::INTERLACED ||
         executionScan.scan != VideoSourceScanType::INTERLACED ||
         sourceScan.fieldOrder != executionScan.fieldOrder))
      return false;

    if (executionScan.scan == VideoSourceScanType::INTERLACED &&
        deinterlace != VideoScanDeinterlaceIntent::NONE)
    {
      if (sourceScan.scan != VideoSourceScanType::INTERLACED || !fieldPairRequired ||
          !executionScan.ToPolicyScanState().HasQualifiedFieldOrder())
        return false;
      if (deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB &&
          (!fieldTimestampsRequired || outputCadence != VideoFieldOutputCadence::FIELD_RATE))
        return false;
      if (deinterlace == VideoScanDeinterlaceIntent::RENDER_BLEND &&
          outputCadence != VideoFieldOutputCadence::SOURCE_PICTURE_RATE)
        return false;
    }

    return true;
  }

  [[nodiscard]] bool HasCompleteRequiredFieldFacts() const noexcept
  {
    return supplied && (!fieldPairRequired || fieldSequence.has_value()) &&
           (!fieldTimestampsRequired || fieldTimestamps.has_value());
  }
};

[[nodiscard]] inline VideoFieldProcessingRequirement MakeVideoFieldProcessingRequirement(
    const VideoSourceScanState& sourceScan,
    const VideoExecutionScanState& executionScan,
    const VideoSourceTemporalState& sourceTemporal,
    VideoScanDeinterlaceIntent deinterlace) noexcept
{
  VideoFieldProcessingRequirement requirement;
  requirement.supplied = true;
  requirement.sourceScan = sourceScan;
  requirement.executionScan = executionScan;
  requirement.sourceTemporal = sourceTemporal;
  requirement.deinterlace = deinterlace;

  const bool interlaced = executionScan.scan == VideoSourceScanType::INTERLACED;
  requirement.fieldPairRequired =
      interlaced && deinterlace != VideoScanDeinterlaceIntent::NONE;
  requirement.fieldTimestampsRequired =
      interlaced && deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB;

  if (sourceScan.scan == VideoSourceScanType::PROGRESSIVE)
  {
    requirement.fieldSequenceAvailability = VideoFieldFactsAvailability::NOT_APPLICABLE;
    requirement.fieldTimestampAvailability = VideoFieldFactsAvailability::NOT_APPLICABLE;
  }
  else
  {
    // The current decoded-picture contract supplies scan order and repeat_pict,
    // but not a separate exact field-pair sequence or per-field PTS pair.
    requirement.fieldSequenceAvailability = VideoFieldFactsAvailability::NOT_PROVIDED;
    requirement.fieldTimestampAvailability = VideoFieldFactsAvailability::NOT_PROVIDED;
  }

  switch (deinterlace)
  {
    case VideoScanDeinterlaceIntent::NONE:
    case VideoScanDeinterlaceIntent::RENDER_BLEND:
      requirement.outputCadence = VideoFieldOutputCadence::SOURCE_PICTURE_RATE;
      break;
    case VideoScanDeinterlaceIntent::RENDER_BOB:
      requirement.outputCadence = VideoFieldOutputCadence::FIELD_RATE;
      break;
    case VideoScanDeinterlaceIntent::OTHER:
      requirement.outputCadence = VideoFieldOutputCadence::BACKEND_SELECTED;
      break;
  }

  if (executionScan.scan == VideoSourceScanType::PROGRESSIVE)
    requirement.outputCadence = VideoFieldOutputCadence::SOURCE_PICTURE_RATE;
  else if (executionScan.scan == VideoSourceScanType::UNKNOWN)
    requirement.outputCadence = VideoFieldOutputCadence::UNKNOWN;

  return requirement;
}

[[nodiscard]] inline bool CheckedMultiplyPositive(int64_t left,
                                                   int64_t right,
                                                   int64_t& result) noexcept
{
  if (left < 0 || right <= 0 || left > std::numeric_limits<int64_t>::max() / right)
    return false;
  result = left * right;
  return true;
}

[[nodiscard]] inline VideoFieldProcessingRequirement MakeVideoFieldProcessingRequirement(
    const VideoSourceScanState& sourceScan,
    const VideoExecutionScanState& executionScan,
    const VideoSourceTemporalState& sourceTemporal,
    VideoScanDeinterlaceIntent deinterlace,
    const VideoPictureIdentity& identity,
    std::optional<double> framePtsTicks) noexcept
{
  auto requirement = MakeVideoFieldProcessingRequirement(sourceScan, executionScan,
                                                          sourceTemporal, deinterlace);
  if (!identity.IsValid() || !sourceScan.HasQualifiedFieldOrder() ||
      !requirement.fieldPairRequired)
    return requirement;

  requirement.fieldSequence = VideoFieldSequencePair{{
      VideoFieldSampleIdentity{identity, 0}, VideoFieldSampleIdentity{identity, 1}}};
  requirement.fieldSequenceAvailability = VideoFieldFactsAvailability::PROVIDED;
  requirement.fieldSequenceOrigin = VideoFieldFactsOrigin::SOURCE_SCAN_ORDER;

  if (requirement.fieldTimestampsRequired && framePtsTicks)
  {
    requirement.sourceFramePtsTicks = framePtsTicks;
    requirement.fieldTimestamps = MakeExactBobFieldTimestamps(sourceTemporal, *framePtsTicks);
    if (requirement.fieldTimestamps)
    {
      requirement.fieldTimestampAvailability = VideoFieldFactsAvailability::PROVIDED;
      requirement.fieldTimestampOrigin = VideoFieldFactsOrigin::FRAME_PTS_AND_FIXED_CADENCE;
    }
  }

  return requirement;
}

[[nodiscard]] inline std::optional<VideoScanDeinterlaceIntent>
ResolveVideoFieldProcessingIntent(const VideoExecutionScanState& executionScan,
                                  VideoScanDeinterlaceIntent requested,
                                  bool wantsDoublePass) noexcept
{
  const auto decision = ResolveVideoScanPresentationPolicy(
      executionScan.ToPolicyScanState(), requested, wantsDoublePass);
  if (!decision.IsResolved())
    return std::nullopt;

  switch (decision.method)
  {
    case VideoScanPresentationMethod::BOB:
      return VideoScanDeinterlaceIntent::RENDER_BOB;
    case VideoScanPresentationMethod::BLEND:
      return VideoScanDeinterlaceIntent::RENDER_BLEND;
    case VideoScanPresentationMethod::SINGLE:
      return VideoScanDeinterlaceIntent::NONE;
  }
  return std::nullopt;
}

[[nodiscard]] inline std::optional<VideoFieldProcessingRequirement>
MakeResolvedVideoFieldProcessingRequirement(
    const VideoSourceScanState& sourceScan,
    const VideoExecutionScanState& executionScan,
    const VideoSourceTemporalState& sourceTemporal,
    VideoScanDeinterlaceIntent requested,
    bool wantsDoublePass,
    const VideoPictureIdentity& identity,
    std::optional<double> framePtsTicks) noexcept
{
  const auto selected =
      ResolveVideoFieldProcessingIntent(executionScan, requested, wantsDoublePass);
  if (!selected)
    return std::nullopt;

  return MakeVideoFieldProcessingRequirement(sourceScan, executionScan, sourceTemporal,
                                              *selected, identity, framePtsTicks);
}

// A qualified progressive picture resolves to SINGLE regardless of the
// configured deinterlacing method or the renderer's double-pass capability.
// Publish that actual contract at materialization, not a provisional request.
[[nodiscard]] inline std::optional<VideoFieldProcessingRequirement>
MakeProgressiveVideoFieldProcessingRequirement(
    const VideoSourceScanState& sourceScan,
    const VideoExecutionScanState& executionScan,
    const VideoSourceTemporalState& sourceTemporal,
    VideoScanDeinterlaceIntent requested,
    const VideoPictureIdentity& identity,
    std::optional<double> framePtsTicks) noexcept
{
  if (sourceScan.scan != VideoSourceScanType::PROGRESSIVE ||
      executionScan.scan != VideoSourceScanType::PROGRESSIVE)
    return std::nullopt;
  return MakeResolvedVideoFieldProcessingRequirement(sourceScan, executionScan, sourceTemporal,
                                                      requested, false, identity, framePtsTicks);
}

[[nodiscard]] inline std::optional<VideoFieldExecutionSample> ResolveVideoFieldExecutionSample(
    const VideoFieldProcessingRequirement& requirement,
    const VideoPictureIdentity& identity,
    uint8_t ordinal) noexcept
{
  if (ordinal > 1 || requirement.deinterlace != VideoScanDeinterlaceIntent::RENDER_BOB ||
      !requirement.IsStructurallyValidFor(identity, SourceScanMode::INTERLACED) ||
      !requirement.HasCompleteRequiredFieldFacts() || !requirement.fieldSequence ||
      !requirement.fieldTimestamps)
    return std::nullopt;

  VideoFieldExecutionSample sample{requirement.fieldSequence->fields[ordinal],
                                   requirement.sourceScan.fieldOrder,
                                   requirement.fieldTimestamps->fields[ordinal]};
  return sample.IsStructurallyValid() ? std::optional{sample} : std::nullopt;
}

/*!
 * \brief Immutable identity of one qualified output operation derived from a source picture.
 *
 * Both Bob outputs retain the same decoded source identity and differ by their exact field
 * sample. The complete qualification travels with the operation so a backend cannot replace
 * field order, cadence, or timestamp after RenderManager selects it.
 */
struct VideoFieldOutputOperationIdentity
{
  VideoPictureIdentity source;
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeGeneration{};
  VideoFieldProcessingRequirement qualification;
  VideoFieldExecutionSample sample;

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (!source.IsPresentationAdmissible() || rendererExecutionGeneration == 0 ||
        runtimeGeneration == 0 ||
        !qualification.IsStructurallyValidFor(source, SourceScanMode::INTERLACED) ||
        !qualification.HasCompleteRequiredFieldFacts() ||
        qualification.deinterlace != VideoScanDeinterlaceIntent::RENDER_BOB ||
        !sample.IsStructurallyValid() || sample.identity.picture != source)
      return false;

    const auto exact = ResolveVideoFieldExecutionSample(qualification, source,
                                                         sample.identity.ordinal);
    return exact && *exact == sample;
  }

  [[nodiscard]] bool operator==(const VideoFieldOutputOperationIdentity&) const noexcept = default;
};

[[nodiscard]] inline std::optional<VideoFieldOutputOperationIdentity>
MakeVideoFieldOutputOperationIdentity(const VideoFieldProcessingRequirement& qualification,
                                      const VideoPictureIdentity& source,
                                      uint64_t rendererExecutionGeneration,
                                      uint64_t runtimeGeneration,
                                      uint8_t ordinal) noexcept
{
  const auto sample = ResolveVideoFieldExecutionSample(qualification, source, ordinal);
  if (!sample)
    return std::nullopt;

  VideoFieldOutputOperationIdentity identity{source, rendererExecutionGeneration,
                                             runtimeGeneration, qualification, *sample};
  return identity.IsValid() ? std::optional{std::move(identity)} : std::nullopt;
}

} // namespace KODI::VIDEO

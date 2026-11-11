/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoExecutionScanState.h"
#include "VideoScanPresentationPolicy.h"

#include <array>
#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

enum class VideoFieldFactsAvailability
{
  NOT_APPLICABLE,
  NOT_PROVIDED,
  PROVIDED,
};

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
  VideoSourceFieldOrder order{VideoSourceFieldOrder::UNKNOWN};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return picture.IsValid() && ordinal < 2 && order != VideoSourceFieldOrder::UNKNOWN;
  }
};

struct VideoFieldSequencePair
{
  std::array<VideoFieldSampleIdentity, 2> fields{};

  [[nodiscard]] static constexpr bool SamePicture(const VideoPictureIdentity& left,
                                                   const VideoPictureIdentity& right) noexcept
  {
    return left.epoch == right.epoch && left.sequence == right.sequence &&
           left.timelineGeneration == right.timelineGeneration;
  }

  [[nodiscard]] bool IsStructurallyValidFor(
      const VideoPictureIdentity& presentation) const noexcept
  {
    const auto& first = fields[0];
    const auto& second = fields[1];
    return first.IsStructurallyValid() && second.IsStructurallyValid() &&
           SamePicture(first.picture, presentation) && SamePicture(second.picture, presentation) &&
           first.order != second.order && first.ordinal != second.ordinal;
  }
};

struct VideoFieldTimestamp
{
  int64_t ticks{0};
  int32_t timeBaseNumerator{0};
  int32_t timeBaseDenominator{0};

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    return timeBaseNumerator > 0 && timeBaseDenominator > 0;
  }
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
};

/*!
 * Immutable field-processing requirements attached to one canonical video
 * execution request. The scan/cadence values are source facts already owned
 * by the exact VideoPicture. Optional field-pair and per-field timestamp
 * payloads are only populated when a decoder actually supplies those facts;
 * their availability is never inferred from frame PTS or field order.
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
  std::optional<VideoFieldSequencePair> fieldSequence;
  bool fieldTimestampsRequired{false};
  VideoFieldFactsAvailability fieldTimestampAvailability{
      VideoFieldFactsAvailability::NOT_PROVIDED};
  std::optional<VideoFieldTimestampPair> fieldTimestamps;

  [[nodiscard]] bool IsStructurallyValidFor(const VideoPictureIdentity& identity,
                                             SourceScanMode scanMode) const noexcept
  {
    if (!supplied)
      return scanMode == SourceScanMode::PROGRESSIVE;

    if (!IsDefinedVideoFieldFactsAvailability(fieldSequenceAvailability) ||
        !IsDefinedVideoFieldFactsAvailability(fieldTimestampAvailability) ||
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

    if (fieldSequenceAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE ||
        fieldTimestampAvailability == VideoFieldFactsAvailability::NOT_APPLICABLE)
    {
      if (sourceScan.scan != VideoSourceScanType::PROGRESSIVE || fieldPairRequired ||
          fieldTimestampsRequired || sequenceProvided || timestampProvided)
        return false;
    }

    if (fieldSequence && !fieldSequence->IsStructurallyValidFor(identity))
      return false;
    if (fieldTimestamps && !fieldTimestamps->IsStructurallyValid())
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
         executionScan.scan != VideoSourceScanType::INTERLACED))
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

} // namespace KODI::VIDEO

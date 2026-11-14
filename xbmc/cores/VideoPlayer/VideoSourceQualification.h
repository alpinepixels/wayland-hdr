/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoColorState.h"

#include <cmath>
#include <cstdint>
#include <string>

namespace KODI::VIDEO
{

/*!
 * \brief Provenance for a normalized source fact.
 *
 * Renderer-independent source evidence. This describes where a normalized
 * fact came from; it does not select processing or presentation policy.
 *
 * Domain-specific inference may retain more precise provenance where needed.
 * The existing colour state, for example, distinguishes individual SDR
 * inference mechanisms.
 */
enum class VideoSourceFactOrigin
{
  UNRESOLVED,
  FRAME,
  CODEC,
  STREAM,
  DEMUXER,
  PRODUCER,
  INFERRED_STRUCTURE,
  INFERRED_CADENCE,
  DEFAULTED,
};

enum class VideoSourceFactAvailability
{
  NOT_OBSERVED,
  KNOWN,
  KNOWN_ABSENT,
  UNRESOLVED,
};

struct VideoSourceCodedFact
{
  std::string value;
  VideoSourceFactAvailability availability{VideoSourceFactAvailability::NOT_OBSERVED};
  VideoSourceFactOrigin origin{VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    switch (availability)
    {
      case VideoSourceFactAvailability::KNOWN:
        return !value.empty() && origin != VideoSourceFactOrigin::UNRESOLVED;
      case VideoSourceFactAvailability::KNOWN_ABSENT:
        return value.empty() && origin != VideoSourceFactOrigin::UNRESOLVED;
      case VideoSourceFactAvailability::NOT_OBSERVED:
        return value.empty() && origin == VideoSourceFactOrigin::UNRESOLVED;
      case VideoSourceFactAvailability::UNRESOLVED:
        return value.empty();
    }

    return false;
  }
};

struct VideoSourceCodedFormat
{
  VideoSourceCodedFact codec;
  VideoSourceCodedFact profile;
  VideoSourceCodedFact level;
  VideoSourceCodedFact container;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return codec.IsStructurallyValid() && profile.IsStructurallyValid() &&
           level.IsStructurallyValid() && container.IsStructurallyValid();
  }
};

/*!
 * \brief Normalized scan representation of the decoded source.
 *
 * UNKNOWN is deliberately representable. Missing evidence must not silently
 * become progressive merely because a later policy API requires a binary
 * progressive/interlaced decision.
 */
enum class VideoSourceScanType
{
  UNKNOWN,
  PROGRESSIVE,
  INTERLACED,
};

/*!
 * \brief Normalized field order of an interlaced decoded source.
 *
 * INTERLACED + UNKNOWN is valid when scan type is known but field order is not.
 */
enum class VideoSourceFieldOrder
{
  UNKNOWN,
  TOP_FIRST,
  BOTTOM_FIRST,
};

/*!
 * \brief Immutable renderer-independent scan facts for the decoded source.
 *
 * This structure describes source semantics. It intentionally contains no
 * EINTERLACEMETHOD, bob/blend selection, renderer flags, presentation timing,
 * or post-processing result.
 *
 * Repeat-picture/cadence information is temporal state and is intentionally
 * not represented here.
 */
struct VideoSourceScanState
{
  VideoSourceScanType scan{VideoSourceScanType::UNKNOWN};
  VideoSourceFieldOrder fieldOrder{VideoSourceFieldOrder::UNKNOWN};

  VideoSourceFactOrigin scanOrigin{VideoSourceFactOrigin::UNRESOLVED};
  VideoSourceFactOrigin fieldOrderOrigin{VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] constexpr bool operator==(const VideoSourceScanState&) const noexcept = default;

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    const bool scanResolved =
        scan != VideoSourceScanType::UNKNOWN;
    const bool scanOriginResolved =
        scanOrigin != VideoSourceFactOrigin::UNRESOLVED;

    if (scanResolved != scanOriginResolved)
      return false;

    const bool fieldOrderResolved =
        fieldOrder != VideoSourceFieldOrder::UNKNOWN;
    const bool fieldOrderOriginResolved =
        fieldOrderOrigin != VideoSourceFactOrigin::UNRESOLVED;

    if (fieldOrderResolved != fieldOrderOriginResolved)
      return false;

    // Field order has semantic meaning only for interlaced source material.
    if (fieldOrderResolved &&
        scan != VideoSourceScanType::INTERLACED)
      return false;

    return true;
  }

  [[nodiscard]] constexpr bool IsScanQualified() const noexcept
  {
    return IsStructurallyValid() &&
           scan != VideoSourceScanType::UNKNOWN;
  }

  [[nodiscard]] constexpr bool HasQualifiedFieldOrder() const noexcept
  {
    return IsStructurallyValid() &&
           scan == VideoSourceScanType::INTERLACED &&
           fieldOrder != VideoSourceFieldOrder::UNKNOWN;
  }
};

/*!
 * \brief Normalize explicit decoded-frame scan flags.
 *
 * This is intentionally independent of FFmpeg types. Codec adapters provide
 * the two frame facts; this function owns their normalized representation.
 *
 * For an explicitly interlaced decoded frame, the current Kodi/FFmpeg
 * contract interprets TOP_FIELD_FIRST=false as bottom-field-first.
 *
 * A progressive frame has no meaningful field order; any top-field flag is
 * therefore ignored.
 */
[[nodiscard]] constexpr VideoSourceScanState
MakeVideoSourceScanStateFromFrame(bool interlaced,
                                  bool topFieldFirst) noexcept
{
  VideoSourceScanState state;

  state.scan = interlaced ? VideoSourceScanType::INTERLACED
                          : VideoSourceScanType::PROGRESSIVE;
  state.scanOrigin = VideoSourceFactOrigin::FRAME;

  if (interlaced)
  {
    state.fieldOrder =
        topFieldFirst ? VideoSourceFieldOrder::TOP_FIRST
                      : VideoSourceFieldOrder::BOTTOM_FIRST;
    state.fieldOrderOrigin = VideoSourceFactOrigin::FRAME;
  }

  return state;
}


/*!
 * \brief High-level cadence character of the source stream.
 *
 * This is source qualification, not presentation scheduling. A VARIABLE_RATE
 * source may still carry a nominal rate supplied by the demuxer, but that rate
 * must not be treated as a fixed cadence.
 */
enum class VideoSourceTemporalMode
{
  UNKNOWN,
  FIXED_RATE,
  VARIABLE_RATE,
  STILL,
};

/*!
 * \brief Exact rational source rate as reported by the stream.
 *
 * No floating-point conversion is performed here so 24000/1001,
 * 30000/1001, 60000/1001, and similar rates remain exact.
 */
struct VideoSourceRationalRate
{
  int64_t rate{0};
  int64_t scale{0};
  VideoSourceFactOrigin origin{VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] constexpr bool operator==(const VideoSourceRationalRate&) const noexcept = default;

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    const bool resolved = rate > 0 && scale > 0;
    const bool originResolved =
        origin != VideoSourceFactOrigin::UNRESOLVED;

    if (resolved != originResolved)
      return false;

    if (!resolved && (rate != 0 || scale != 0))
      return false;

    return true;
  }

  [[nodiscard]] constexpr bool IsQualified() const noexcept
  {
    return IsStructurallyValid() && rate > 0 && scale > 0;
  }

  [[nodiscard]] constexpr bool Matches(int64_t candidateRate,
                                       int64_t candidateScale) const noexcept
  {
    return IsQualified() &&
           candidateRate > 0 &&
           candidateScale > 0 &&
           rate * candidateScale == candidateRate * scale;
  }
};

/*!
 * \brief Immutable temporal facts describing the decoded source.
 *
 * This deliberately does not duplicate VideoPicture::pts, dts, iDuration, or
 * iRepeatPicture. Those are mutable transport/presentation values.
 *
 * frameRepeatPict preserves the decoder's original AVFrame::repeat_pict fact.
 */
struct VideoSourceTemporalState
{
  VideoSourceTemporalMode mode{VideoSourceTemporalMode::UNKNOWN};
  VideoSourceFactOrigin modeOrigin{VideoSourceFactOrigin::UNRESOLVED};

  VideoSourceRationalRate nominalRate;

  int frameRepeatPict{0};
  VideoSourceFactOrigin frameRepeatPictOrigin{
      VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] constexpr bool operator==(const VideoSourceTemporalState&) const noexcept = default;

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    const bool modeResolved =
        mode != VideoSourceTemporalMode::UNKNOWN;
    const bool modeOriginResolved =
        modeOrigin != VideoSourceFactOrigin::UNRESOLVED;

    if (modeResolved != modeOriginResolved)
      return false;

    if (!nominalRate.IsStructurallyValid())
      return false;

    // A non-zero decoder repeat_pict cannot exist without provenance.
    if (frameRepeatPict != 0 &&
        frameRepeatPictOrigin == VideoSourceFactOrigin::UNRESOLVED)
      return false;

    // Fixed cadence requires an exact qualified nominal rate.
    if (mode == VideoSourceTemporalMode::FIXED_RATE &&
        !nominalRate.IsQualified())
      return false;

    return true;
  }

  [[nodiscard]] constexpr bool HasStableCadence() const noexcept
  {
    return IsStructurallyValid() &&
           mode == VideoSourceTemporalMode::FIXED_RATE &&
           nominalRate.IsQualified();
  }
};

/*!
 * \brief Normalize immutable stream cadence plus decoded-frame repeat evidence.
 *
 * Stream rate remains available for diagnostics even for VFR/still material,
 * but HasStableCadence() is true only for FIXED_RATE.
 */
[[nodiscard]] constexpr VideoSourceTemporalState
MakeVideoSourceTemporalState(int fpsRate,
                             int fpsScale,
                             bool variableFrameRate,
                             bool still,
                             int frameRepeatPict) noexcept
{
  VideoSourceTemporalState state;

  if (fpsRate > 0 && fpsScale > 0)
  {
    state.nominalRate.rate = fpsRate;
    state.nominalRate.scale = fpsScale;
    state.nominalRate.origin = VideoSourceFactOrigin::STREAM;
  }

  if (still)
  {
    state.mode = VideoSourceTemporalMode::STILL;
    state.modeOrigin = VideoSourceFactOrigin::STREAM;
  }
  else if (variableFrameRate)
  {
    state.mode = VideoSourceTemporalMode::VARIABLE_RATE;
    state.modeOrigin = VideoSourceFactOrigin::STREAM;
  }
  else if (state.nominalRate.IsQualified())
  {
    state.mode = VideoSourceTemporalMode::FIXED_RATE;
    state.modeOrigin = VideoSourceFactOrigin::STREAM;
  }

  state.frameRepeatPict = frameRepeatPict;
  state.frameRepeatPictOrigin = VideoSourceFactOrigin::FRAME;

  return state;
}


/*!
 * \brief Exact rational geometry fact with provenance.
 *
 * This is intentionally separate from VideoSourceRationalRate: aspect ratio
 * and temporal cadence have different semantics even though both are rational.
 */
struct VideoSourceAspectRatio
{
  int32_t numerator{0};
  int32_t denominator{0};
  VideoSourceFactOrigin origin{VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] constexpr bool IsStructurallyValid() const noexcept
  {
    const bool resolved = numerator > 0 && denominator > 0;
    const bool originResolved =
        origin != VideoSourceFactOrigin::UNRESOLVED;

    if (resolved != originResolved)
      return false;

    if (!resolved && (numerator != 0 || denominator != 0))
      return false;

    return true;
  }

  [[nodiscard]] constexpr bool IsQualified() const noexcept
  {
    return IsStructurallyValid() &&
           numerator > 0 &&
           denominator > 0;
  }
};

/*!
 * \brief Immutable display-facing geometry facts for the decoded source.
 *
 * Physical decoded/coded/crop/visible geometry and pixel/storage layout remain
 * authoritative in VideoSourceLayout. This state contains only geometry facts
 * that VideoSourceLayout intentionally does not represent.
 *
 * streamDisplayAspect is retained separately from sampleAspectRatio because a
 * container may explicitly force a display aspect independent of frame SAR.
 */
struct VideoSourceDisplayGeometryState
{
  VideoSourceAspectRatio sampleAspectRatio;

  double streamDisplayAspect{0.0};
  VideoSourceFactOrigin streamDisplayAspectOrigin{
      VideoSourceFactOrigin::UNRESOLVED};
  bool forcedDisplayAspect{false};

  int orientationDegrees{0};
  VideoSourceFactOrigin orientationOrigin{
      VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if (!sampleAspectRatio.IsStructurallyValid())
      return false;

    const bool displayAspectResolved =
        std::isfinite(streamDisplayAspect) &&
        streamDisplayAspect > 0.0;
    const bool displayAspectOriginResolved =
        streamDisplayAspectOrigin != VideoSourceFactOrigin::UNRESOLVED;

    if (displayAspectResolved != displayAspectOriginResolved)
      return false;

    if (!displayAspectResolved && streamDisplayAspect != 0.0)
      return false;

    // A forced aspect without an actual aspect value is contradictory.
    if (forcedDisplayAspect && !displayAspectResolved)
      return false;

    const bool orientationResolved =
        orientationOrigin != VideoSourceFactOrigin::UNRESOLVED;

    if (!orientationResolved && orientationDegrees != 0)
      return false;

    if (orientationResolved &&
        (orientationDegrees < 0 || orientationDegrees >= 360))
      return false;

    return true;
  }

  [[nodiscard]] bool HasQualifiedSampleAspectRatio() const noexcept
  {
    return IsStructurallyValid() &&
           sampleAspectRatio.IsQualified();
  }

  [[nodiscard]] bool HasQualifiedStreamDisplayAspect() const noexcept
  {
    return IsStructurallyValid() &&
           streamDisplayAspectOrigin != VideoSourceFactOrigin::UNRESOLVED;
  }

  [[nodiscard]] bool HasQualifiedOrientation() const noexcept
  {
    return IsStructurallyValid() &&
           orientationOrigin != VideoSourceFactOrigin::UNRESOLVED;
  }
};

[[nodiscard]] constexpr int
NormalizeVideoSourceOrientation(int degrees) noexcept
{
  return ((degrees % 360) + 360) % 360;
}

/*!
 * \brief Normalize source display geometry without selecting presentation policy.
 *
 * Sample-aspect precedence:
 *   FRAME -> CODEC -> unresolved
 *
 * Stream/container DAR remains an independent STREAM fact. A forced DAR is
 * recorded but not applied here.
 *
 * Orientation is supplied by the demux/stream layer. Zero is represented as a
 * DEFAULTED source orientation because current CDVDStreamInfo cannot
 * distinguish an explicitly encoded zero-degree transform from no transform.
 */
[[nodiscard]] inline VideoSourceDisplayGeometryState
MakeVideoSourceDisplayGeometryState(int frameSarNum,
                                    int frameSarDen,
                                    int codecSarNum,
                                    int codecSarDen,
                                    double streamDisplayAspect,
                                    bool forcedDisplayAspect,
                                    int streamOrientationDegrees) noexcept
{
  VideoSourceDisplayGeometryState state;

  if (frameSarNum > 0 && frameSarDen > 0)
  {
    state.sampleAspectRatio = {
        frameSarNum,
        frameSarDen,
        VideoSourceFactOrigin::FRAME};
  }
  else if (codecSarNum > 0 && codecSarDen > 0)
  {
    state.sampleAspectRatio = {
        codecSarNum,
        codecSarDen,
        VideoSourceFactOrigin::CODEC};
  }

  if (std::isfinite(streamDisplayAspect) &&
      streamDisplayAspect > 0.0)
  {
    state.streamDisplayAspect = streamDisplayAspect;
    state.streamDisplayAspectOrigin = VideoSourceFactOrigin::STREAM;
    state.forcedDisplayAspect = forcedDisplayAspect;
  }
  else
  {
    // Preserve a contradictory "forced but no aspect" input so structural
    // validation can reject it rather than silently inventing geometry.
    state.forcedDisplayAspect = forcedDisplayAspect;
  }

  state.orientationDegrees =
      NormalizeVideoSourceOrientation(streamOrientationDegrees);
  state.orientationOrigin =
      state.orientationDegrees == 0
          ? VideoSourceFactOrigin::DEFAULTED
          : VideoSourceFactOrigin::STREAM;

  return state;
}


/*!
 * \brief Unified normalized source snapshot for one decoded picture.
 *
 * This is a transient value assembled from the authoritative VideoPicture
 * members. It deliberately does not become another persistent owner of source
 * facts.
 *
 * "Qualified" here means facts have entered the typed normalization model and
 * retain explicit unknown/provenance states. It does not mean every optional
 * source fact is known.
 *
 * Physical geometry and pixel/storage semantics remain authoritative in
 * color.layout; they are not duplicated here.
 */
struct QualifiedVideoSource
{
  VideoPictureIdentity identity;

  VideoSourceColorState color;
  VideoSourceCodedFormat coded;
  VideoSourceScanState scan;
  VideoSourceTemporalState temporal;
  VideoSourceDisplayGeometryState displayGeometry;

  [[nodiscard]] bool IsIdentityQualified() const noexcept
  {
    return identity.IsValid() &&
           identity.timelineGeneration != 0;
  }

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return color.IsStructurallyValid() &&
           coded.IsStructurallyValid() &&
           scan.IsStructurallyValid() &&
           temporal.IsStructurallyValid() &&
           displayGeometry.IsStructurallyValid();
  }

  /*!
   * \brief Whether this snapshot is safe to transport into policy.
   *
   * Individual domains may still contain explicit UNKNOWN values. Policy must
   * resolve or reject those facts according to its own requirements rather
   * than source qualification inventing an answer.
   */
  [[nodiscard]] bool IsQualifiedForTransport() const noexcept
  {
    return IsIdentityQualified() &&
           IsStructurallyValid();
  }

  [[nodiscard]] const VideoSourceLayout& Layout() const noexcept
  {
    return color.layout;
  }

  [[nodiscard]] bool HasQualifiedScan() const noexcept
  {
    return scan.IsScanQualified();
  }

  [[nodiscard]] bool HasStableCadence() const noexcept
  {
    return temporal.HasStableCadence();
  }

  [[nodiscard]] bool HasQualifiedSampleAspectRatio() const noexcept
  {
    return displayGeometry.HasQualifiedSampleAspectRatio();
  }
};

/*!
 * \brief Compose a transient unified source snapshot.
 *
 * Kept independent of VideoPicture itself so codecs, tests, or future source
 * producers can construct the same contract without depending on the decoder
 * container type.
 */
[[nodiscard]] inline QualifiedVideoSource
MakeQualifiedVideoSource(const VideoPictureIdentity& identity,
                         const VideoSourceColorState& color,
                         const VideoSourceCodedFormat& coded,
                         const VideoSourceScanState& scan,
                         const VideoSourceTemporalState& temporal,
                         const VideoSourceDisplayGeometryState& displayGeometry)
{
  return {
      identity,
      color,
      coded,
      scan,
      temporal,
      displayGeometry,
  };
}

[[nodiscard]] inline QualifiedVideoSource
MakeQualifiedVideoSource(const VideoPictureIdentity& identity,
                         const VideoSourceColorState& color,
                         const VideoSourceScanState& scan,
                         const VideoSourceTemporalState& temporal,
                         const VideoSourceDisplayGeometryState& displayGeometry)
{
  return MakeQualifiedVideoSource(identity, color, {}, scan, temporal, displayGeometry);
}

} // namespace KODI::VIDEO

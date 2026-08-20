/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoSourceQualification.h"

namespace KODI::VIDEO
{

/*!
 * \brief Normalized deinterlace intent presented to scan policy.
 *
 * This deliberately does not depend on Kodi's legacy EINTERLACEMETHOD enum.
 * The current compatibility caller adapts that enum at the boundary.
 */
enum class VideoScanDeinterlaceIntent
{
  NONE,
  RENDER_BLEND,
  RENDER_BOB,
  OTHER,
};

enum class VideoScanPresentationField
{
  NONE,
  TOP,
  BOTTOM,
};

enum class VideoScanPresentationMethod
{
  SINGLE,
  BOB,
  BLEND,
};

enum class VideoScanPresentationStatus
{
  RESOLVED,
  INVALID_SCAN_STATE,
  SCAN_UNRESOLVED,
  FIELD_ORDER_UNRESOLVED,
};

/*!
 * \brief Typed source-scan → presentation decision.
 *
 * This is policy only. It does not schedule fields, issue renderer flags,
 * import resources, or perform deinterlacing.
 */
struct VideoScanPresentationDecision
{
  VideoScanPresentationStatus status{
      VideoScanPresentationStatus::INVALID_SCAN_STATE};

  VideoScanPresentationField field{
      VideoScanPresentationField::NONE};

  VideoScanPresentationMethod method{
      VideoScanPresentationMethod::SINGLE};

  [[nodiscard]] constexpr bool IsResolved() const noexcept
  {
    return status == VideoScanPresentationStatus::RESOLVED;
  }
};

/*!
 * \brief Resolve presentation semantics from qualified source scan facts.
 *
 * The precedence intentionally mirrors the current RenderManager behavior
 * where the source facts are sufficiently qualified:
 *
 *   deinterlace NONE -> SINGLE / no field
 *   progressive      -> SINGLE / no field
 *   interlaced       -> preserve qualified field order
 *     blend          -> BLEND
 *     bob            -> BOB
 *     other          -> BOB iff renderer requests a double pass
 *
 * Unlike the legacy flag path, missing field order is never silently treated
 * as bottom-field-first.
 */
[[nodiscard]] constexpr VideoScanPresentationDecision
ResolveVideoScanPresentationPolicy(const VideoSourceScanState& scan,
                                   VideoScanDeinterlaceIntent deinterlace,
                                   bool wantsDoublePass) noexcept
{
  VideoScanPresentationDecision decision;

  if (!scan.IsStructurallyValid())
  {
    decision.status =
        VideoScanPresentationStatus::INVALID_SCAN_STATE;
    return decision;
  }

  // No deinterlacing means the exact legacy outcome is independent of source
  // scan qualification: one presentation, no selected field.
  if (deinterlace == VideoScanDeinterlaceIntent::NONE)
  {
    decision.status = VideoScanPresentationStatus::RESOLVED;
    return decision;
  }

  if (scan.scan == VideoSourceScanType::UNKNOWN)
  {
    decision.status =
        VideoScanPresentationStatus::SCAN_UNRESOLVED;
    return decision;
  }

  if (scan.scan == VideoSourceScanType::PROGRESSIVE)
  {
    decision.status = VideoScanPresentationStatus::RESOLVED;
    return decision;
  }

  if (scan.fieldOrder == VideoSourceFieldOrder::UNKNOWN)
  {
    decision.status =
        VideoScanPresentationStatus::FIELD_ORDER_UNRESOLVED;
    return decision;
  }

  decision.field =
      scan.fieldOrder == VideoSourceFieldOrder::TOP_FIRST
          ? VideoScanPresentationField::TOP
          : VideoScanPresentationField::BOTTOM;

  switch (deinterlace)
  {
    case VideoScanDeinterlaceIntent::RENDER_BLEND:
      decision.method = VideoScanPresentationMethod::BLEND;
      break;

    case VideoScanDeinterlaceIntent::RENDER_BOB:
      decision.method = VideoScanPresentationMethod::BOB;
      break;

    case VideoScanDeinterlaceIntent::OTHER:
      decision.method =
          wantsDoublePass
              ? VideoScanPresentationMethod::BOB
              : VideoScanPresentationMethod::SINGLE;
      break;

    case VideoScanDeinterlaceIntent::NONE:
      // Handled above.
      break;
  }

  decision.status = VideoScanPresentationStatus::RESOLVED;
  return decision;
}

} // namespace KODI::VIDEO

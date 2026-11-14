/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoSourceQualification.h"

namespace KODI::VIDEO
{

/*
 * Scan semantics of the actual VideoPicture being handed downstream.
 *
 * This is deliberately distinct from VideoSourceScanState:
 *
 *   sourceScanState
 *     Immutable description of the decoded source frame.
 *
 *   VideoExecutionScanState
 *     Description of the current producer output that RenderManager and
 *     renderer execution must act upon.
 *
 * A producer may therefore transform:
 *
 *   source      INTERLACED / TOP_FIRST / FRAME
 *   execution   PROGRESSIVE / UNKNOWN / PRODUCER
 *
 * without destroying the original source fact.
 */
struct VideoExecutionScanState
{
  VideoSourceScanType scan{VideoSourceScanType::UNKNOWN};
  VideoSourceFieldOrder fieldOrder{VideoSourceFieldOrder::UNKNOWN};
  VideoSourceFactOrigin scanOrigin{VideoSourceFactOrigin::UNRESOLVED};
  VideoSourceFactOrigin fieldOrderOrigin{VideoSourceFactOrigin::UNRESOLVED};

  [[nodiscard]] constexpr bool operator==(const VideoExecutionScanState&) const noexcept = default;

  constexpr VideoSourceScanState ToPolicyScanState() const noexcept
  {
    VideoSourceScanState state{};
    state.scan = scan;
    state.fieldOrder = fieldOrder;
    state.scanOrigin = scanOrigin;
    state.fieldOrderOrigin = fieldOrderOrigin;
    return state;
  }

  constexpr bool IsStructurallyValid() const noexcept
  {
    return ToPolicyScanState().IsStructurallyValid();
  }

  constexpr bool IsScanQualified() const noexcept
  {
    return ToPolicyScanState().IsScanQualified();
  }
};

constexpr VideoExecutionScanState MakeVideoExecutionScanStateFromSource(
    const VideoSourceScanState& source) noexcept
{
  VideoExecutionScanState state{};
  state.scan = source.scan;
  state.fieldOrder = source.fieldOrder;
  state.scanOrigin = source.scanOrigin;
  state.fieldOrderOrigin = source.fieldOrderOrigin;
  return state;
}

constexpr VideoExecutionScanState MakeProducerProgressiveVideoExecutionScanState() noexcept
{
  VideoExecutionScanState state{};
  state.scan = VideoSourceScanType::PROGRESSIVE;
  state.fieldOrder = VideoSourceFieldOrder::UNKNOWN;
  state.scanOrigin = VideoSourceFactOrigin::PRODUCER;
  state.fieldOrderOrigin = VideoSourceFactOrigin::UNRESOLVED;
  return state;
}

} // namespace KODI::VIDEO

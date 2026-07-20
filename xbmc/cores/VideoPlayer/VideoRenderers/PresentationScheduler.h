/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "RenderFrameHandle.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::VIDEO
{
enum class PresentationSchedulerState
{
  EMPTY,
  WAITING_FOR_TIME,
  READY,
  STARVED,
  PAUSED,
  RECOVERING,
  DRAINING,
  STOPPED,
};

enum class PresentationDecisionType
{
  WAIT,
  PRESENT,
  SKIP,
  HOLD_CURRENT,
  REJECT_STALE,
  REQUEST_BUFFER,
  BLOCKED_RESOURCE,
  INVALID_INPUT,
};

enum class PresentationDecisionReason
{
  EARLY,
  DUE,
  LATE,
  SUPERSEDED,
  PAUSED,
  FRAME_ADVANCE,
  RECOVERY_BOUNDARY,
  STALE_TIMELINE,
  STARVATION,
  NO_LOGICAL_SLOT,
  PHYSICAL_RETIREMENT_PENDING,
  RECONFIGURE,
  SHUTDOWN,
  REVERSE_PLAYBACK,
  DISCONTINUITY,
  DRAINING,
  INVALID_QUEUE_ORDER,
};

enum class PresentationDirection
{
  FORWARD,
  REVERSE,
};

enum class PresentationLifecycleState
{
  RUNNING,
  RECONFIGURING,
  DRAINING,
  SHUTDOWN,
};

// These policy vocabulary types deliberately avoid depending on CBaseRenderer's
// EFIELDSYNC and CRenderManager's private EPRESENTMETHOD. Explicit adapters to
// those existing renderer types are required at the P3-03 cutover boundary.
enum class PresentationField
{
  NONE,
  TOP,
  BOTTOM,
};

enum class PresentationMethod
{
  SINGLE,
  BLEND,
  BOB,
};

enum class ClockCorrectionType
{
  NONE,
  DISCONTINUITY,
  ADJUST,
};

struct PresentationTimingFacts
{
  double mediaTime{0.0};
  double absoluteTime{0.0};
  double frameDuration{0.0};
  double displayLatency{0.0};
  double playbackSpeed{1.0};
  int lateFrameHistory{0};
  uint64_t timelineGeneration{0};
  bool discontinuity{false};
};

// Metadata remains attached to the selected presentation unit. Only transport
// capability is visible here; payload contents are deliberately opaque to policy.
struct PresentationMetadataCapabilities
{
  bool hasFrameLocalMetadata{false};
  bool hasDynamicMetadataPayload{false};
};

struct PresentationUnit
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  double pts{0.0};
  double duration{0.0};
  PresentationField field{PresentationField::NONE};
  PresentationMethod method{PresentationMethod::SINGLE};
  PresentationMetadataCapabilities metadata;
  // Observed when the immutable scheduler snapshot is built. Decision
  // application must revalidate the authoritative handle generation.
  bool observedGenerationCurrent{true};

  bool IsActionable() const
  {
    return identity.IsValid() && handle.HasGeneration();
  }
};

struct PresentationIntent
{
  bool paused{false};
  bool frameAdvance{false};
  bool recovery{false};
  std::optional<double> recoveryBoundaryPts;
};

struct PresentationResourceFacts
{
  bool logicalSlotAvailable{true};
  bool physicalRetirementPending{false};
  bool starved{false};
};

// queue is ordered by intended presentation order before evaluation. Forward
// playback uses nondecreasing PTS; reverse playback uses nonincreasing PTS.
// Equal PTS retains input order. The kernel never sorts or otherwise reorders it.
struct PresentationSchedulerSnapshot
{
  PresentationTimingFacts timing;
  PresentationDirection direction{PresentationDirection::FORWARD};
  PresentationLifecycleState lifecycle{PresentationLifecycleState::RUNNING};
  PresentationIntent intent;
  PresentationResourceFacts resources;
  std::vector<PresentationUnit> queue;
  std::optional<PresentationUnit> current;
  std::optional<PresentationUnit> past;
};

struct ClockCorrectionRequest
{
  ClockCorrectionType type{ClockCorrectionType::NONE};
  double targetMediaTime{0.0};
};

struct PresentationDecision
{
  PresentationSchedulerState state{PresentationSchedulerState::EMPTY};
  PresentationDecisionType type{PresentationDecisionType::WAIT};
  PresentationDecisionReason reason{PresentationDecisionReason::EARLY};
  std::optional<PresentationUnit> selected;
  std::vector<RenderFrameHandle> skipped;
  ClockCorrectionRequest clockCorrection;
};

PresentationDecision EvaluatePresentation(const PresentationSchedulerSnapshot& snapshot);
} // namespace KODI::VIDEO

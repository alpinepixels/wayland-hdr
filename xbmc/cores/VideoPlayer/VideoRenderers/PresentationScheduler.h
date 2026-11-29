/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "RenderFrameHandle.h"
#include "PresentationTimingSnapshot.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{
// Phase 3 frozen policy boundary. These value types and
// EvaluatePresentation() contain no RenderManager, renderer, or clock owner
// references. Future platform adapters may populate them but must not add
// ownership mutation or backend-completion behavior to this interface.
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
  INVALID_PLAYBACK_INTENT,
  NEAR_DUE,
  BACKEND_CAPACITY,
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

// Metadata remains attached to the selected presentation unit. Only transport
// capability is visible here; payload contents are deliberately opaque to policy.
struct PresentationMetadataCapabilities
{
  bool hasFrameLocalMetadata{false};
  bool hasDynamicMetadataPayload{false};
};

enum class PresentationOneShotIntent
{
  NONE,
  FRAME_ADVANCE,
  RECOVERY,
};

enum class PresentationOneShotFrontierDecision
{
  ALLOW,
  REJECT_ONE_SHOT_FRONTIER_CROSSING,
};

struct PresentationOneShotFrontierEntry
{
  PresentationOneShotIntent intent{PresentationOneShotIntent::NONE};
  double pts{0.0};
};

// A valid queued one-shot owns the exact presentation frontier. This pure
// admission rule prevents a later normal decode result from making the queue
// invalid through ordinary PTS insertion. Malformed queues remain the
// scheduler's existing fail-closed concern and are not repaired here.
[[nodiscard]] inline PresentationOneShotFrontierDecision QualifyOneShotFrontierAdmission(
    bool reversePlayback,
    PresentationOneShotIntent incomingIntent,
    double incomingPts,
    const std::vector<PresentationOneShotFrontierEntry>& queued)
{
  if (incomingIntent != PresentationOneShotIntent::NONE || queued.empty() ||
      queued.front().intent == PresentationOneShotIntent::NONE)
    return PresentationOneShotFrontierDecision::ALLOW;

  for (std::size_t index = 1; index < queued.size(); ++index)
  {
    if (queued[index].intent != PresentationOneShotIntent::NONE)
      return PresentationOneShotFrontierDecision::ALLOW;
  }

  const bool crossesFrontier = reversePlayback ? incomingPts > queued.front().pts
                                                : incomingPts < queued.front().pts;
  return crossesFrontier ? PresentationOneShotFrontierDecision::REJECT_ONE_SHOT_FRONTIER_CROSSING
                         : PresentationOneShotFrontierDecision::ALLOW;
}

struct PresentationUnit
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  double pts{0.0};
  double duration{0.0};
  PresentationField field{PresentationField::NONE};
  PresentationMethod method{PresentationMethod::SINGLE};
  PresentationMetadataCapabilities metadata;
  PresentationOneShotIntent oneShotIntent{PresentationOneShotIntent::NONE};
  // Observed when the immutable scheduler snapshot is built. Decision
  // application must revalidate the authoritative handle generation.
  bool observedGenerationCurrent{true};

  bool IsActionable() const
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration();
  }
};

enum class PresentationPlaybackMode
{
  NORMAL_FORWARD,
  PAUSED_HOLD,
  FRAME_ADVANCE,
  REVERSE,
  RECOVERY,
  FORCED_PRESENTATION,
  TRICK_PLAY_FORWARD,
  TRICK_PLAY_REVERSE,
};

struct PresentationPlaybackIntent
{
  PresentationPlaybackMode mode{PresentationPlaybackMode::NORMAL_FORWARD};
  std::optional<double> recoveryBoundaryPts;
  ClockCorrectionRequest clockCorrection;
};

struct PresentationResourceFacts
{
  enum class BackendCapacity
  {
    UNKNOWN,
    AVAILABLE,
    BLOCKED,
  };

  enum class ProducerBlock
  {
    NONE,
    LOGICAL_OWNERSHIP,
    BACKEND_CAPACITY,
    ADMISSION_CLOSED,
  };

  size_t logicalFreeSlots{1};
  size_t reservationSlots{1};
  size_t retiringLifetimes{0};
  BackendCapacity backendCapacity{BackendCapacity::UNKNOWN};
  ProducerBlock producerBlock{ProducerBlock::NONE};

  bool LogicalSlotAvailable() const { return logicalFreeSlots > 0; }
  bool RetirementPending() const { return retiringLifetimes > 0; }
};

// Legacy RenderManager timing policy, expressed in frame-duration units. The
// observed late-frame history selects a threshold; it is never mutated here.
struct PresentationLatenessPolicy
{
  static constexpr double NEAR_DUE_FRAME_WINDOW{1.0};
  static constexpr double STABLE_HISTORY_SKIP_FACTOR{0.98};
  static constexpr int LATE_HISTORY_CUTOFF{6};
};

// queue is ordered by intended presentation order before evaluation. Forward
// playback uses nondecreasing PTS; reverse playback uses nonincreasing PTS.
// Equal PTS retains input order. The kernel never sorts or otherwise reorders it.
struct PresentationSchedulerSnapshot
{
  explicit PresentationSchedulerSnapshot(PresentationTimingSnapshot timingSnapshot)
    : timing(std::move(timingSnapshot))
  {
  }

  PresentationTimingSnapshot timing;
  PresentationLifecycleState lifecycle{PresentationLifecycleState::RUNNING};
  // RenderManager-owned lifecycle observation. Decision application must
  // revalidate it before any ownership transition.
  uint64_t observedLifecycleGeneration{0};
  PresentationPlaybackIntent playback;
  PresentationResourceFacts resources;
  std::vector<PresentationUnit> queue;
  std::optional<PresentationUnit> current;
  std::optional<PresentationUnit> past;
};

enum class PresentationOwnershipRole
{
  NONE,
  QUEUED,
  CURRENT,
};

struct PresentationStaleOwnership
{
  PresentationOwnershipRole role{PresentationOwnershipRole::NONE};
  PresentationUnit unit;
};

struct PresentationDecision
{
  PresentationSchedulerState state{PresentationSchedulerState::EMPTY};
  PresentationDecisionType type{PresentationDecisionType::WAIT};
  PresentationDecisionReason reason{PresentationDecisionReason::EARLY};
  std::optional<PresentationUnit> selected;
  std::optional<PresentationStaleOwnership> stale;
  std::vector<RenderFrameHandle> skipped;
  ClockCorrectionRequest clockCorrection;
  // For an ordinary EARLY decision, the adjusted presentation clock must
  // strictly exceed this boundary before the selected frontier can advance.
  // This is a media-time observation, not a monotonic deadline or permission
  // to select: the caller must revalidate the snapshot and its dependencies.
  std::optional<double> nextSelectionAfterPts;
};

PresentationDecision EvaluatePresentation(const PresentationSchedulerSnapshot& snapshot);
} // namespace KODI::VIDEO

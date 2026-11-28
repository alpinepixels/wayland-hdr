/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorPolicySnapshots.h"
#include "VideoOutputCoordinator.h"
#include "utils/Geometry.h"

#include <algorithm>
#include <compare>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{

enum class GuiContentKind
{
  UNDEFINED,
  TRANSPARENT,
  VALID,
};

struct GuiRenderExecution
{
  bool executed{false};
};

enum class GuiCompositionRequirement
{
  NOT_REQUIRED,
  REQUIRED,
};

// These are independent per-frame semantic facts. In particular,
// GetGUIElementCount() == 0 observes submissions only; it does not prove
// transparency, render execution, composition policy, preservation, readiness,
// or resource lifetime validity.
struct GuiSemanticState
{
  GuiContentKind content{GuiContentKind::UNDEFINED};
  GuiRenderExecution renderExecution;
  GuiCompositionRequirement composition{GuiCompositionRequirement::NOT_REQUIRED};
};

// This is a backend-issued physical-lifetime identity. It is deliberately
// independent of output authorization and output-environment generations.
struct GuiCompositeResourceIdentity
{
  uint64_t generation{0};
  // Some backends issue generations from a process/window-system-wide sequence, while native
  // Vulkan uses a generation local to its runtime bundle. Preserve the exact physical owner when
  // available so two bundles at generation 1 cannot alias one another's GUI resource.
  OutputOwnerInstanceIdentity ownerInstanceIdentity;

  GuiCompositeResourceIdentity() = default;
  GuiCompositeResourceIdentity(uint64_t generation_) : generation{generation_} {}
  GuiCompositeResourceIdentity(uint64_t generation_, OutputOwnerInstanceIdentity owner)
    : generation{generation_}, ownerInstanceIdentity{owner}
  {
  }

  [[nodiscard]] bool IsValid() const { return generation != 0; }
  auto operator<=>(const GuiCompositeResourceIdentity&) const = default;
};

enum class GuiRenderPassLoadOperation
{
  CLEAR,
  LOAD,
  DONT_CARE,
};

struct GuiRenderPassClearValue
{
  float red{0.0F};
  float green{0.0F};
  float blue{0.0F};
  float alpha{0.0F};

  [[nodiscard]] bool IsValid() const
  {
    return std::isfinite(red) && std::isfinite(green) && std::isfinite(blue) &&
           std::isfinite(alpha);
  }
};

// Rectangles are half-open physical target coordinates. Keeping the set as
// rectangles preserves disjoint coverage; its bounding box is not authority.
struct GuiRenderRegion
{
  std::vector<CRectInt> rectangles;

  [[nodiscard]] bool IsEmpty() const { return rectangles.empty(); }

  [[nodiscard]] bool IsValidFor(CSizeInt extent) const
  {
    return extent.Width() > 0 && extent.Height() > 0 &&
           std::all_of(rectangles.begin(), rectangles.end(), [extent](const auto& rectangle)
           {
             return rectangle.x1 >= 0 && rectangle.y1 >= 0 && rectangle.x2 <= extent.Width() &&
                    rectangle.y2 <= extent.Height() && rectangle.x1 < rectangle.x2 &&
                    rectangle.y1 < rectangle.y2;
           });
  }

  [[nodiscard]] bool Covers(const GuiRenderRegion& required) const
  {
    std::vector<CRectInt> uncovered = required.rectangles;
    for (const auto& valid : rectangles)
    {
      std::vector<CRectInt> remaining;
      for (auto& region : uncovered)
      {
        auto fragments = region.SubtractRect(valid);
        remaining.insert(remaining.end(), fragments.begin(), fragments.end());
      }
      uncovered = std::move(remaining);
      if (uncovered.empty())
        return true;
    }
    return uncovered.empty();
  }

  [[nodiscard]] static GuiRenderRegion FullExtent(CSizeInt extent)
  {
    return {{{0, 0, extent.Width(), extent.Height()}}};
  }
};

// This is a request for a GUI pass, not permission to execute it. In
// particular, LOAD remains subject to future preservation qualification.
struct GuiRenderPassRequest
{
  GuiCompositeResourceIdentity target;
  CSizeInt physicalExtent;
  GuiContentKind initialContent{GuiContentKind::UNDEFINED};
  GuiRenderPassLoadOperation loadOperation{GuiRenderPassLoadOperation::CLEAR};
  GuiRenderPassClearValue clearValue;
  GuiRenderRegion renderRegion;

  // G2a models a full-extent pass. A partial render region and prior-content
  // validity region require the G3 preservation contract.
  [[nodiscard]] bool IsWellFormed() const
  {
    if (!target.IsValid() || !renderRegion.IsValidFor(physicalExtent))
      return false;

    switch (loadOperation)
    {
      case GuiRenderPassLoadOperation::CLEAR:
        return clearValue.IsValid();
      case GuiRenderPassLoadOperation::LOAD:
      case GuiRenderPassLoadOperation::DONT_CARE:
        return true;
    }

    return false;
  }
};

struct GuiContentValidity
{
  GuiCompositeResourceIdentity resource;
  GuiContentKind content{GuiContentKind::UNDEFINED};
  GuiRenderRegion validRegion;
};

// Producer completion is a separate fact from content validity. The resource
// owner publishes it only for the exact resource whose producer interval ended.
struct GuiProducerCompletion
{
  GuiCompositeResourceIdentity resource;
  bool completed{false};
};

struct GuiConsumerObservation
{
  GuiCompositeResourceIdentity resource;
  bool available{false};
};

struct GuiCompositeTargetUse
{
  GuiCompositeResourceIdentity resource;
  PresentationTargetUseCorrelation target;

  [[nodiscard]] bool IsValid() const { return resource.IsValid() && target.IsValid(); }
  bool operator==(const GuiCompositeTargetUse&) const = default;
};

enum class GuiConsumerReadinessResult
{
  READY,
  CONTENT_INVALID,
  PRODUCER_INCOMPLETE,
  RESOURCE_MISMATCH,
  CONSUMER_UNAVAILABLE,
};

// This is a pure semantic gate. Backend ordering or synchronization evidence
// is reduced to the completed producer observation before reaching this API.
[[nodiscard]] inline GuiConsumerReadinessResult QualifyGuiConsumerUse(
    const GuiContentValidity& validity,
    const GuiProducerCompletion& completion,
    const GuiConsumerObservation& consumer)
{
  if (!validity.resource.IsValid() || validity.content == GuiContentKind::UNDEFINED ||
      validity.validRegion.IsEmpty())
    return GuiConsumerReadinessResult::CONTENT_INVALID;
  if (completion.resource != validity.resource || consumer.resource != validity.resource)
    return GuiConsumerReadinessResult::RESOURCE_MISMATCH;
  if (!completion.completed)
    return GuiConsumerReadinessResult::PRODUCER_INCOMPLETE;
  if (!consumer.available)
    return GuiConsumerReadinessResult::CONSUMER_UNAVAILABLE;
  return GuiConsumerReadinessResult::READY;
}

// A short-lived observation supplied by the existing resource owner. It is
// deliberately not a second lifetime or ownership authority.
struct GuiRenderPassTargetObservation
{
  GuiCompositeResourceIdentity resource;
  CSizeInt physicalExtent;
  bool available{false};
};

enum class GuiRenderPassQualificationResult
{
  QUALIFIED,
  MALFORMED_REQUEST,
  TARGET_IDENTITY_MISMATCH,
  TARGET_UNAVAILABLE,
  EXTENT_MISMATCH,
  PRIOR_CONTENT_UNDEFINED,
  VALID_REGION_INCOMPLETE,
  RENDER_REGION_INVALID,
};

[[nodiscard]] inline GuiRenderPassQualificationResult QualifyGuiRenderPass(
    const GuiRenderPassRequest& request,
    const GuiRenderPassTargetObservation& target,
    const GuiContentValidity& priorValidity)
{
  if (!request.target.IsValid() || request.physicalExtent.Width() <= 0 ||
      request.physicalExtent.Height() <= 0)
    return GuiRenderPassQualificationResult::MALFORMED_REQUEST;
  if (!request.renderRegion.IsValidFor(request.physicalExtent))
    return GuiRenderPassQualificationResult::RENDER_REGION_INVALID;
  if (!request.IsWellFormed())
    return GuiRenderPassQualificationResult::MALFORMED_REQUEST;
  if (!target.available)
    return GuiRenderPassQualificationResult::TARGET_UNAVAILABLE;
  if (request.target != target.resource)
    return GuiRenderPassQualificationResult::TARGET_IDENTITY_MISMATCH;
  if (request.physicalExtent != target.physicalExtent)
    return GuiRenderPassQualificationResult::EXTENT_MISMATCH;

  switch (request.loadOperation)
  {
    case GuiRenderPassLoadOperation::CLEAR:
      return GuiRenderPassQualificationResult::QUALIFIED;
    case GuiRenderPassLoadOperation::LOAD:
    {
      if (priorValidity.resource != request.target)
        return GuiRenderPassQualificationResult::TARGET_IDENTITY_MISMATCH;
      if (priorValidity.content == GuiContentKind::UNDEFINED)
        return GuiRenderPassQualificationResult::PRIOR_CONTENT_UNDEFINED;
      if (!priorValidity.validRegion.IsValidFor(request.physicalExtent))
        return GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE;
      GuiRenderRegion untouched = GuiRenderRegion::FullExtent(request.physicalExtent);
      for (const auto& rewritten : request.renderRegion.rectangles)
      {
        std::vector<CRectInt> remaining;
        for (auto& region : untouched.rectangles)
        {
          auto fragments = region.SubtractRect(rewritten);
          remaining.insert(remaining.end(), fragments.begin(), fragments.end());
        }
        untouched.rectangles = std::move(remaining);
      }
      // The untouched set is the complement of renderRegion. Only that set
      // needs prior coverage; no bounding-box expansion is permitted.
      if (!priorValidity.validRegion.Covers(untouched))
        return GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE;
      return GuiRenderPassQualificationResult::QUALIFIED;
    }
    case GuiRenderPassLoadOperation::DONT_CARE:
      return request.renderRegion.Covers(GuiRenderRegion::FullExtent(request.physicalExtent))
                 ? GuiRenderPassQualificationResult::QUALIFIED
                 : GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE;
  }

  return GuiRenderPassQualificationResult::MALFORMED_REQUEST;
}

enum class GuiCompositeBackendPreparationResult
{
  READY,
  FAILED,
  UNSUPPORTED,
};

enum class GuiCompositeRetirementCompletion
{
  COMPLETE,
  FAILED,
};

enum class GuiCompositeParticipantState
{
  ABSENT,
  PREPARING,
  READY,
  PROMOTION_QUALIFIED,
  ACTIVE,
  RETIRING,
};

enum class GuiCompositeParticipantStatus
{
  ACCEPTED,
  READY,
  QUALIFIED,
  COMMITTED,
  RETIRING,
  COMPLETE,
  REQUALIFIED,
  DUPLICATE,
  STALE,
  CLOSED,
  UNSUPPORTED,
  INVALID,
};

// A request is logical authority only. In particular, it must never be used
// as a stand-in for a backend resource lifetime. A backend can attach its
// independently-issued resource identity only when it has actually prepared
// that resource (Phase 10B).
struct GuiCompositePreparationRequest
{
  OutputPresentationAuthorization authorization;
  OutputEnvironmentSnapshot environment;
  GuiCompositeContract contract;

  [[nodiscard]] bool IsValid() const
  {
    if (!authorization.IsValid() ||
        !environment.IsValidForDisplay(authorization.displayGeneration) ||
        !environment.HasAuthoritativeGuiFacts())
    {
      return false;
    }

    switch (contract.encoding)
    {
      case GuiCompositeEncoding::SDR_DIRECT:
      case GuiCompositeEncoding::SDR_IN_PQ:
      case GuiCompositeEncoding::SDR_IN_HLG:
        break;
    }
    return contract.range == *environment.range &&
           contract.sdrReferenceWhiteNits == *environment.guiReferenceWhiteNits;
  }
};

[[nodiscard]] inline bool SameGuiCompositePreparationRequest(
    const GuiCompositePreparationRequest& left, const GuiCompositePreparationRequest& right)
{
  const auto sameIdentity = [](const VideoPictureIdentity& first,
                               const VideoPictureIdentity& second)
  {
    return first.epoch == second.epoch && first.sequence == second.sequence &&
           first.timelineGeneration == second.timelineGeneration;
  };
  return left.authorization.owner == right.authorization.owner &&
         sameIdentity(left.authorization.identity, right.authorization.identity) &&
         left.authorization.handle == right.authorization.handle &&
         left.authorization.rendererGeneration == right.authorization.rendererGeneration &&
         left.authorization.displayGeneration == right.authorization.displayGeneration &&
         left.authorization.settingsGeneration == right.authorization.settingsGeneration &&
         left.environment.Identity() == right.environment.Identity() &&
         HasSameGuiCompositeContract(left.contract, right.contract);
}

// Presentation identity/handle are exact logical authority, not GUI physical
// preparation facts. A newer frame may therefore requalify an in-flight or
// READY backend bundle only when the immutable environment, renderer/display
// generations and GUI contract remain identical.
[[nodiscard]] inline bool HasSameGuiCompositePhysicalPreparation(
    const GuiCompositePreparationRequest& left, const GuiCompositePreparationRequest& right)
{
  return left.authorization.owner == right.authorization.owner &&
         left.authorization.rendererGeneration == right.authorization.rendererGeneration &&
         left.authorization.displayGeneration == right.authorization.displayGeneration &&
         left.authorization.settingsGeneration == right.authorization.settingsGeneration &&
         HasSameOutputEnvironmentSnapshot(left.environment, right.environment) &&
         left.environment.Identity() == right.environment.Identity() &&
         left.environment.IsValidForDisplay(right.authorization.displayGeneration) &&
         right.environment.IsValidForDisplay(left.authorization.displayGeneration) &&
         HasSameGuiCompositeContract(left.contract, right.contract);
}

// A READY candidate owns exactly one genuine backend resource. The generation
// is intentionally absent while the request is PREPARING.
struct GuiCompositeParticipantCandidate
{
  GuiCompositePreparationRequest request;
  GuiCompositeResourceIdentity resource;

  [[nodiscard]] bool IsValid() const { return request.IsValid() && resource.IsValid(); }
};

[[nodiscard]] inline bool SameGuiCompositeParticipantCandidate(
    const GuiCompositeParticipantCandidate& left,
    const GuiCompositeParticipantCandidate& right)
{
  return left.resource == right.resource &&
         SameGuiCompositePreparationRequest(left.request, right.request);
}

struct GuiCompositePromotionLease
{
  GuiCompositeParticipantCandidate candidate;

  [[nodiscard]] bool IsValid() const { return candidate.IsValid(); }
};

struct GuiCompositeRetirementRecord
{
  GuiCompositeParticipantCandidate candidate;
  bool backendCompletionPending{true};

  [[nodiscard]] bool IsValid() const { return candidate.IsValid(); }
};

struct GuiCompositeParticipantSnapshot
{
  GuiCompositeParticipantState state{GuiCompositeParticipantState::ABSENT};
  std::optional<GuiCompositePreparationRequest> preparing;
  std::optional<GuiCompositeParticipantCandidate> ready;
  std::optional<GuiCompositePreparationRequest> requalifying;
  std::optional<GuiCompositeParticipantCandidate> active;
  std::vector<GuiCompositeRetirementRecord> retiring;
  bool activePhysicalResourceAvailable{false};
  std::optional<GuiCompositeTargetUse> consumerUse;
};

// Equivalent physical GUI resources can serve a new exact output authorization without
// preparing a second backend resource. Keep this predicate shared by the participant's request
// path and callers deciding whether a REQUALIFIED request is already physically ready.
[[nodiscard]] inline bool HasReusableGuiCompositePhysicalResource(
    const GuiCompositeParticipantCandidate& active,
    bool activePhysicalResourceAvailable,
    const GuiCompositePreparationRequest& request)
{
  // A native runtime-owned GUI resource cannot satisfy a different
  // drawable merely because its colour and environment contracts match.
  // Logical frame advancement within the same drawable remains reusable.
  const auto& activeTarget = active.request.authorization.targetUse;
  const auto& requestedTarget = request.authorization.targetUse;
  const bool nativeDrawableCompatible =
      !active.resource.ownerInstanceIdentity.IsValid() ||
      !requestedTarget ||
      (activeTarget &&
       activeTarget->targetIdentity.surface ==
           requestedTarget->targetIdentity.surface &&
       activeTarget->targetIdentity.drawable ==
           requestedTarget->targetIdentity.drawable);

  return active.IsValid() && activePhysicalResourceAvailable && request.IsValid() &&
         nativeDrawableCompatible &&
         active.request.authorization.rendererGeneration ==
             request.authorization.rendererGeneration &&
         active.request.authorization.displayGeneration ==
             request.authorization.displayGeneration &&
         active.request.authorization.settingsGeneration ==
             request.authorization.settingsGeneration &&
         active.request.environment.IsValidForDisplay(request.authorization.displayGeneration) &&
         request.environment.IsValidForDisplay(active.request.authorization.displayGeneration) &&
         HasSameOutputEnvironmentSnapshot(active.request.environment, request.environment) &&
         active.request.environment.Identity() == request.environment.Identity() &&
         HasSameGuiCompositeContract(active.request.contract, request.contract);
}

[[nodiscard]] inline bool IsExactReusableActiveGuiCompositeRequalification(
    const GuiCompositeParticipantSnapshot& snapshot,
    const GuiCompositePreparationRequest& request)
{
  return request.IsValid() && snapshot.requalifying &&
         SameGuiCompositePreparationRequest(*snapshot.requalifying, request) && snapshot.active &&
         HasReusableGuiCompositePhysicalResource(*snapshot.active,
                                                 snapshot.activePhysicalResourceAvailable, request);
}

// Locking is supplied by the authoritative output transaction which hosts this
// model. The model deliberately has no backend object, native call, timer, or
// platform type: a backend only reports the typed preparation/retirement facts.
class GuiCompositeParticipant
{
public:
  [[nodiscard]] GuiCompositeParticipantStatus Request(
      const GuiCompositePreparationRequest& request)
  {
    if (!request.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    if (m_preparing)
    {
      if (SameGuiCompositePreparationRequest(*m_preparing, request))
        return GuiCompositeParticipantStatus::DUPLICATE;
      if (!HasSameGuiCompositePhysicalPreparation(*m_preparing, request))
        return GuiCompositeParticipantStatus::STALE;

      // The backend bundle is still physically equivalent. Advance only the
      // exact logical authority; never retire an in-flight/READY resource
      // because a decoded frame or render request changed.
      m_preparing = request;
      if (m_ready)
        m_ready->request = request;
      m_lease.reset();
      m_state = m_ready ? GuiCompositeParticipantState::READY
                        : GuiCompositeParticipantState::PREPARING;
      return GuiCompositeParticipantStatus::REQUALIFIED;
    }
    if (CanReuseActive(request))
    {
      m_requalifying = request;
      return GuiCompositeParticipantStatus::REQUALIFIED;
    }
    if (m_active && SameGuiCompositePreparationRequest(m_active->request, request))
      return GuiCompositeParticipantStatus::DUPLICATE;
    m_preparing = request;
    m_state = GuiCompositeParticipantState::PREPARING;
    return GuiCompositeParticipantStatus::ACCEPTED;
  }

  // READY is the first point at which a physical resource generation exists.
  // A logical PREPARING request can never reach READY without this exact
  // backend-issued identity.
  [[nodiscard]] GuiCompositeParticipantStatus ReportPreparation(
      const GuiCompositePreparationRequest& request,
      GuiCompositeBackendPreparationResult result,
      std::optional<GuiCompositeResourceIdentity> resource = std::nullopt)
  {
    if (!request.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    if (!m_preparing || !SameGuiCompositePreparationRequest(*m_preparing, request))
      return GuiCompositeParticipantStatus::STALE;

    switch (result)
    {
      case GuiCompositeBackendPreparationResult::READY:
        if (!resource || !resource->IsValid())
          return GuiCompositeParticipantStatus::INVALID;
        m_ready = GuiCompositeParticipantCandidate{*m_preparing, *resource};
        m_state = GuiCompositeParticipantState::READY;
        return GuiCompositeParticipantStatus::READY;
      case GuiCompositeBackendPreparationResult::FAILED:
        // A backend which has acquired a resource must first report the
        // resource as READY, then retire that exact candidate through the
        // named path. Silently accepting it here would lose physical
        // ownership behind a logical failure result.
        if (resource)
          return GuiCompositeParticipantStatus::INVALID;
        m_preparing.reset();
        m_ready.reset();
        m_lease.reset();
        m_state = StateAfterPendingRemoval();
        return GuiCompositeParticipantStatus::ACCEPTED;
      case GuiCompositeBackendPreparationResult::UNSUPPORTED:
        if (resource)
          return GuiCompositeParticipantStatus::INVALID;
        m_preparing.reset();
        m_ready.reset();
        m_lease.reset();
        m_state = StateAfterPendingRemoval();
        return GuiCompositeParticipantStatus::UNSUPPORTED;
    }
    return GuiCompositeParticipantStatus::INVALID;
  }

  [[nodiscard]] GuiCompositeParticipantStatus QualifyPromotion(
      const GuiCompositeParticipantCandidate& candidate,
      const OutputPresentationAuthorization& exactOutputAuthorization,
      GuiCompositePromotionLease& lease)
  {
    if (!candidate.IsValid() || !exactOutputAuthorization.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    if (!m_preparing || !m_ready || m_state != GuiCompositeParticipantState::READY ||
        !SameGuiCompositeParticipantCandidate(*m_ready, candidate) ||
        !SameAuthorization(candidate.request.authorization, exactOutputAuthorization))
    {
      return GuiCompositeParticipantStatus::STALE;
    }
    if (m_lease)
    {
      if (!SameGuiCompositeParticipantCandidate(m_lease->candidate, candidate))
        return GuiCompositeParticipantStatus::STALE;
      lease = *m_lease;
      return GuiCompositeParticipantStatus::DUPLICATE;
    }
    lease = {candidate};
    m_lease = lease;
    m_state = GuiCompositeParticipantState::PROMOTION_QUALIFIED;
    return GuiCompositeParticipantStatus::QUALIFIED;
  }

  [[nodiscard]] bool CanCommit(const GuiCompositePromotionLease& lease,
                               const OutputPresentationAuthorization& exactOutputAuthorization) const
  {
    return lease.IsValid() && exactOutputAuthorization.IsValid() && m_preparing && m_lease &&
           m_state == GuiCompositeParticipantState::PROMOTION_QUALIFIED &&
           m_ready && SameGuiCompositeParticipantCandidate(*m_ready, lease.candidate) &&
           SameGuiCompositeParticipantCandidate(m_lease->candidate, lease.candidate) &&
           SameAuthorization(lease.candidate.request.authorization, exactOutputAuthorization);
  }

  [[nodiscard]] GuiCompositeParticipantStatus Commit(
      const GuiCompositePromotionLease& lease,
      const OutputPresentationAuthorization& exactOutputAuthorization)
  {
    if (!CanCommit(lease, exactOutputAuthorization))
      return GuiCompositeParticipantStatus::STALE;
    if (m_active)
      RememberCandidateCleanup(*m_active);
    m_active = *m_ready;
    m_preparing.reset();
    m_ready.reset();
    m_lease.reset();
    m_activePhysicalResourceAvailable = true;
    m_state = GuiCompositeParticipantState::ACTIVE;
    return GuiCompositeParticipantStatus::COMMITTED;
  }

  // Native Vulkan owns its composition resource independently of the
  // ColorManager image-description activation transaction.
  // The caller must establish exact native PRESENTED authority before
  // publishing this replacement. Qualification alone changes no state.
  [[nodiscard]] GuiCompositeParticipantStatus AdoptPresentedNativeReplacement(
      const GuiCompositeParticipantCandidate& successor,
      const GuiCompositeResourceIdentity& predecessor,
      const PresentationTargetUseCorrelation& predecessorTarget,
      bool publish)
  {
    const auto& nextTarget = successor.request.authorization.targetUse;

    if (!successor.IsValid() || !predecessor.IsValid() ||
        !predecessor.ownerInstanceIdentity.IsValid() ||
        !successor.resource.ownerInstanceIdentity.IsValid() ||
        successor.resource.ownerInstanceIdentity ==
            predecessor.ownerInstanceIdentity ||
        !predecessorTarget.IsValid() || !nextTarget ||
        !nextTarget->IsValid() ||
        predecessorTarget.targetIdentity.surface !=
            nextTarget->targetIdentity.surface ||
        predecessorTarget.targetIdentity.drawable ==
            nextTarget->targetIdentity.drawable ||
        predecessorTarget.targetGeneration == nextTarget->targetGeneration)
      return GuiCompositeParticipantStatus::INVALID;

    // Never overwrite a separately qualified promotion lease or
    // discard an outstanding consumer-use obligation.
    if (m_lease || m_consumerUse)
      return GuiCompositeParticipantStatus::STALE;

    const auto ownedByTransaction = [&](const auto& record)
    {
      return !record || record->resource == predecessor ||
             record->resource == successor.resource;
    };

    if (!ownedByTransaction(m_active) ||
        !ownedByTransaction(m_ready))
      return GuiCompositeParticipantStatus::STALE;

    if (std::any_of(m_retiring.begin(), m_retiring.end(),
                    [&](const auto& record)
                    {
                      return record.candidate.resource ==
                             successor.resource;
                    }))
      return GuiCompositeParticipantStatus::STALE;

    const auto requestCompatible = [&](const auto& request)
    {
      if (!request)
        return true;

      const auto matches = [&](const auto& candidate)
      {
        return SameGuiCompositePreparationRequest(
                   *request, candidate.request) &&
               request->authorization.targetUse ==
                   candidate.request.authorization.targetUse;
      };

      if (matches(successor) ||
          (m_active && matches(*m_active)) ||
          (m_ready && matches(*m_ready)))
        return true;

      const auto& target = request->authorization.targetUse;
      return target &&
             (*target == predecessorTarget || *target == *nextTarget) &&
             HasSameGuiCompositePhysicalPreparation(
                 *request, successor.request);
    };

    if (!requestCompatible(m_preparing) ||
        !requestCompatible(m_requalifying))
      return GuiCompositeParticipantStatus::STALE;

    if (!publish)
      return GuiCompositeParticipantStatus::QUALIFIED;

    // Preserve the previous physical resource for normal retirement.
    // A READY predecessor may also carry an unresolved backend lifetime.
    if (m_active && m_active->resource == predecessor)
      RememberCandidateCleanup(*m_active);

    if (m_ready && m_ready->resource == predecessor)
      RememberCandidateCleanup(*m_ready);

    m_active = successor;
    m_preparing.reset();
    m_ready.reset();
    m_requalifying.reset();
    m_activePhysicalResourceAvailable = true;
    m_state = GuiCompositeParticipantState::ACTIVE;

    return GuiCompositeParticipantStatus::COMMITTED;
  }

  // A presented native GUI-only successor may require no separate GUI
  // participant, independently of its SDR or PQ output encoding.
  // The caller establishes the exact physical predecessor and PRESENTED
  // successor. Qualification must not revoke the predecessor's ownership.
  [[nodiscard]] GuiCompositeParticipantStatus WithdrawPresentedNativePredecessor(
      const GuiCompositeResourceIdentity& predecessor,
      const PresentationTargetUseCorrelation& predecessorTarget,
      const PresentationTargetUseCorrelation& successorTarget,
      bool publish)
  {
    if (!predecessor.IsValid() ||
        !predecessor.ownerInstanceIdentity.IsValid() ||
        !predecessorTarget.IsValid() || !successorTarget.IsValid() ||
        predecessorTarget.targetGeneration == successorTarget.targetGeneration ||
        predecessorTarget.targetIdentity.surface !=
            successorTarget.targetIdentity.surface ||
        predecessorTarget.targetIdentity.output.surfaceEncoding !=
            OutputSurfaceEncoding::PQ ||
        (successorTarget.targetIdentity.output.surfaceEncoding !=
             OutputSurfaceEncoding::SDR &&
         successorTarget.targetIdentity.output.surfaceEncoding !=
             OutputSurfaceEncoding::PQ))
      return GuiCompositeParticipantStatus::INVALID;

    // The exact resource identity names the physical owner independently of
    // logical frame authorization. Never discard a pending preparation,
    // qualified promotion, or outstanding consumer-use obligation.
    if (!m_active || m_active->resource != predecessor ||
        m_preparing || m_ready || m_requalifying || m_lease || m_consumerUse)
      return GuiCompositeParticipantStatus::STALE;

    if (!publish)
      return GuiCompositeParticipantStatus::QUALIFIED;

    RememberCandidateCleanup(*m_active);
    m_active.reset();
    m_activePhysicalResourceAvailable = false;
    m_state = StateAfterPendingRemoval();

    return GuiCompositeParticipantStatus::COMMITTED;
  }

  [[nodiscard]] GuiCompositeParticipantStatus CommitActiveRequalification(
      const OutputPresentationAuthorization& exactOutputAuthorization)
  {
    if (!CanCommitActiveRequalification(exactOutputAuthorization))
    {
      return GuiCompositeParticipantStatus::STALE;
    }
    m_active->request = *m_requalifying;
    m_requalifying.reset();
    m_state = GuiCompositeParticipantState::ACTIVE;
    return GuiCompositeParticipantStatus::REQUALIFIED;
  }

  [[nodiscard]] GuiCompositeParticipantStatus RevokeCandidate(
      const GuiCompositeParticipantCandidate& candidate)
  {
    if (!candidate.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    if (!m_preparing || !m_ready || !SameGuiCompositeParticipantCandidate(*m_ready, candidate))
      return GuiCompositeParticipantStatus::STALE;
    RememberCandidateCleanup(*m_ready);
    m_preparing.reset();
    m_ready.reset();
    m_lease.reset();
    m_requalifying.reset();
    m_state = StateAfterPendingRemoval();
    return GuiCompositeParticipantStatus::RETIRING;
  }

  [[nodiscard]] GuiCompositeParticipantStatus RevokeRequest(
      const GuiCompositePreparationRequest& request)
  {
    if (!request.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    if (!m_preparing || !SameGuiCompositePreparationRequest(*m_preparing, request))
      return GuiCompositeParticipantStatus::STALE;
    if (m_ready)
      RememberCandidateCleanup(*m_ready);
    m_preparing.reset();
    m_ready.reset();
    m_lease.reset();
    m_requalifying.reset();
    m_state = StateAfterPendingRemoval();
    return GuiCompositeParticipantStatus::ACCEPTED;
  }

  void RevokeAll()
  {
    if (m_ready)
      RememberCandidateCleanup(*m_ready);
    if (m_active)
      RememberCandidateCleanup(*m_active);
    m_preparing.reset();
    m_ready.reset();
    m_lease.reset();
    m_requalifying.reset();
    m_active.reset();
    m_consumerUse.reset();
    m_activePhysicalResourceAvailable = false;
    m_state = m_retiring.empty() ? GuiCompositeParticipantState::ABSENT
                                 : GuiCompositeParticipantState::RETIRING;
  }

  [[nodiscard]] GuiCompositeParticipantStatus CompleteRetirement(
      const GuiCompositeResourceIdentity& resource,
      GuiCompositeRetirementCompletion completion)
  {
    if (!resource.IsValid())
      return GuiCompositeParticipantStatus::INVALID;
    const auto record = std::find_if(m_retiring.begin(), m_retiring.end(),
                                     [&resource](const auto& candidate)
                                     { return candidate.candidate.resource == resource; });
    if (record == m_retiring.end())
      return GuiCompositeParticipantStatus::STALE;
    if (completion == GuiCompositeRetirementCompletion::FAILED)
      return GuiCompositeParticipantStatus::RETIRING;
    m_retiring.erase(record);
    m_state = StateAfterPendingRemoval();
    return GuiCompositeParticipantStatus::COMPLETE;
  }

  [[nodiscard]] bool IsResourceTerminal(const GuiCompositeResourceIdentity& resource) const
  {
    if (!resource.IsValid())
      return false;
    const auto matches = [&resource](const auto& candidate)
    {
      return candidate && candidate->resource == resource;
    };
    return !matches(m_ready) && !matches(m_active) &&
           std::none_of(m_retiring.begin(), m_retiring.end(), [&resource](const auto& record)
           {
             return record.candidate.resource == resource;
           });
  }

  [[nodiscard]] GuiCompositeParticipantStatus BeginConsumerUse(
      const GuiCompositeResourceIdentity& resource,
      const PresentationTargetUseCorrelation& target)
  {
    if (!resource.IsValid() || !target.IsValid() || !m_active ||
        m_active->resource != resource || m_state != GuiCompositeParticipantState::ACTIVE)
      return GuiCompositeParticipantStatus::STALE;
    const GuiCompositeTargetUse use{resource, target};
    if (m_consumerUse)
      return *m_consumerUse == use ? GuiCompositeParticipantStatus::DUPLICATE
                                   : GuiCompositeParticipantStatus::STALE;
    m_consumerUse = use;
    return GuiCompositeParticipantStatus::ACCEPTED;
  }

  [[nodiscard]] GuiCompositeParticipantStatus EndConsumerUse(
      const GuiCompositeResourceIdentity& resource,
      const PresentationTargetUseCorrelation& target)
  {
    const GuiCompositeTargetUse use{resource, target};
    if (!m_consumerUse || *m_consumerUse != use)
      return GuiCompositeParticipantStatus::STALE;
    m_consumerUse.reset();
    return GuiCompositeParticipantStatus::COMPLETE;
  }

  // A context can destroy the physical object, but not the active immutable
  // contract. The backend must subsequently prepare a new resource against
  // that contract through the normal candidate path.
  [[nodiscard]] GuiCompositeParticipantStatus MarkActivePhysicalUnavailable(
      const GuiCompositeResourceIdentity& resource)
  {
    if (!resource.IsValid() || !m_active || m_active->resource != resource)
      return GuiCompositeParticipantStatus::STALE;
    m_activePhysicalResourceAvailable = false;
    return GuiCompositeParticipantStatus::ACCEPTED;
  }

  [[nodiscard]] GuiCompositeParticipantSnapshot GetSnapshot() const
  {
    return {m_state, m_preparing, m_ready, m_requalifying, m_active, m_retiring,
            m_activePhysicalResourceAvailable, m_consumerUse};
  }

  [[nodiscard]] bool HasLiveState() const
  {
    return m_preparing.has_value() || m_ready.has_value() || m_requalifying.has_value() ||
           m_active.has_value() || !m_retiring.empty();
  }

  [[nodiscard]] bool HasAuthoritativeOrPendingState() const
  {
    return m_ready.has_value() || m_active.has_value();
  }

  [[nodiscard]] bool HasPromotionQualifiedCandidate() const { return m_lease.has_value(); }

  [[nodiscard]] std::optional<GuiCompositeParticipantCandidate> GetReadyCandidate() const
  {
    return m_ready;
  }

  [[nodiscard]] bool RequiresReadyCandidate(
      const OutputPresentationAuthorization& authorization) const
  {
    return m_preparing && SameAuthorization(m_preparing->authorization, authorization) && !m_ready;
  }

  [[nodiscard]] bool HasActiveRequalification(
      const OutputPresentationAuthorization& authorization) const
  {
    return m_requalifying && SameAuthorization(m_requalifying->authorization, authorization);
  }

  [[nodiscard]] bool CanCommitActiveRequalification(
      const OutputPresentationAuthorization& authorization) const
  {
    return m_requalifying && m_active &&
           SameAuthorization(m_requalifying->authorization, authorization) &&
           CanReuseActive(*m_requalifying);
  }

  [[nodiscard]] bool HasActiveCandidate() const { return m_active.has_value(); }

  // A newer output authorization invalidates only its predecessor request;
  // it never changes the active/LKG resource. If a future backend had already
  // made the request READY, that exact resource is retained for retirement.
  void InvalidateForNewerOutput(const OutputPresentationAuthorization& authorization)
  {
    if (m_preparing && !SameAuthorization(m_preparing->authorization, authorization))
      static_cast<void>(RevokeRequest(*m_preparing));
    if (m_requalifying && !SameAuthorization(m_requalifying->authorization, authorization))
      m_requalifying.reset();
  }

  [[nodiscard]] GuiCompositeParticipantStatus RequalifyActive(
      const OutputPresentationAuthorization& successorAuthorization)
  {
    if (!successorAuthorization.IsValid() || !m_active ||
        m_active->request.authorization.rendererGeneration != successorAuthorization.rendererGeneration ||
        m_active->request.authorization.displayGeneration != successorAuthorization.displayGeneration ||
        m_active->request.authorization.settingsGeneration != successorAuthorization.settingsGeneration ||
        !m_active->request.environment.IsValidForDisplay(
            successorAuthorization.displayGeneration))
    {
      return GuiCompositeParticipantStatus::STALE;
    }
    m_active->request.authorization = successorAuthorization;
    return GuiCompositeParticipantStatus::ACCEPTED;
  }

private:
  // OutputPresentationAuthorization already supplies the authoritative
  // renderer/display/settings/picture/handle domains. Keep the comparison
  // local so the participant never introduces a second output identity.
  [[nodiscard]] static bool SameAuthorization(const OutputPresentationAuthorization& left,
                                              const OutputPresentationAuthorization& right)
  {
    return left.owner == right.owner &&
           left.runtimeOutputRequest == right.runtimeOutputRequest &&
           left.identity.epoch == right.identity.epoch &&
           left.identity.sequence == right.identity.sequence &&
           left.identity.timelineGeneration == right.identity.timelineGeneration &&
           left.handle == right.handle &&
           left.rendererGeneration == right.rendererGeneration &&
           left.displayGeneration == right.displayGeneration &&
           left.settingsGeneration == right.settingsGeneration;
  }

  void RememberCandidateCleanup(const GuiCompositeParticipantCandidate& candidate)
  {
    const auto existing = std::find_if(m_retiring.begin(), m_retiring.end(),
                                       [&candidate](const auto& record)
                                       { return record.candidate.resource == candidate.resource; });
    if (existing == m_retiring.end())
      m_retiring.push_back({candidate, true});
  }

  [[nodiscard]] bool CanReuseActive(const GuiCompositePreparationRequest& request) const
  {
    return m_active &&
           HasReusableGuiCompositePhysicalResource(*m_active, m_activePhysicalResourceAvailable,
                                                  request);
  }

  [[nodiscard]] GuiCompositeParticipantState StateAfterPendingRemoval() const
  {
    return m_active ? GuiCompositeParticipantState::ACTIVE
                    : m_retiring.empty() ? GuiCompositeParticipantState::ABSENT
                                         : GuiCompositeParticipantState::RETIRING;
  }

  GuiCompositeParticipantState m_state{GuiCompositeParticipantState::ABSENT};
  std::optional<GuiCompositePreparationRequest> m_preparing;
  std::optional<GuiCompositeParticipantCandidate> m_ready;
  std::optional<GuiCompositePromotionLease> m_lease;
  std::optional<GuiCompositePreparationRequest> m_requalifying;
  std::optional<GuiCompositeParticipantCandidate> m_active;
  std::vector<GuiCompositeRetirementRecord> m_retiring;
  bool m_activePhysicalResourceAvailable{false};
  std::optional<GuiCompositeTargetUse> m_consumerUse;
};

} // namespace KODI::VIDEO

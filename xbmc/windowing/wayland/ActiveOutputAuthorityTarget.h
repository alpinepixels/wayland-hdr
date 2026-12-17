/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoOutputImageDescriptionPreparation.h"
#include "cores/VideoPlayer/VideoGuiCompositeParticipant.h"

#include "ActivationMailboxAuthorityTarget.h"
#include "ImageDescriptionPreparation.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandAuthoritativeActiveOutputState
{
  IMAGE_DESCRIPTION_ACTIVE,
  SDR_UNSET_ACTIVE,
};

enum class WaylandAuthoritativeActiveOutputIdentityKind
{
  IMAGE_DESCRIPTION,
  SDR_UNSET,
};

struct WaylandAuthoritativeImageDescriptionIdentity
{
  uint64_t imageDescriptionMailboxRequestGeneration{0};
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return imageDescriptionMailboxRequestGeneration != 0 && preparedResourceGeneration != 0;
  }
};

struct WaylandAuthoritativeActiveOutputIdentity
{
  WaylandAuthoritativeActiveOutputIdentityKind kind{
      WaylandAuthoritativeActiveOutputIdentityKind::IMAGE_DESCRIPTION};
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  std::optional<WaylandAuthoritativeImageDescriptionIdentity> imageDescription;

  [[nodiscard]] bool IsValid() const
  {
    if (surfaceMailboxRequestGeneration == 0 || surfaceLifetimeToken == 0 ||
        outputLifetimeGeneration == 0 || bindingGeneration == 0 || !authorization.IsValid())
      return false;

    if (kind == WaylandAuthoritativeActiveOutputIdentityKind::IMAGE_DESCRIPTION)
      return imageDescription && imageDescription->IsValid();

    return kind == WaylandAuthoritativeActiveOutputIdentityKind::SDR_UNSET && !imageDescription;
  }

  [[nodiscard]] bool IsImageDescription() const
  {
    return kind == WaylandAuthoritativeActiveOutputIdentityKind::IMAGE_DESCRIPTION &&
           imageDescription && imageDescription->IsValid();
  }

  [[nodiscard]] bool IsSdrUnset() const
  {
    return kind == WaylandAuthoritativeActiveOutputIdentityKind::SDR_UNSET && !imageDescription &&
           IsValid();
  }

  [[nodiscard]] uint64_t GetPreparedResourceGeneration() const
  {
    return imageDescription ? imageDescription->preparedResourceGeneration : 0;
  }
};

[[nodiscard]] inline WaylandAuthoritativeActiveOutputIdentity
MakeWaylandAuthoritativeActiveOutputIdentity(
    const WaylandActivationReceiverQualification& qualification)
{
  return {WaylandAuthoritativeActiveOutputIdentityKind::IMAGE_DESCRIPTION,
          qualification.surfaceMailboxRequestGeneration,
          qualification.surfaceLifetimeToken,
          qualification.outputLifetimeGeneration,
          qualification.bindingGeneration,
          qualification.authorization,
          WaylandAuthoritativeImageDescriptionIdentity{
              qualification.imageDescriptionMailboxRequestGeneration,
              qualification.preparedResourceGeneration}};
}

struct WaylandSdrUnsetOutputQualification
{
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  bool revoked{false};

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailboxRequestGeneration != 0 && surfaceLifetimeToken != 0 &&
           outputLifetimeGeneration != 0 && bindingGeneration != 0 && surfaceIdentity.IsValid() &&
           drawable.IsValid() && authorization.IsValid();
  }
};

[[nodiscard]] inline WaylandAuthoritativeActiveOutputIdentity
MakeWaylandAuthoritativeSdrUnsetOutputIdentity(const WaylandSdrUnsetOutputQualification& qualification)
{
  return {WaylandAuthoritativeActiveOutputIdentityKind::SDR_UNSET,
          qualification.surfaceMailboxRequestGeneration,
          qualification.surfaceLifetimeToken,
          qualification.outputLifetimeGeneration,
          qualification.bindingGeneration,
          qualification.authorization,
          std::nullopt};
}

[[nodiscard]] inline bool SameWaylandAuthoritativeActiveOutputIdentity(
    const WaylandAuthoritativeActiveOutputIdentity& left,
    const WaylandAuthoritativeActiveOutputIdentity& right)
{
  const bool sameImageDescription =
      left.imageDescription.has_value() == right.imageDescription.has_value() &&
      (!left.imageDescription ||
       (left.imageDescription->imageDescriptionMailboxRequestGeneration ==
            right.imageDescription->imageDescriptionMailboxRequestGeneration &&
        left.imageDescription->preparedResourceGeneration ==
            right.imageDescription->preparedResourceGeneration));
  return left.kind == right.kind &&
         left.surfaceMailboxRequestGeneration == right.surfaceMailboxRequestGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputLifetimeGeneration == right.outputLifetimeGeneration &&
         left.bindingGeneration == right.bindingGeneration &&
         sameImageDescription &&
         SameActivationAuthorization(left.authorization, right.authorization);
}

// Physical surface representation that realized a committed SDR authority. SDR authority is
// logical; a Vulkan runtime may realize it either with an unset surface description
// (conventional nonlinear SDR storage) or with its exact runtime-owned linear BT.709 SDR image
// description (FP16 extended-linear storage). Storage format alone never implies either.
enum class WaylandSdrSurfaceRepresentation
{
  UNSET,
  ATTACHED_LINEAR_SDR_DESCRIPTION,
};

// Existing authority that settles an exact SDR presentation binding.
enum class WaylandSdrPresentationSettlementOwner
{
  // ColorManager's reserved SDR authority transition (lease, mutation ticket, commit).
  OUTPUT_AUTHORITY_TRANSITION,
  // A Vulkan runtime successor removing a description committed by its runtime predecessor
  // while the logical SDR authority is unchanged. Settled only by the Vulkan surface
  // description activation authority; it never commits output-authority state.
  RUNTIME_DESCRIPTION_UNSET,
};

// Owner-sourced proof of an SDR unset that actually completed. This is never
// constructed by the logical-model commit or by the Media Info observer.
struct WaylandSdrCommittedPhysicalCompletion
{
  // UNSET unless the exact presented Vulkan binding committed an attached linear SDR
  // description. Restoration must never reproduce a linear representation with an unset.
  WaylandSdrSurfaceRepresentation surfaceRepresentation{WaylandSdrSurfaceRepresentation::UNSET};
  uint64_t ticketId{0};
  WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::INVALID};
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> presentedTarget;

  [[nodiscard]] bool IsValid() const
  {
    return ticketId != 0 &&
           outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS &&
           surfaceMailboxRequestGeneration != 0 && surfaceLifetimeToken != 0 &&
           outputLifetimeGeneration != 0 && bindingGeneration != 0 &&
           surface.IsValid() && drawable.IsValid() &&
           (!presentedTarget ||
            (presentedTarget->IsValid() &&
             presentedTarget->targetIdentity.surface == surface &&
             presentedTarget->targetIdentity.drawable == drawable &&
             presentedTarget->targetIdentity.output.surfaceEncoding ==
                 KODI::VIDEO::OutputSurfaceEncoding::SDR));
  }
};

struct WaylandAuthoritativeActiveOutputSnapshot
{
  WaylandAuthoritativeActiveOutputIdentity identity;
  WaylandAuthoritativeActiveOutputState state{
      WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
  // Observed only from the coordinator-owned active physical resource (or a
  // committed SDR unset), never copied from the requested output policy.
  std::optional<KODI::VIDEO::OutputSurfaceEncoding> committedEncoding{};
  // Present only when CommitSdrTransition installed this physical SDR state.
  // Replaced or revoked atomically with m_current, not separately cached.
  std::optional<WaylandSdrCommittedPhysicalCompletion> sdrPhysicalCompletion{};

  [[nodiscard]] bool IsValid() const
  {
    return identity.IsValid() &&
           ((state == WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE &&
             identity.IsImageDescription()) ||
            (state == WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE &&
             identity.IsSdrUnset()));
  }
};

enum class WaylandActiveOutputCommitStatus
{
  INSTALLED,
  REPLACED,
  DUPLICATE,
  NOT_AUTHORITATIVE,
  PHYSICAL_TRANSITION_REQUIRED,
  STALE,
  INVALID,
};

struct WaylandActiveOutputPromotionLease
{
  WaylandAuthoritativeActiveOutputIdentity identity;

  [[nodiscard]] bool IsValid() const { return identity.IsValid(); }
};

enum class WaylandActiveOutputPromotionQualificationStatus
{
  QUALIFIED,
  INVALID,
  STALE,
  CLOSED,
};

struct WaylandActiveOutputPromotionQualificationResult
{
  WaylandActiveOutputPromotionQualificationStatus status{
      WaylandActiveOutputPromotionQualificationStatus::INVALID};
  std::optional<WaylandActivationReceiverQualification> qualification;

  [[nodiscard]] bool IsQualified() const
  {
    return status == WaylandActiveOutputPromotionQualificationStatus::QUALIFIED &&
           qualification && qualification->IsValid();
  }
};

struct WaylandActiveOutputRestorationObligation
{
  WaylandAuthoritativeActiveOutputIdentity priorActive;
  WaylandAuthoritativeActiveOutputIdentity physicalCandidate;

  [[nodiscard]] bool IsValid() const
  {
    return priorActive.IsValid() && physicalCandidate.IsValid();
  }
};

struct WaylandOutputMutationQualification
{
  WaylandActivationMutationOperation operation{
      WaylandActivationMutationOperation::CANDIDATE_ACTIVATION};
  WaylandAuthoritativeActiveOutputIdentity activeIdentity;

  [[nodiscard]] bool IsValid() const
  {
    if (!activeIdentity.IsValid())
      return false;
    if (operation == WaylandActivationMutationOperation::CANDIDATE_ACTIVATION ||
        operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION)
      return activeIdentity.IsImageDescription();
    return operation == WaylandActivationMutationOperation::SDR_UNSET_RESTORATION &&
           activeIdentity.IsSdrUnset();
  }
};

[[nodiscard]] inline bool SameWaylandOutputMutationQualification(
    const WaylandOutputMutationQualification& left,
    const WaylandOutputMutationQualification& right)
{
  return left.operation == right.operation &&
         SameWaylandAuthoritativeActiveOutputIdentity(left.activeIdentity, right.activeIdentity);
}

struct WaylandActiveOutputRestorationLease
{
  WaylandOutputMutationQualification qualification;
  WaylandActiveOutputRestorationObligation obligation;

  [[nodiscard]] bool IsValid() const
  {
    return qualification.IsValid() && obligation.IsValid() &&
           SameWaylandAuthoritativeActiveOutputIdentity(qualification.activeIdentity,
                                                        obligation.priorActive);
  }
};

enum class WaylandActiveOutputRestorationClaimStatus
{
  CLAIMED,
  DUPLICATE,
  STALE,
  CLOSED,
  INVALID,
};

enum class WaylandActiveOutputPromotionStatus
{
  RESERVED,
  PUBLISHED,
  COMMITTED,
  STALE,
  CLOSED,
  NOT_AUTHORITATIVE,
  INVALID,
};

struct WaylandActiveOutputPromotionCommitResult
{
  WaylandActiveOutputPromotionStatus status{WaylandActiveOutputPromotionStatus::INVALID};
  bool retirementAttemptRequired{false};
};

struct WaylandActiveOutputRevocationWork
{
  bool logicalAuthorityRevoked{false};
  bool retirementAttemptRequired{false};
};

struct WaylandActiveOutputPromotionAbortResult
{
  bool cancelled{false};
  bool retirementAttemptRequired{false};
};

// A logical successor may retain the coordinator-owned LKG only when the immutable preparation
// facts remain F-01 equivalent. This is deliberately distinct from promotion: it never takes a
// preparation handle, invokes a native edge, or changes physical ownership.
enum class WaylandActiveOutputEquivalentSuccessorStatus
{
  REQUALIFIED,
  NOT_EQUIVALENT,
  STALE,
  CLOSED,
  INVALID,
};

struct WaylandReadyPhysicalPreparation
{
  KODI::VIDEO::OutputImageDescriptionPreparationCommand preparation;
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return preparation.IsValid() && preparedResourceGeneration != 0;
  }
};

struct WaylandActiveOutputCleanupObservation
{
  enum class TransactionRole
  {
    ACTIVE_LKG_REVOCATION,
    SECONDARY_RETIREMENT,
  };

  TransactionRole role{TransactionRole::SECONDARY_RETIREMENT};
  WaylandAuthoritativeActiveOutputIdentity identity;
  uint64_t preparedResourceGeneration{0};
  std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion;
};

enum class WaylandPendingOutputSuccessorKind
{
  HDR_IMAGE_DESCRIPTION,
  SDR_UNSET,
  UNSUPPORTED,
};

enum class WaylandPendingOutputSuccessorStatus
{
  ACCEPTED,
  DUPLICATE,
  STALE,
  CLOSED,
  INVALID,
};

enum class WaylandSdrTransitionPredecessorKind
{
  HDR_ACTIVE,
  SDR_ACTIVE,
  ABSENT,
};

struct WaylandSdrTransitionPredecessor
{
  WaylandSdrTransitionPredecessorKind kind{WaylandSdrTransitionPredecessorKind::ABSENT};
  std::optional<WaylandAuthoritativeActiveOutputIdentity> activeIdentity;

  [[nodiscard]] bool IsValid() const
  {
    switch (kind)
    {
      case WaylandSdrTransitionPredecessorKind::HDR_ACTIVE:
        return activeIdentity && activeIdentity->IsImageDescription();
      case WaylandSdrTransitionPredecessorKind::SDR_ACTIVE:
        return activeIdentity && activeIdentity->IsSdrUnset();
      case WaylandSdrTransitionPredecessorKind::ABSENT:
        return !activeIdentity;
    }
    return false;
  }
};

[[nodiscard]] inline bool SameWaylandSdrTransitionPredecessor(
    const WaylandSdrTransitionPredecessor& left,
    const WaylandSdrTransitionPredecessor& right)
{
  return left.kind == right.kind &&
         left.activeIdentity.has_value() == right.activeIdentity.has_value() &&
         (!left.activeIdentity ||
          SameWaylandAuthoritativeActiveOutputIdentity(*left.activeIdentity, *right.activeIdentity));
}

struct WaylandSdrTransitionQualification
{
  KODI::VIDEO::CurrentOutputAuthorizationCommand command;
  WaylandSdrUnsetOutputQualification desired;
  WaylandSdrTransitionPredecessor predecessor;

  [[nodiscard]] bool IsValid() const
  {
    return command.IsTransportValid() &&
           command.policy.desiredOutput.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
           desired.IsValid() && !desired.revoked && predecessor.IsValid() &&
           SameActivationAuthorization(command.authorization, desired.authorization);
  }
};

// Exact Vulkan presentation that may settle a reserved SDR unset. This binds the existing
// coordinator lease to the candidate runtime, logical presentation target, WSI image and the
// wp_presentation feedback request created for that submission.
struct WaylandSdrPresentationBinding
{
  uint64_t feedbackId{0};
  PresentationSurfaceIdentity surface;
  KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{0};
  KODI::VIDEO::PresentationTargetGeneration targetGeneration;
  KODI::VIDEO::PresentationTargetIdentity targetIdentity;
  uint64_t swapchainGeneration{0};
  uint64_t imageGeneration{0};
  // Physical representation carried by this exact submission and the authority that settles
  // it. Defaults preserve the conventional ColorManager-reserved unset.
  WaylandSdrSurfaceRepresentation surfaceRepresentation{WaylandSdrSurfaceRepresentation::UNSET};
  WaylandSdrPresentationSettlementOwner settlementOwner{
      WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION};

  [[nodiscard]] bool IsValid() const
  {
    return feedbackId != 0 && surface.IsValid() && runtimeOwner.value != 0 &&
           runtimeGeneration != 0 && targetGeneration.IsValid() && targetIdentity.IsValid() &&
           targetIdentity.surface == surface && swapchainGeneration != 0 &&
           imageGeneration != 0 &&
           (settlementOwner != WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET ||
            surfaceRepresentation == WaylandSdrSurfaceRepresentation::UNSET);
  }
  friend bool operator==(const WaylandSdrPresentationBinding&,
                         const WaylandSdrPresentationBinding&) = default;
};

[[nodiscard]] inline bool SameWaylandSdrTransitionQualification(
    const WaylandSdrTransitionQualification& left,
    const WaylandSdrTransitionQualification& right)
{
  const auto sameCommand =
      left.command.mailboxGeneration == right.command.mailboxGeneration &&
      left.command.qualificationGeneration == right.command.qualificationGeneration &&
      SameActivationAuthorization(left.command.authorization, right.command.authorization) &&
      left.command.policy.desiredOutput.encoding == right.command.policy.desiredOutput.encoding &&
      left.command.policy.desiredOutput.mode == right.command.policy.desiredOutput.mode &&
      left.command.policy.rendererGeneration == right.command.policy.rendererGeneration &&
      left.command.policy.displayGeneration == right.command.policy.displayGeneration &&
      left.command.policy.settingsGeneration == right.command.policy.settingsGeneration &&
      left.command.preparation.has_value() == right.command.preparation.has_value();
  const auto sameDesired =
      left.desired.surfaceMailboxRequestGeneration == right.desired.surfaceMailboxRequestGeneration &&
      left.desired.surfaceLifetimeToken == right.desired.surfaceLifetimeToken &&
      left.desired.outputLifetimeGeneration == right.desired.outputLifetimeGeneration &&
      left.desired.bindingGeneration == right.desired.bindingGeneration &&
      left.desired.surfaceIdentity == right.desired.surfaceIdentity &&
      left.desired.drawable == right.desired.drawable &&
      SameActivationAuthorization(left.desired.authorization, right.desired.authorization);
  return sameCommand && sameDesired &&
         SameWaylandSdrTransitionPredecessor(left.predecessor, right.predecessor);
}

struct WaylandSdrTransitionLease
{
  WaylandSdrTransitionQualification qualification;

  [[nodiscard]] bool IsValid() const { return qualification.IsValid(); }
};

enum class WaylandSdrTransitionReservationStatus
{
  RESERVED,
  DUPLICATE,
  STALE,
  CLOSED,
  INVALID,
};

struct WaylandSdrTransitionPhysicalCompletionEvidence
{
  uint64_t ticketId{0};
  WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::INVALID};

  [[nodiscard]] bool IsValid() const
  {
    return ticketId != 0 &&
           (outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS ||
            outcome == WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
  }
};

enum class WaylandSdrTransitionCommitStatus
{
  COMMITTED,
  DIVERGED,
  STALE,
  CLOSED,
  INVALID,
};

struct WaylandSdrTransitionCommitResult
{
  WaylandSdrTransitionCommitStatus status{WaylandSdrTransitionCommitStatus::INVALID};
  bool retirementAttemptRequired{false};
};

struct WaylandPendingOutputSuccessor
{
  KODI::VIDEO::CurrentOutputAuthorizationCommand command;
  WaylandPendingOutputSuccessorKind kind{WaylandPendingOutputSuccessorKind::UNSUPPORTED};

  [[nodiscard]] bool IsValid() const { return command.IsTransportValid(); }
};

enum class WaylandOutputPhysicalDivergenceKind
{
  SDR_UNSET_SUPERSEDED,
};

struct WaylandOutputSupersessionDivergence
{
  WaylandOutputPhysicalDivergenceKind kind{
      WaylandOutputPhysicalDivergenceKind::SDR_UNSET_SUPERSEDED};
  WaylandAuthoritativeActiveOutputIdentity priorActive;
  std::optional<WaylandSdrTransitionQualification> attemptedSdrTransition;
  std::optional<WaylandSdrTransitionPhysicalCompletionEvidence> physicalCompletion;
  // A transition may start from HDR, SDR, or ABSENT. Keep that tagged predecessor alongside the
  // physical fact rather than fabricating an HDR identity for the latter two cases. Legacy
  // model-only divergence records leave this empty and retain their HDR-only priorActive form.
  std::optional<WaylandSdrTransitionPredecessor> transitionPredecessor;

  [[nodiscard]] bool IsValid() const
  {
    if (!attemptedSdrTransition && !physicalCompletion && !transitionPredecessor)
      return priorActive.IsImageDescription();
    if (!attemptedSdrTransition || !physicalCompletion || !transitionPredecessor ||
        !attemptedSdrTransition->IsValid() || !physicalCompletion->IsValid() ||
        !SameWaylandSdrTransitionPredecessor(attemptedSdrTransition->predecessor,
                                              *transitionPredecessor))
    {
      return false;
    }

    if (transitionPredecessor->kind == WaylandSdrTransitionPredecessorKind::ABSENT)
      return !priorActive.IsValid() && !transitionPredecessor->activeIdentity;

    return transitionPredecessor->activeIdentity && priorActive.IsValid() &&
           SameWaylandAuthoritativeActiveOutputIdentity(*transitionPredecessor->activeIdentity,
                                                        priorActive);
  }
};

[[nodiscard]] inline WaylandPendingOutputSuccessorKind ClassifyWaylandPendingOutputSuccessor(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  if (!command.IsTransportValid())
    return WaylandPendingOutputSuccessorKind::UNSUPPORTED;

  switch (command.policy.desiredOutput.encoding)
  {
    case KODI::VIDEO::OutputEncoding::PQ_BT2020:
    case KODI::VIDEO::OutputEncoding::HLG_BT2020:
      return WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION;
    case KODI::VIDEO::OutputEncoding::SDR_BT709:
      return WaylandPendingOutputSuccessorKind::SDR_UNSET;
    case KODI::VIDEO::OutputEncoding::NATIVE_DOLBY_VISION:
    case KODI::VIDEO::OutputEncoding::INVALID:
      return WaylandPendingOutputSuccessorKind::UNSUPPORTED;
  }
  return WaylandPendingOutputSuccessorKind::UNSUPPORTED;
}

// The sole linearization owner for an active Wayland output. It deliberately contains logical
// authority and physical retained ownership in one state record, while preparation ownership
// remains in CWaylandImageDescriptionPreparationOwner.
class CWaylandActiveOutputTransactionCoordinator
{
public:
  void SetCleanupOwnerIdentity(uint64_t ownerIdentity)
  {
    std::scoped_lock lock(m_mutex);
    if (!m_closed)
      m_cleanupOwnerIdentity = ownerIdentity;
  }

  [[nodiscard]] uint64_t GetCleanupOwnerIdentity() const
  {
    std::scoped_lock lock(m_mutex);
    return m_cleanupOwnerIdentity;
  }
  [[nodiscard]] bool QualifyCandidate(const WaylandActivationReceiverQualification& qualification,
                                      WaylandActivationReceiverStatus receiverStatus,
                                      uint64_t preparationTransitionGeneration = 0,
                                      uint64_t preparationMailboxGeneration = 0)
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || receiverStatus != WaylandActivationReceiverStatus::READY ||
        !qualification.IsValid() || qualification.revoked ||
        (m_supersessionDivergence &&
         (preparationTransitionGeneration == 0 || preparationMailboxGeneration == 0 ||
          !IsDesignatedHdrConvergenceCandidateLocked(
              MakeWaylandAuthoritativeActiveOutputIdentity(qualification),
              preparationTransitionGeneration, preparationMailboxGeneration))))
    {
      m_eligibleCandidate.reset();
      return false;
    }
    m_eligibleCandidate = MakeWaylandAuthoritativeActiveOutputIdentity(qualification);
    return true;
  }

  // READY routing records the immutable F-01 descriptor beside the resource generation before
  // attachment. CommitPromotion moves this record into coordinator-owned active state together
  // with the promoted physical handle.
  [[nodiscard]] bool RecordReadyPhysicalPreparation(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& preparation,
      uint64_t preparedResourceGeneration)
  {
    if (!preparation.IsValid() || preparedResourceGeneration == 0)
      return false;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return false;
    m_readyPhysicalPreparation = {preparation, preparedResourceGeneration};
    return true;
  }

  // Preflight only. It has no external effect and is repeated by the committing operation after
  // mailbox authority is freshly sampled.
  [[nodiscard]] WaylandActiveOutputEquivalentSuccessorStatus
  ValidateEquivalentActiveSuccessor(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& successor) const
  {
    std::scoped_lock lock(m_mutex);
    return EvaluateEquivalentActiveSuccessorLocked(successor);
  }

  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot> GetSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    if (!m_current)
      return std::nullopt;

    auto observation = *m_current;
    // Never trust externally submitted logical-model snapshot encoding.
    // The physical coordinator alone determines reportable colour output.
    observation.committedEncoding.reset();
    if (!observation.IsValid())
      return observation;
    if (observation.identity.IsSdrUnset())
    {
      const auto& proof = observation.sdrPhysicalCompletion;
      const auto& id = observation.identity;
      if (proof && proof->IsValid() &&
          proof->surfaceMailboxRequestGeneration == id.surfaceMailboxRequestGeneration &&
          proof->surfaceLifetimeToken == id.surfaceLifetimeToken &&
          proof->outputLifetimeGeneration == id.outputLifetimeGeneration &&
          proof->bindingGeneration == id.bindingGeneration)
        observation.committedEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
    }
    else if (observation.identity.IsImageDescription() && m_activePhysical &&
             m_activePhysicalPreparation &&
             m_activePhysical->GetPreparedResourceGeneration() ==
                 observation.identity.GetPreparedResourceGeneration())
    {
      // The immutable preparation was transferred alongside this exact
      // physical handle on authoritative commit. Equivalent successors retain
      // the same handle and physical description, not a new requested policy.
      observation.committedEncoding = m_activePhysicalPreparation->parameters.encoding;
    }
    return observation;
  }

  // The coordinator is the sole production output owner. This platform-neutral
  // participant stores only immutable GUI contract/resource authority; Wayland
  // adds the exact surface/image promotion qualification before a GUI lease can
  // be committed. No backend object or native operation is represented here.
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus RequestGuiCandidate(
      const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
    if (!request.IsValid() || !m_pendingOutputSuccessor ||
        !SameActivationAuthorization(request.authorization,
                                     m_pendingOutputSuccessor->command.authorization))
    {
      return KODI::VIDEO::GuiCompositeParticipantStatus::STALE;
    }
    return m_guiParticipant.Request(request);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus ReportGuiCandidatePreparation(
      const KODI::VIDEO::GuiCompositePreparationRequest& request,
      KODI::VIDEO::GuiCompositeBackendPreparationResult result,
      std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> resource = std::nullopt)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
                    : m_guiParticipant.ReportPreparation(request, result, resource);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus QualifyGuiPromotion(
      const WaylandActiveOutputPromotionLease& outputLease,
      const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate,
      KODI::VIDEO::GuiCompositePromotionLease& guiLease)
  {
    if (!outputLease.IsValid() || !candidate.IsValid() ||
        !SameActivationAuthorization(candidate.request.authorization, outputLease.identity.authorization))
    {
      return KODI::VIDEO::GuiCompositeParticipantStatus::INVALID;
    }
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_promotionLease ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, outputLease.identity))
    {
      return KODI::VIDEO::GuiCompositeParticipantStatus::STALE;
    }
    return m_guiParticipant.QualifyPromotion(candidate, outputLease.identity.authorization, guiLease);
  }

  // The owner-thread activation path must decide whether a modern GUI request
  // has a genuine READY backend resource before it reaches native mutation.
  // A PREPARING request is deliberately not a substitute for readiness.
  [[nodiscard]] bool CanBeginImagePromotionWithGui(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization) const
  {
    std::scoped_lock lock(m_mutex);
    return !m_closed && !m_guiParticipant.RequiresReadyCandidate(authorization);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus QualifyReadyGuiPromotion(
      const WaylandActiveOutputPromotionLease& outputLease,
      KODI::VIDEO::GuiCompositePromotionLease& guiLease)
  {
    if (!outputLease.IsValid())
      return KODI::VIDEO::GuiCompositeParticipantStatus::INVALID;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_promotionLease ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, outputLease.identity))
    {
      return KODI::VIDEO::GuiCompositeParticipantStatus::STALE;
    }
    const auto ready = m_guiParticipant.GetReadyCandidate();
    if (!ready || !SameActivationAuthorization(ready->request.authorization,
                                                outputLease.identity.authorization))
    {
      return KODI::VIDEO::GuiCompositeParticipantStatus::STALE;
    }
    return m_guiParticipant.QualifyPromotion(*ready, outputLease.identity.authorization, guiLease);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  AdoptPresentedNativeGuiReplacement(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& successor,
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      bool publish)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed
               ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
               : m_guiParticipant.AdoptPresentedNativeReplacement(
                     successor, predecessor, predecessorTarget, publish);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  WithdrawPresentedNativeGuiPredecessor(
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      const KODI::VIDEO::PresentationTargetUseCorrelation& successorTarget,
      bool publish)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed
               ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
               : m_guiParticipant.WithdrawPresentedNativePredecessor(
                     predecessor, predecessorTarget, successorTarget, publish);
  }

  [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GetGuiParticipantSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    if (!m_guiParticipant.HasLiveState())
      return std::nullopt;
    return m_guiParticipant.GetSnapshot();
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus BeginGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
                    : m_guiParticipant.BeginConsumerUse(resource, target);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus EndGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target)
  {
    std::scoped_lock lock(m_mutex);
    return m_guiParticipant.EndConsumerUse(resource, target);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus CompleteGuiRetirement(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      KODI::VIDEO::GuiCompositeRetirementCompletion completion)
  {
    std::scoped_lock lock(m_mutex);
    return m_guiParticipant.CompleteRetirement(resource, completion);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus MarkActiveGuiPhysicalUnavailable(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
                    : m_guiParticipant.MarkActivePhysicalUnavailable(resource);
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus RevokeGuiCandidate(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate)
  {
    std::scoped_lock lock(m_mutex);
    return m_closed ? KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED
                    : m_guiParticipant.RevokeCandidate(candidate);
  }

  // This records only the latest immutable command published by RenderManager's existing
  // current-output mailbox. It does not grant native mutation or replace active authority.
  [[nodiscard]] WaylandPendingOutputSuccessorStatus ValidatePendingOutputSuccessor(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
  {
    if (!command.IsTransportValid() ||
        ClassifyWaylandPendingOutputSuccessor(command) == WaylandPendingOutputSuccessorKind::UNSUPPORTED)
    {
      return WaylandPendingOutputSuccessorStatus::INVALID;
    }

    std::scoped_lock lock(m_mutex);
    return EvaluatePendingOutputSuccessorLocked(command);
  }

  [[nodiscard]] WaylandPendingOutputSuccessorStatus SubmitPendingOutputSuccessor(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      bool requireGuiParticipant = false)
  {
    if (!command.IsTransportValid())
      return WaylandPendingOutputSuccessorStatus::INVALID;

    if (requireGuiParticipant &&
        (!command.guiPreparation || !command.guiPreparation->IsValid() ||
         !SameActivationAuthorization(command.guiPreparation->authorization, command.authorization)))
    {
      return WaylandPendingOutputSuccessorStatus::INVALID;
    }

    const auto kind = ClassifyWaylandPendingOutputSuccessor(command);
    if (kind == WaylandPendingOutputSuccessorKind::UNSUPPORTED)
      return WaylandPendingOutputSuccessorStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    const auto status = EvaluatePendingOutputSuccessorLocked(command);
    if (status != WaylandPendingOutputSuccessorStatus::ACCEPTED)
      return status;

    // A modern GUI request is part of this exact successor admission, not a
    // second handoff after the command becomes visible to owner-thread
    // activation. Validate the participant transition on a local copy before
    // changing the authoritative transaction so a rejected GUI request cannot
    // leave a half-admitted output command behind.
    std::optional<KODI::VIDEO::GuiCompositeParticipant> nextGuiParticipant;
    if (requireGuiParticipant)
    {
      nextGuiParticipant = m_guiParticipant;
      auto guiStatus = nextGuiParticipant->Request(*command.guiPreparation);
      if (guiStatus == KODI::VIDEO::GuiCompositeParticipantStatus::STALE)
      {
        // Only a physically incompatible successor revokes B. Equivalent
        // frame/output authority requalifies B's existing backend bundle.
        nextGuiParticipant->InvalidateForNewerOutput(command.authorization);
        guiStatus = nextGuiParticipant->Request(*command.guiPreparation);
      }
      if (guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::ACCEPTED &&
          guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE &&
          guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::REQUALIFIED)
      {
        return WaylandPendingOutputSuccessorStatus::INVALID;
      }
    }

    // A newer current-output command never revokes the active resource, but it does invalidate
    // any pre-promotion candidate qualification. This makes the existing candidate identity
    // fail at the native edge/commit if C is replaced by D, including the case where D retains
    // C's presentation authorization but advances only command ordering.
    m_eligibleCandidate.reset();
    if (nextGuiParticipant)
      m_guiParticipant = std::move(*nextGuiParticipant);
    else
      m_guiParticipant.InvalidateForNewerOutput(command.authorization);
    m_pendingOutputSuccessor = WaylandPendingOutputSuccessor{command, kind};
    return WaylandPendingOutputSuccessorStatus::ACCEPTED;
  }

  [[nodiscard]] std::optional<WaylandPendingOutputSuccessor> GetPendingOutputSuccessor() const
  {
    std::scoped_lock lock(m_mutex);
    return m_pendingOutputSuccessor;
  }

  [[nodiscard]] WaylandSdrTransitionReservationStatus ReserveSdrTransition(
      const WaylandSdrTransitionQualification& qualification, WaylandSdrTransitionLease& lease)
  {
    if (!qualification.IsValid())
      return WaylandSdrTransitionReservationStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return WaylandSdrTransitionReservationStatus::CLOSED;
    if (m_sdrTransition)
    {
      return SameWaylandSdrTransitionQualification(m_sdrTransition->qualification, qualification)
                 ? WaylandSdrTransitionReservationStatus::DUPLICATE
                 : WaylandSdrTransitionReservationStatus::STALE;
    }
    if (!m_supersessionDivergence &&
        qualification.predecessor.kind == WaylandSdrTransitionPredecessorKind::SDR_ACTIVE &&
        m_current && SameWaylandAuthoritativeActiveOutputIdentity(
                         m_current->identity,
                         MakeWaylandAuthoritativeSdrUnsetOutputIdentity(qualification.desired)))
    {
      return WaylandSdrTransitionReservationStatus::DUPLICATE;
    }
    if (m_promotionLease || m_provisional || m_restorationObligation ||
        HasUnresolvedRetirementLocked() ||
        !MatchesPendingOutputSuccessorLocked(qualification.command) ||
        !MatchesSdrTransitionPredecessorLocked(qualification.predecessor))
    {
      return WaylandSdrTransitionReservationStatus::STALE;
    }

    // Slice C grants the existing SDR machinery one narrow forward-only exception: the exact
    // current SDR successor, with the divergence's immutable predecessor. The original B record
    // remains evidence; this lease is always a fresh C transaction.
    if (m_supersessionDivergence &&
        (!IsExactConvergenceSuccessorLocked(
             qualification.command, WaylandPendingOutputSuccessorKind::SDR_UNSET) ||
         !m_supersessionDivergence->transitionPredecessor ||
         !SameWaylandSdrTransitionPredecessor(
             *m_supersessionDivergence->transitionPredecessor, qualification.predecessor)))
      return WaylandSdrTransitionReservationStatus::STALE;

    // Bind the lease to the immutable command copy the coordinator accepted, never to a
    // semantically similar caller copy that happens to carry the same transport ordering.
    auto acceptedQualification = qualification;
    acceptedQualification.command = m_pendingOutputSuccessor->command;
    lease = {std::move(acceptedQualification)};
    m_sdrTransition = lease;
    return WaylandSdrTransitionReservationStatus::RESERVED;
  }

  [[nodiscard]] bool ValidateSdrTransitionLease(
      const WaylandSdrTransitionLease& lease,
      const WaylandSdrTransitionQualification& currentQualification) const
  {
    if (!lease.IsValid() || !currentQualification.IsValid() ||
        !SameWaylandSdrTransitionQualification(lease.qualification, currentQualification))
      return false;

    std::scoped_lock lock(m_mutex);
    return !m_closed && m_sdrTransition &&
           SameWaylandSdrTransitionQualification(m_sdrTransition->qualification,
                                                  lease.qualification) &&
           MatchesPendingOutputSuccessorLocked(lease.qualification.command) &&
           MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor) &&
           !m_promotionLease && !m_provisional && !m_restorationObligation &&
           !HasUnresolvedRetirementLocked() &&
           (!m_supersessionDivergence ||
            (IsExactConvergenceSuccessorLocked(
                 lease.qualification.command, WaylandPendingOutputSuccessorKind::SDR_UNSET) &&
             m_supersessionDivergence->transitionPredecessor &&
             SameWaylandSdrTransitionPredecessor(
                 *m_supersessionDivergence->transitionPredecessor,
                 lease.qualification.predecessor)));
  }

  [[nodiscard]] bool ReleaseSdrTransitionLease(const WaylandSdrTransitionLease& lease)
  {
    std::scoped_lock lock(m_mutex);
    if (!lease.IsValid() || !m_sdrTransition ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification, lease.qualification))
      return false;
    m_sdrTransition.reset();
    m_sdrTransitionTicketId.reset();
    m_sdrPresentationBinding.reset();
    return true;
  }

  // The ticket ID is owned by the existing tracker. Retaining it here only binds physical
  // completion evidence to this exact coordinator lease; it is not a second ticket/lease domain.
  [[nodiscard]] bool BindSdrTransitionTicket(const WaylandSdrTransitionLease& lease,
                                              uint64_t ticketId)
  {
    if (!lease.IsValid() || ticketId == 0)
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_sdrTransition ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification, lease.qualification))
    {
      return false;
    }
    if (m_sdrTransitionTicketId)
      return *m_sdrTransitionTicketId == ticketId;
    m_sdrTransitionTicketId = ticketId;
    return true;
  }

  [[nodiscard]] bool BindSdrTransitionPresentation(
      const WaylandSdrTransitionLease& lease,
      const WaylandSdrTransitionQualification& currentQualification,
      const WaylandSdrPresentationBinding& binding)
  {
    // A runtime-only description unset is not an output-authority settlement witness.
    if (!binding.IsValid() ||
        binding.settlementOwner !=
            WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION ||
        !ValidateSdrTransitionLease(lease, currentQualification))
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_sdrTransition ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification,
                                               lease.qualification))
      return false;
    if (m_sdrPresentationBinding)
      return *m_sdrPresentationBinding == binding;
    m_sdrPresentationBinding = binding;
    return true;
  }

  // An issued mutation remains a physical obligation after its logical
  // command is superseded. This binds only its settlement witness; it
  // neither requalifies the old command nor admits a new native mutation.
  // The caller must establish that the exact mutation ticket has begun.
  [[nodiscard]] bool BindSupersededSdrSettlementPresentation(
      const WaylandSdrTransitionLease& lease,
      uint64_t ticketId,
      const WaylandSdrPresentationBinding& binding)
  {
    if (!lease.IsValid() || ticketId == 0 || !binding.IsValid() ||
        binding.settlementOwner !=
            WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION ||
        binding.surface != lease.qualification.desired.surfaceIdentity ||
        binding.targetIdentity.drawable != lease.qualification.desired.drawable ||
        binding.targetIdentity.output.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
      return false;

    std::scoped_lock lock(m_mutex);

    if (m_closed || !m_sdrTransition || !m_sdrTransitionTicketId ||
        *m_sdrTransitionTicketId != ticketId ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification,
                                               lease.qualification) ||
        !m_pendingOutputSuccessor ||
        MatchesPendingOutputSuccessorLocked(lease.qualification.command) ||
        !MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor) ||
        m_supersessionDivergence || m_promotionLease || m_provisional ||
        m_restorationObligation || HasUnresolvedRetirementLocked())
      return false;

    if (m_sdrPresentationBinding)
      return *m_sdrPresentationBinding == binding;

    m_sdrPresentationBinding = binding;
    return true;
  }

  [[nodiscard]] std::optional<WaylandSdrPresentationBinding>
  GetSdrTransitionPresentationBinding() const
  {
    std::scoped_lock lock(m_mutex);
    return m_sdrPresentationBinding;
  }

  [[nodiscard]] bool ClearSdrTransitionPresentationBinding(
      const WaylandSdrTransitionLease& lease,
      const WaylandSdrPresentationBinding& expected)
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_sdrTransition || !m_sdrPresentationBinding ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification,
                                               lease.qualification) ||
        *m_sdrPresentationBinding != expected)
      return false;
    m_sdrPresentationBinding.reset();
    return true;
  }

  // The native transaction records this only after a successful unset has become
  // non-authoritative. The coordinator preserves the exact typed predecessor and lets the
  // separately stored newest command own later convergence.
  [[nodiscard]] bool RecordSdrTransitionSupersession(
      const WaylandSdrTransitionLease& lease,
      const WaylandSdrTransitionPhysicalCompletionEvidence& evidence)
  {
    if (!lease.IsValid() || !evidence.IsValid())
      return false;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return false;

    // The first exact report consumes the live lease into the bounded divergence record. A
    // repeated callback carrying that same ticket evidence must be idempotent rather than look
    // stale solely because no lease remains. It cannot change the retained predecessor or the
    // separately ordered successor command.
    if (m_supersessionDivergence)
    {
      return m_supersessionDivergence->attemptedSdrTransition &&
             SameWaylandSdrTransitionQualification(
                 *m_supersessionDivergence->attemptedSdrTransition, lease.qualification) &&
             m_supersessionDivergence->physicalCompletion &&
             m_supersessionDivergence->physicalCompletion->ticketId == evidence.ticketId &&
             m_supersessionDivergence->physicalCompletion->outcome == evidence.outcome &&
             m_supersessionDivergence->transitionPredecessor &&
             SameWaylandSdrTransitionPredecessor(
                 *m_supersessionDivergence->transitionPredecessor, lease.qualification.predecessor) &&
             MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor);
    }

    if (!m_sdrTransition ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification, lease.qualification) ||
        !m_sdrTransitionTicketId || *m_sdrTransitionTicketId != evidence.ticketId ||
        !MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor) ||
        !m_pendingOutputSuccessor ||
        SameOutputCommandIdentity(m_pendingOutputSuccessor->command, lease.qualification.command))
    {
      return false;
    }

    WaylandOutputSupersessionDivergence divergence;
    divergence.priorActive = lease.qualification.predecessor.activeIdentity.value_or(
        WaylandAuthoritativeActiveOutputIdentity{});
    divergence.attemptedSdrTransition = lease.qualification;
    divergence.physicalCompletion = evidence;
    divergence.transitionPredecessor = lease.qualification.predecessor;
    m_sdrTransition.reset();
    m_sdrTransitionTicketId.reset();
    m_sdrPresentationBinding.reset();
    m_supersessionDivergence = divergence;
    return true;
  }

  // The native owner task records only physical ticket evidence. This is the sole linearization
  // point that may turn that evidence into logical SDR authority and move the predecessor LKG
  // into actionable retirement ownership.
  [[nodiscard]] WaylandSdrTransitionCommitResult CommitSdrTransition(
      const WaylandSdrTransitionLease& lease,
      const WaylandSdrTransitionQualification& currentQualification,
      const WaylandSdrTransitionPhysicalCompletionEvidence& evidence,
      const WaylandSdrPresentationBinding* presented = nullptr)
  {
    if (!lease.IsValid() || !currentQualification.IsValid() || !evidence.IsValid() ||
        evidence.outcome != WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS ||
        !SameWaylandSdrTransitionQualification(lease.qualification, currentQualification))
    {
      return {WaylandSdrTransitionCommitStatus::INVALID, false};
    }

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return {WaylandSdrTransitionCommitStatus::CLOSED, false};
    if (!m_sdrTransition ||
        !SameWaylandSdrTransitionQualification(m_sdrTransition->qualification,
                                                lease.qualification) ||
        !m_sdrTransitionTicketId || *m_sdrTransitionTicketId != evidence.ticketId)
    {
      return {WaylandSdrTransitionCommitStatus::STALE, false};
    }
    if ((m_sdrPresentationBinding &&
         (!presented || *m_sdrPresentationBinding != *presented || !presented->IsValid())) ||
        (!m_sdrPresentationBinding && presented))
      return {WaylandSdrTransitionCommitStatus::STALE, false};
    if (presented && presented->settlementOwner !=
                         WaylandSdrPresentationSettlementOwner::OUTPUT_AUTHORITY_TRANSITION)
      return {WaylandSdrTransitionCommitStatus::INVALID, false};
    const bool resolvingDivergence = m_supersessionDivergence.has_value();
    if (resolvingDivergence &&
        (!IsExactConvergenceSuccessorLocked(
             lease.qualification.command, WaylandPendingOutputSuccessorKind::SDR_UNSET) ||
         !m_supersessionDivergence->transitionPredecessor ||
         !SameWaylandSdrTransitionPredecessor(
             *m_supersessionDivergence->transitionPredecessor, lease.qualification.predecessor)))
    {
      return {WaylandSdrTransitionCommitStatus::STALE, false};
    }

    // A later exact command won after the physical unset, so the native fact must be retained as
    // bounded divergence rather than allowing the old command to commit. The typed predecessor
    // is copied verbatim; HDR identity is never rewritten with successor authorization and SDR/
    // ABSENT predecessors never fabricate HDR fields.
    if (!MatchesPendingOutputSuccessorLocked(lease.qualification.command))
    {
      // A convergence C superseded by D leaves the original B divergence unchanged. C's ticket
      // remains ticket-tracker evidence only; it never replaces B or creates another record.
      if (resolvingDivergence)
        return {WaylandSdrTransitionCommitStatus::STALE, false};
      if (MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor) &&
          m_pendingOutputSuccessor)
      {
        WaylandOutputSupersessionDivergence divergence;
        divergence.priorActive = lease.qualification.predecessor.activeIdentity.value_or(
            WaylandAuthoritativeActiveOutputIdentity{});
        divergence.attemptedSdrTransition = lease.qualification;
        divergence.physicalCompletion = evidence;
        divergence.transitionPredecessor = lease.qualification.predecessor;
        m_supersessionDivergence = std::move(divergence);
        m_sdrTransition.reset();
        m_sdrTransitionTicketId.reset();
        m_sdrPresentationBinding.reset();
        return {WaylandSdrTransitionCommitStatus::DIVERGED, false};
      }
      return {WaylandSdrTransitionCommitStatus::STALE, false};
    }

    if (m_promotionLease || m_provisional || m_restorationObligation ||
        HasUnresolvedRetirementLocked() ||
        !MatchesSdrTransitionPredecessorLocked(lease.qualification.predecessor))
    {
      return {WaylandSdrTransitionCommitStatus::STALE, false};
    }

    const auto& desired = lease.qualification.desired;
    WaylandSdrCommittedPhysicalCompletion physicalProof;
    physicalProof.ticketId = evidence.ticketId;
    physicalProof.outcome = evidence.outcome;
    if (presented)
      physicalProof.surfaceRepresentation = presented->surfaceRepresentation;
    physicalProof.surfaceMailboxRequestGeneration = desired.surfaceMailboxRequestGeneration;
    physicalProof.surfaceLifetimeToken = desired.surfaceLifetimeToken;
    physicalProof.outputLifetimeGeneration = desired.outputLifetimeGeneration;
    physicalProof.bindingGeneration = desired.bindingGeneration;
    physicalProof.surface = desired.surfaceIdentity;
    physicalProof.drawable = desired.drawable;
    if (presented)
      physicalProof.presentedTarget = KODI::VIDEO::PresentationTargetUseCorrelation{
          presented->targetGeneration, presented->targetIdentity};
    // Observation is fail-closed, but an invalid optional Media Info proof must
    // NEVER change the existing native commit's admission or result.
    WaylandAuthoritativeActiveOutputSnapshot sdrSnapshot{
        MakeWaylandAuthoritativeSdrUnsetOutputIdentity(desired),
        WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE};
    if (physicalProof.IsValid())
      sdrSnapshot.sdrPhysicalCompletion = physicalProof;
    bool retirementAttemptRequired{false};
    if (m_activePhysical)
    {
      // MatchesSdrTransitionPredecessorLocked proved this is the exact HDR A LKG. Retention is
      // installed before the active slot is cleared, and Retire() is deliberately deferred until
      // after this mutex is released.
      auto retiring = std::move(*m_activePhysical);
      retirementAttemptRequired = RememberRetirementLocked(
          WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
          m_current->identity, std::move(retiring));
      if (!retirementAttemptRequired)
      {
        // Defensive restoration of the active slot: exact predecessor validation makes this
        // unreachable in normal operation, but a rejected retirement record must never turn an
        // owned physical LKG into an unowned local handle.
        m_activePhysical.emplace(std::move(retiring));
        return {WaylandSdrTransitionCommitStatus::INVALID, false};
      }
      m_activePhysical.reset();
      m_activePhysicalPreparation.reset();
    }

    m_current = sdrSnapshot;
    m_sdrTransition.reset();
    m_sdrTransitionTicketId.reset();
    m_sdrPresentationBinding.reset();
    if (MatchesPendingOutputSuccessorLocked(lease.qualification.command))
      m_pendingOutputSuccessor.reset();
    if (resolvingDivergence)
      m_supersessionDivergence.reset();
    return {WaylandSdrTransitionCommitStatus::COMMITTED, retirementAttemptRequired};
  }

  [[nodiscard]] std::optional<WaylandSdrTransitionLease> GetSdrTransitionLease() const
  {
    std::scoped_lock lock(m_mutex);
    return m_sdrTransition;
  }

  // No native SDR transition exists yet. This explicit future record only makes the bounded
  // admission rule testable without treating a pending command as a physical transition.
  [[nodiscard]] bool RecordSupersessionDivergence(
      const WaylandOutputSupersessionDivergence& divergence)
  {
    if (!divergence.IsValid())
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed || m_sdrTransition || divergence.attemptedSdrTransition ||
        divergence.physicalCompletion || divergence.transitionPredecessor || !m_current ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity, divergence.priorActive))
      return false;
    // The command that named the prior active output cannot own convergence after that output
    // was superseded. A command already delivered for a different exact authorization remains
    // eligible; otherwise convergence waits for the successor handoff.
    if (m_pendingOutputSuccessor &&
        SameActivationAuthorization(m_pendingOutputSuccessor->command.authorization,
                                    divergence.priorActive.authorization))
    {
      m_pendingOutputSuccessor.reset();
    }
    m_supersessionDivergence = divergence;
    return true;
  }

  [[nodiscard]] std::optional<WaylandOutputSupersessionDivergence>
  GetSupersessionDivergence() const
  {
    std::scoped_lock lock(m_mutex);
    return m_supersessionDivergence;
  }

  [[nodiscard]] std::optional<WaylandPendingOutputSuccessor> GetConvergenceSuccessor() const
  {
    std::scoped_lock lock(m_mutex);
    if (!m_supersessionDivergence || !m_pendingOutputSuccessor)
      return std::nullopt;
    if (m_supersessionDivergence->attemptedSdrTransition)
    {
      const auto& attempted = m_supersessionDivergence->attemptedSdrTransition->command;
      if (SameOutputCommandIdentity(m_pendingOutputSuccessor->command, attempted))
        return std::nullopt;
      return m_pendingOutputSuccessor;
    }
    if (SameActivationAuthorization(m_pendingOutputSuccessor->command.authorization,
                                    m_supersessionDivergence->priorActive.authorization))
      return std::nullopt;
    return m_pendingOutputSuccessor;
  }

  [[nodiscard]] WaylandActiveOutputPromotionStatus ReservePromotion(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& qualification,
      WaylandActiveOutputPromotionLease& lease)
  {
    if (!candidate.IsValid() || !candidate.identity.IsImageDescription() ||
        !qualification.IsValid() || qualification.revoked ||
        !SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeActiveOutputIdentity(qualification)))
      return WaylandActiveOutputPromotionStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return WaylandActiveOutputPromotionStatus::CLOSED;
    // Capacity reclamation only: completed records remain observable until a later ownership
    // transition needs bounded record capacity. Observation itself never erases them.
    PruneCompletedRetirementsLocked();
    if (m_promotionLease || m_provisional || m_sdrTransition || m_restorationObligation || m_restorationLease ||
        HasUnresolvedRetirementLocked() ||
        !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity) ||
        (m_supersessionDivergence && !IsDesignatedHdrConvergenceCandidateLocked(candidate.identity)))
      return WaylandActiveOutputPromotionStatus::STALE;

    m_promotionLease = candidate.identity;
    lease.identity = candidate.identity;
    return WaylandActiveOutputPromotionStatus::RESERVED;
  }

  [[nodiscard]] WaylandActiveOutputPromotionStatus PublishProvisional(
      const WaylandActiveOutputPromotionLease& lease,
      CWaylandImageDescriptionPromotedPhysicalHandle& handle)
  {
    if (!lease.IsValid() || !handle.IsValid() ||
        handle.GetPreparedResourceGeneration() != lease.identity.GetPreparedResourceGeneration())
      return WaylandActiveOutputPromotionStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return WaylandActiveOutputPromotionStatus::CLOSED;
    if (!m_promotionLease || m_provisional ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, lease.identity))
      return WaylandActiveOutputPromotionStatus::STALE;

    m_provisional.emplace(std::move(handle));
    return WaylandActiveOutputPromotionStatus::PUBLISHED;
  }

  // After preparation transfer, physical identity must be read only from this coordinator's
  // exact provisional handle. Logical authority is freshly supplied by the caller and is still
  // revalidated by CommitPromotion immediately after this query.
  [[nodiscard]] WaylandActiveOutputPromotionQualificationResult QualifyProvisionalPromotion(
      const WaylandActiveOutputPromotionLease& lease,
      const WaylandActivationReceiverLogicalQualification& logicalQualification) const
  {
    if (!lease.IsValid() || !logicalQualification.IsValid() || logicalQualification.revoked)
      return {WaylandActiveOutputPromotionQualificationStatus::INVALID, std::nullopt};

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return {WaylandActiveOutputPromotionQualificationStatus::CLOSED, std::nullopt};
    if (!m_promotionLease || !m_provisional || !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, lease.identity) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, lease.identity) ||
        m_provisional->GetPreparedResourceGeneration() !=
            lease.identity.GetPreparedResourceGeneration())
    {
      return {WaylandActiveOutputPromotionQualificationStatus::STALE, std::nullopt};
    }

    WaylandActivationReceiverQualification qualification;
    qualification.surfaceMailboxRequestGeneration =
        logicalQualification.surfaceMailboxRequestGeneration;
    qualification.imageDescriptionMailboxRequestGeneration =
        logicalQualification.imageDescriptionMailboxRequestGeneration;
    qualification.surfaceLifetimeToken = logicalQualification.surfaceLifetimeToken;
    qualification.outputLifetimeGeneration = logicalQualification.outputLifetimeGeneration;
    qualification.bindingGeneration = logicalQualification.bindingGeneration;
    qualification.authorization = logicalQualification.authorization;
    qualification.preparedResourceGeneration = m_provisional->GetPreparedResourceGeneration();
    qualification.revoked = logicalQualification.revoked;
    return {WaylandActiveOutputPromotionQualificationStatus::QUALIFIED,
            std::move(qualification)};
  }

  [[nodiscard]] WaylandActiveOutputPromotionCommitResult CommitPromotion(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& qualification,
      WaylandActivationMutationOutcome outcome,
      const KODI::VIDEO::GuiCompositePromotionLease* guiLease = nullptr)
  {
    if (!candidate.IsValid() || !candidate.identity.IsImageDescription() ||
        !qualification.IsValid() || qualification.revoked)
      return {WaylandActiveOutputPromotionStatus::INVALID, false};
    if (outcome != WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
      return {WaylandActiveOutputPromotionStatus::NOT_AUTHORITATIVE, false};
    if (!SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeActiveOutputIdentity(qualification)))
      return {WaylandActiveOutputPromotionStatus::STALE, false};

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return {WaylandActiveOutputPromotionStatus::CLOSED, false};
    if (!m_promotionLease || !m_provisional || !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, candidate.identity) ||
        m_provisional->GetPreparedResourceGeneration() !=
            candidate.identity.GetPreparedResourceGeneration())
      return {WaylandActiveOutputPromotionStatus::STALE, false};

    const bool resolvingDivergence = m_supersessionDivergence.has_value();
    if (resolvingDivergence && !IsDesignatedHdrConvergenceCandidateLocked(candidate.identity))
      return {WaylandActiveOutputPromotionStatus::STALE, false};

    // A changed GUI contract is required output authority. PREPARING has no
    // physical resource and cannot satisfy it: admission normally rejects the
    // native edge first, and this locked check closes every alternate route to
    // authoritative commit. An active equivalent GUI requalification remains
    // separately permitted below without a new physical candidate.
    if (m_guiParticipant.RequiresReadyCandidate(candidate.identity.authorization))
      return {WaylandActiveOutputPromotionStatus::STALE, false};
    if (m_guiParticipant.HasPromotionQualifiedCandidate())
    {
      if (!guiLease || !m_guiParticipant.CanCommit(*guiLease, candidate.identity.authorization))
        return {WaylandActiveOutputPromotionStatus::STALE, false};
    }
    else if (guiLease)
    {
      return {WaylandActiveOutputPromotionStatus::STALE, false};
    }
    if (!guiLease && m_guiParticipant.HasActiveRequalification(candidate.identity.authorization) &&
        !m_guiParticipant.CanCommitActiveRequalification(candidate.identity.authorization))
    {
      return {WaylandActiveOutputPromotionStatus::STALE, false};
    }

    const auto previousActive = m_current;
    bool retirementAttemptRequired{false};
    if (m_activePhysical && previousActive)
    {
      auto retiring = std::move(*m_activePhysical);
      retirementAttemptRequired = RememberRetirementLocked(
          WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
          previousActive->identity, std::move(retiring));
      if (!retirementAttemptRequired)
      {
        // A successful C promotion cannot discard the retained predecessor A if its exact
        // retirement record cannot be installed. Keep A coordinator-owned and fail closed.
        m_activePhysical.emplace(std::move(retiring));
        return {WaylandActiveOutputPromotionStatus::INVALID, false};
      }
    }
    m_activePhysicalPreparation.reset();
    m_activePhysical.emplace(std::move(*m_provisional));
    if (m_readyPhysicalPreparation &&
        m_readyPhysicalPreparation->preparedResourceGeneration ==
            candidate.identity.GetPreparedResourceGeneration())
    {
      m_activePhysicalPreparation = m_readyPhysicalPreparation->preparation;
      m_readyPhysicalPreparation.reset();
    }
    else
    {
      // Unit-only logical-model callers may not have traversed READY routing. Such an active
      // handle remains fully owned, but cannot satisfy the production F-01 reuse path.
      m_activePhysicalPreparation.reset();
    }
    m_provisional.reset();
    m_promotionLease.reset();
    m_restorationObligation.reset();
    m_restorationLease.reset();
    if (resolvingDivergence)
    {
      // The same mutex transfer installs C, preserves/moves only the typed HDR predecessor A,
      // consumes C's current command, and resolves the one immutable B divergence record.
      if (m_pendingOutputSuccessor &&
          m_pendingOutputSuccessor->kind ==
              WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION &&
          SameActivationAuthorization(m_pendingOutputSuccessor->command.authorization,
                                      candidate.identity.authorization))
      {
        m_pendingOutputSuccessor.reset();
      }
      m_supersessionDivergence.reset();
    }
    if (guiLease &&
        m_guiParticipant.Commit(*guiLease, candidate.identity.authorization) !=
            KODI::VIDEO::GuiCompositeParticipantStatus::COMMITTED)
    {
      // CanCommit above and this call share m_mutex, so this is an invariant
      // failure rather than a recoverable race. The physical promotion has not
      // yet been published as current.
      return {WaylandActiveOutputPromotionStatus::INVALID, false};
    }
    if (!guiLease && m_guiParticipant.HasActiveRequalification(candidate.identity.authorization) &&
        m_guiParticipant.CommitActiveRequalification(candidate.identity.authorization) !=
            KODI::VIDEO::GuiCompositeParticipantStatus::REQUALIFIED)
    {
      return {WaylandActiveOutputPromotionStatus::INVALID, false};
    }
    m_current = candidate;
    return {WaylandActiveOutputPromotionStatus::COMMITTED, retirementAttemptRequired};
  }

  [[nodiscard]] WaylandActiveOutputEquivalentSuccessorStatus
  RequalifyEquivalentActiveSuccessor(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& successor,
      const WaylandActivationReceiverLogicalQualification& logicalQualification)
  {
    if (!successor.IsValid() || !logicalQualification.IsValid() || logicalQualification.revoked ||
        !SameActivationAuthorization(successor.authorization, logicalQualification.authorization))
    {
      return WaylandActiveOutputEquivalentSuccessorStatus::INVALID;
    }

    std::scoped_lock lock(m_mutex);
    const auto admission = EvaluateEquivalentActiveSuccessorLocked(successor);
    if (admission != WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED)
      return admission;

    const auto& active = m_current->identity;
    if (active.surfaceLifetimeToken != logicalQualification.surfaceLifetimeToken ||
        active.outputLifetimeGeneration != logicalQualification.outputLifetimeGeneration ||
        active.bindingGeneration != logicalQualification.bindingGeneration)
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;

    WaylandActivationReceiverQualification qualification{
        logicalQualification.surfaceMailboxRequestGeneration,
        logicalQualification.imageDescriptionMailboxRequestGeneration,
        logicalQualification.surfaceLifetimeToken,
        logicalQualification.outputLifetimeGeneration,
        logicalQualification.bindingGeneration,
        logicalQualification.authorization,
        m_activePhysical->GetPreparedResourceGeneration(),
        logicalQualification.revoked};
    const auto successorIdentity = MakeWaylandAuthoritativeActiveOutputIdentity(qualification);
    if (!successorIdentity.IsValid())
      return WaylandActiveOutputEquivalentSuccessorStatus::INVALID;

    if (m_guiParticipant.RequiresReadyCandidate(successorIdentity.authorization))
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;

    // F-01 can advance the logical output without a second image-description
    // mutation. A READY GUI candidate joins this same locked equivalent-
    // successor commit; it is never independently installed by the authority
    // coordinator or the GL backend.
    KODI::VIDEO::GuiCompositeParticipantStatus guiStatus{
        KODI::VIDEO::GuiCompositeParticipantStatus::ACCEPTED};
    std::optional<KODI::VIDEO::GuiCompositePromotionLease> readyGuiLease;
    if (const auto ready = m_guiParticipant.GetReadyCandidate())
    {
      if (!SameActivationAuthorization(ready->request.authorization,
                                       successorIdentity.authorization))
      {
        return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
      }
      KODI::VIDEO::GuiCompositePromotionLease lease;
      guiStatus = m_guiParticipant.QualifyPromotion(*ready, successorIdentity.authorization, lease);
      if (guiStatus == KODI::VIDEO::GuiCompositeParticipantStatus::QUALIFIED ||
          guiStatus == KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE)
      {
        if (!m_guiParticipant.CanCommit(lease, successorIdentity.authorization))
          return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
        readyGuiLease = std::move(lease);
      }
    }
    else if (m_guiParticipant.HasActiveRequalification(successorIdentity.authorization))
    {
      if (!m_guiParticipant.CanCommitActiveRequalification(successorIdentity.authorization))
        return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
      guiStatus = m_guiParticipant.CommitActiveRequalification(successorIdentity.authorization);
    }
    else if (m_guiParticipant.HasActiveCandidate())
    {
      guiStatus = m_guiParticipant.RequalifyActive(successorIdentity.authorization);
    }
    if (guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::ACCEPTED &&
        guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::REQUALIFIED &&
        guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::QUALIFIED &&
        guiStatus != KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE)
    {
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
    }

    if (readyGuiLease &&
        m_guiParticipant.Commit(*readyGuiLease, successorIdentity.authorization) !=
            KODI::VIDEO::GuiCompositeParticipantStatus::COMMITTED)
    {
      // The predicate was checked under this same coordinator lock. Treat a
      // contradiction as an invariant failure rather than publishing only
      // half of the equivalent-successor tuple.
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
    }

    m_current = {successorIdentity, WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
    m_pendingOutputSuccessor.reset();
    return WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED;
  }

  [[nodiscard]] WaylandActiveOutputPromotionAbortResult AbortPromotion(
      const WaylandActiveOutputPromotionLease& lease)
  {
    std::scoped_lock lock(m_mutex);
    if (!lease.IsValid() || !m_promotionLease ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, lease.identity))
      return {};
    m_promotionLease.reset();
    if (!m_provisional)
      return {true, false};
    auto abandoned = std::move(*m_provisional);
    m_provisional.reset();
    return {true,
            RememberRetirementLocked(
                WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
                lease.identity, std::move(abandoned))};
  }

  // A revocation may invalidate the lease after preparation transfer but before provisional
  // publication. The coordinator must take the detached handle back before any retirement
  // attempt, so a rejected owner-task submission remains retryable.
  [[nodiscard]] bool RetireDetachedPromotion(
      const WaylandActiveOutputPromotionLease& lease,
      CWaylandImageDescriptionPromotedPhysicalHandle& handle)
  {
    if (!lease.IsValid() || !handle.IsValid() ||
        handle.GetPreparedResourceGeneration() != lease.identity.GetPreparedResourceGeneration())
      return false;

    std::scoped_lock lock(m_mutex);
    PruneCompletedRetirementsLocked();
    return RememberRetirementLocked(
        WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
        lease.identity, std::move(handle));
  }

  // Retained solely for the Phase 8-A logical model tests. Production HDR promotion uses the
  // reserve/transfer/publish/CommitPromotion path above.
  [[nodiscard]] WaylandActiveOutputCommitStatus CommitLogicalModel(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& currentQualification,
      WaylandActivationMutationOutcome completionOutcome)
  {
    if (!candidate.IsValid() || !candidate.identity.IsImageDescription() ||
        !currentQualification.IsValid() || currentQualification.revoked)
      return WaylandActiveOutputCommitStatus::INVALID;
    if (completionOutcome != WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
      return WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE;
    if (!SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeActiveOutputIdentity(currentQualification)))
      return WaylandActiveOutputCommitStatus::STALE;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity))
      return WaylandActiveOutputCommitStatus::STALE;
    if (m_current && SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity, candidate.identity) &&
        m_current->state == candidate.state)
      return WaylandActiveOutputCommitStatus::DUPLICATE;
    const bool replacing = m_current.has_value();
    m_restorationObligation.reset();
    m_restorationLease.reset();
    m_supersessionDivergence.reset();
    m_current = candidate;
    return replacing ? WaylandActiveOutputCommitStatus::REPLACED
                     : WaylandActiveOutputCommitStatus::INSTALLED;
  }

  [[nodiscard]] bool QualifySdrUnsetCandidate(
      const WaylandSdrUnsetOutputQualification& qualification)
  {
    if (!qualification.IsValid() || qualification.revoked)
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return false;
    m_eligibleCandidate = MakeWaylandAuthoritativeSdrUnsetOutputIdentity(qualification);
    return true;
  }

  // SDR has no image-description resource. This deliberately remains a logical-model operation
  // until the later owner-thread unset transaction supplies physical evidence.
  [[nodiscard]] WaylandActiveOutputCommitStatus CommitSdrUnsetLogicalModel(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandSdrUnsetOutputQualification& currentQualification,
      WaylandActivationMutationOutcome completionOutcome)
  {
    if (!candidate.IsValid() || candidate.state != WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE ||
        !currentQualification.IsValid() || currentQualification.revoked ||
        !SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(currentQualification)))
      return WaylandActiveOutputCommitStatus::INVALID;
    if (completionOutcome != WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
      return WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE;

    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity))
      return WaylandActiveOutputCommitStatus::STALE;
    // Moving HDR LKG to SDR requires the later owner-thread unset transaction. This logical
    // pre-native helper must never discard retained physical HDR ownership.
    if (m_activePhysical)
      return WaylandActiveOutputCommitStatus::PHYSICAL_TRANSITION_REQUIRED;
    if (m_current && SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity, candidate.identity) &&
        m_current->state == candidate.state)
      return WaylandActiveOutputCommitStatus::DUPLICATE;
    const bool replacing = m_current.has_value();
    m_restorationObligation.reset();
    m_restorationLease.reset();
    m_supersessionDivergence.reset();
    m_current = candidate;
    // This old logical-model test hook cannot establish native completion.
    m_current->sdrPhysicalCompletion.reset();
    m_current->committedEncoding.reset();
    return replacing ? WaylandActiveOutputCommitStatus::REPLACED
                     : WaylandActiveOutputCommitStatus::INSTALLED;
  }

  [[nodiscard]] WaylandActiveOutputRevocationWork RevokeTransaction()
  {
    std::scoped_lock lock(m_mutex);
    WaylandActiveOutputRevocationWork work;
    const auto provisionalIdentity = m_promotionLease;
    m_eligibleCandidate.reset();
    m_promotionLease.reset();
    m_restorationObligation.reset();
    m_restorationLease.reset();
    m_sdrTransition.reset();
    m_sdrTransitionTicketId.reset();
    m_sdrPresentationBinding.reset();
    m_pendingOutputSuccessor.reset();
    m_supersessionDivergence.reset();
    m_guiParticipant.RevokeAll();
    work.logicalAuthorityRevoked = m_current.has_value();
    if (m_activePhysical)
    {
      if (m_current)
      {
        auto active = std::move(*m_activePhysical);
        work.retirementAttemptRequired = RememberRetirementLocked(
            WaylandActiveOutputCleanupObservation::TransactionRole::ACTIVE_LKG_REVOCATION,
            m_current->identity, std::move(active));
      }
      m_activePhysical.reset();
      m_activePhysicalPreparation.reset();
    }
    if (m_provisional)
    {
      if (provisionalIdentity)
      {
        auto provisional = std::move(*m_provisional);
        work.retirementAttemptRequired =
            RememberRetirementLocked(
            WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
            *provisionalIdentity, std::move(provisional)) || work.retirementAttemptRequired;
      }
      m_provisional.reset();
    }
    m_current.reset();
    return work;
  }

  [[nodiscard]] WaylandActiveOutputRevocationWork CloseAndExtract()
  {
    std::scoped_lock lock(m_mutex);
    m_closed = true;
    WaylandActiveOutputRevocationWork work;
    const auto provisionalIdentity = m_promotionLease;
    m_eligibleCandidate.reset();
    m_promotionLease.reset();
    m_restorationObligation.reset();
    m_restorationLease.reset();
    m_sdrTransition.reset();
    m_sdrTransitionTicketId.reset();
    m_sdrPresentationBinding.reset();
    m_pendingOutputSuccessor.reset();
    m_supersessionDivergence.reset();
    m_guiParticipant.RevokeAll();
    work.logicalAuthorityRevoked = m_current.has_value();
    if (m_activePhysical)
    {
      if (m_current)
      {
        auto active = std::move(*m_activePhysical);
        work.retirementAttemptRequired = RememberRetirementLocked(
            WaylandActiveOutputCleanupObservation::TransactionRole::ACTIVE_LKG_REVOCATION,
            m_current->identity, std::move(active));
      }
      m_activePhysical.reset();
      m_activePhysicalPreparation.reset();
    }
    if (m_provisional)
    {
      if (provisionalIdentity)
      {
        auto provisional = std::move(*m_provisional);
        work.retirementAttemptRequired =
            RememberRetirementLocked(
            WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
            *provisionalIdentity, std::move(provisional)) || work.retirementAttemptRequired;
      }
      m_provisional.reset();
    }
    m_current.reset();
    return work;
  }

  [[nodiscard]] bool CanStartPhysicalCandidate() const
  {
    std::scoped_lock lock(m_mutex);
    return !m_closed && !m_promotionLease && !m_provisional && !m_sdrTransition && !m_restorationObligation &&
           !m_supersessionDivergence && !HasUnresolvedRetirementLocked();
  }

  // Preparation is normally closed by divergence. The only exception is the exact current HDR
  // successor's existing command/preparation transition identity; its full native qualification
  // is subsequently bound by QualifyCandidate/ReservePromotion and revalidated immediately
  // before the native edge.
  [[nodiscard]] bool CanStartPhysicalCandidate(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command) const
  {
    if (!command.IsValid())
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed || m_promotionLease || m_provisional || m_sdrTransition ||
        m_restorationObligation || HasUnresolvedRetirementLocked())
    {
      return false;
    }
    return !m_supersessionDivergence ||
           IsDesignatedHdrConvergencePreparationLocked(command);
  }

  // Called after the candidate ticket reaches MUTATION_BEGUN and before the Wayland call. It
  // closes the C->D window using the candidate's existing qualified mailbox/resource identity;
  // no convergence generation or token is introduced.
  [[nodiscard]] bool ValidateCandidateAdmission(
      const WaylandAuthoritativeActiveOutputIdentity& candidate) const
  {
    if (!candidate.IsImageDescription())
      return false;
    std::scoped_lock lock(m_mutex);
    return !m_closed && m_eligibleCandidate &&
           SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate) &&
           (!m_supersessionDivergence || IsDesignatedHdrConvergenceCandidateLocked(candidate));
  }

  [[nodiscard]] bool RecordNonAuthoritativePhysicalCompletion(
      const WaylandAuthoritativeActiveOutputIdentity& physicalCandidate,
      WaylandActivationMutationOutcome outcome)
  {
    if (!physicalCandidate.IsImageDescription() ||
        outcome != WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE)
      return false;
    std::scoped_lock lock(m_mutex);
    // A successor convergence failure remains fail-closed under its existing immutable B/A
    // divergence. It is never converted into restoration of A.
    if (m_closed || m_supersessionDivergence || !m_current || !m_current->identity.IsValid())
      return false;
    m_restorationObligation = {m_current->identity, physicalCandidate};
    return true;
  }

  [[nodiscard]] std::optional<WaylandActiveOutputRestorationObligation>
  GetRestorationObligation() const
  {
    std::scoped_lock lock(m_mutex);
    return m_restorationObligation;
  }

  [[nodiscard]] WaylandActiveOutputRestorationClaimStatus ClaimRestoration(
      const WaylandOutputMutationQualification& qualification,
      WaylandActiveOutputRestorationLease& lease)
  {
    if (!qualification.IsValid() ||
        qualification.operation == WaylandActivationMutationOperation::CANDIDATE_ACTIVATION)
      return WaylandActiveOutputRestorationClaimStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return WaylandActiveOutputRestorationClaimStatus::CLOSED;
    if (!m_restorationObligation || !m_current || m_restorationLease ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity,
                                                       qualification.activeIdentity) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_restorationObligation->priorActive,
                                                       qualification.activeIdentity))
    {
      return m_restorationLease ? WaylandActiveOutputRestorationClaimStatus::DUPLICATE
                                : WaylandActiveOutputRestorationClaimStatus::STALE;
    }

    const bool isHdr =
        qualification.operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION;
    if ((isHdr && (!m_current->identity.IsImageDescription() || !m_activePhysical)) ||
        (!isHdr && !m_current->identity.IsSdrUnset()))
      return WaylandActiveOutputRestorationClaimStatus::STALE;

    lease = {qualification, *m_restorationObligation};
    m_restorationLease = lease;
    return WaylandActiveOutputRestorationClaimStatus::CLAIMED;
  }

  [[nodiscard]] bool ValidateRestorationLease(
      const WaylandActiveOutputRestorationLease& lease,
      const WaylandOutputMutationQualification& currentQualification) const
  {
    if (!lease.IsValid() || !currentQualification.IsValid() ||
        !SameWaylandOutputMutationQualification(lease.qualification, currentQualification))
      return false;

    std::scoped_lock lock(m_mutex);
    const bool exact = !m_closed && m_current && m_restorationObligation && m_restorationLease &&
                       SameWaylandOutputMutationQualification(m_restorationLease->qualification,
                                                               lease.qualification) &&
                       SameWaylandAuthoritativeActiveOutputIdentity(
                           m_current->identity, lease.obligation.priorActive) &&
                       SameWaylandAuthoritativeActiveOutputIdentity(
                           m_restorationObligation->priorActive, lease.obligation.priorActive) &&
                       SameWaylandAuthoritativeActiveOutputIdentity(
                           m_restorationObligation->physicalCandidate,
                           lease.obligation.physicalCandidate);
    if (!exact)
      return false;
    if (lease.qualification.operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION)
    {
      return m_current->identity.IsImageDescription() && m_activePhysical &&
             m_activePhysical->GetPreparedResourceGeneration() ==
                 lease.qualification.activeIdentity.GetPreparedResourceGeneration();
    }
    return lease.qualification.operation ==
               WaylandActivationMutationOperation::SDR_UNSET_RESTORATION &&
           m_current->identity.IsSdrUnset();
  }

  [[nodiscard]] std::optional<CWaylandImageDescriptionRestorationReference>
  AcquireHdrRestorationReference(const WaylandActiveOutputRestorationLease& lease,
                                 const WaylandOutputMutationQualification& qualification) const
  {
    if (!lease.IsValid() ||
        qualification.operation != WaylandActivationMutationOperation::HDR_LKG_RESTORATION ||
        !ValidateRestorationLease(lease, qualification))
    {
      return std::nullopt;
    }

    std::scoped_lock lock(m_mutex);
    if (!m_activePhysical || !m_current || !m_current->identity.IsImageDescription() ||
        m_activePhysical->GetPreparedResourceGeneration() !=
            m_current->identity.GetPreparedResourceGeneration())
    {
      return std::nullopt;
    }
    auto reference = m_activePhysical->AcquireRestorationReference();
    if (!reference.IsValid() || reference.GetPreparedResourceGeneration() !=
                                    lease.qualification.activeIdentity.GetPreparedResourceGeneration())
      return std::nullopt;
    return reference;
  }

  // Completion is the only restoration transition that clears an obligation. It never creates a
  // new active identity: the retained LKG remains the same logical and physical authority.
  [[nodiscard]] bool CompleteRestoration(
      const WaylandActiveOutputRestorationLease& lease,
      const WaylandOutputMutationQualification& currentQualification,
      WaylandActivationMutationOutcome outcome)
  {
    if (outcome != WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED ||
        !lease.IsValid() || !currentQualification.IsValid() ||
        !SameWaylandOutputMutationQualification(lease.qualification, currentQualification))
    {
      return false;
    }

    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_current || !m_restorationObligation || !m_restorationLease ||
        !SameWaylandOutputMutationQualification(m_restorationLease->qualification,
                                                 lease.qualification) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity,
                                                       lease.obligation.priorActive) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_restorationObligation->priorActive,
                                                       lease.obligation.priorActive) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_restorationObligation->physicalCandidate,
                                                       lease.obligation.physicalCandidate))
    {
      return false;
    }

    if (lease.qualification.operation == WaylandActivationMutationOperation::HDR_LKG_RESTORATION)
    {
      if (!m_activePhysical || !m_current->identity.IsImageDescription() ||
          m_activePhysical->GetPreparedResourceGeneration() !=
              m_current->identity.GetPreparedResourceGeneration())
      {
        return false;
      }
    }
    else if (!m_current->identity.IsSdrUnset())
    {
      return false;
    }

    m_restorationLease.reset();
    m_restorationObligation.reset();
    return true;
  }

  // This pre-native substrate has no physical restoration completion. Returning a claimed
  // obligation to REQUIRED is therefore the only legal terminal action after owner-task
  // admission or pre-mutation qualification fails.
  [[nodiscard]] bool ReleaseRestorationLease(const WaylandActiveOutputRestorationLease& lease)
  {
    std::scoped_lock lock(m_mutex);
    if (!lease.IsValid() || !m_restorationLease ||
        !SameWaylandOutputMutationQualification(m_restorationLease->qualification,
                                                 lease.qualification) ||
        !m_restorationObligation ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_restorationObligation->priorActive,
                                                       lease.obligation.priorActive) ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_restorationObligation->physicalCandidate,
                                                       lease.obligation.physicalCandidate))
      return false;
    m_restorationLease.reset();
    return true;
  }

  [[nodiscard]] std::optional<WaylandActiveOutputCleanupObservation> GetCleanupObservation(
      size_t index) const
  {
    std::scoped_lock lock(m_mutex);
    const RetiringRecord* primary = nullptr;
    const RetiringRecord* secondary = nullptr;
    for (const auto& record : m_retiring)
    {
      if (record.role ==
              WaylandActiveOutputCleanupObservation::TransactionRole::ACTIVE_LKG_REVOCATION &&
          !primary)
        primary = &record;
      else if (record.role ==
                   WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT &&
               (!secondary || record.preparedResourceGeneration <
                                  secondary->preparedResourceGeneration))
        secondary = &record;
    }

    const RetiringRecord* selected = nullptr;
    if (index == 0)
      selected = primary ? primary : secondary;
    else if (index == 1 && primary)
      selected = secondary;
    if (!selected || !selected->completion)
      return std::nullopt;
    return {{selected->role, selected->identity, selected->preparedResourceGeneration,
             selected->completion}};
  }

  [[nodiscard]] bool IsPreparedResourceTerminal(uint64_t preparedResourceGeneration) const
  {
    if (preparedResourceGeneration == 0)
      return false;
    std::scoped_lock lock(m_mutex);
    if ((m_current && m_current->identity.IsImageDescription() &&
         m_current->identity.GetPreparedResourceGeneration() == preparedResourceGeneration) ||
        (m_activePhysical && m_activePhysical->GetPreparedResourceGeneration() ==
                                 preparedResourceGeneration) ||
        (m_provisional && m_provisional->GetPreparedResourceGeneration() ==
                              preparedResourceGeneration) ||
        (m_readyPhysicalPreparation &&
         m_readyPhysicalPreparation->preparedResourceGeneration == preparedResourceGeneration) ||
        (m_eligibleCandidate && m_eligibleCandidate->IsImageDescription() &&
         m_eligibleCandidate->GetPreparedResourceGeneration() == preparedResourceGeneration))
      return false;
    for (const auto& record : m_retiring)
    {
      if (record.preparedResourceGeneration != preparedResourceGeneration)
        continue;
      return record.completion && record.completion->GetSnapshot().complete;
    }
    // Retiring physical handles are retained until their own completion record is terminal;
    // once pruned, absence from every current/prepared owner above is exact terminal evidence.
    return true;
  }

  [[nodiscard]] bool IsGuiResourceTerminal(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource) const
  {
    std::scoped_lock lock(m_mutex);
    return m_guiParticipant.IsResourceTerminal(resource);
  }

private:
  [[nodiscard]] WaylandActiveOutputEquivalentSuccessorStatus
  EvaluateEquivalentActiveSuccessorLocked(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& successor) const
  {
    if (!successor.IsValid())
      return WaylandActiveOutputEquivalentSuccessorStatus::INVALID;
    if (m_closed)
      return WaylandActiveOutputEquivalentSuccessorStatus::CLOSED;
    if (!m_current || !m_current->identity.IsImageDescription() || !m_activePhysical ||
        !m_activePhysicalPreparation || m_promotionLease || m_provisional || m_sdrTransition ||
        m_restorationObligation || m_restorationLease || m_eligibleCandidate ||
        m_supersessionDivergence || HasUnresolvedRetirementLocked() || !m_pendingOutputSuccessor ||
        m_pendingOutputSuccessor->kind != WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION)
    {
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
    }

    const auto& active = m_current->identity;
    if (m_activePhysical->GetPreparedResourceGeneration() != active.GetPreparedResourceGeneration() ||
        m_pendingOutputSuccessor->command.mailboxGeneration !=
            successor.outputCommandMailboxGeneration ||
        m_pendingOutputSuccessor->command.qualificationGeneration !=
            successor.transitionGeneration ||
        !SameActivationAuthorization(m_pendingOutputSuccessor->command.authorization,
                                     successor.authorization))
    {
      return WaylandActiveOutputEquivalentSuccessorStatus::STALE;
    }

    return KODI::VIDEO::HasSameOutputImageDescriptionPhysicalPreparation(
               *m_activePhysicalPreparation, successor)
               ? WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED
               : WaylandActiveOutputEquivalentSuccessorStatus::NOT_EQUIVALENT;
  }

  // The coordinator continues to own every retained handle. This internal helper takes only
  // temporary const references so Retire() runs outside the coordinator mutex.
  [[nodiscard]] std::vector<std::shared_ptr<const CWaylandImageDescriptionPromotedPhysicalHandle>>
  GetRetryableRetirementAttempts() const
  {
    std::vector<std::shared_ptr<const CWaylandImageDescriptionPromotedPhysicalHandle>> attempts;
    std::scoped_lock lock(m_mutex);
    for (const auto& record : m_retiring)
    {
      if (!record.handle || !record.completion)
        continue;
      const auto completion = record.completion->GetSnapshot();
      if (!completion.complete &&
          (completion.cleanupState == WaylandImageDescriptionPhysicalCleanupState::NOT_REQUESTED ||
           completion.cleanupState ==
               WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED ||
           completion.cleanupState ==
               WaylandImageDescriptionPhysicalCleanupState::EXECUTION_FAILED))
      {
        attempts.emplace_back(record.handle);
      }
    }
    return attempts;
  }

  [[nodiscard]] std::vector<std::shared_ptr<const CWaylandImageDescriptionPromotedPhysicalHandle>>
  GetIncompleteRetirementHandles() const
  {
    std::vector<std::shared_ptr<const CWaylandImageDescriptionPromotedPhysicalHandle>> handles;
    std::scoped_lock lock(m_mutex);
    for (const auto& record : m_retiring)
    {
      if (record.handle && record.completion && !record.completion->GetSnapshot().complete)
        handles.emplace_back(record.handle);
    }
    return handles;
  }

public:
  [[nodiscard]] std::vector<WaylandImageDescriptionRetirementResult>
  RetryPendingRetirements() const
  {
    std::vector<WaylandImageDescriptionRetirementResult> results;
    for (const auto& handle : GetRetryableRetirementAttempts())
      results.emplace_back(handle->Retire());
    return results;
  }

  [[nodiscard]] bool WaitForPendingRetirements(std::chrono::milliseconds timeout) const
  {
    for (const auto& handle : GetIncompleteRetirementHandles())
    {
      const auto completion = handle->GetCompletionRecord();
      if (!completion || !completion->WaitForComplete(timeout))
        return false;
    }
    return true;
  }

  [[nodiscard]] bool WaitForPendingRetirements() const
  {
    for (const auto& handle : GetIncompleteRetirementHandles())
    {
      const auto completion = handle->GetCompletionRecord();
      if (!completion || !completion->WaitForComplete())
        return false;
    }
    return true;
  }

  [[nodiscard]] bool IsGuiCompositeQuiescent() const
  {
    std::scoped_lock lock(m_mutex);
    return !m_guiParticipant.HasLiveState();
  }

private:
  [[nodiscard]] bool HasUnresolvedRetirementLocked() const
  {
    for (const auto& retiring : m_retiring)
    {
      if (retiring.completion && !retiring.completion->GetSnapshot().complete)
        return true;
    }
    return false;
  }

  struct RetiringRecord
  {
    WaylandActiveOutputCleanupObservation::TransactionRole role{
        WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT};
    WaylandAuthoritativeActiveOutputIdentity identity;
    uint64_t preparedResourceGeneration{0};
    std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion;
    std::shared_ptr<CWaylandImageDescriptionPromotedPhysicalHandle> handle;
  };

  void PruneCompletedRetirementsLocked()
  {
    m_retiring.erase(
        std::remove_if(m_retiring.begin(), m_retiring.end(),
                       [](const RetiringRecord& record)
                       { return record.completion && record.completion->GetSnapshot().complete; }),
        m_retiring.end());
  }

  [[nodiscard]] bool RememberRetirementLocked(
      WaylandActiveOutputCleanupObservation::TransactionRole role,
      const WaylandAuthoritativeActiveOutputIdentity& identity,
      CWaylandImageDescriptionPromotedPhysicalHandle&& handle)
  {
    if (!identity.IsImageDescription() || !handle.IsValid() ||
        identity.GetPreparedResourceGeneration() != handle.GetPreparedResourceGeneration())
      return false;
    m_retiring.push_back(
        {role, identity, handle.GetPreparedResourceGeneration(), handle.GetCompletionRecord(),
         std::make_shared<CWaylandImageDescriptionPromotedPhysicalHandle>(std::move(handle))});
    return true;
  }

  [[nodiscard]] static bool SameOutputCommandIdentity(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& left,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& right)
  {
    return left.mailboxGeneration == right.mailboxGeneration &&
           left.qualificationGeneration == right.qualificationGeneration &&
           SameActivationAuthorization(left.authorization, right.authorization);
  }

  [[nodiscard]] bool MatchesPendingOutputSuccessorLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
  {
    return MatchesPendingOutputSuccessorLocked(command,
                                               WaylandPendingOutputSuccessorKind::SDR_UNSET);
  }

  [[nodiscard]] bool MatchesPendingOutputSuccessorLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      WaylandPendingOutputSuccessorKind kind) const
  {
    return m_pendingOutputSuccessor &&
           SameOutputCommandIdentity(m_pendingOutputSuccessor->command, command) &&
           m_pendingOutputSuccessor->kind == kind;
  }

  [[nodiscard]] bool IsExactConvergenceSuccessorLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      WaylandPendingOutputSuccessorKind kind) const
  {
    if (!m_supersessionDivergence ||
        !MatchesPendingOutputSuccessorLocked(command, kind))
    {
      return false;
    }

    // B is immutable non-authoritative physical evidence and can never be selected as the
    // successor that clears it. A current C/D is independently ordered in m_pendingOutputSuccessor.
    if (m_supersessionDivergence->attemptedSdrTransition &&
        SameOutputCommandIdentity(
            m_supersessionDivergence->attemptedSdrTransition->command, command))
    {
      return false;
    }
    return !m_supersessionDivergence->transitionPredecessor ||
           MatchesSdrTransitionPredecessorLocked(
               *m_supersessionDivergence->transitionPredecessor);
  }

  [[nodiscard]] bool IsDesignatedHdrConvergenceAuthorizationLocked(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      uint64_t preparationTransitionGeneration = 0,
      uint64_t preparationMailboxGeneration = 0) const
  {
    if (!m_supersessionDivergence || !m_pendingOutputSuccessor ||
        m_pendingOutputSuccessor->kind != WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION ||
        !SameActivationAuthorization(m_pendingOutputSuccessor->command.authorization, authorization) ||
        (preparationMailboxGeneration != 0 &&
         m_pendingOutputSuccessor->command.mailboxGeneration != preparationMailboxGeneration) ||
        (preparationTransitionGeneration != 0 &&
         m_pendingOutputSuccessor->command.qualificationGeneration !=
             preparationTransitionGeneration))
    {
      return false;
    }

    if (m_supersessionDivergence->attemptedSdrTransition &&
        SameOutputCommandIdentity(m_supersessionDivergence->attemptedSdrTransition->command,
                                  m_pendingOutputSuccessor->command))
    {
      return false;
    }
    return !m_supersessionDivergence->transitionPredecessor ||
           MatchesSdrTransitionPredecessorLocked(
               *m_supersessionDivergence->transitionPredecessor);
  }

  [[nodiscard]] bool IsDesignatedHdrConvergenceCandidateLocked(
      const WaylandAuthoritativeActiveOutputIdentity& candidate,
      uint64_t preparationTransitionGeneration = 0,
      uint64_t preparationMailboxGeneration = 0) const
  {
    return candidate.IsImageDescription() &&
           IsDesignatedHdrConvergenceAuthorizationLocked(candidate.authorization,
                                                         preparationTransitionGeneration,
                                                         preparationMailboxGeneration);
  }

  [[nodiscard]] bool IsDesignatedHdrConvergencePreparationLocked(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command) const
  {
    return command.IsValid() &&
           IsDesignatedHdrConvergenceAuthorizationLocked(command.authorization,
                                                         command.transitionGeneration,
                                                         command.outputCommandMailboxGeneration) &&
           m_pendingOutputSuccessor &&
           m_pendingOutputSuccessor->command.policy.desiredOutput.encoding ==
               command.desiredOutput.encoding &&
           m_pendingOutputSuccessor->command.policy.desiredOutput.mode == command.desiredOutput.mode;
  }

  [[nodiscard]] bool MatchesSdrTransitionPredecessorLocked(
      const WaylandSdrTransitionPredecessor& predecessor) const
  {
    if (!predecessor.IsValid())
      return false;
    if (predecessor.kind == WaylandSdrTransitionPredecessorKind::ABSENT)
      return !m_current && !m_activePhysical;
    if (!m_current || !predecessor.activeIdentity ||
        !SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity,
                                                       *predecessor.activeIdentity))
      return false;
    if (predecessor.kind == WaylandSdrTransitionPredecessorKind::HDR_ACTIVE)
    {
      return m_current->state == WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE &&
             m_activePhysical &&
             m_activePhysical->GetPreparedResourceGeneration() ==
                 predecessor.activeIdentity->GetPreparedResourceGeneration();
    }
    return predecessor.kind == WaylandSdrTransitionPredecessorKind::SDR_ACTIVE &&
           m_current->state == WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE &&
           !m_activePhysical;
  }

  [[nodiscard]] WaylandPendingOutputSuccessorStatus EvaluatePendingOutputSuccessorLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
  {
    if (m_closed)
      return WaylandPendingOutputSuccessorStatus::CLOSED;
    if (!m_pendingOutputSuccessor)
      return WaylandPendingOutputSuccessorStatus::ACCEPTED;

    const auto& current = m_pendingOutputSuccessor->command;
    if (command.qualificationGeneration < current.qualificationGeneration ||
        (command.qualificationGeneration == current.qualificationGeneration &&
         command.mailboxGeneration < current.mailboxGeneration))
    {
      return WaylandPendingOutputSuccessorStatus::STALE;
    }
    if (command.qualificationGeneration == current.qualificationGeneration &&
        command.mailboxGeneration == current.mailboxGeneration)
    {
      return current.authorization.IsValid() &&
                     SameActivationAuthorization(command.authorization, current.authorization)
                 ? WaylandPendingOutputSuccessorStatus::DUPLICATE
                 : WaylandPendingOutputSuccessorStatus::STALE;
    }
    return WaylandPendingOutputSuccessorStatus::ACCEPTED;
  }

  mutable std::mutex m_mutex;
  std::optional<WaylandAuthoritativeActiveOutputIdentity> m_eligibleCandidate;
  std::optional<WaylandAuthoritativeActiveOutputIdentity> m_promotionLease;
  std::optional<WaylandAuthoritativeActiveOutputSnapshot> m_current;
  std::optional<CWaylandImageDescriptionPromotedPhysicalHandle> m_provisional;
  std::optional<CWaylandImageDescriptionPromotedPhysicalHandle> m_activePhysical;
  // Platform-neutral GUI candidate/active/retiring authority, serialized by
  // this transaction mutex. Backend-specific physical ownership joins it in
  // Phase 10B; until then no live production path creates a GUI candidate.
  KODI::VIDEO::GuiCompositeParticipant m_guiParticipant;
  std::optional<WaylandReadyPhysicalPreparation> m_readyPhysicalPreparation;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>
      m_activePhysicalPreparation;
  std::vector<RetiringRecord> m_retiring;
  std::optional<WaylandActiveOutputRestorationObligation> m_restorationObligation;
  std::optional<WaylandActiveOutputRestorationLease> m_restorationLease;
  std::optional<WaylandSdrTransitionLease> m_sdrTransition;
  std::optional<uint64_t> m_sdrTransitionTicketId;
  std::optional<WaylandSdrPresentationBinding> m_sdrPresentationBinding;
  std::optional<WaylandPendingOutputSuccessor> m_pendingOutputSuccessor;
  std::optional<WaylandOutputSupersessionDivergence> m_supersessionDivergence;
  uint64_t m_cleanupOwnerIdentity{0};
  bool m_closed{false};
};

enum class WaylandActiveOutputPreNativeRestorationTaskStatus
{
  QUEUED,
  ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID,
};

struct WaylandPreNativeRestorationBarrierSnapshot
{
  uint64_t outstandingOperations{};
  bool closed{};
};

// This is deliberately a pre-native task boundary. The shared operation state owns only immutable
// qualification/lease data and the coordinator; it never retains CColorManager or a Wayland
// proxy. Closing the coordinator invalidates every task before its would-mutate hook can run.
class CWaylandActiveOutputPreNativeRestorationTaskBarrier
{
  class SdrTransitionPreflightOperation;
  class NativeSdrTransitionOperation;

public:
  using CurrentQualificationProvider = std::function<WaylandOutputMutationQualification()>;
  using CurrentSdrTransitionQualificationProvider =
      std::function<WaylandSdrTransitionQualification()>;
  using WouldMutateHook = std::function<void()>;
  using NativeMutationHook = std::function<bool()>;
  using RestorationTerminalHook = std::function<void(WaylandActivationMutationOutcome)>;
  using SdrTransitionTerminalHook =
      std::function<void(uint64_t,
                         WaylandActivationMutationOutcome,
                         WaylandSdrTransitionCommitResult)>;
  using MutationBegunHook = std::function<void()>;

  // The same lifetime barrier also protects normal output-transition preflight. This operation
  // intentionally ends at qualifiedWouldMutate: Slice A must not issue a Wayland mutation.
  [[nodiscard]] WaylandActiveOutputPreNativeRestorationTaskStatus EnqueueSdrTransitionPreflight(
      const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor>& executor,
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
      std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
      WaylandSdrTransitionLease lease,
      CurrentSdrTransitionQualificationProvider currentQualification,
      WouldMutateHook qualifiedWouldMutate,
      RestorationTerminalHook terminal,
      MutationBegunHook mutationBegun = {})
  {
    if (!executor || !coordinator || !ticketTracker || !lease.IsValid() || !currentQualification ||
        !qualifiedWouldMutate || !terminal)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;

    const auto state = m_state;
    {
      std::scoped_lock lock(state->mutex);
      if (state->closed)
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      ++state->outstanding;
    }

    auto operation = std::make_shared<SdrTransitionPreflightOperation>(
        std::move(coordinator), std::move(ticketTracker), std::move(lease),
        std::move(currentQualification), std::move(qualifiedWouldMutate), std::move(terminal),
        std::move(mutationBegun), state);
    const auto submission = executor->Enqueue(
        {[operation] { operation->Execute(); }, [operation] { operation->Reconcile(); }, 1});
    if (submission == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED;

    operation->Reconcile();
    switch (submission)
    {
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::OWNER_UNAVAILABLE;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
    }
    return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
  }

  // Slice B's normal SDR transaction. The delayed operation owns only shared coordinator/ticket
  // state, immutable command qualification, and an opaque native endpoint callback.
  [[nodiscard]] WaylandActiveOutputPreNativeRestorationTaskStatus EnqueueNativeSdrTransition(
      const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor>& executor,
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
      std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
      WaylandSdrTransitionLease lease,
      CurrentSdrTransitionQualificationProvider currentQualification,
      NativeMutationHook nativeMutation,
      SdrTransitionTerminalHook terminal,
      MutationBegunHook mutationBegun = {})
  {
    if (!executor || !coordinator || !ticketTracker || !lease.IsValid() || !currentQualification ||
        !nativeMutation || !terminal)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;

    const auto state = m_state;
    {
      std::scoped_lock lock(state->mutex);
      if (state->closed)
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      ++state->outstanding;
    }

    auto operation = std::make_shared<NativeSdrTransitionOperation>(
        std::move(coordinator), std::move(ticketTracker), std::move(lease),
        std::move(currentQualification), std::move(nativeMutation), std::move(terminal),
        std::move(mutationBegun), state);
    const auto submission = executor->Enqueue(
        {[operation] { operation->Execute(); }, [operation] { operation->Reconcile(); }, 1});
    if (submission == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED;

    operation->Reconcile();
    switch (submission)
    {
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::OWNER_UNAVAILABLE;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
    }
    return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
  }

  [[nodiscard]] WaylandActiveOutputPreNativeRestorationTaskStatus Enqueue(
      const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor>& executor,
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
      WaylandActiveOutputRestorationLease lease,
      CurrentQualificationProvider currentQualification,
      WouldMutateHook wouldMutate)
  {
    if (!executor || !coordinator || !lease.IsValid() || !currentQualification || !wouldMutate)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;

    const auto state = m_state;
    {
      std::scoped_lock lock(state->mutex);
      if (state->closed)
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      ++state->outstanding;
    }

    auto operation = std::make_shared<Operation>(std::move(coordinator), std::move(lease),
                                                 std::move(currentQualification),
                                                 std::move(wouldMutate), state);
    const auto submission = executor->Enqueue(
        {[operation] { operation->Execute(); }, [operation] { operation->Reconcile(); }, 1});
    if (submission == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED;

    operation->Reconcile();
    switch (submission)
    {
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::OWNER_UNAVAILABLE;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
    }
    return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
  }

  // The native extension keeps the pre-native lifetime barrier: every delayed reference is
  // shared state, never CColorManager. It performs both exact coordinator qualifications on the
  // Wayland owner thread and leaves the coordinator lock before ticket/native work.
  [[nodiscard]] WaylandActiveOutputPreNativeRestorationTaskStatus EnqueueNative(
      const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor>& executor,
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
      std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
      WaylandActiveOutputRestorationLease lease,
      CurrentQualificationProvider currentQualification,
      NativeMutationHook nativeMutation,
      RestorationTerminalHook terminal,
      MutationBegunHook mutationBegun = {})
  {
    if (!executor || !coordinator || !ticketTracker || !lease.IsValid() ||
        !currentQualification || !nativeMutation || !terminal)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;

    const auto state = m_state;
    {
      std::scoped_lock lock(state->mutex);
      if (state->closed)
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      ++state->outstanding;
    }

    auto operation = std::make_shared<NativeOperation>(
        std::move(coordinator), std::move(ticketTracker), std::move(lease),
        std::move(currentQualification), std::move(nativeMutation), std::move(terminal),
        std::move(mutationBegun), state);
    const auto submission = executor->Enqueue(
        {[operation] { operation->Execute(); }, [operation] { operation->Reconcile(); }, 1});
    if (submission == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED;

    operation->Reconcile();
    switch (submission)
    {
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::OWNER_UNAVAILABLE;
      case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
        return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
    }
    return WaylandActiveOutputPreNativeRestorationTaskStatus::INVALID;
  }

  // The caller closes/invalidate the coordinator before this wait. No coordinator lock is held
  // while awaiting owner-thread completion.
  [[nodiscard]] bool CloseAndDrain(std::chrono::milliseconds timeout)
  {
    const auto state = m_state;
    std::unique_lock lock(state->mutex);
    state->closed = true;
    return state->condition.wait_for(lock, timeout, [&state] { return state->outstanding == 0; });
  }

  [[nodiscard]] bool CloseAndDrain()
  {
    const auto state = m_state;
    std::unique_lock lock(state->mutex);
    state->closed = true;
    state->condition.wait(lock, [&state] { return state->outstanding == 0; });
    return true;
  }

  [[nodiscard]] uint64_t OutstandingTaskCount() const
  {
    std::scoped_lock lock(m_state->mutex);
    return m_state->outstanding;
  }

  [[nodiscard]] WaylandPreNativeRestorationBarrierSnapshot GetSnapshot() const
  {
    std::scoped_lock lock(m_state->mutex);
    return {m_state->outstanding, m_state->closed};
  }

private:
  struct SharedState
  {
    mutable std::mutex mutex;
    std::condition_variable condition;
    uint64_t outstanding{0};
    bool closed{false};
  };

  class Operation
  {
  public:
    Operation(std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
              WaylandActiveOutputRestorationLease lease,
              CurrentQualificationProvider currentQualification,
              WouldMutateHook wouldMutate,
              std::shared_ptr<SharedState> state)
      : m_coordinator(std::move(coordinator)),
        m_lease(std::move(lease)),
        m_currentQualification(std::move(currentQualification)),
        m_wouldMutate(std::move(wouldMutate)),
        m_state(std::move(state))
    {
    }

    void Execute()
    {
      if (m_coordinator && m_currentQualification &&
          m_coordinator->ValidateRestorationLease(m_lease, m_currentQualification()))
      {
        // This is intentionally the last action in the pre-native substrate. Future restoration
        // supplies the native mutation only after this exact owner-thread qualification succeeds.
        m_wouldMutate();
      }
      if (m_coordinator)
        static_cast<void>(m_coordinator->ReleaseRestorationLease(m_lease));
      Complete();
    }

    void Reconcile()
    {
      if (m_coordinator)
        static_cast<void>(m_coordinator->ReleaseRestorationLease(m_lease));
      Complete();
    }

  private:
    void Complete()
    {
      if (m_complete.exchange(true))
        return;
      std::scoped_lock lock(m_state->mutex);
      if (m_state->outstanding != 0)
        --m_state->outstanding;
      m_state->condition.notify_all();
    }

    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
    const WaylandActiveOutputRestorationLease m_lease;
    const CurrentQualificationProvider m_currentQualification;
    const WouldMutateHook m_wouldMutate;
    const std::shared_ptr<SharedState> m_state;
    std::atomic_bool m_complete{false};
  };

  class NativeOperation
  {
  public:
    NativeOperation(std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
                    std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
                    WaylandActiveOutputRestorationLease lease,
                    CurrentQualificationProvider currentQualification,
                    NativeMutationHook nativeMutation,
                    RestorationTerminalHook terminal,
                    MutationBegunHook mutationBegun,
                    std::shared_ptr<SharedState> state)
      : m_coordinator(std::move(coordinator)),
        m_ticketTracker(std::move(ticketTracker)),
        m_lease(std::move(lease)),
        m_currentQualification(std::move(currentQualification)),
        m_nativeMutation(std::move(nativeMutation)),
        m_terminal(std::move(terminal)),
        m_mutationBegun(std::move(mutationBegun)),
        m_state(std::move(state))
    {
    }

    void Execute()
    {
      WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION};
      bool releaseLease{true};
      try
      {
        if (!m_coordinator || !m_ticketTracker || !m_currentQualification || !m_nativeMutation ||
            !m_coordinator->ValidateRestorationLease(m_lease, m_currentQualification()))
        {
          Finish(outcome, releaseLease);
          return;
        }

        const auto claim = m_ticketTracker->ClaimRestoration(m_lease.qualification.operation);
        if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || claim.ticketId == 0 ||
            !m_coordinator->ValidateRestorationLease(m_lease, m_currentQualification()))
        {
          if (claim.ticketId != 0)
          {
            m_ticketTracker->Revoke();
            outcome = m_ticketTracker->BeginMutation(claim.ticketId).outcome;
          }
          Finish(outcome, releaseLease);
          return;
        }

        const auto begin = m_ticketTracker->BeginMutation(claim.ticketId);
        outcome = begin.outcome;
        if (outcome != WaylandActivationMutationOutcome::MUTATION_BEGUN)
        {
          Finish(outcome, releaseLease);
          return;
        }

        if (m_mutationBegun)
          m_mutationBegun();

        // BeginMutation and the native call cannot share either mutex. Revalidate once more at
        // the native edge so an active-output revocation that does not itself touch the ticket
        // tracker cannot permit a stale pre-mutation restore.
        if (!m_coordinator->ValidateRestorationLease(m_lease, m_currentQualification()))
        {
          outcome = m_ticketTracker->AbortBeforeNative(claim.ticketId).outcome;
          Finish(outcome, releaseLease);
          return;
        }

        bool nativeSucceeded{false};
        try
        {
          nativeSucceeded = m_nativeMutation();
        }
        catch (...)
        {
          nativeSucceeded = false;
        }
        // Central revocation owns authority. If it won after BeginMutation, retain the native
        // physical-completion evidence but never report a successful restoration transaction.
        if (!m_coordinator->ValidateRestorationLease(m_lease, m_currentQualification()))
          m_ticketTracker->Revoke();
        outcome = m_ticketTracker->Complete(claim.ticketId, nativeSucceeded).outcome;
        if (outcome == WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED)
        {
          releaseLease = !m_coordinator->CompleteRestoration(
              m_lease, m_currentQualification(), outcome);
        }
        Finish(outcome, releaseLease);
      }
      catch (...)
      {
        Finish(WaylandActivationMutationOutcome::MUTATION_FAILED, true);
      }
    }

    void Reconcile()
    {
      Finish(WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION, true);
    }

  private:
    void Finish(WaylandActivationMutationOutcome outcome, bool releaseLease)
    {
      if (m_finished.exchange(true))
        return;
      if (releaseLease && m_coordinator)
        static_cast<void>(m_coordinator->ReleaseRestorationLease(m_lease));
      if (m_terminal)
        m_terminal(outcome);
      std::scoped_lock lock(m_state->mutex);
      if (m_state->outstanding != 0)
        --m_state->outstanding;
      m_state->condition.notify_all();
    }

    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
    const std::shared_ptr<CWaylandActivationMutationTicketTracker> m_ticketTracker;
    const WaylandActiveOutputRestorationLease m_lease;
    const CurrentQualificationProvider m_currentQualification;
    const NativeMutationHook m_nativeMutation;
    const RestorationTerminalHook m_terminal;
    const MutationBegunHook m_mutationBegun;
    const std::shared_ptr<SharedState> m_state;
    std::atomic_bool m_finished{false};
  };

  class NativeSdrTransitionOperation
  {
  public:
    NativeSdrTransitionOperation(
        std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
        std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
        WaylandSdrTransitionLease lease,
        CurrentSdrTransitionQualificationProvider currentQualification,
        NativeMutationHook nativeMutation,
        SdrTransitionTerminalHook terminal,
        MutationBegunHook mutationBegun,
        std::shared_ptr<SharedState> state)
      : m_coordinator(std::move(coordinator)),
        m_ticketTracker(std::move(ticketTracker)),
        m_lease(std::move(lease)),
        m_currentQualification(std::move(currentQualification)),
        m_nativeMutation(std::move(nativeMutation)),
        m_terminal(std::move(terminal)),
        m_mutationBegun(std::move(mutationBegun)),
        m_state(std::move(state))
    {
    }

    void Execute()
    {
      WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION};
      WaylandSdrTransitionCommitResult commit;
      uint64_t ticketId{0};
      try
      {
        if (!m_coordinator || !m_ticketTracker || !m_currentQualification || !m_nativeMutation ||
            !m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          Finish(ticketId, outcome, commit);
          return;
        }

        const auto claim = m_ticketTracker->ClaimOutputMutation(
            WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
        ticketId = claim.ticketId;
        if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || ticketId == 0 ||
            !m_coordinator->BindSdrTransitionTicket(m_lease, ticketId) ||
            !m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          if (ticketId != 0)
          {
            m_ticketTracker->Revoke();
            outcome = m_ticketTracker->BeginMutation(ticketId).outcome;
          }
          Finish(ticketId, outcome, commit);
          return;
        }

        outcome = m_ticketTracker->BeginMutation(ticketId).outcome;
        if (outcome != WaylandActivationMutationOutcome::MUTATION_BEGUN)
        {
          Finish(ticketId, outcome, commit);
          return;
        }
        if (m_mutationBegun)
          m_mutationBegun();

        // Native-adjacent revalidation closes the BeginMutation race without altering candidate
        // activation semantics. No coordinator mutex is retained across the endpoint call.
        if (!m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          outcome = m_ticketTracker->AbortBeforeNative(ticketId).outcome;
          Finish(ticketId, outcome, commit);
          return;
        }

        bool nativeSucceeded{false};
        try
        {
          nativeSucceeded = m_nativeMutation();
        }
        catch (...)
        {
          nativeSucceeded = false;
        }

        // A revocation/supersession that wins while the native call is in flight must make the
        // first terminal ticket evidence non-authoritative before it is frozen.
        if (!m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
          m_ticketTracker->Revoke();
        outcome = m_ticketTracker->Complete(ticketId, nativeSucceeded).outcome;

        if (outcome == WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS)
        {
          commit = m_coordinator->CommitSdrTransition(
              m_lease, m_currentQualification(), {ticketId, outcome});
        }
        else if (outcome == WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE)
        {
          if (m_coordinator->RecordSdrTransitionSupersession(m_lease, {ticketId, outcome}))
            commit.status = WaylandSdrTransitionCommitStatus::DIVERGED;
        }
        Finish(ticketId, outcome, commit);
      }
      catch (...)
      {
        Finish(ticketId, WaylandActivationMutationOutcome::MUTATION_FAILED, commit);
      }
    }

    void Reconcile()
    {
      Finish(0, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION, {});
    }

  private:
    void Finish(uint64_t ticketId,
                WaylandActivationMutationOutcome outcome,
                WaylandSdrTransitionCommitResult commit)
    {
      if (m_finished.exchange(true))
        return;
      if (m_coordinator)
        static_cast<void>(m_coordinator->ReleaseSdrTransitionLease(m_lease));
      if (m_terminal)
        m_terminal(ticketId, outcome, commit);
      std::scoped_lock lock(m_state->mutex);
      if (m_state->outstanding != 0)
        --m_state->outstanding;
      m_state->condition.notify_all();
    }

    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
    const std::shared_ptr<CWaylandActivationMutationTicketTracker> m_ticketTracker;
    const WaylandSdrTransitionLease m_lease;
    const CurrentSdrTransitionQualificationProvider m_currentQualification;
    const NativeMutationHook m_nativeMutation;
    const SdrTransitionTerminalHook m_terminal;
    const MutationBegunHook m_mutationBegun;
    const std::shared_ptr<SharedState> m_state;
    std::atomic_bool m_finished{false};
  };

  class SdrTransitionPreflightOperation
  {
  public:
    SdrTransitionPreflightOperation(
        std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator,
        std::shared_ptr<CWaylandActivationMutationTicketTracker> ticketTracker,
        WaylandSdrTransitionLease lease,
        CurrentSdrTransitionQualificationProvider currentQualification,
        WouldMutateHook qualifiedWouldMutate,
        RestorationTerminalHook terminal,
        MutationBegunHook mutationBegun,
        std::shared_ptr<SharedState> state)
      : m_coordinator(std::move(coordinator)),
        m_ticketTracker(std::move(ticketTracker)),
        m_lease(std::move(lease)),
        m_currentQualification(std::move(currentQualification)),
        m_qualifiedWouldMutate(std::move(qualifiedWouldMutate)),
        m_terminal(std::move(terminal)),
        m_mutationBegun(std::move(mutationBegun)),
        m_state(std::move(state))
    {
    }

    void Execute()
    {
      WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION};
      try
      {
        if (!m_coordinator || !m_ticketTracker || !m_currentQualification ||
            !m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          Finish(outcome);
          return;
        }

        const auto claim = m_ticketTracker->ClaimOutputMutation(
            WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
        if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || claim.ticketId == 0 ||
            !m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          if (claim.ticketId != 0)
          {
            m_ticketTracker->Revoke();
            outcome = m_ticketTracker->BeginMutation(claim.ticketId).outcome;
          }
          Finish(outcome);
          return;
        }

        outcome = m_ticketTracker->BeginMutation(claim.ticketId).outcome;
        if (outcome != WaylandActivationMutationOutcome::MUTATION_BEGUN)
        {
          Finish(outcome);
          return;
        }
        if (m_mutationBegun)
          m_mutationBegun();

        // The coordinator owns transition authority. This is the same final pre-native race
        // check as restoration, but no mutation is made by the Slice-A preflight hook.
        if (!m_coordinator->ValidateSdrTransitionLease(m_lease, m_currentQualification()))
        {
          outcome = m_ticketTracker->AbortBeforeNative(claim.ticketId).outcome;
          Finish(outcome);
          return;
        }

        m_qualifiedWouldMutate();
        outcome = m_ticketTracker->AbortBeforeNative(claim.ticketId).outcome;
        Finish(outcome);
      }
      catch (...)
      {
        Finish(WaylandActivationMutationOutcome::MUTATION_FAILED);
      }
    }

    void Reconcile() { Finish(WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION); }

  private:
    void Finish(WaylandActivationMutationOutcome outcome)
    {
      if (m_finished.exchange(true))
        return;
      if (m_coordinator)
        static_cast<void>(m_coordinator->ReleaseSdrTransitionLease(m_lease));
      if (m_terminal)
        m_terminal(outcome);
      std::scoped_lock lock(m_state->mutex);
      if (m_state->outstanding != 0)
        --m_state->outstanding;
      m_state->condition.notify_all();
    }

    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
    const std::shared_ptr<CWaylandActivationMutationTicketTracker> m_ticketTracker;
    const WaylandSdrTransitionLease m_lease;
    const CurrentSdrTransitionQualificationProvider m_currentQualification;
    const WouldMutateHook m_qualifiedWouldMutate;
    const RestorationTerminalHook m_terminal;
    const MutationBegunHook m_mutationBegun;
    const std::shared_ptr<SharedState> m_state;
    std::atomic_bool m_finished{false};
  };

  const std::shared_ptr<SharedState> m_state{std::make_shared<SharedState>()};
};

class CWaylandActiveOutputAuthorityTarget final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  explicit CWaylandActiveOutputAuthorityTarget(
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator =
          std::make_shared<CWaylandActiveOutputTransactionCoordinator>())
    : m_coordinator(std::move(coordinator))
  {
  }
  [[nodiscard]] KODI::VIDEO::VideoAuthorityRevocationTarget GetTarget() const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY;
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingKind GetBindingKind()
      const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityDeferredBindingKind::PRODUCTION;
  }

  [[nodiscard]] WaylandActiveOutputCommitStatus Commit(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& currentQualification,
      WaylandActivationMutationOutcome completionOutcome)
  {
    return m_coordinator ? m_coordinator->CommitLogicalModel(candidate, currentQualification,
                                                              completionOutcome)
                         : WaylandActiveOutputCommitStatus::INVALID;
  }

  [[nodiscard]] bool QualifyCandidate(
      const WaylandActivationReceiverQualification& qualification,
      WaylandActivationReceiverStatus receiverStatus,
      uint64_t preparationTransitionGeneration = 0,
      uint64_t preparationMailboxGeneration = 0)
  {
    return m_coordinator && m_coordinator->QualifyCandidate(
                                qualification, receiverStatus, preparationTransitionGeneration,
                                preparationMailboxGeneration);
  }

  [[nodiscard]] bool QualifySdrUnsetCandidate(
      const WaylandSdrUnsetOutputQualification& qualification)
  {
    return m_coordinator && m_coordinator->QualifySdrUnsetCandidate(qualification);
  }

  [[nodiscard]] WaylandActiveOutputCommitStatus CommitSdrUnset(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandSdrUnsetOutputQualification& currentQualification,
      WaylandActivationMutationOutcome completionOutcome)
  {
    return m_coordinator
               ? m_coordinator->CommitSdrUnsetLogicalModel(candidate, currentQualification,
                                                            completionOutcome)
               : WaylandActiveOutputCommitStatus::INVALID;
  }

  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot> GetSnapshot() const
  {
    return m_coordinator ? m_coordinator->GetSnapshot() : std::nullopt;
  }

  [[nodiscard]] std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> GetCoordinator() const
  {
    return m_coordinator;
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest& request) override
  {
    using namespace KODI::VIDEO;
    constexpr auto target = VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY;

    if (request.target != target ||
        ValidateVideoAuthorityRevocationRequest(request.revocation) !=
            VideoAuthorityRevocationValidationStatus::VALID)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }

    const auto* rules = GetVideoAuthorityRevocationTargetRules(request.revocation.event);
    bool mapped = false;
    if (rules)
    {
      for (const auto& rule : *rules)
        mapped = mapped || rule.target == target;
    }
    if (!mapped)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }

    if (!m_coordinator)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }
    auto work = m_coordinator->RevokeTransaction();
    bool retirementSubmissionFailed = false;
    for (const auto& retirement : m_coordinator->RetryPendingRetirements())
    {
      retirementSubmissionFailed = retirementSubmissionFailed ||
                                   retirement == WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED ||
                                   retirement == WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE ||
                                   retirement == WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK;
    }

    std::optional<VideoAuthorityCleanupObligationSnapshot> cleanup;
    const auto observation = m_coordinator->GetCleanupObservation(0);
    const auto physical = observation && observation->completion
                              ? observation->completion->GetSnapshot()
                              : WaylandImageDescriptionPhysicalCompletionSnapshot{};
    if (observation && m_coordinator->GetCleanupOwnerIdentity() != 0 &&
        observation->preparedResourceGeneration != 0)
    {
      cleanup = VideoAuthorityCleanupObligationSnapshot{
          target, physical.complete ? VideoAuthorityCleanupState::COMPLETE
                                    : VideoAuthorityCleanupState::PENDING,
          VideoAuthorityCleanupIdentity{m_coordinator->GetCleanupOwnerIdentity(),
                                        observation->preparedResourceGeneration},
          VideoAuthorityCleanupDiagnostic::NATIVE_RESOURCE_RETIREMENT};
    }
    if (retirementSubmissionFailed)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED,
              cleanup ? VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL
                      : (work.logicalAuthorityRevoked ? VideoAuthorityTargetObligation::LOGICAL_AUTHORITY
                                                      : VideoAuthorityTargetObligation::NONE),
              VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED, std::move(cleanup)};
    }
    if (cleanup)
    {
      return {target,
              physical.complete ? VideoAuthorityTargetOutcome::CLEANUP_COMPLETE
                                : VideoAuthorityTargetOutcome::CLEANUP_PENDING,
              VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
              VideoAuthorityTargetFailureReason::NONE, std::move(cleanup)};
    }
    if (!work.logicalAuthorityRevoked)
    {
      return {target, VideoAuthorityTargetOutcome::NO_OBLIGATION,
              VideoAuthorityTargetObligation::NONE, VideoAuthorityTargetFailureReason::NONE,
              std::nullopt};
    }

    return {target, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
            VideoAuthorityTargetObligation::LOGICAL_AUTHORITY,
            VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  }

private:
  const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
};

// Observational secondary channel for the bounded second transaction cleanup record. It neither
// owns nor retires a physical resource.
class CWaylandActiveOutputCleanupObligationReporter final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  explicit CWaylandActiveOutputCleanupObligationReporter(
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator)
    : m_coordinator(std::move(coordinator))
  {
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityRevocationTarget GetTarget() const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER;
  }
  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingKind GetBindingKind()
      const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityDeferredBindingKind::PRODUCTION;
  }
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest& request) override
  {
    using namespace KODI::VIDEO;
    constexpr auto target = VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER;
    if (!m_coordinator || request.target != target ||
        ValidateVideoAuthorityRevocationRequest(request.revocation) !=
            VideoAuthorityRevocationValidationStatus::VALID)
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    const auto* rules = GetVideoAuthorityRevocationTargetRules(request.revocation.event);
    bool mapped = false;
    if (rules)
    {
      for (const auto& rule : *rules)
        mapped = mapped || rule.target == target;
    }
    if (!mapped)
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    const auto observation = m_coordinator->GetCleanupObservation(1);
    if (!observation || observation->preparedResourceGeneration == 0 ||
        m_coordinator->GetCleanupOwnerIdentity() == 0)
      return {target, VideoAuthorityTargetOutcome::NO_OBLIGATION,
              VideoAuthorityTargetObligation::NONE, VideoAuthorityTargetFailureReason::NONE,
              std::nullopt};
    const auto physical = observation->completion ? observation->completion->GetSnapshot()
                                                  : WaylandImageDescriptionPhysicalCompletionSnapshot{};
    const auto state = physical.complete ? VideoAuthorityCleanupState::COMPLETE
                                         : VideoAuthorityCleanupState::PENDING;
    return {target,
            physical.complete ? VideoAuthorityTargetOutcome::CLEANUP_COMPLETE
                              : VideoAuthorityTargetOutcome::CLEANUP_PENDING,
            VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
            VideoAuthorityTargetFailureReason::NONE,
            VideoAuthorityCleanupObligationSnapshot{
                target, state,
                VideoAuthorityCleanupIdentity{m_coordinator->GetCleanupOwnerIdentity(),
                                              observation->preparedResourceGeneration},
                VideoAuthorityCleanupDiagnostic::NATIVE_RESOURCE_RETIREMENT}};
  }
private:
  const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> m_coordinator;
};

} // namespace KODI::WINDOWING::WAYLAND

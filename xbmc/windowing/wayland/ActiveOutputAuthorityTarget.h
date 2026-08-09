/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ActivationMailboxAuthorityTarget.h"
#include "ImageDescriptionPreparation.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandAuthoritativeActiveOutputState
{
  IMAGE_DESCRIPTION_ACTIVE,
  SDR_UNSET_ACTIVE,
};

struct WaylandAuthoritativeActiveOutputIdentity
{
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t imageDescriptionMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailboxRequestGeneration != 0 &&
           imageDescriptionMailboxRequestGeneration != 0 && surfaceLifetimeToken != 0 &&
           outputLifetimeGeneration != 0 && bindingGeneration != 0 && authorization.IsValid() &&
           preparedResourceGeneration != 0;
  }
};

[[nodiscard]] inline WaylandAuthoritativeActiveOutputIdentity
MakeWaylandAuthoritativeActiveOutputIdentity(
    const WaylandActivationReceiverQualification& qualification)
{
  return {qualification.surfaceMailboxRequestGeneration,
          qualification.imageDescriptionMailboxRequestGeneration,
          qualification.surfaceLifetimeToken,
          qualification.outputLifetimeGeneration,
          qualification.bindingGeneration,
          qualification.authorization,
          qualification.preparedResourceGeneration};
}

[[nodiscard]] inline bool SameWaylandAuthoritativeActiveOutputIdentity(
    const WaylandAuthoritativeActiveOutputIdentity& left,
    const WaylandAuthoritativeActiveOutputIdentity& right)
{
  return left.surfaceMailboxRequestGeneration == right.surfaceMailboxRequestGeneration &&
         left.imageDescriptionMailboxRequestGeneration ==
             right.imageDescriptionMailboxRequestGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputLifetimeGeneration == right.outputLifetimeGeneration &&
         left.bindingGeneration == right.bindingGeneration &&
         left.preparedResourceGeneration == right.preparedResourceGeneration &&
         SameActivationAuthorization(left.authorization, right.authorization);
}

struct WaylandAuthoritativeActiveOutputSnapshot
{
  WaylandAuthoritativeActiveOutputIdentity identity;
  WaylandAuthoritativeActiveOutputState state{
      WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};

  [[nodiscard]] bool IsValid() const { return identity.IsValid(); }
};

enum class WaylandActiveOutputCommitStatus
{
  INSTALLED,
  REPLACED,
  DUPLICATE,
  NOT_AUTHORITATIVE,
  STALE,
  INVALID,
};

struct WaylandActiveOutputPromotionLease
{
  WaylandAuthoritativeActiveOutputIdentity identity;

  [[nodiscard]] bool IsValid() const { return identity.IsValid(); }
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
                                      WaylandActivationReceiverStatus receiverStatus)
  {
    std::scoped_lock lock(m_mutex);
    if (m_closed || receiverStatus != WaylandActivationReceiverStatus::READY ||
        !qualification.IsValid() || qualification.revoked)
    {
      m_eligibleCandidate.reset();
      return false;
    }
    m_eligibleCandidate = MakeWaylandAuthoritativeActiveOutputIdentity(qualification);
    return true;
  }

  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot> GetSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    return m_current;
  }

  [[nodiscard]] WaylandActiveOutputPromotionStatus ReservePromotion(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& qualification,
      WaylandActiveOutputPromotionLease& lease)
  {
    if (!candidate.IsValid() || !qualification.IsValid() || qualification.revoked ||
        !SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeActiveOutputIdentity(qualification)))
      return WaylandActiveOutputPromotionStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return WaylandActiveOutputPromotionStatus::CLOSED;
    // Capacity reclamation only: completed records remain observable until a later ownership
    // transition needs bounded record capacity. Observation itself never erases them.
    PruneCompletedRetirementsLocked();
    if (m_promotionLease || m_provisional || HasUnresolvedRetirementLocked() ||
        !m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity))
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
        handle.GetPreparedResourceGeneration() != lease.identity.preparedResourceGeneration)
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

  [[nodiscard]] WaylandActiveOutputPromotionCommitResult CommitPromotion(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& qualification,
      WaylandActivationMutationOutcome outcome)
  {
    if (!candidate.IsValid() || !qualification.IsValid() || qualification.revoked)
      return {WaylandActiveOutputPromotionStatus::INVALID, false};
    if (outcome != WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
      return {WaylandActiveOutputPromotionStatus::NOT_AUTHORITATIVE, false};
    if (!SameWaylandAuthoritativeActiveOutputIdentity(
            candidate.identity, MakeWaylandAuthoritativeActiveOutputIdentity(qualification)))
      return {WaylandActiveOutputPromotionStatus::STALE, false};

    std::scoped_lock lock(m_mutex);
    if (m_closed)
      return {WaylandActiveOutputPromotionStatus::CLOSED, false};
    if (!m_promotionLease || !m_provisional ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_promotionLease, candidate.identity) ||
        m_provisional->GetPreparedResourceGeneration() != candidate.identity.preparedResourceGeneration)
      return {WaylandActiveOutputPromotionStatus::STALE, false};

    const auto previousActive = m_current;
    bool retirementAttemptRequired{false};
    if (m_activePhysical && previousActive)
    {
      auto retiring = std::move(*m_activePhysical);
      retirementAttemptRequired = RememberRetirementLocked(
          WaylandActiveOutputCleanupObservation::TransactionRole::SECONDARY_RETIREMENT,
          previousActive->identity, std::move(retiring));
    }
    m_activePhysical.emplace(std::move(*m_provisional));
    m_provisional.reset();
    m_promotionLease.reset();
    m_current = candidate;
    return {WaylandActiveOutputPromotionStatus::COMMITTED, retirementAttemptRequired};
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
        handle.GetPreparedResourceGeneration() != lease.identity.preparedResourceGeneration)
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
    if (!candidate.IsValid() || !currentQualification.IsValid() || currentQualification.revoked)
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
    m_current = candidate;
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
    return !m_closed && !m_promotionLease && !m_provisional && !m_restorationObligation &&
           !HasUnresolvedRetirementLocked();
  }

  [[nodiscard]] bool RecordNonAuthoritativePhysicalCompletion(
      const WaylandAuthoritativeActiveOutputIdentity& physicalCandidate,
      WaylandActivationMutationOutcome outcome)
  {
    if (!physicalCandidate.IsValid() ||
        outcome != WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE)
      return false;
    std::scoped_lock lock(m_mutex);
    if (m_closed || !m_current || !m_current->identity.IsValid())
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

private:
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
    if (!identity.IsValid() || !handle.IsValid() ||
        identity.preparedResourceGeneration != handle.GetPreparedResourceGeneration())
      return false;
    m_retiring.push_back(
        {role, identity, handle.GetPreparedResourceGeneration(), handle.GetCompletionRecord(),
         std::make_shared<CWaylandImageDescriptionPromotedPhysicalHandle>(std::move(handle))});
    return true;
  }

  mutable std::mutex m_mutex;
  std::optional<WaylandAuthoritativeActiveOutputIdentity> m_eligibleCandidate;
  std::optional<WaylandAuthoritativeActiveOutputIdentity> m_promotionLease;
  std::optional<WaylandAuthoritativeActiveOutputSnapshot> m_current;
  std::optional<CWaylandImageDescriptionPromotedPhysicalHandle> m_provisional;
  std::optional<CWaylandImageDescriptionPromotedPhysicalHandle> m_activePhysical;
  std::vector<RetiringRecord> m_retiring;
  std::optional<WaylandActiveOutputRestorationObligation> m_restorationObligation;
  uint64_t m_cleanupOwnerIdentity{0};
  bool m_closed{false};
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
      WaylandActivationReceiverStatus receiverStatus)
  {
    return m_coordinator && m_coordinator->QualifyCandidate(qualification, receiverStatus);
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

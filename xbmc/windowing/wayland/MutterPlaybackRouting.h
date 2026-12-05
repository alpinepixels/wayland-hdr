/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigTransactionOwner.h"
#include "windowing/DisplayAdaptation.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// Value-only application/worker ingress. All operations, including the native
// owner's final authorization and possible-send step, hold mutex. No D-Bus
// objects or callbacks are exposed to a policy caller.
struct MutterPlaybackRouting
{
  using Kind = PhysicalDisplayTransactionOutcomeKind;
  using Release = NativeConfigurationReleaseState;
  using Publication = PhysicalDisplayIntentPublicationResult;
  using Withdrawal = PhysicalDisplayIntentWithdrawalResult;
  using Time = std::chrono::steady_clock::time_point;

  mutable std::mutex mutex;
  std::atomic<bool> requested{false}; // native mutation opt-in
  std::atomic<bool> observing{false}; // read-only observation has its own service lifetime
  bool selected{}; // sticky for this window-system lifetime once associated
  bool permitted{};
  // Discovery and idle observation are owner-polled even before selection.
  bool observationPending{};
  std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> snapshot;
  // Read-only colour witness of the associated monitor. Published by every exact
  // observation, including the read-only probe, before and without selection.
  std::optional<bool> observedOutputHdr;
  std::optional<PlaybackDisplayModeAuthorization> authorization;
  std::optional<PhysicalDisplayModeIntent> intent;
  std::optional<PhysicalDisplayModeObservation> admitted;
  std::optional<PhysicalDisplayTransactionOutcome> outcome;
  std::optional<PlaybackSessionIdentity> releaseSession;
  bool withdrawn{};
  bool releaseFailed{};
  std::uint64_t transactionSequence{};
  std::map<std::uint64_t, std::uint64_t> issuerSequences;

  [[nodiscard]] bool Outstanding() const
  {
    return releaseSession || (outcome && (outcome->outcome == Kind::PENDING_ADMISSION ||
                       !outcome->CanStartAnotherNativeTransaction()));
  }

  // Only an admitted, actively progressing native transaction excludes a new
  // renderer activation. A queued intent must not exclude the activation it
  // is waiting behind; terminal uncertainty still blocks native writes via
  // Outstanding(), but must not indefinitely prohibit ordinary rendering.
  [[nodiscard]] bool BlocksRuntimeActivation() const
  {
    return selected && outcome &&
           (outcome->outcome == Kind::PREPARED || outcome->outcome == Kind::SUBMITTED ||
            outcome->outcome == Kind::ACKNOWLEDGED);
  }

  [[nodiscard]] bool DeferNativePreparation(
      bool presentationTransitionInFlight, Time now,
      std::optional<DisplayAdaptationPolicyRevision> policy) const
  {
    return presentationTransitionInFlight && outcome &&
           outcome->outcome == Kind::PENDING_ADMISSION && Authorized(now, policy);
  }

  [[nodiscard]] bool PollNeeded() const
  {
    if (releaseFailed || (outcome && outcome->outcome == Kind::UNRESOLVED_AFTER_SUBMISSION))
      return false;
    return observationPending || releaseSession || (outcome && Outstanding());
  }

  void Reset()
  {
    requested.store(false, std::memory_order_release);
    observing.store(false, std::memory_order_release);
    observedOutputHdr.reset();
    selected = permitted = observationPending = withdrawn = releaseFailed = false;
    snapshot.reset();
    authorization.reset();
    intent.reset();
    admitted.reset();
    outcome.reset();
    releaseSession.reset();
    transactionSequence = 0;
    issuerSequences.clear();
  }

  [[nodiscard]] PhysicalDisplayAdaptationBackendStatus Status() const
  {
    const bool qualified = snapshot && snapshot->HasQualifiedCurrentMode();
    const bool available = selected && permitted && qualified && !outcome && !releaseSession;
    return {selected, qualified, qualified, qualified && permitted, available,
            Outstanding(), available && snapshot->currentObservation->colour.HasCompleteWitness()};
  }

  void InvalidateObservation()
  {
    permitted = false;
    snapshot.reset();
    observedOutputHdr.reset();
  }

  void Authorize(PlaybackDisplayModeAuthorization value)
  {
    if (!value.IsValid())
      return;
    if (authorization)
    {
      const auto& old = *authorization;
      if (value.session.value < old.session.value ||
          (value.session == old.session &&
           (value.contentRevision.value < old.contentRevision.value ||
            (old.stopped && !value.stopped))))
        return;
      if (value.session == old.session && value.contentRevision == old.contentRevision &&
          old.IsRevoked())
      {
        value.itemBoundary = value.itemBoundary || old.itemBoundary;
        value.stopped = value.stopped || old.stopped;
      }
    }
    authorization = value;
  }

  [[nodiscard]] bool Authorized(Time now,
                               std::optional<DisplayAdaptationPolicyRevision> policy) const
  {
    if (!intent || withdrawn || intent->IsExpired(now) || !policy || intent->policyRevision != policy)
      return false;
    if (intent->purpose == DisplayModeRequestPurpose::PLAYBACK_RESTORATION)
      return true; // independently published restoration intent, not playback authorization
    return authorization && !authorization->IsRevoked() &&
           intent->session == std::optional{authorization->session} &&
           intent->contentRevision == std::optional{authorization->contentRevision} &&
           (intent->configuration.IsLegacyModeOnly() ||
            intent->nativeColourRequirement == authorization->nativeColourRequirement);
  }

  [[nodiscard]] Publication Publish(PhysicalDisplayModeIntent value, Time now)
  {
    if (!selected)
      return Publication::UNSUPPORTED;
    if (outcome || releaseSession || !snapshot || !permitted)
      return Publication::TEMPORARILY_UNAVAILABLE;
    if (!value.IsConfigurationValid() || !value.displaySession ||
        value.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
        AssessPhysicalDisplayConfiguration(value, *snapshot, now).decision !=
            PhysicalDisplayConfigurationDecision::CHANGE_REQUIRED)
      return Publication::REJECTED;
    const auto issuer = issuerSequences.find(value.identity.issuerLifetime);
    if ((issuer != issuerSequences.end() && value.identity.sequence <= issuer->second) ||
        (issuer == issuerSequences.end() && issuerSequences.size() >= 8))
      return Publication::REJECTED;
    issuerSequences[value.identity.issuerLifetime] = value.identity.sequence;
    admitted = snapshot->currentObservation;
    intent = std::move(value);
    outcome = PhysicalDisplayTransactionOutcome{};
    outcome->request = intent->identity;
    outcome->origin = intent->origin;
    outcome->outcome = Kind::PENDING_ADMISSION;
    withdrawn = false;
    return Publication::ACCEPTED;
  }

  [[nodiscard]] Withdrawal Withdraw(const DisplayModeRequestIdentity& identity)
  {
    if (!outcome || outcome->request != identity)
      return Withdrawal::NOT_FOUND;
    if (outcome->HasOutstandingNativeReconciliation())
      return Withdrawal::ALREADY_SUBMITTED;
    if (outcome->outcome == Kind::PENDING_ADMISSION)
    {
      FinishBeforeSubmission(Kind::SUPERSEDED_BEFORE_SUBMISSION);
      return Withdrawal::WITHDRAWN_BEFORE_PREPARATION;
    }
    if (outcome->outcome == Kind::PREPARED)
    {
      withdrawn = true;
      return Withdrawal::PREPARATION_CANCELLATION_REQUESTED;
    }
    return Withdrawal::ALREADY_TERMINAL;
  }

  [[nodiscard]] bool Prepare(const BackendScopedDisplayIdentity& owner, std::uint64_t lifetime)
  {
    if (!intent || !admitted || !outcome || outcome->outcome != Kind::PENDING_ADMISSION ||
        !owner.IsValid() || !lifetime || transactionSequence == std::numeric_limits<std::uint64_t>::max())
      return false;
    auto candidate = *outcome;
    candidate.transaction = PhysicalDisplayTransactionIdentity{owner, lifetime, ++transactionSequence,
                                                                intent->identity};
    candidate.outcome = Kind::PREPARED;
    candidate.nativeConfiguration = Release::OWNED;
    if (!intent->configuration.IsLegacyModeOnly())
      candidate.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
          *candidate.transaction, *admitted};
    if (!MatchesPlaybackDisplayConfigurationOutcome(candidate, *intent))
      return false;
    outcome = std::move(candidate);
    return true;
  }

  void Submitted()
  {
    if (outcome && outcome->outcome == Kind::PREPARED)
      outcome->outcome = Kind::SUBMITTED;
  }

  void FinishBeforeSubmission(Kind kind)
  {
    if (!outcome || outcome->HasOutstandingNativeReconciliation())
      return;
    outcome->outcome = kind;
    if (outcome->transaction)
      outcome->nativeConfiguration = Release::RELEASED;
  }

  void Unresolved()
  {
    Submitted();
    if (outcome && outcome->HasOutstandingNativeReconciliation())
      outcome->outcome = Kind::UNRESOLVED_AFTER_SUBMISSION;
  }

  // A terminal pre-mutation denial is not physical success. For colour-aware
  // requests publish an independently qualified baseline witness if available;
  // otherwise the shared policy must retain its unattributed-effect disposition.
  [[nodiscard]] bool ResolveDenied(Time deniedAt,
                                   std::optional<PhysicalDisplayModeObservation> observation)
  {
    if (!intent || !outcome || !outcome->transaction || deniedAt == Time{} ||
        !outcome->HasOutstandingNativeReconciliation())
      return false;
    auto candidate = *outcome;
    candidate.outcome = Kind::FAILED_AFTER_SUBMISSION_RESOLVED;
    candidate.nativeConfiguration = Release::RELEASED;
    using Evidence = PhysicalDisplayResolutionEvidenceKind;
    if (intent->configuration.IsLegacyModeOnly())
      candidate.resolutionEvidence = PhysicalDisplayResolutionEvidence{
          Evidence::NATIVE_FAILURE_CALLBACK, *candidate.transaction, std::nullopt, {}};
    else
      candidate.resolutionEvidence = PhysicalDisplayResolutionEvidence{
          Evidence::COLOUR_FAILED_CALLBACK_RECONCILED, *candidate.transaction,
          std::move(observation), deniedAt};
    if (!MatchesPlaybackDisplayConfigurationOutcome(candidate, *intent))
      return false;
    outcome = std::move(candidate);
    return true;
  }

  // Native mutation is conclusively finished, but independent physical
  // attribution could not be established. This is not a timeout-based
  // cancellation of a possible send. Preserve the session baseline until
  // explicit session release, and never claim physical success.
  [[nodiscard]] bool ResolveAcknowledgedUnverified(
      const MutterDisplayConfigTransactionOwner& native)
  {
    if (!intent || !intent->displaySession || !outcome || !outcome->transaction ||
        !outcome->HasOutstandingNativeReconciliation() ||
        intent->configuration.IsLegacyModeOnly() ||
        !native.VerifiedForSession(intent->displaySession->value) ||
        outcome->transaction->owner != BackendScopedDisplayIdentity{
            "mutter-display-config", native.Identity().uniqueBusOwner} ||
        outcome->transaction->ownerLifetime != native.Identity().waylandLifetime)
      return false;
    auto candidate = *outcome;
    candidate.outcome = Kind::FAILED_AFTER_SUBMISSION_RESOLVED;
    candidate.nativeConfiguration = Release::RELEASED;
    candidate.resolutionEvidence = PhysicalDisplayResolutionEvidence{
        PhysicalDisplayResolutionEvidenceKind::COLOUR_ACKNOWLEDGED_UNVERIFIED,
        *candidate.transaction, std::nullopt, native.CompletedAt()};
    if (!MatchesPlaybackDisplayConfigurationOutcome(candidate, *intent))
      return false;
    outcome = std::move(candidate);
    return true;
  }

  [[nodiscard]] bool Verified(const PhysicalDisplayModeObservation& observation)
  {
    if (!intent || !outcome || !outcome->HasOutstandingNativeReconciliation())
      return false;
    auto candidate = *outcome;
    candidate.outcome = Kind::PHYSICALLY_VERIFIED;
    candidate.nativeConfiguration = Release::RELEASED;
    candidate.verifiedPhysicalState = observation;
    if (!MatchesPlaybackDisplayConfigurationOutcome(candidate, *intent))
      return false;
    outcome = std::move(candidate);
    return true;
  }

  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome> Outcome(
      const DisplayModeRequestIdentity& identity) const
  {
    return outcome && outcome->request == identity ? outcome : std::nullopt;
  }

  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome> Consume(
      const DisplayModeRequestIdentity& identity)
  {
    if (!outcome || outcome->request != identity || Outstanding())
      return std::nullopt;
    auto result = std::move(outcome);
    outcome.reset();
    intent.reset();
    admitted.reset();
    withdrawn = false;
    return result;
  }
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

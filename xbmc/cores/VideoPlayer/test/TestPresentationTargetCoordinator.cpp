/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetCoordinator.h"

#include <gtest/gtest.h>
#include <limits>

namespace
{
using namespace KODI::VIDEO;
using KODI::WINDOWING::PresentationDrawableGeneration;
using KODI::WINDOWING::PresentationSurfaceIdentity;

PresentationTargetOutputProjection SdrProjection()
{
  return {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
          OutputColorRange::FULL, OutputEncoding::SDR_BT709};
}

PresentationTargetFormatAlphaRequirements Requirements()
{
  return {PresentationTargetComponentModel::RGB,
          PresentationTargetPrecisionRequirement::UNKNOWN,
          PresentationTargetAlphaRequirement::UNKNOWN};
}

PresentationTargetIdentity Identity(std::uint64_t surface = 1, std::uint64_t drawable = 1)
{
  return *BuildPresentationTargetIdentity(PresentationSurfaceIdentity{surface},
                                          PresentationDrawableGeneration{drawable}, SdrProjection(),
                                          Requirements());
}

PresentationTargetInstance RequirePreparing(const PresentationTargetCoordinator& coordinator)
{
  return *coordinator.Snapshot().preparing;
}

PresentationTargetInstance RequireActive(const PresentationTargetCoordinator& coordinator)
{
  return *coordinator.Snapshot().active;
}

PresentationTargetCandidateObservation Candidate(const PresentationTargetIdentity& identity)
{
  return {PresentationTargetCandidateAvailability::AVAILABLE, identity};
}

PresentationTargetActivationEvidence ReadyEvidence(PresentationTargetGeneration generation,
                                                   const PresentationTargetIdentity& identity)
{
  return {generation, identity, PresentationTargetReadiness::READY,
          PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
}

PresentationTargetRetirementEvidence CompleteEvidence(PresentationTargetGeneration generation)
{
  return {generation,
          std::nullopt,
          PresentationTargetRetirementEvidenceState::COMPLETE,
          PresentationTargetRetirementEvidenceState::COMPLETE,
          PresentationTargetRetirementEvidenceState::COMPLETE,
          PresentationTargetRetirementEvidenceState::COMPLETE};
}

} // namespace

TEST(TestPresentationTargetCoordinator, StartsUnavailable)
{
  PresentationTargetCoordinator coordinator;
  const auto snapshot = coordinator.Snapshot();
  EXPECT_TRUE(snapshot.IsUnavailable());
  EXPECT_FALSE(snapshot.preparing);
  EXPECT_FALSE(snapshot.active);
  EXPECT_FALSE(snapshot.retiring);
}

TEST(TestPresentationTargetCoordinator, CreatesPreparingWithGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(generation->value, 1U);
  const auto preparing = RequirePreparing(coordinator);
  EXPECT_EQ(preparing.lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_EQ(preparing.generation, *generation);
  EXPECT_EQ(preparing.identity, Identity());
}

TEST(TestPresentationTargetCoordinator, GenerationIsCreatedWithInstance)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_TRUE(coordinator.BeginPreparing(Identity()));
  EXPECT_FALSE(coordinator.BeginPreparing(Identity(2)));
}

TEST(TestPresentationTargetCoordinator, PreparingActivatesOnlyByExactGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  EXPECT_EQ(coordinator.Activate(PresentationTargetGeneration{2}),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = RequireActive(coordinator);
  EXPECT_EQ(active.lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(active.generation, *generation);
}

TEST(TestPresentationTargetCoordinator, ActiveRetiresOnlyByExactGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.BeginRetirement(PresentationTargetGeneration{2}),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto retiring = coordinator.Snapshot().retiring;
  ASSERT_TRUE(retiring);
  EXPECT_EQ(retiring->lifecycle, PresentationTargetLifecycle::RETIRING);
}

TEST(TestPresentationTargetCoordinator, PreparingCanBeCancelledToTerminal)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  EXPECT_EQ(coordinator.MarkTerminal(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  EXPECT_TRUE(snapshot.IsUnavailable());
  ASSERT_TRUE(snapshot.terminal);
  EXPECT_EQ(snapshot.terminal->lifecycle, PresentationTargetLifecycle::TERMINAL);
}

TEST(TestPresentationTargetCoordinator, RetiringCanBecomeTerminal)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.MarkTerminal(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_TRUE(coordinator.Snapshot().IsUnavailable());
}

TEST(TestPresentationTargetCoordinator, IllegalResurrectionIsRejected)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.MarkTerminal(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(coordinator.MarkTerminal(*generation),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
}

TEST(TestPresentationTargetCoordinator, ActiveAndPreparingOverlapIsBounded)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.Activate(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = coordinator.BeginPreparing(Identity(2));
  ASSERT_TRUE(second);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.active);
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_EQ(snapshot.active->generation, *first);
  EXPECT_EQ(snapshot.preparing->generation, *second);
  EXPECT_FALSE(coordinator.BeginPreparing(Identity(3)));
}

TEST(TestPresentationTargetCoordinator, RetiringAndActiveOverlapIsBounded)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.Activate(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(*first),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = coordinator.BeginPreparing(Identity(2));
  ASSERT_TRUE(second);
  ASSERT_EQ(coordinator.Activate(*second), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.retiring);
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.retiring->generation, *first);
  EXPECT_EQ(snapshot.active->generation, *second);
}

TEST(TestPresentationTargetCoordinator, ActivationDoesNotImplicitlyRetireActive)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.Activate(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = coordinator.BeginPreparing(Identity(2));
  ASSERT_TRUE(second);
  EXPECT_EQ(coordinator.Activate(*second), PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  EXPECT_TRUE(coordinator.Snapshot().preparing);
  EXPECT_TRUE(coordinator.Snapshot().active);
}

TEST(TestPresentationTargetCoordinator, IdentityDoesNotMutateWithinGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  const auto before = RequirePreparing(coordinator);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto after = RequireActive(coordinator);
  EXPECT_EQ(after.generation, before.generation);
  EXPECT_EQ(after.identity, before.identity);
}

TEST(TestPresentationTargetCoordinator, DistinctIdentityGetsFreshGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.MarkTerminal(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = coordinator.BeginPreparing(Identity(2));
  ASSERT_TRUE(second);
  EXPECT_GT(second->value, first->value);
}

TEST(TestPresentationTargetCoordinator, SameIdentityAfterResetGetsFreshGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  coordinator.Reset();
  EXPECT_TRUE(coordinator.Snapshot().IsUnavailable());
  const auto second = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(second);
  EXPECT_GT(second->value, first->value);
}

TEST(TestPresentationTargetCoordinator, ResetClearsRolesWithoutRecyclingGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.Activate(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  coordinator.Reset();
  const auto snapshot = coordinator.Snapshot();
  EXPECT_TRUE(snapshot.IsUnavailable());
  EXPECT_FALSE(snapshot.terminal);
  const auto second = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(second);
  EXPECT_GT(second->value, first->value);
}

TEST(TestPresentationTargetCoordinator, ExhaustionFailsClosed)
{
  PresentationTargetCoordinator coordinator({std::numeric_limits<std::uint64_t>::max() - 1});
  ASSERT_TRUE(coordinator.BeginPreparing(Identity()));
  coordinator.Reset();
  EXPECT_FALSE(coordinator.BeginPreparing(Identity(2)));
  EXPECT_TRUE(coordinator.Snapshot().IsUnavailable());
}

TEST(TestPresentationTargetCoordinator, InvalidIdentityCannotCreateTarget)
{
  PresentationTargetCoordinator coordinator;
  auto invalid = Identity();
  invalid.surface = {};
  EXPECT_FALSE(coordinator.BeginPreparing(invalid));
}

TEST(TestPresentationTargetCoordinator, TargetNeedsNoBackendRealizationOrFrame)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  const auto target = RequirePreparing(coordinator);
  EXPECT_TRUE(target.IsStructurallyValid());
}

TEST(TestPresentationTargetCoordinator, UnknownRequirementsRemainUsable)
{
  PresentationTargetCoordinator coordinator;
  auto identity = Identity();
  EXPECT_EQ(identity.formatAlpha.precision, PresentationTargetPrecisionRequirement::UNKNOWN);
  EXPECT_EQ(identity.formatAlpha.alpha, PresentationTargetAlphaRequirement::UNKNOWN);
  EXPECT_TRUE(coordinator.BeginPreparing(identity));
}

TEST(TestPresentationTargetCoordinator, GenerationIsNotDerivedFromComponentValues)
{
  PresentationTargetCoordinator coordinator;
  const auto first = coordinator.BeginPreparing(Identity(7, 9));
  ASSERT_TRUE(first);
  ASSERT_EQ(coordinator.MarkTerminal(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = coordinator.BeginPreparing(Identity(7, 9));
  ASSERT_TRUE(second);
  EXPECT_EQ(second->value, first->value + 1);
}

TEST(TestPresentationTargetCoordinator, PresentationGenerationIsNotRequired)
{
  PresentationTargetCoordinator coordinator;
  const auto target = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(target);
  EXPECT_TRUE(coordinator.Snapshot().preparing->identity.IsValid());
}

TEST(TestPresentationTargetCoordinator, CandidateAdmissionCreatesOnePreparingTarget)
{
  PresentationTargetCoordinator coordinator;
  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto first = RequirePreparing(coordinator).generation;
  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(RequirePreparing(coordinator).generation, first);
}

TEST(TestPresentationTargetCoordinator, SameActiveCandidateRetainsOpenGeneration)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(RequireActive(coordinator).generation, generation);
}

TEST(TestPresentationTargetCoordinator, ReplacementCreatesPreparingSuccessor)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(active), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(2))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(RequirePreparing(coordinator).identity, Identity(2));
  EXPECT_GT(RequirePreparing(coordinator).generation.value, active.value);
}

TEST(TestPresentationTargetCoordinator, SuccessorChurnTerminalizesOldPreparing)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(active), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(2))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto stale = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(3))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.Activate(stale), PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(coordinator.Snapshot().preparing->identity, Identity(3));
  EXPECT_EQ(coordinator.Snapshot().terminal->generation, stale);
}

TEST(TestPresentationTargetCoordinator, UnknownAndUnavailableCloseOrCancelFailClosed)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto preparing = RequirePreparing(coordinator).generation;
  EXPECT_EQ(coordinator.ReconcileCandidate({PresentationTargetCandidateAvailability::UNKNOWN,
                                            std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);
  EXPECT_EQ(coordinator.ReconcileCandidate({PresentationTargetCandidateAvailability::UNAVAILABLE,
                                            std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE);
  EXPECT_FALSE(coordinator.Snapshot().preparing);
  EXPECT_EQ(coordinator.Snapshot().terminal->generation, preparing);
}

TEST(TestPresentationTargetCoordinator, CandidateUnknownDoesNotInvalidateActivePhysicalTarget)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
  EXPECT_EQ(coordinator.ReconcileCandidate({PresentationTargetCandidateAvailability::UNKNOWN,
                                            std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
  EXPECT_EQ(RequireActive(coordinator).generation, generation);
  EXPECT_EQ(RequireActive(coordinator).identity, Identity());
  EXPECT_FALSE(coordinator.Snapshot().preparing);
  EXPECT_FALSE(coordinator.Snapshot().retiring);
}

TEST(TestPresentationTargetCoordinator, CloseUseAdmissionPreservesExactActiveAuthority)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Identity();
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  EXPECT_EQ(coordinator.CloseActiveUseAdmission(PresentationTargetGeneration{generation.value + 1},
                                                identity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  auto otherIdentity = Identity(2);
  EXPECT_EQ(coordinator.CloseActiveUseAdmission(generation, otherIdentity),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);

  EXPECT_EQ(coordinator.CloseActiveUseAdmission(generation, identity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto closed = coordinator.Snapshot();
  ASSERT_TRUE(closed.active);
  EXPECT_EQ(closed.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(closed.active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(closed.active->identity, identity);
  EXPECT_FALSE(closed.retiring);

  EXPECT_EQ(coordinator.ReconcileCandidate(Candidate(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto stillClosed = coordinator.Snapshot();
  ASSERT_TRUE(stillClosed.active);
  EXPECT_EQ(stillClosed.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(stillClosed.active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(stillClosed.active->generation, generation);
}

TEST(TestPresentationTargetCoordinator,
     ExplicitSuccessorIntentCreatesFreshPreparingGenerationForSameActiveIdentity)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Identity();
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto activeGeneration = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(activeGeneration), PresentationTargetCoordinatorResult::ACCEPTED);

  // Ordinary geometry observations remain idempotent for an identical active target.
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_FALSE(coordinator.Snapshot().preparing);

  // A distinct output request may require a new logical target generation even though
  // surface/geometry/output identity is unchanged. This only nominates PREPARING; it does not
  // alter physical ACTIVE authority or open candidate use.
  const PresentationTargetCandidateObservation successor{
      PresentationTargetCandidateAvailability::AVAILABLE, identity, true};
  ASSERT_EQ(coordinator.ReconcileCandidate(successor),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.active);
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_EQ(snapshot.active->generation, activeGeneration);
  EXPECT_EQ(snapshot.active->identity, identity);
  EXPECT_EQ(snapshot.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(snapshot.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_GT(snapshot.preparing->generation.value, activeGeneration.value);
  EXPECT_EQ(snapshot.preparing->identity, identity);
  EXPECT_EQ(snapshot.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_EQ(snapshot.preparing->useAdmission, PresentationTargetUseAdmission::CLOSED);

  // Repeated observation of the explicit request is idempotent and does not mint a third
  // generation.
  ASSERT_EQ(coordinator.ReconcileCandidate(successor),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.Snapshot().preparing->generation, snapshot.preparing->generation);
}

TEST(TestPresentationTargetCoordinator, ExplicitActiveInvalidationBeginsPhysicalRetirement)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto activeGeneration = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(activeGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);

  EXPECT_EQ(coordinator.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::UNAVAILABLE, std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
  EXPECT_FALSE(coordinator.Snapshot().retiring);

  EXPECT_EQ(coordinator.InvalidateActive(activeGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_FALSE(coordinator.Snapshot().active);
  ASSERT_TRUE(coordinator.Snapshot().retiring);
  EXPECT_EQ(coordinator.Snapshot().retiring->generation, activeGeneration);
  EXPECT_FALSE(coordinator.Snapshot().retiring->AdmitsNewUse());
}

TEST(TestPresentationTargetCoordinator, SuccessorActivationIsExactAndFailureAtomic)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto first = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(2))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = RequirePreparing(coordinator).generation;
  EXPECT_EQ(coordinator.ActivateSuccessor(
                {second, Identity(2), PresentationTargetReadiness::READY,
                 PresentationTargetReadiness::UNKNOWN, PresentationTargetReadiness::READY},
                first),
            PresentationTargetCoordinatorResult::ACTIVATION_NOT_READY);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
  EXPECT_EQ(coordinator.ActivateSuccessor(ReadyEvidence(second, Identity(2)), first),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_FALSE(coordinator.Snapshot().retiring->AdmitsNewUse());
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
}

TEST(TestPresentationTargetCoordinator, OccupiedRetiringSlotDefersSuccessorActivation)
{
  PresentationTargetCoordinator coordinator;
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity())),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto first = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(2))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = RequirePreparing(coordinator).generation;
  ASSERT_EQ(coordinator.Activate(second), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.ReconcileCandidate(Candidate(Identity(3))),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto third = RequirePreparing(coordinator).generation;
  EXPECT_EQ(coordinator.ActivateSuccessor(ReadyEvidence(third, Identity(3)), second),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);
  EXPECT_TRUE(RequireActive(coordinator).AdmitsNewUse());
}

TEST(TestPresentationTargetCoordinator, PreparingCancellationNeedsNoRetirementEvidence)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  EXPECT_EQ(coordinator.MarkTerminal(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
}

TEST(TestPresentationTargetCoordinator, RetirementNeedsExactCompleteEvidence)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto evidence = CompleteEvidence(*generation);
  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
}

TEST(TestPresentationTargetCoordinator, RetirementUnknownAndOutstandingFailClosed)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto evidence = CompleteEvidence(*generation);
  evidence.frameReferences = PresentationTargetRetirementEvidenceState::UNKNOWN;
  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_UNKNOWN);
  evidence.frameReferences = PresentationTargetRetirementEvidenceState::OUTSTANDING;
  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_OUTSTANDING);
}

TEST(TestPresentationTargetCoordinator, EveryRetirementEvidenceComponentMustBeComplete)
{
  PresentationTargetCoordinator coordinator;
  const auto generation = coordinator.BeginPreparing(Identity());
  ASSERT_TRUE(generation);
  ASSERT_EQ(coordinator.Activate(*generation), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.BeginRetirement(*generation),
            PresentationTargetCoordinatorResult::ACCEPTED);

  auto evidence = CompleteEvidence(*generation);
  const auto assertRejectedUntilComplete = [&](auto& component)
  {
    component = PresentationTargetRetirementEvidenceState::OUTSTANDING;
    EXPECT_EQ(coordinator.CompleteRetirement(evidence),
              PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_OUTSTANDING);
    component = PresentationTargetRetirementEvidenceState::UNKNOWN;
    EXPECT_EQ(coordinator.CompleteRetirement(evidence),
              PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_UNKNOWN);
    component = PresentationTargetRetirementEvidenceState::COMPLETE;
  };
  assertRejectedUntilComplete(evidence.frameReferences);
  assertRejectedUntilComplete(evidence.guiReferences);
  assertRejectedUntilComplete(evidence.realization);
  assertRejectedUntilComplete(evidence.output);

  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.CompleteRetirement(evidence),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
}

TEST(TestPresentationTargetCoordinator, StaleOrWrongIdentityRetirementCannotTerminalizeSuccessor)
{
  PresentationTargetCoordinator coordinator;
  const auto firstIdentity = Identity(1);
  const auto firstGeneration = coordinator.BeginPreparing(firstIdentity);
  ASSERT_TRUE(firstGeneration);
  ASSERT_EQ(coordinator.Activate(*firstGeneration), PresentationTargetCoordinatorResult::ACCEPTED);

  const auto secondIdentity = Identity(2);
  const auto secondGeneration = coordinator.BeginPreparing(secondIdentity);
  ASSERT_TRUE(secondGeneration);
  ASSERT_EQ(coordinator.ActivateSuccessor(ReadyEvidence(*secondGeneration, secondIdentity),
                                          firstGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);

  auto staleGeneration = CompleteEvidence(PresentationTargetGeneration{
      firstGeneration->value + 1});
  staleGeneration.identity = firstIdentity;
  EXPECT_EQ(coordinator.CompleteRetirement(staleGeneration),
            PresentationTargetCoordinatorResult::STALE_GENERATION);

  auto wrongIdentity = CompleteEvidence(*firstGeneration);
  wrongIdentity.identity = secondIdentity;
  EXPECT_EQ(coordinator.CompleteRetirement(wrongIdentity),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);

  const auto beforeExact = coordinator.Snapshot();
  ASSERT_TRUE(beforeExact.active);
  ASSERT_TRUE(beforeExact.retiring);
  EXPECT_EQ(beforeExact.active->generation, *secondGeneration);
  EXPECT_EQ(beforeExact.active->identity, secondIdentity);
  EXPECT_EQ(beforeExact.retiring->generation, *firstGeneration);

  auto exact = CompleteEvidence(*firstGeneration);
  exact.identity = firstIdentity;
  EXPECT_EQ(coordinator.CompleteRetirement(exact), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto afterExact = coordinator.Snapshot();
  ASSERT_TRUE(afterExact.active);
  EXPECT_EQ(afterExact.active->generation, *secondGeneration);
  EXPECT_FALSE(afterExact.retiring);
  ASSERT_TRUE(afterExact.terminal);
  EXPECT_EQ(afterExact.terminal->identity, firstIdentity);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetCoordinator.h"
#include "PresentationTargetRealization.h"
#include "VideoOutputCoordinator.h"
#include "windowing/PresentationGeometry.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
PresentationTargetIdentity Target(uint64_t surface, uint64_t drawable,
                                  OutputSurfaceEncoding encoding = OutputSurfaceEncoding::SDR)
{
  const auto projection = PresentationTargetOutputProjection{
      encoding,
      encoding == OutputSurfaceEncoding::SDR ? OutputColorPrimaries::BT709
                                             : OutputColorPrimaries::BT2020,
      encoding == OutputSurfaceEncoding::SDR ? OutputColorTransfer::SDR
                                             : encoding == OutputSurfaceEncoding::PQ
                                                 ? OutputColorTransfer::PQ
                                                 : OutputColorTransfer::HLG,
      OutputColorRange::FULL,
      encoding == OutputSurfaceEncoding::SDR ? OutputEncoding::SDR_BT709
                                             : encoding == OutputSurfaceEncoding::PQ
                                                 ? OutputEncoding::PQ_BT2020
                                                 : OutputEncoding::HLG_BT2020};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}

PresentationTargetCandidateObservation Available(const PresentationTargetIdentity& identity)
{
  return {PresentationTargetCandidateAvailability::AVAILABLE, identity};
}

PresentationTargetRealizationParticipantObservation ReadyParticipant(
    const PresentationTargetGeneration& generation, const PresentationTargetIdentity& identity)
{
  const PresentationTargetRealizationBinding binding{
      generation, identity,
      {{KODI::RENDERING::GraphicsBackendType::OPENGL,
        KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 3}, 9}};
  PresentationTargetRealizationParticipantObservation participant;
  participant.participation = PresentationTargetRealizationParticipation::PARTICIPATING;
  participant.realization =
      PresentationTargetRealizationObservation{binding,
                                               PresentationTargetRealizationLifecycle::READY, true};
  participant.rendererExecutionGeneration = 5;
  participant.current = true;
  return participant;
}
} // namespace

TEST(TestPresentationTargetReconciliation, FirstCandidatePreparesBeforeActivation)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(1, 17);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_EQ(snapshot.preparing->identity, identity);
  EXPECT_EQ(snapshot.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_EQ(snapshot.preparing->useAdmission, PresentationTargetUseAdmission::CLOSED);
}

TEST(TestPresentationTargetReconciliation, SameIdentityDoesNotChurnActiveGeneration)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(1, 17);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.Snapshot().active->generation, generation);
  EXPECT_FALSE(coordinator.Snapshot().preparing);
}

TEST(TestPresentationTargetReconciliation, ReplacementPreparesOneFreshSuccessor)
{
  PresentationTargetCoordinator coordinator;
  const auto first = Target(1, 17);
  const auto second = Target(1, 18, OutputSurfaceEncoding::PQ);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(first)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto firstGeneration = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(firstGeneration), PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(second)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_NE(snapshot.preparing->generation, firstGeneration);
  EXPECT_EQ(snapshot.preparing->identity, second);
  EXPECT_EQ(snapshot.active->generation, firstGeneration);
}

TEST(TestPresentationTargetReconciliation, UnknownCandidateDoesNotCreateOrActivateTarget)
{
  PresentationTargetCoordinator coordinator;
  const PresentationTargetCandidateObservation unknown{
      PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt};

  EXPECT_EQ(coordinator.ReconcileCandidate(unknown),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);
  EXPECT_TRUE(coordinator.Snapshot().IsUnavailable());
}

TEST(TestPresentationTargetReconciliation, OddDrawableGenerationRemainsExact)
{
  const auto identity = Target(4, 19);
  EXPECT_EQ(identity.drawable.value, 19U);
  EXPECT_NE(identity.drawable.value, 20U);
}

TEST(TestPresentationTargetReconciliation, DrawableAndVideoTargetExtentsAreIndependent)
{
  const KODI::WINDOWING::PresentationGeometry geometry{
      {2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
      KODI::WINDOWING::PresentationGeneration{7},
      KODI::WINDOWING::PresentationDrawableGeneration{19}};
  const PresentationTargetIdentity identity = Target(4, 19);
  VideoOutputContracts output;
  output.target.width = 3840;
  output.target.height = 2160;

  ASSERT_TRUE(geometry.IsValid());
  ASSERT_TRUE(identity.IsValid());
  EXPECT_EQ(output.target.width, 3840U);
  EXPECT_EQ(output.target.height, 2160U);
  EXPECT_NE(geometry.drawableExtent, CSizeInt(output.target.width, output.target.height));
}

TEST(TestPresentationTargetReconciliation, FrameTargetCorrelationIsIndependentIdentity)
{
  const auto identity = Target(4, 19);
  const PresentationTargetUseCorrelation correlation{{42}, identity};

  EXPECT_TRUE(correlation.IsValid());
  EXPECT_EQ(correlation.targetGeneration.value, 42U);
  EXPECT_EQ(correlation.targetIdentity, identity);
}

TEST(TestPresentationTargetReconciliation, InvalidCorrelationCannotAuthorizeLifetime)
{
  const auto identity = Target(4, 19);
  EXPECT_FALSE((PresentationTargetUseCorrelation{{}, identity}).IsValid());
  EXPECT_FALSE((PresentationTargetUseCorrelation{{42}, {}}).IsValid());
}

TEST(TestPresentationTargetReconciliation, ActiveOpenReadyTargetAuthorizesUse)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt,
                                         ReadyParticipant(generation, identity), 5),
            PresentationTargetUseQualification::AUTHORIZED);
}

TEST(TestPresentationTargetReconciliation, UnknownCandidatePreservesActiveUse)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(coordinator.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);

  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(),
                                         PresentationTargetUseCorrelation{generation, identity},
                                         ReadyParticipant(generation, identity), 5),
            PresentationTargetUseQualification::AUTHORIZED);
}

TEST(TestPresentationTargetReconciliation, SameActiveIdentityRemainsOpenAfterUnknown)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(coordinator.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);
  const auto unchanged = coordinator.Snapshot();
  ASSERT_TRUE(unchanged.active);
  EXPECT_EQ(unchanged.active->generation, generation);
  EXPECT_EQ(unchanged.active->identity, identity);
  EXPECT_EQ(unchanged.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(unchanged.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_FALSE(unchanged.preparing);
  EXPECT_FALSE(unchanged.retiring);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto reopened = coordinator.Snapshot();
  ASSERT_TRUE(reopened.active);
  EXPECT_EQ(reopened.active->generation, generation);
  EXPECT_EQ(reopened.active->identity, identity);
  EXPECT_EQ(reopened.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(reopened.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_FALSE(reopened.preparing);
  EXPECT_FALSE(reopened.retiring);
}

TEST(TestPresentationTargetReconciliation, DifferentIdentityPreparesWithoutClosingActive)
{
  PresentationTargetCoordinator coordinator;
  const auto first = Target(5, 21);
  const auto second = Target(5, 22, OutputSurfaceEncoding::PQ);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(first)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(coordinator.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(second)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  ASSERT_TRUE(snapshot.active);
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_EQ(snapshot.active->generation, generation);
  EXPECT_EQ(snapshot.active->identity, first);
  EXPECT_EQ(snapshot.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_EQ(snapshot.preparing->identity, second);
  EXPECT_NE(snapshot.preparing->generation, generation);
}

TEST(TestPresentationTargetReconciliation, UnavailableCandidateDoesNotRetireActiveTarget)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(coordinator.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::UNAVAILABLE, std::nullopt}),
            PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE);
  const auto unchanged = coordinator.Snapshot();
  ASSERT_TRUE(unchanged.active);
  EXPECT_EQ(unchanged.active->generation, generation);
  EXPECT_EQ(unchanged.active->identity, identity);
  EXPECT_FALSE(unchanged.retiring);

  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto replacement = coordinator.Snapshot();
  ASSERT_TRUE(replacement.active);
  EXPECT_EQ(replacement.active->identity, identity);
  EXPECT_EQ(replacement.active->generation, generation);
  EXPECT_FALSE(replacement.preparing);
  EXPECT_FALSE(replacement.retiring);
}

TEST(TestPresentationTargetReconciliation, ExplicitActiveInvalidationBeginsRetirement)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(coordinator.InvalidateActive(generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = coordinator.Snapshot();
  EXPECT_FALSE(snapshot.active);
  ASSERT_TRUE(snapshot.retiring);
  EXPECT_EQ(snapshot.retiring->generation, generation);
  EXPECT_EQ(snapshot.retiring->identity, identity);
}

TEST(TestPresentationTargetReconciliation, MissingOrWrongRealizationRejectsUse)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  auto unknown = ReadyParticipant(generation, identity);
  unknown.realization.reset();
  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt, unknown, 5),
            PresentationTargetUseQualification::REALIZATION_UNKNOWN);

  auto stale = ReadyParticipant(generation, identity);
  stale.realization->binding.targetGeneration = PresentationTargetGeneration{99};
  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt, stale, 5),
            PresentationTargetUseQualification::STALE_REALIZATION);
}

TEST(TestPresentationTargetReconciliation, UnboundSuccessorRequiresBootstrapNotStaleUse)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  // The replacement renderer participates in target ownership, but its graph
  // has no realization binding yet. Absence must remain an empty optional.
  auto successor = ReadyParticipant(generation, identity);
  successor.realization.reset();
  successor.retirement.reset();
  const auto unbound = QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt,
                                                    successor, 5);
  EXPECT_EQ(unbound, PresentationTargetUseQualification::REALIZATION_UNKNOWN);
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(unbound));

  // An *engaged* default-constructed observation is not equivalent to absent
  // evidence: it must fail closed and must never acquire bootstrap authority.
  successor.realization.emplace();
  const auto fabricated = QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt,
                                                       successor, 5);
  EXPECT_EQ(fabricated, PresentationTargetUseQualification::STALE_REALIZATION);
  EXPECT_FALSE(IsPresentationTargetUseBootstrapRecoverable(fabricated));
}

TEST(TestPresentationTargetReconciliation, ReplacementBindingStaysGenerationExact)
{
  PresentationTargetCoordinator coordinator;
  const auto identity = Target(5, 21);
  ASSERT_EQ(coordinator.ReconcileCandidate(Available(identity)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto generation = coordinator.Snapshot().preparing->generation;
  ASSERT_EQ(coordinator.Activate(generation), PresentationTargetCoordinatorResult::ACCEPTED);

  auto successor = ReadyParticipant(generation, identity);
  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt, successor, 5),
            PresentationTargetUseQualification::AUTHORIZED);

  successor.realization->lifecycle = PresentationTargetRealizationLifecycle::PREPARING;
  const auto preparing = QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt,
                                                      successor, 5);
  EXPECT_EQ(preparing, PresentationTargetUseQualification::REALIZATION_NOT_READY);
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(preparing));

  successor.realization->lifecycle = PresentationTargetRealizationLifecycle::READY;
  successor.realization->binding.targetGeneration =
      PresentationTargetGeneration{generation.value + 1};
  const auto stale = QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt,
                                                  successor, 5);
  EXPECT_EQ(stale, PresentationTargetUseQualification::STALE_REALIZATION);
  EXPECT_FALSE(IsPresentationTargetUseBootstrapRecoverable(stale));

  successor = ReadyParticipant(generation, identity);
  successor.rendererExecutionGeneration = 6;
  EXPECT_EQ(QualifyPresentationTargetUse(coordinator.Snapshot(), std::nullopt, successor, 5),
            PresentationTargetUseQualification::STALE_RENDERER);
}

TEST(TestPresentationTargetReconciliation, NonparticipantUsesLegacyCompatibility)
{
  PresentationTargetRealizationParticipantObservation participant;
  EXPECT_EQ(QualifyPresentationTargetUse({}, std::nullopt, participant, 0),
            PresentationTargetUseQualification::LEGACY_COMPATIBILITY);
}

TEST(TestPresentationTargetReconciliation, BootstrapRecoveryIsNarrowAndOneShotEligible)
{
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(
      PresentationTargetUseQualification::TARGET_NOT_ACTIVE));
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(
      PresentationTargetUseQualification::TARGET_CLOSED));
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(
      PresentationTargetUseQualification::REALIZATION_UNKNOWN));
  EXPECT_TRUE(IsPresentationTargetUseBootstrapRecoverable(
      PresentationTargetUseQualification::REALIZATION_NOT_READY));

  for (const auto qualification : {
           PresentationTargetUseQualification::AUTHORIZED,
           PresentationTargetUseQualification::LEGACY_COMPATIBILITY,
           PresentationTargetUseQualification::FRAME_NOT_CURRENT,
           PresentationTargetUseQualification::STALE_TARGET,
           PresentationTargetUseQualification::STALE_RENDERER,
           PresentationTargetUseQualification::STALE_REALIZATION})
  {
    EXPECT_FALSE(IsPresentationTargetUseBootstrapRecoverable(qualification));
  }
}

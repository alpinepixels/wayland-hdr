/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetCoordinator.h"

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

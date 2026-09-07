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

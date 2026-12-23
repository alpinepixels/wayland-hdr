/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoOutputCoordinator.h"

#include <limits>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
OutputPresentationAuthorization Presentation(uint64_t sequence = 1, uint64_t handleGeneration = 1)
{
  return {OutputAuthorizationOwner::PRESENTATION,
          {1, sequence, 1},
          {static_cast<int>(sequence % 5 + 1), handleGeneration},
          1,
          1,
          1,
          std::nullopt};
}

OutputPresentationAuthorization Neutral()
{
  return {OutputAuthorizationOwner::SYSTEM_NEUTRAL,
          {},
          RenderFrameHandle::ReservedPresentation(),
          1,
          1,
          1,
          std::nullopt};
}

VideoOutputContracts Pq()
{
  VideoOutputContracts contracts;
  contracts.surface = {OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL};
  contracts.metadata.encoding = OutputSurfaceEncoding::PQ;
  contracts.metadata.primaries = OutputColorPrimaries::BT2020;
  contracts.metadata.transfer = OutputColorTransfer::PQ;
  contracts.target.encoding = OutputEncoding::PQ_BT2020;
  contracts.target.primaries = OutputColorPrimaries::BT2020;
  contracts.target.transfer = OutputColorTransfer::PQ;
  contracts.target.peakLuminanceNits = 1000.0F;
  contracts.target.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  contracts.target.width = 1920;
  contracts.target.height = 1080;
  contracts.target.executionContextGeneration = 1;
  contracts.gui = {GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL};
  contracts.participants = OutputParticipantComposition::VIDEO_GUI;
  contracts.videoRenderTargetRequired = true;
  contracts.outputWidth = contracts.target.width;
  contracts.outputHeight = contracts.target.height;
  contracts.executionContextGeneration = contracts.target.executionContextGeneration;
  return contracts;
}

VideoOutputContracts Sdr()
{
  auto contracts = Pq();
  contracts.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  contracts.metadata = {};
  contracts.target.encoding = OutputEncoding::SDR_BT709;
  contracts.target.primaries = OutputColorPrimaries::BT709;
  contracts.target.transfer = OutputColorTransfer::SDR;
  contracts.target.peakLuminanceNits.reset();
  contracts.target.luminanceSource = HdrOutputLuminanceSource::NONE;
  contracts.gui.encoding = GuiCompositeEncoding::SDR_DIRECT;
  return contracts;
}

VideoOutputContracts SdrGuiOnly()
{
  auto contracts = Sdr();
  contracts.participants = OutputParticipantComposition::GUI_ONLY;
  contracts.videoRenderTargetRequired = false;
  contracts.outputWidth = 1920;
  contracts.outputHeight = 1080;
  contracts.executionContextGeneration = 1;
  return contracts;
}

VideoOutputContracts Hlg()
{
  auto contracts = Pq();
  contracts.surface.encoding = OutputSurfaceEncoding::HLG;
  contracts.metadata.encoding = OutputSurfaceEncoding::HLG;
  contracts.metadata.transfer = OutputColorTransfer::HLG;
  contracts.target.encoding = OutputEncoding::HLG_BT2020;
  contracts.target.transfer = OutputColorTransfer::HLG;
  contracts.gui.encoding = GuiCompositeEncoding::SDR_IN_HLG;
  return contracts;
}

OutputResourceTokens Prerequisites(uint64_t base = 10)
{
  OutputResourceTokens tokens;
  tokens.metadata = OutputResourceToken{base + 1};
  tokens.target = OutputResourceToken{base + 2};
  tokens.gui = OutputResourceToken{base + 3};
  return tokens;
}

OutputResourceTokens InitialSdrPrerequisites(uint64_t targetToken = 12)
{
  OutputResourceTokens prerequisites;
  prerequisites.metadata = OutputResourceRequirement::NotRequired();
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{targetToken});
  prerequisites.gui = OutputResourceRequirement::NotRequired();
  return prerequisites;
}

PresentationTargetIdentity Target(uint64_t surface, uint64_t drawable)
{
  const auto projection = PresentationTargetOutputProjection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}

PresentationTargetIdentity PqTarget(uint64_t surface, uint64_t drawable)
{
  const auto projection = PresentationTargetOutputProjection{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}

PresentationTargetUseCorrelation BaselineTargetUse()
{
  return {{42}, Target(1, 1)};
}

uint64_t AuthorizeSurfaceActivation(VideoOutputCoordinator& coordinator,
                                    uint64_t transitionGeneration)
{
  const auto authorized = coordinator.BeginDestructiveActivation(transitionGeneration);
  EXPECT_EQ(authorized.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  EXPECT_TRUE(authorized.activationAttemptGeneration.has_value());
  return authorized.activationAttemptGeneration.value_or(0);
}

uint64_t BeginSurfaceActivation(VideoOutputCoordinator& coordinator, uint64_t transitionGeneration)
{
  const bool hadActive = coordinator.GetActive().has_value();
  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, transitionGeneration);
  const auto disposition =
      hadActive ? PreviousSurfaceDisposition::DESTROYED : PreviousSurfaceDisposition::NOT_PRESENT;
  EXPECT_EQ(
      coordinator.RecordPreviousSurfaceDisposition(transitionGeneration, attempt, disposition).code,
      OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  return attempt;
}

ActiveOutputRecord Activate(VideoOutputCoordinator& coordinator,
                            const OutputPresentationAuthorization& authorization,
                            const VideoOutputContracts& contracts,
                            uint64_t tokenBase = 10)
{
  const auto requested = coordinator.Request(authorization, contracts, 100);
  EXPECT_EQ(requested.code, OutputCoordinatorResultCode::REQUESTED);
  EXPECT_EQ(coordinator.MarkReady(requested.transitionGeneration, Prerequisites(tokenBase)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, requested.transitionGeneration);
  EXPECT_EQ(
      coordinator
          .Activate(requested.transitionGeneration, OutputResourceToken{tokenBase + 4}, attempt)
          .code,
      OutputCoordinatorResultCode::ACTIVATED);
  EXPECT_TRUE(coordinator.GetActive().has_value());
  EXPECT_NE(coordinator.GetDrawableActive(), nullptr);
  return *coordinator.GetActive();
}
} // namespace

TEST(TestVideoOutputCoordinator, OrthogonalOwnershipCoexists)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord first = Activate(coordinator, Presentation(), Sdr());
  const auto pending = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_TRUE(coordinator.GetActive());
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, first.outputGeneration);
  EXPECT_EQ(coordinator.MarkReady(pending.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, pending.transitionGeneration);
  EXPECT_EQ(
      coordinator.Activate(pending.transitionGeneration, OutputResourceToken{24}, attempt).code,
      OutputCoordinatorResultCode::ACTIVATED);
  EXPECT_TRUE(coordinator.GetActive());
  EXPECT_FALSE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetRetiring().size(), 1U);
}

TEST(TestVideoOutputCoordinator, PhysicalActivationPlanSealsExactPreEdgeIntent)
{
  PresentationTargetCoordinator presentationAuthority;
  const auto predecessorTarget = Target(1, 1);
  ASSERT_EQ(presentationAuthority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, predecessorTarget}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessorPresentationGeneration =
      presentationAuthority.Snapshot().preparing->generation;
  ASSERT_EQ(presentationAuthority.Activate(predecessorPresentationGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto candidateTarget = PqTarget(2, 3);
  ASSERT_EQ(presentationAuthority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, candidateTarget}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto presentationBefore = presentationAuthority.Snapshot();
  ASSERT_TRUE(presentationBefore.active);
  ASSERT_TRUE(presentationBefore.preparing);

  VideoOutputCoordinator coordinator;
  auto predecessorAuthorization = Presentation();
  predecessorAuthorization.targetUse = PresentationTargetUseCorrelation{
      presentationBefore.active->generation, presentationBefore.active->identity};
  const auto predecessor = Activate(coordinator, predecessorAuthorization, Sdr(), 10);

  auto candidateAuthorization = Presentation(22, 4);
  candidateAuthorization.targetUse = PresentationTargetUseCorrelation{
      presentationBefore.preparing->generation, presentationBefore.preparing->identity};
  const auto request = coordinator.Request(candidateAuthorization, Pq(), 200);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  auto prerequisites = Prerequisites(30);
  prerequisites.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{39});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  const auto activeBefore = *coordinator.GetActive();
  const auto pendingBefore = *coordinator.GetPending();
  const auto generationBefore = coordinator.GenerationState();
  PhysicalActivationPlan plan;
  const auto context = PhysicalActivationPlanContext{
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{101}, 7},
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{102}, 8}};
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*request.correlation, plan, context).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  ASSERT_TRUE(plan.IsValid());
  EXPECT_TRUE(plan.destructiveActivationRequired);
  EXPECT_EQ(plan.expectedDisposition, PreviousSurfaceDisposition::DESTROYED);
  EXPECT_EQ(plan.requestGeneration, 0U);
  EXPECT_EQ(plan.predecessorOutputGeneration, predecessor.outputGeneration);
  EXPECT_EQ(plan.predecessorOwnerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(plan.predecessorTargetUse, predecessor.targetUse);
  EXPECT_EQ(plan.candidateTargetUse, candidateAuthorization.targetUse);
  EXPECT_EQ(plan.predecessorRuntimeIdentity, context.predecessorRuntime);
  EXPECT_EQ(plan.candidateRuntimeIdentity, context.candidateRuntime);
  ASSERT_TRUE(plan.candidateRuntimeOutputTarget);
  EXPECT_EQ(plan.candidateRuntimeOutputTarget->token,
            std::optional<OutputResourceToken>{OutputResourceToken{39}});
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, activeBefore.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, activeBefore.outputGeneration);
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration,
            pendingBefore.transitionGeneration);
  EXPECT_EQ(coordinator.GetPending()->state, pendingBefore.state);
  EXPECT_EQ(coordinator.GenerationState().outputGeneration, generationBefore.outputGeneration);
  EXPECT_TRUE(coordinator.IsPhysicalActivationPlanCurrent(plan));
  EXPECT_EQ(presentationAuthority.Snapshot().active->generation,
            presentationBefore.active->generation);
  EXPECT_EQ(presentationAuthority.Snapshot().active->identity,
            presentationBefore.active->identity);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->generation,
            presentationBefore.preparing->generation);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->identity,
            presentationBefore.preparing->identity);
  EXPECT_FALSE(presentationAuthority.Snapshot().retiring);

  OutputCoordinatorActivationTicket premature;
  EXPECT_EQ(coordinator.PrepareActivation(plan, OutputResourceToken{40}, 1, premature).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_FALSE(premature.IsValid());

  auto wrong = plan;
  ++wrong.requestGeneration;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  EXPECT_EQ(coordinator.BeginDestructiveActivation(wrong).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  wrong = plan;
  ++wrong.correlation.transitionGeneration;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  wrong = plan;
  wrong.predecessorOwnerIdentity.value++;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  wrong = plan;
  ++wrong.predecessorOutputGeneration;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  wrong = plan;
  ++wrong.candidateTargetUse->targetGeneration.value;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  wrong = plan;
  ++wrong.candidateContracts.surface.channelDepth;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));
  wrong = plan;
  ++wrong.candidateRuntimeIdentity->owner.value;
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(wrong));

  const auto attempt = coordinator.BeginDestructiveActivation(plan);
  ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(attempt.activationAttemptGeneration);
  EXPECT_TRUE(coordinator.IsPhysicalActivationPlanCurrent(plan));
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::DRAWABLE);
  EXPECT_EQ(presentationAuthority.Snapshot().active->generation,
            presentationBefore.active->generation);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->generation,
            presentationBefore.preparing->generation);
  EXPECT_EQ(coordinator.RecordPreviousSurfaceDisposition(
                plan, *attempt.activationAttemptGeneration, PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(coordinator.RecordPreviousSurfaceDisposition(
                plan, *attempt.activationAttemptGeneration + 1,
                PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::STALE_TRANSITION);

  EXPECT_EQ(coordinator.RecordPreviousSurfaceDisposition(
                plan, *attempt.activationAttemptGeneration, PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(coordinator.GetActive());
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_TRUE(coordinator.IsPhysicalActivationPlanCurrent(plan));
  EXPECT_EQ(presentationAuthority.Snapshot().active->generation,
            presentationBefore.active->generation);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->generation,
            presentationBefore.preparing->generation);
  EXPECT_FALSE(presentationAuthority.Snapshot().retiring);

  OutputCoordinatorActivationTicket reserved;
  ASSERT_EQ(coordinator.PrepareActivation(plan, OutputResourceToken{40},
                                          attempt.activationAttemptGeneration, reserved)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  EXPECT_EQ(reserved.physicalActivationPlanGeneration, plan.generation);
  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(reserved));
  // Preparation creates a post-disposition reservation only. No ownership/currentness promotion
  // has happened until the separate commit operation.
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  EXPECT_EQ(presentationAuthority.Snapshot().active->lifecycle,
            PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->lifecycle,
            PresentationTargetLifecycle::PREPARING);
  EXPECT_FALSE(presentationAuthority.Snapshot().retiring);
  coordinator.CancelActivation(reserved);
  OutputCoordinatorActivationTicket duplicate;
  EXPECT_EQ(coordinator.PrepareActivation(request.transitionGeneration, OutputResourceToken{40},
                                          attempt.activationAttemptGeneration, duplicate)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_FALSE(duplicate.IsValid());
}

TEST(TestVideoOutputCoordinator, PostExecutionAbandonmentPreservesDestroyedPredecessorRecoveryFacts)
{
  VideoOutputCoordinator coordinator;
  const auto predecessor = Activate(coordinator, Presentation(), Sdr(), 110);
  const auto request = coordinator.Request(Presentation(112, 4), Pq(), 500);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  auto ready = Prerequisites(120);
  ready.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{129});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, ready).code,
            OutputCoordinatorResultCode::READY);

  PhysicalActivationPlan plan;
  const PhysicalActivationPlanContext context{
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{111}, 1},
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{112}, 2}};
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*request.correlation, plan, context).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  const auto attempt = coordinator.BeginDestructiveActivation(plan);
  ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(attempt.activationAttemptGeneration);
  ASSERT_EQ(coordinator.RecordPreviousSurfaceDisposition(
                plan, *attempt.activationAttemptGeneration, PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);

  OutputCoordinatorActivationTicket activation;
  ASSERT_EQ(coordinator.PrepareActivation(plan, OutputResourceToken{130},
                                          attempt.activationAttemptGeneration, activation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  auto abandonment = coordinator.PrepareActivationAbandonment(activation, *request.correlation);
  ASSERT_TRUE(abandonment);
  EXPECT_TRUE(coordinator.IsActivationAbandonmentCurrent(*abandonment));

  auto stale = *abandonment;
  ++stale.destructive.generation;
  EXPECT_FALSE(coordinator.IsActivationAbandonmentCurrent(stale));
  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(activation));
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);

  coordinator.CommitActivationAbandonmentAfterValidation(*abandonment);
  EXPECT_FALSE(coordinator.IsActivationTicketCurrent(activation));
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, request.transitionGeneration);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(coordinator.GetPending()->destructiveActivation);
  EXPECT_EQ(coordinator.GetPending()->destructiveActivation->previousSurface,
            PreviousSurfaceDisposition::DESTROYED);
  EXPECT_FALSE(coordinator.GetPending()->preparedResources.surface);
  EXPECT_FALSE(coordinator.GetPending()->preparedResources.metadata.HasToken());
  EXPECT_FALSE(coordinator.GetPending()->preparedResources.target.HasToken());
  EXPECT_FALSE(coordinator.GetPending()->preparedResources.gui.HasToken());
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputCoordinator, PreservedSurfaceDispositionFailsPlanWithoutFakingDestruction)
{
  VideoOutputCoordinator coordinator;
  const auto predecessor = Activate(coordinator, Presentation(), Sdr(), 80);
  const auto request = coordinator.Request(Presentation(53, 7), Pq(), 500);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(90)).code,
            OutputCoordinatorResultCode::READY);
  PhysicalActivationPlan plan;
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*request.correlation, plan).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  const auto attempt = coordinator.BeginDestructiveActivation(plan);
  ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);

  EXPECT_EQ(coordinator.RecordPreviousSurfaceDisposition(
                plan, *attempt.activationAttemptGeneration,
                PreviousSurfaceDisposition::PRESERVED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_PRESERVED);
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(plan));
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::DRAWABLE);
  ASSERT_TRUE(coordinator.GetActive()->resources.surface);
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation,
            predecessor.resources.surface->generation);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::ACTIVATION_FAILED_PRESERVED);
  OutputCoordinatorActivationTicket ticket;
  EXPECT_EQ(coordinator.PrepareActivation(plan, OutputResourceToken{99},
                                          attempt.activationAttemptGeneration, ticket)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
}

TEST(TestVideoOutputCoordinator, SupersessionRevokesPreIrreversibleActivationPlan)
{
  VideoOutputCoordinator coordinator;
  const auto predecessor = Activate(coordinator, Presentation(), Sdr(), 50);
  auto requestAAuth = Presentation(41, 5);
  requestAAuth.targetUse = PresentationTargetUseCorrelation{
      PresentationTargetGeneration{21}, PqTarget(3, 4)};
  const auto requestA = coordinator.Request(requestAAuth, Pq(), 300);
  ASSERT_EQ(requestA.code, OutputCoordinatorResultCode::REQUESTED);
  auto ready = Prerequisites(60);
  ready.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{69});
  ASSERT_EQ(coordinator.MarkReady(requestA.transitionGeneration, ready).code,
            OutputCoordinatorResultCode::READY);

  PhysicalActivationPlan planA;
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*requestA.correlation, planA).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  ASSERT_TRUE(coordinator.IsPhysicalActivationPlanCurrent(planA));
  EXPECT_TRUE(coordinator.RevokePhysicalActivationPlan(planA));
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(planA));
  EXPECT_EQ(coordinator.BeginDestructiveActivation(planA).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);

  // A fresh exact plan remains supersedable while still before the destructive edge.
  PhysicalActivationPlan planA2;
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*requestA.correlation, planA2).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  const auto requestB = coordinator.Request(Presentation(42, 6), Hlg(), 400);
  ASSERT_EQ(requestB.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
  EXPECT_EQ(requestB.cancelledTransitionGeneration,
            std::optional<uint64_t>{requestA.transitionGeneration});
  EXPECT_FALSE(coordinator.IsPhysicalActivationPlanCurrent(planA2));
  EXPECT_EQ(coordinator.BeginDestructiveActivation(planA2).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  OutputCoordinatorActivationTicket staleReservation;
  EXPECT_EQ(coordinator.PrepareActivation(planA2, OutputResourceToken{70}, 1,
                                          staleReservation)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::DRAWABLE);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, requestB.transitionGeneration);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
}

TEST(TestVideoOutputCoordinator, AdoptsExistingOutputWithoutTransitionProvenance)
{
  VideoOutputCoordinator coordinator;
  OutputResourceTokens baseline;
  baseline.surface = OutputResourceToken{41};
  baseline.metadata = OutputResourceRequirement::NotRequired();
  baseline.target = OutputResourceRequirement::NotRequired();
  baseline.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{42});
  baseline.gui = OutputResourceRequirement::NotRequired();

  const auto adopted = coordinator.AdoptExistingOutputBaseline(BaselineTargetUse(), SdrGuiOnly(),
                                                                 baseline);
  ASSERT_EQ(adopted.code, OutputCoordinatorResultCode::ADOPTED_BASELINE);
  ASSERT_TRUE(coordinator.GetActive());
  const auto& active = *coordinator.GetActive();
  EXPECT_EQ(active.transitionGeneration, 0U);
  EXPECT_FALSE(active.transitionProvenance);
  EXPECT_TRUE(active.ownerIdentity.IsValid());
  EXPECT_NE(coordinator.GetDrawableActive(), nullptr);
  EXPECT_EQ(coordinator.GenerationState().transitionGeneration, 0U);
  EXPECT_TRUE(coordinator.GetPending() == std::nullopt);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputCoordinator, FirstSuccessorUsesAdoptedBaselineAndReplacesRuntimeTarget)
{
  VideoOutputCoordinator coordinator;
  OutputResourceTokens baseline;
  baseline.surface = OutputResourceToken{41};
  baseline.metadata = OutputResourceRequirement::NotRequired();
  baseline.target = OutputResourceRequirement::NotRequired();
  baseline.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{42});
  baseline.gui = OutputResourceRequirement::NotRequired();
  ASSERT_EQ(coordinator.AdoptExistingOutputBaseline(BaselineTargetUse(), SdrGuiOnly(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto predecessorOwner = coordinator.GetActive()->ownerIdentity;

  auto successorContracts = Sdr();
  successorContracts.gui.sdrReferenceWhiteNits = 250.0F;
  const auto request = coordinator.Request(Presentation(2, 2), successorContracts, 200);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens prerequisites;
  prerequisites.metadata = OutputResourceRequirement::NotRequired();
  prerequisites.target = OutputResourceRequirement::NotRequired();
  prerequisites.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{43});
  prerequisites.gui = OutputResourceRequirement::NotRequired();
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  OutputCoordinatorActivationTicket ticket;
  ASSERT_EQ(coordinator.PrepareActivation(request.transitionGeneration, std::nullopt, std::nullopt,
                                          ticket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  EXPECT_TRUE(ticket.successorOwnerIdentity.IsValid());
  coordinator.CommitActivation(ticket);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->resources.surface, baseline.surface);
  EXPECT_NE(coordinator.GetActive()->ownerIdentity, predecessorOwner);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().ownerIdentity, predecessorOwner);
  EXPECT_EQ(coordinator.GetRetiring().front().runtimeOutputTarget.token,
            std::optional<OutputResourceToken>{OutputResourceToken{42}});
  EXPECT_EQ(coordinator.GetRetiring().front().surface.state,
            OutputResourceRetirementState::NOT_REQUIRED);
}

TEST(TestVideoOutputCoordinator, SameContractsRebindWithoutChangingResources)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord first = Activate(coordinator, Presentation(), Pq());
  const auto rebound = coordinator.Request(Presentation(2, 2), Pq(), 200);
  EXPECT_EQ(rebound.code, OutputCoordinatorResultCode::REBOUND_ACTIVE);
  EXPECT_FALSE(rebound.correlation);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, first.outputGeneration);
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation,
            first.resources.surface->generation);
  EXPECT_EQ(coordinator.GetActive()->authorization.identity.sequence, 2U);
  EXPECT_FALSE(coordinator.GetPending());
}

TEST(TestVideoOutputCoordinator, RepeatedForcedPhysicalSuccessorKeepsPendingCorrelation)
{
  VideoOutputCoordinator coordinator;
  static_cast<void>(Activate(coordinator, Presentation(), Sdr()));

  // The output semantics can be unchanged while a runtime-local physical target still requires
  // a successor owner set. A duplicate of that exact request must not rebound to ACTIVE.
  const auto first = coordinator.Request(Presentation(2, 2), Sdr(), 200, true);
  ASSERT_EQ(first.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(first.correlation);
  ASSERT_TRUE(coordinator.GetPending());

  const auto repeated = coordinator.Request(Presentation(2, 2), Sdr(), 200);
  EXPECT_EQ(repeated.code, OutputCoordinatorResultCode::REQUESTED);
  EXPECT_EQ(repeated.transitionGeneration, first.transitionGeneration);
  EXPECT_EQ(repeated.correlation, first.correlation);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, first.transitionGeneration);
}

TEST(TestVideoOutputCoordinator, ActiveRebindAtomicallyCancelsIncompatiblePending)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto pending = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(pending.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);

  const auto rebound = coordinator.Request(Presentation(3, 3), Sdr(), 300);
  EXPECT_EQ(rebound.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
  EXPECT_FALSE(rebound.correlation);
  EXPECT_EQ(rebound.cancelledTransitionGeneration, pending.transitionGeneration);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  EXPECT_EQ(coordinator.GetActive()->authorization.identity.sequence, 3U);
  EXPECT_FALSE(coordinator.GetPending());
  EXPECT_EQ(coordinator.Activate(pending.transitionGeneration, OutputResourceToken{24}).code,
            OutputCoordinatorResultCode::NO_PENDING_TRANSITION);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
}

TEST(TestVideoOutputCoordinator, NewerRequestCancelsExactPendingGeneration)
{
  VideoOutputCoordinator coordinator;
  const auto old = coordinator.Request(Presentation(), Sdr(), 100);
  ASSERT_EQ(coordinator.MarkReady(old.transitionGeneration, Prerequisites()).code,
            OutputCoordinatorResultCode::READY);
  const auto replacement = coordinator.Request(Presentation(2, 2), Pq(), 200);
  EXPECT_EQ(replacement.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
  EXPECT_EQ(replacement.cancelledTransitionGeneration, old.transitionGeneration);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, replacement.transitionGeneration);
  EXPECT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.MarkReady(old.transitionGeneration, Prerequisites(30)).code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
}

TEST(TestVideoOutputCoordinator, SemanticGenerationChangeReplacesPendingRequest)
{
  VideoOutputCoordinator coordinator;
  const auto old = coordinator.Request(Presentation(), Pq(), 100);
  auto changed = Presentation();
  changed.displayGeneration = 2;
  const auto replacement = coordinator.Request(changed, Pq(), 200);
  EXPECT_EQ(replacement.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
  EXPECT_EQ(replacement.cancelledTransitionGeneration, old.transitionGeneration);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->authorization.displayGeneration, 2U);
}

TEST(TestVideoOutputCoordinator, StaleEventsCannotAffectNewerPendingGeneration)
{
  VideoOutputCoordinator coordinator;
  const auto old = coordinator.Request(Presentation(), Sdr(), 100);
  const auto current = coordinator.Request(Presentation(2, 2), Pq(), 200);
  EXPECT_EQ(
      coordinator.FailPending(old.transitionGeneration, OutputTransitionFailure::TIMEOUT).code,
      OutputCoordinatorResultCode::STALE_TRANSITION);
  EXPECT_EQ(coordinator.Activate(old.transitionGeneration, OutputResourceToken{44}).code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, current.transitionGeneration);
}

TEST(TestVideoOutputCoordinator, ReadyRequiresEveryNonDestructivePrerequisite)
{
  VideoOutputCoordinator coordinator;
  const auto requested = coordinator.Request(Presentation(), Pq(), 100);
  OutputResourceTokens incomplete = Prerequisites();
  incomplete.gui.reset();
  EXPECT_EQ(coordinator.MarkReady(requested.transitionGeneration, incomplete).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_EQ(coordinator.Activate(requested.transitionGeneration, OutputResourceToken{14}).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
}

TEST(TestVideoOutputCoordinator, NativeSdrAndSdrDirectCanDeclareNoConcreteResources)
{
  VideoOutputCoordinator coordinator;
  const auto requested = coordinator.Request(Presentation(), Sdr(), 100);
  ASSERT_EQ(requested.code, OutputCoordinatorResultCode::REQUESTED);

  // NATIVE_SDR has no physical image-description object, and SDR_DIRECT does not require a
  // separate GUI-composite resource. The render target remains a required owned resource.
  const auto prerequisites = InitialSdrPrerequisites();
  ASSERT_EQ(coordinator.MarkReady(requested.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);
  const auto& ready = coordinator.GetPending()->preparedResources;
  EXPECT_EQ(ready.metadata.state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_FALSE(ready.metadata.token);
  EXPECT_EQ(ready.target.state, OutputResourceRequirementState::READY);
  EXPECT_TRUE(ready.target.token);
  EXPECT_EQ(ready.gui.state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_FALSE(ready.gui.token);
}

TEST(TestVideoOutputCoordinator, MixedRequiredAndNotRequiredResourcesCanBecomeReady)
{
  VideoOutputCoordinator coordinator;
  const auto requested = coordinator.Request(Presentation(), Pq(), 100);
  auto prerequisites = Prerequisites();
  prerequisites.target = OutputResourceRequirement::NotRequired();
  ASSERT_EQ(coordinator.MarkReady(requested.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata.state,
            OutputResourceRequirementState::READY);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.gui.state,
            OutputResourceRequirementState::READY);
}

TEST(TestVideoOutputCoordinator, RequiredButNotReadyResourceBlocksReady)
{
  VideoOutputCoordinator coordinator;
  const auto requested = coordinator.Request(Presentation(), Pq(), 100);
  auto prerequisites = Prerequisites();
  prerequisites.gui = OutputResourceRequirement::RequiredNotReady();
  EXPECT_EQ(coordinator.MarkReady(requested.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
}

TEST(TestVideoOutputCoordinator, NotRequiredResourcesDoNotFabricateRetirementOwnership)
{
  VideoOutputCoordinator coordinator;
  const auto first = coordinator.Request(Presentation(), Sdr(), 100);
  ASSERT_EQ(coordinator.MarkReady(first.transitionGeneration, InitialSdrPrerequisites()).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, first.transitionGeneration);
  ASSERT_EQ(coordinator.Activate(first.transitionGeneration, OutputResourceToken{13}, attempt).code,
            OutputCoordinatorResultCode::ACTIVATED);

  auto changedTarget = Sdr();
  changedTarget.target.width++;
  changedTarget.outputWidth = changedTarget.target.width;
  const auto replacement = coordinator.Request(Presentation(2, 2), changedTarget, 200);
  OutputResourceTokens prerequisites;
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{22});
  ASSERT_EQ(coordinator.MarkReady(replacement.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);
  ASSERT_EQ(coordinator.Activate(replacement.transitionGeneration, std::nullopt).code,
            OutputCoordinatorResultCode::ACTIVATED);

  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  const auto& retiring = coordinator.GetRetiring().front();
  EXPECT_EQ(retiring.metadata.state, OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_FALSE(retiring.metadata.token);
  EXPECT_EQ(retiring.gui.state, OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_FALSE(retiring.gui.token);
  ASSERT_EQ(retiring.target.state, OutputResourceRetirementState::PENDING);
  EXPECT_EQ(retiring.target.token->generation, 12U);
}

TEST(TestVideoOutputCoordinator, ReadyRejectsSurfaceToken)
{
  VideoOutputCoordinator coordinator;
  const auto requested = coordinator.Request(Presentation(), Pq(), 100);
  auto prerequisites = Prerequisites();
  prerequisites.surface = OutputResourceToken{14};
  EXPECT_EQ(coordinator.MarkReady(requested.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
}

TEST(TestVideoOutputCoordinator, MarkReadyIsOneWayAndPreservesFirstTokens)
{
  VideoOutputCoordinator coordinator;
  const auto request = coordinator.Request(Presentation(), Pq(), 100);
  const auto first = Prerequisites(10);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, first).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, 11U);

  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  EXPECT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(30)).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::ACTIVATING);
  EXPECT_EQ(coordinator.GetPending()->destructiveActivation->generation, attempt);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, 11U);
}

TEST(TestVideoOutputCoordinator, DestructionRequiresCoordinatorAllocatedAttempt)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, 999,
                                                  PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);

  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  EXPECT_NE(attempt, 0U);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::ACTIVATING);
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
}

TEST(TestVideoOutputCoordinator, DestroyedPreviousSurfaceMakesActiveNonDrawable)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, attempt,
                                                  PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_FALSE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetDrawableActive(), nullptr);
  EXPECT_FALSE(coordinator.GetActive()->resources.surface);
  EXPECT_TRUE(
      coordinator.GetPending()->destructiveActivation->terminalPreviousSurfaceToken.has_value());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, attempt,
                                                  PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(30)).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_FALSE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, 21U);
}

TEST(TestVideoOutputCoordinator, RequestCannotSupersedeDestructiveActivation)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);

  auto blocked = coordinator.Request(Presentation(3, 3), Sdr(), 300);
  EXPECT_EQ(blocked.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  EXPECT_EQ(blocked.activationAttemptGeneration, attempt);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, request.transitionGeneration);
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);

  ASSERT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, attempt,
                                                  PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  blocked = coordinator.Request(Presentation(4, 4), Pq(), 400);
  EXPECT_EQ(blocked.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  EXPECT_FALSE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, request.transitionGeneration);
}

TEST(TestVideoOutputCoordinator, DestructiveActivationCanAbortOnlyBeforeSurfaceDisposition)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const auto attempt = coordinator.BeginDestructiveActivation(request.transitionGeneration);
  ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(attempt.activationAttemptGeneration);

  EXPECT_FALSE(coordinator.AbortDestructiveActivationBeforeDisposition(
      request.transitionGeneration, *attempt.activationAttemptGeneration + 1));
  ASSERT_TRUE(coordinator.AbortDestructiveActivationBeforeDisposition(
      request.transitionGeneration, *attempt.activationAttemptGeneration));
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_FALSE(coordinator.GetPending()->destructiveActivation);
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);

  const auto retry = coordinator.BeginDestructiveActivation(request.transitionGeneration);
  ASSERT_EQ(retry.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  EXPECT_NE(retry.activationAttemptGeneration, attempt.activationAttemptGeneration);
  EXPECT_FALSE(coordinator.AbortDestructiveActivationBeforeDisposition(
      request.transitionGeneration, *attempt.activationAttemptGeneration));
}

TEST(TestVideoOutputCoordinator, StaleDestructionEvidenceCannotAffectNewerAttempt)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr());
  auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t oldAttempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, oldAttempt,
                                                  PreviousSurfaceDisposition::PRESERVED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_PRESERVED);
  ASSERT_EQ(coordinator
                .FailDestructiveActivation(request.transitionGeneration, oldAttempt,
                                           OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED)
                .code,
            OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE);

  request = coordinator.Request(Presentation(3, 3), Pq(), 300);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(30)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t newAttempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_NE(newAttempt, oldAttempt);
  EXPECT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, oldAttempt,
                                                  PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::ACTIVATING);
  EXPECT_EQ(coordinator.GetPending()->destructiveActivation->generation, newAttempt);
}

TEST(TestVideoOutputCoordinator, ActivationPublishesCoherentTupleAndRetiresOldTokens)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord old = Activate(coordinator, Presentation(), Sdr(), 10);
  const auto requested = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(requested.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, requested.transitionGeneration);
  const auto activated =
      coordinator.Activate(requested.transitionGeneration, OutputResourceToken{24}, attempt);
  EXPECT_EQ(activated.code, OutputCoordinatorResultCode::ACTIVATED);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, activated.outputGeneration);
  EXPECT_EQ(coordinator.GetActive()->resources.metadata->generation, 21U);
  EXPECT_EQ(coordinator.GetActive()->resources.target->generation, 22U);
  EXPECT_EQ(coordinator.GetActive()->resources.gui->generation, 23U);
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation, 24U);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().outputGeneration, old.outputGeneration);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
}

TEST(TestVideoOutputCoordinator, ActivationTransfersUnchangedTokensAndRetiresOnlyReplacement)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord old = Activate(coordinator, Presentation(), Pq(), 10);
  auto metadataOnly = Pq();
  metadataOnly.metadata.staticMetadata.contentLight = VideoContentLightMetadata{900, 300};
  const auto request = coordinator.Request(Presentation(2, 2), metadataOnly, 200);
  OutputResourceTokens prerequisites;
  prerequisites.metadata = OutputResourceToken{21};
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);
  ASSERT_EQ(coordinator.Activate(request.transitionGeneration, std::nullopt).code,
            OutputCoordinatorResultCode::ACTIVATED);

  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation,
            old.resources.surface->generation);
  EXPECT_EQ(coordinator.GetActive()->resources.target->generation,
            old.resources.target->generation);
  EXPECT_EQ(coordinator.GetActive()->resources.gui->generation, old.resources.gui->generation);
  EXPECT_EQ(coordinator.GetActive()->resources.metadata->generation, 21U);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  const auto& retiring = coordinator.GetRetiring().front();
  EXPECT_EQ(retiring.surface.state, OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_EQ(retiring.target.state, OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_EQ(retiring.gui.state, OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_EQ(retiring.metadata.token->generation, old.resources.metadata->generation);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
}

TEST(TestVideoOutputCoordinator, PreparedActivationIsInvisibleUntilNoFailCommit)
{
  VideoOutputCoordinator coordinator;
  const auto initial = Activate(coordinator, Presentation(), Pq(), 10);
  auto changedTarget = Pq();
  changedTarget.target.width += 1;
  changedTarget.outputWidth = changedTarget.target.width;
  const auto request = coordinator.Request(Presentation(2, 2), changedTarget, 200);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens prerequisites;
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{42});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  OutputCoordinatorActivationTicket ticket;
  const auto prepared = coordinator.PrepareActivation(request.transitionGeneration, std::nullopt,
                                                       std::nullopt, ticket);
  ASSERT_EQ(prepared.code, OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  ASSERT_TRUE(ticket.IsValid());
  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(ticket));
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, initial.outputGeneration);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_TRUE(coordinator.GetRetiring().empty());

  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(ticket));

  coordinator.CommitActivation(ticket);
  EXPECT_FALSE(coordinator.IsActivationTicketCurrent(ticket));
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, ticket.outputGeneration);
  ASSERT_TRUE(coordinator.GetActive()->resources.surface);
  ASSERT_TRUE(initial.resources.surface);
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation,
            initial.resources.surface->generation);
  ASSERT_TRUE(coordinator.GetActive()->resources.target.token);
  EXPECT_EQ(coordinator.GetActive()->resources.target.token->generation, 42U);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  ASSERT_TRUE(coordinator.GetRetiring().front().target.token);
  ASSERT_TRUE(initial.resources.target.token);
  EXPECT_EQ(coordinator.GetRetiring().front().target.token->generation,
            initial.resources.target.token->generation);
  EXPECT_EQ(coordinator.GetRetiring().front().surface.state,
            OutputResourceRetirementState::NOT_REQUIRED);
}

TEST(TestVideoOutputCoordinator, PostExecutionAbandonmentPreservesSameSurfacePredecessor)
{
  VideoOutputCoordinator coordinator;
  const auto predecessor = Activate(coordinator, Presentation(), Pq(), 10);
  auto successor = Pq();
  successor.target.width += 1;
  successor.outputWidth = successor.target.width;
  const auto request = coordinator.Request(Presentation(2, 2), successor, 200);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens prerequisites;
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{42});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  PhysicalActivationPlan plan;
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*request.correlation, plan).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  ASSERT_FALSE(plan.destructiveActivationRequired);
  OutputCoordinatorActivationTicket activation;
  ASSERT_EQ(coordinator.PrepareActivation(plan, std::nullopt, std::nullopt, activation).code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);

  auto abandonment = coordinator.PrepareActivationAbandonment(activation, *request.correlation);
  ASSERT_TRUE(abandonment);
  ASSERT_TRUE(coordinator.IsActivationAbandonmentCurrent(*abandonment));
  EXPECT_EQ(abandonment->preservedOwner, predecessor.ownerIdentity);
  EXPECT_EQ(abandonment->preservedSurface, predecessor.resources.surface);
  auto stale = *abandonment;
  stale.preservedSurface = OutputResourceToken{999};
  EXPECT_FALSE(coordinator.IsActivationAbandonmentCurrent(stale));

  coordinator.CommitActivationAbandonmentAfterValidation(*abandonment);
  EXPECT_FALSE(coordinator.IsActivationAbandonmentCurrent(*abandonment));
  EXPECT_FALSE(coordinator.IsActivationTicketCurrent(activation));
  EXPECT_FALSE(coordinator.HasPreparedActivation());
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessor.ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->resources.surface, predecessor.resources.surface);
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(coordinator.GetPending()->destructiveActivation);
  EXPECT_FALSE(coordinator.GetPending()->preparedResources.target.HasToken());
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  EXPECT_FALSE(coordinator.PrepareActivationAbandonment(activation, *request.correlation));
}

TEST(TestVideoOutputCoordinator, PreparedActivationRejectsCompetingRequestUntilCancelled)
{
  VideoOutputCoordinator coordinator;
  const auto initial = Activate(coordinator, Presentation(), Pq(), 10);
  auto changedTarget = Pq();
  changedTarget.target.width += 1;
  changedTarget.outputWidth = changedTarget.target.width;
  const auto request = coordinator.Request(Presentation(2, 2), changedTarget, 200);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens prerequisites;
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{42});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  OutputCoordinatorActivationTicket ticket;
  ASSERT_EQ(coordinator.PrepareActivation(request.transitionGeneration, std::nullopt,
                                          std::nullopt, ticket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  EXPECT_FALSE(coordinator.DiscardPreparedRuntimeCandidate(
      request.transitionGeneration, OutputResourceToken{42}));
  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(ticket));
  const auto competing = coordinator.Request(Presentation(3, 3), Sdr(), 300);
  EXPECT_EQ(competing.code, OutputCoordinatorResultCode::ACTIVATION_RESERVED);
  EXPECT_TRUE(coordinator.IsActivationTicketCurrent(ticket));
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, initial.outputGeneration);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, request.transitionGeneration);

  coordinator.CancelActivation(ticket);
  const auto admitted = coordinator.Request(Presentation(3, 3), Sdr(), 300);
  EXPECT_EQ(admitted.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
  EXPECT_FALSE(coordinator.IsActivationTicketCurrent(ticket));
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, admitted.transitionGeneration);
}

TEST(TestVideoOutputCoordinator, CancelPreparedActivationPreservesReadyTransition)
{
  VideoOutputCoordinator coordinator;
  static_cast<void>(Activate(coordinator, Presentation(), Pq(), 10));
  auto changedTarget = Pq();
  changedTarget.target.width += 1;
  changedTarget.outputWidth = changedTarget.target.width;
  const auto request = coordinator.Request(Presentation(), changedTarget, 100);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens prerequisites;
  prerequisites.metadata = OutputResourceRequirement::NotRequired();
  prerequisites.target = OutputResourceRequirement::Ready(OutputResourceToken{62});
  prerequisites.gui = OutputResourceRequirement::NotRequired();
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::READY);

  OutputCoordinatorActivationTicket ticket;
  ASSERT_EQ(coordinator.PrepareActivation(request.transitionGeneration, std::nullopt,
                                          std::nullopt, ticket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  coordinator.CancelActivation(ticket);
  EXPECT_FALSE(coordinator.IsActivationTicketCurrent(ticket));
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_TRUE(coordinator.GetRetiring().empty());

  const auto replacement = coordinator.Request(Presentation(2, 2), Sdr(), 200);
  EXPECT_EQ(replacement.code, OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
}

TEST(TestVideoOutputCoordinator, PreparedTokenCannotAliasActiveOwnership)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord old = Activate(coordinator, Presentation(), Pq(), 10);
  auto metadataOnly = Pq();
  metadataOnly.metadata.staticMetadata.contentLight = VideoContentLightMetadata{900, 300};
  const auto request = coordinator.Request(Presentation(2, 2), metadataOnly, 200);
  OutputResourceTokens prerequisites;
  prerequisites.metadata = old.resources.metadata;
  EXPECT_EQ(coordinator.MarkReady(request.transitionGeneration, prerequisites).code,
            OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
}

TEST(TestVideoOutputCoordinator, RetirementNeedsExactCompletionForEveryResource)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr(), 10);
  const auto requested = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(requested.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, requested.transitionGeneration);
  ASSERT_EQ(
      coordinator.Activate(requested.transitionGeneration, OutputResourceToken{24}, attempt).code,
      OutputCoordinatorResultCode::ACTIVATED);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  const uint64_t retirement = coordinator.GetRetiring().front().retirementGeneration;

  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::SURFACE, 999,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION);
  EXPECT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().surface.state,
            OutputResourceRetirementState::NOT_REQUIRED);
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::METADATA, 11,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::RENDER_TARGET, 12,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::GUI_COMPOSITE, 13,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::RETIREMENT_COMPLETE);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::SURFACE, 14,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION);
}

TEST(TestVideoOutputCoordinator, PresentationTargetOutputCorrelationUsesExactRetiringToken)
{
  VideoOutputCoordinator coordinator;
  auto first = Presentation();
  const PresentationTargetUseCorrelation target{{42}, Target(7, 19)};
  first.targetUse = target;
  const auto firstActive = Activate(coordinator, first, Sdr(), 10);
  EXPECT_EQ(coordinator.ObservePresentationTargetOutputRetirement(target),
            PresentationTargetRetirementEvidenceState::OUTSTANDING);

  const auto second = Presentation(2, 2);
  const auto request = coordinator.Request(second, Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const auto attempt = BeginSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_EQ(coordinator.Activate(request.transitionGeneration, OutputResourceToken{24}, attempt).code,
            OutputCoordinatorResultCode::ACTIVATED);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  const auto retirement = coordinator.GetRetiring().front().retirementGeneration;
  EXPECT_EQ(coordinator.ObservePresentationTargetOutputRetirement(target),
            PresentationTargetRetirementEvidenceState::OUTSTANDING);
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::RENDER_TARGET,
                                          firstActive.resources.target->generation,
                                          OutputResourceCompletion::TERMINAL_SUCCESS)
                .code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  EXPECT_EQ(coordinator.ObservePresentationTargetOutputRetirement(target),
            PresentationTargetRetirementEvidenceState::COMPLETE);
}

TEST(TestVideoOutputCoordinator, FailedResourceCompletionRetainsExplicitOwnership)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr(), 10);
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_EQ(
      coordinator.Activate(request.transitionGeneration, OutputResourceToken{24}, attempt).code,
      OutputCoordinatorResultCode::ACTIVATED);
  const uint64_t retirement = coordinator.GetRetiring().front().retirementGeneration;
  EXPECT_EQ(coordinator
                .CompleteRetiringResource(retirement, OutputResourceKind::METADATA, 11,
                                          OutputResourceCompletion::TERMINAL_FAILURE)
                .code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().state, RetiringOutputState::FAILED);
}

TEST(TestVideoOutputCoordinator, PreparationFailurePreservesActive)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  const auto failed =
      coordinator.FailPending(request.transitionGeneration, OutputTransitionFailure::TIMEOUT);
  EXPECT_EQ(failed.code, OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  EXPECT_FALSE(coordinator.GetPending());
}

TEST(TestVideoOutputCoordinator, FailureNoneIsRejectedWithoutMutation)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(
      coordinator.FailPending(request.transitionGeneration, OutputTransitionFailure::NONE).code,
      OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(
      coordinator
          .FailPending(request.transitionGeneration, OutputTransitionFailure::RESTORATION_FAILED)
          .code,
      OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(
      coordinator.FailPending(request.transitionGeneration, OutputTransitionFailure::CANCELLED)
          .code,
      OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, 21U);
}

TEST(TestVideoOutputCoordinator, RestorationInstallsNewSurfaceAndRestoresDrawability)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  const auto metadata = active.resources.metadata;
  const auto target = active.resources.target;
  const auto gui = active.resources.gui;
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_FALSE(coordinator.GetActive()->IsDrawable());
  const auto restored =
      coordinator.RestoreActive(request.transitionGeneration, attempt, OutputResourceToken{44});
  EXPECT_EQ(restored.code, OutputCoordinatorResultCode::RESTORED_ACTIVE);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  EXPECT_NE(coordinator.GetDrawableActive(), nullptr);
  EXPECT_NE(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, restored.outputGeneration);
  EXPECT_EQ(coordinator.GetActive()->resources.surface->generation, 44U);
  EXPECT_EQ(coordinator.GetActive()->resources.metadata->generation, metadata->generation);
  EXPECT_EQ(coordinator.GetActive()->resources.target->generation, target->generation);
  EXPECT_EQ(coordinator.GetActive()->resources.gui->generation, gui->generation);
  EXPECT_FALSE(coordinator.GetPending());
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
}

TEST(TestVideoOutputCoordinator, RestorationGenerationExhaustionIsFailureAtomic)
{
  VideoOutputCoordinator coordinator({0, std::numeric_limits<uint64_t>::max() - 1, 0, 0, {}});
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  ASSERT_EQ(active.outputGeneration, std::numeric_limits<uint64_t>::max());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, request.transitionGeneration);
  ASSERT_TRUE(coordinator.GetActive());
  ASSERT_FALSE(coordinator.GetActive()->IsDrawable());
  ASSERT_TRUE(coordinator.GetPending());
  const uint64_t preparedMetadata =
      coordinator.GetPending()->preparedResources.metadata->generation;

  const auto exhausted =
      coordinator.RestoreActive(request.transitionGeneration, attempt, OutputResourceToken{44});
  EXPECT_EQ(exhausted.code, OutputCoordinatorResultCode::GENERATION_EXHAUSTED);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  EXPECT_FALSE(coordinator.GetActive()->IsDrawable());
  EXPECT_FALSE(coordinator.GetActive()->resources.surface);
  EXPECT_EQ(coordinator.GetDrawableActive(), nullptr);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_EQ(coordinator.GetPending()->destructiveActivation->generation, attempt);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, preparedMetadata);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputCoordinator, FailedRestorationExplicitlyBecomesInactive)
{
  VideoOutputCoordinator coordinator;
  Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  const uint64_t attempt = BeginSurfaceActivation(coordinator, request.transitionGeneration);
  const auto failed = coordinator.FailRestoration(request.transitionGeneration, attempt);
  EXPECT_EQ(failed.code, OutputCoordinatorResultCode::RESTORATION_FAILED_INACTIVE);
  EXPECT_FALSE(coordinator.GetActive());
  EXPECT_FALSE(coordinator.GetPending());
  EXPECT_GE(coordinator.GetRetiring().size(), 1U);
}

TEST(TestVideoOutputCoordinator, RestorationFailureRequiresDestructiveEvidence)
{
  VideoOutputCoordinator coordinator;
  const ActiveOutputRecord active = Activate(coordinator, Presentation(), Sdr());
  const auto request = coordinator.Request(Presentation(2, 2), Pq(), 200);
  EXPECT_EQ(coordinator.FailRestoration(request.transitionGeneration, 1).code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites(20)).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(coordinator.FailRestoration(request.transitionGeneration, 1).code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
  const uint64_t attempt = AuthorizeSurfaceActivation(coordinator, request.transitionGeneration);
  EXPECT_EQ(coordinator
                .FailPending(request.transitionGeneration,
                             OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_EQ(coordinator
                .RecordPreviousSurfaceDisposition(request.transitionGeneration, attempt,
                                                  PreviousSurfaceDisposition::PRESERVED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_PRESERVED);
  EXPECT_EQ(coordinator
                .FailDestructiveActivation(request.transitionGeneration, attempt,
                                           OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED)
                .code,
            OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE);
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->outputGeneration, active.outputGeneration);
  EXPECT_TRUE(coordinator.GetActive()->IsDrawable());
  EXPECT_FALSE(coordinator.GetPending());
}

TEST(TestVideoOutputCoordinator, ContractChangesClassifyIndependently)
{
  const auto active = Pq();
  auto changed = active;
  changed.metadata.staticMetadata.contentLight = VideoContentLightMetadata{900, 300};
  auto plan = ClassifyVideoOutputContractChange(active, changed);
  EXPECT_EQ(plan.surface, OutputContractAction::NONE);
  EXPECT_EQ(plan.metadata, OutputContractAction::UPDATE_IMAGE_DESCRIPTION);
  EXPECT_EQ(plan.target, OutputContractAction::NONE);
  EXPECT_EQ(plan.gui, OutputContractAction::NONE);

  changed = active;
  changed.gui.sdrReferenceWhiteNits = 219.7F;
  plan = ClassifyVideoOutputContractChange(active, changed);
  EXPECT_EQ(plan.gui, OutputContractAction::UPDATE_GUI_COMPOSITE);
  EXPECT_EQ(plan.surface, OutputContractAction::NONE);

  changed = active;
  changed.target.peakLuminanceNits = 900.0F;
  plan = ClassifyVideoOutputContractChange(active, changed);
  EXPECT_EQ(plan.target, OutputContractAction::REBUILD_RENDER_TARGET);
  EXPECT_EQ(plan.surface, OutputContractAction::NONE);

  auto guiOnlyActive = active;
  guiOnlyActive.participants = OutputParticipantComposition::GUI_ONLY;
  guiOnlyActive.videoRenderTargetRequired = false;
  guiOnlyActive.target = {};
  changed = guiOnlyActive;
  changed.outputWidth = 1280;
  changed.executionContextGeneration += 1;
  plan = ClassifyVideoOutputContractChange(guiOnlyActive, changed);
  EXPECT_EQ(plan.target, OutputContractAction::NONE);
  EXPECT_EQ(plan.gui, OutputContractAction::UPDATE_GUI_COMPOSITE);

  // A same-colour SDR GUI-only runtime has no video render target. Joining VIDEO_GUI therefore
  // requires a fresh T even though the physical SDR surface and GUI encoding stay unchanged.
  auto sdrGuiOnly = SdrGuiOnly();
  auto sdrVideoGui = Sdr();
  sdrVideoGui.gui = sdrGuiOnly.gui;
  const auto sdrVideoJoin = ClassifyVideoOutputContractChange(sdrGuiOnly, sdrVideoGui);
  EXPECT_EQ(sdrVideoJoin.surface, OutputContractAction::NONE);
  EXPECT_EQ(sdrVideoJoin.metadata, OutputContractAction::NONE);
  EXPECT_EQ(sdrVideoJoin.target, OutputContractAction::REBUILD_RENDER_TARGET);
  EXPECT_EQ(sdrVideoJoin.gui, OutputContractAction::NONE);

  changed = Hlg();
  plan = ClassifyVideoOutputContractChange(active, changed);
  EXPECT_EQ(plan.surface, OutputContractAction::TRANSITION_SURFACE);
  EXPECT_EQ(plan.metadata, OutputContractAction::UPDATE_IMAGE_DESCRIPTION);
}

template<typename T, typename = void>
struct HasDynamicMetadataMember : std::false_type
{
};

template<typename T>
struct HasDynamicMetadataMember<T, std::void_t<decltype(std::declval<T>().dynamicMetadata)>>
  : std::true_type
{
};

template<typename T, typename = void>
struct HasDolbyVisionReshapeMember : std::false_type
{
};

template<typename T>
struct HasDolbyVisionReshapeMember<T, std::void_t<decltype(std::declval<T>().dolbyVisionReshape)>>
  : std::true_type
{
};

template<typename T, typename = void>
struct HasNormalizedReferenceWhiteMember : std::false_type
{
};

template<typename T>
struct HasNormalizedReferenceWhiteMember<
    T,
    std::void_t<decltype(std::declval<T>().normalizedReferenceWhite)>> : std::true_type
{
};

TEST(TestVideoOutputCoordinator, OutputContractModelHasNoFramePayloadFields)
{
  static_assert(!HasDynamicMetadataMember<PhysicalOutputSurfaceContract>::value);
  static_assert(!HasDynamicMetadataMember<OutputImageDescriptionContract>::value);
  static_assert(!HasDynamicMetadataMember<VideoRenderTargetContract>::value);
  static_assert(!HasDynamicMetadataMember<GuiCompositeContract>::value);
  static_assert(!HasDolbyVisionReshapeMember<PhysicalOutputSurfaceContract>::value);
  static_assert(!HasDolbyVisionReshapeMember<OutputImageDescriptionContract>::value);
  static_assert(!HasDolbyVisionReshapeMember<VideoRenderTargetContract>::value);
  static_assert(!HasDolbyVisionReshapeMember<GuiCompositeContract>::value);
  static_assert(!HasNormalizedReferenceWhiteMember<GuiCompositeContract>::value);
  SUCCEED();
}

TEST(TestVideoOutputCoordinator, PqAndHlgAreDistinctContracts)
{
  EXPECT_FALSE(HasSamePhysicalOutputSurfaceContract(Pq().surface, Hlg().surface));
  EXPECT_FALSE(HasSameOutputImageDescriptionContract(Pq().metadata, Hlg().metadata));
}

TEST(TestVideoOutputCoordinator, InvalidQualificationRejectsWithoutMutation)
{
  VideoOutputCoordinator coordinator;
  auto invalid = Presentation();
  invalid.identity.timelineGeneration = 0;
  EXPECT_EQ(coordinator.Request(invalid, Pq(), 100).code,
            OutputCoordinatorResultCode::INVALID_AUTHORIZATION);
  invalid = Presentation();
  invalid.handle.generation = 0;
  EXPECT_EQ(coordinator.Request(invalid, Pq(), 100).code,
            OutputCoordinatorResultCode::INVALID_AUTHORIZATION);
  invalid = Presentation();
  invalid.displayGeneration = 0;
  EXPECT_EQ(coordinator.Request(invalid, Pq(), 100).code,
            OutputCoordinatorResultCode::INVALID_AUTHORIZATION);
  EXPECT_FALSE(coordinator.GetActive());
  EXPECT_FALSE(coordinator.GetPending());
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputCoordinator, InvalidContractsRejectWithoutMutation)
{
  VideoOutputCoordinator coordinator;
  auto expectInvalid = [&](const VideoOutputContracts& contracts)
  {
    EXPECT_EQ(coordinator.Request(Presentation(), contracts, 100).code,
              OutputCoordinatorResultCode::INVALID_CONTRACT);
    EXPECT_FALSE(coordinator.GetActive());
    EXPECT_FALSE(coordinator.GetPending());
    EXPECT_TRUE(coordinator.GetRetiring().empty());
  };

  auto invalid = Pq();
  invalid.target.peakLuminanceNits = 0.0F;
  expectInvalid(invalid);
  invalid = Pq();
  invalid.metadata.staticMetadata.contentLight = VideoContentLightMetadata{100, 200};
  expectInvalid(invalid);
  invalid = Pq();
  invalid.target.minimumLuminanceNits = 1001.0F;
  expectInvalid(invalid);
  invalid = Sdr();
  invalid.target.peakLuminanceNits = 203.0F;
  invalid.target.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  expectInvalid(invalid);
  invalid = Sdr();
  invalid.metadata.primaries = OutputColorPrimaries::BT2020;
  expectInvalid(invalid);
  invalid = Pq();
  invalid.gui.range = OutputColorRange::LIMITED;
  expectInvalid(invalid);
  invalid = Pq();
  invalid.metadata.staticMetadata.contentLight = VideoContentLightMetadata{100, 200};
  expectInvalid(invalid);
  invalid = Sdr();
  invalid.metadata.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  expectInvalid(invalid);
  invalid = Sdr();
  VideoMasteringDisplayMetadata mastering;
  mastering.luminance = VideoMasteringDisplayLuminance{{0, 1}, {1000, 1}};
  invalid.metadata.staticMetadata.masteringDisplay = mastering;
  expectInvalid(invalid);
}

TEST(TestVideoOutputCoordinator, NeutralSdrIsSystemOwned)
{
  VideoOutputCoordinator coordinator;
  EXPECT_TRUE(Neutral().IsValid());
  const auto request = coordinator.Request(Neutral(), Sdr(), 100);
  EXPECT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->authorization.owner,
            OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_FALSE(coordinator.GetPending()->authorization.identity.IsValid());

  auto stalePresentation = Neutral();
  stalePresentation.owner = OutputAuthorizationOwner::PRESENTATION;
  EXPECT_FALSE(stalePresentation.IsValid());

  EXPECT_EQ(coordinator.Request(Neutral(), Pq(), 200).code,
            OutputCoordinatorResultCode::INVALID_AUTHORIZATION);
}

TEST(TestVideoOutputCoordinator, RuntimeOutputRequestAdmitsGuiOnlyWithoutVideoTarget)
{
  auto target = Target(7, 19);
  target.output = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                   OutputColorTransfer::PQ, OutputColorRange::FULL,
                   OutputEncoding::PQ_BT2020};
  OutputPresentationAuthorization authorization;
  authorization.owner = OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST;
  authorization.targetUse = PresentationTargetUseCorrelation{{42}, target};
  authorization.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      9, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  ASSERT_TRUE(authorization.IsValid());

  auto contracts = Pq();
  contracts.target = {};
  contracts.participants = OutputParticipantComposition::GUI_ONLY;
  contracts.videoRenderTargetRequired = false;

  VideoOutputCoordinator coordinator;
  const auto request = coordinator.Request(authorization, contracts, 0, true);
  EXPECT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(request.correlation);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_EQ(coordinator.GetPending()->authorization.owner,
            OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST);
  EXPECT_FALSE(coordinator.GetPending()->authorization.identity.IsValid());
  EXPECT_EQ(coordinator.GetPending()->authorization.handle, RenderFrameHandle{});
  EXPECT_EQ(coordinator.GetPending()->contracts.participants,
            OutputParticipantComposition::GUI_ONLY);
  EXPECT_FALSE(coordinator.GetPending()->contracts.videoRenderTargetRequired);
}

TEST(TestVideoOutputCoordinator, RuntimeOutputRequestRejectsStaleAndVideoParticipantFacts)
{
  OutputPresentationAuthorization authorization;
  authorization.owner = OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST;
  auto pqTarget = Target(7, 19);
  pqTarget.output = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                     OutputColorTransfer::PQ, OutputColorRange::FULL,
                     OutputEncoding::PQ_BT2020};
  authorization.targetUse = PresentationTargetUseCorrelation{{42}, pqTarget};
  authorization.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      0, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  EXPECT_FALSE(authorization.IsValid());

  authorization.runtimeOutputRequest->generation = 10;
  ASSERT_TRUE(authorization.IsValid());
  auto contracts = Pq();
  contracts.participants = OutputParticipantComposition::GUI_ONLY;
  contracts.videoRenderTargetRequired = false;
  authorization.runtimeOutputRequest->participants =
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
  VideoOutputCoordinator coordinator;
  EXPECT_EQ(coordinator.Request(authorization, contracts, 0, true).code,
            OutputCoordinatorResultCode::INVALID_AUTHORIZATION);
}

TEST(TestVideoOutputCoordinator, PendingReplacementGenerationExhaustionIsFailureAtomic)
{
  VideoOutputCoordinator coordinator({std::numeric_limits<uint64_t>::max() - 1, 0, 0, 0, {}});
  const auto original = coordinator.Request(Presentation(), Sdr(), 100);
  ASSERT_EQ(original.transitionGeneration, std::numeric_limits<uint64_t>::max());
  ASSERT_EQ(coordinator.MarkReady(original.transitionGeneration, Prerequisites()).code,
            OutputCoordinatorResultCode::READY);

  const auto exhausted = coordinator.Request(Presentation(2, 2), Pq(), 200);
  EXPECT_EQ(exhausted.code, OutputCoordinatorResultCode::GENERATION_EXHAUSTED);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, original.transitionGeneration);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputCoordinator, ActivationAttemptGenerationExhaustionPreservesReady)
{
  VideoOutputCoordinator coordinator({0, 0, std::numeric_limits<uint64_t>::max(), 0, {}});
  const auto request = coordinator.Request(Presentation(), Pq(), 100);
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, Prerequisites()).code,
            OutputCoordinatorResultCode::READY);
  EXPECT_EQ(coordinator.BeginDestructiveActivation(request.transitionGeneration).code,
            OutputCoordinatorResultCode::GENERATION_EXHAUSTED);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_FALSE(coordinator.GetPending()->destructiveActivation);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata->generation, 11U);
}

TEST(TestVideoOutputCoordinator, GenerationsNeverWrapToZero)
{
  EXPECT_EQ(NextOutputCoordinatorGeneration(0), 1U);
  EXPECT_EQ(NextOutputCoordinatorGeneration(41), 42U);
  EXPECT_FALSE(NextOutputCoordinatorGeneration(std::numeric_limits<uint64_t>::max()));
}

TEST(TestVideoOutputCoordinator, ResourceTokensUseIndependentMonotonicCoordinatorDomain)
{
  struct NativeResourceIdentity
  {
    uint64_t generation;
  };
  static_assert(!std::is_convertible_v<NativeResourceIdentity, OutputResourceToken>);

  // Equal native values do not become coordinator tokens: tokens are allocated by the
  // coordinator's own sequence, and different component owners receive distinct identities.
  const NativeResourceIdentity metadata{17};
  const NativeResourceIdentity gui{17};
  VideoOutputCoordinator coordinator;
  const auto metadataToken = coordinator.AllocateResourceToken();
  const auto guiToken = coordinator.AllocateResourceToken();
  ASSERT_TRUE(metadataToken);
  ASSERT_TRUE(guiToken);
  EXPECT_TRUE(metadataToken->IsValid());
  EXPECT_TRUE(guiToken->IsValid());
  EXPECT_NE(metadataToken->generation, guiToken->generation);
  EXPECT_NE(metadataToken->generation, metadata.generation);
  EXPECT_NE(guiToken->generation, gui.generation);

  // A coordinator recreation can preserve its complete generation state so no token is
  // recycled while retained resource owners may still report completion.
  VideoOutputCoordinator successor{coordinator.GenerationState()};
  const auto next = successor.AllocateResourceToken();
  ASSERT_TRUE(next);
  EXPECT_GT(next->generation, guiToken->generation);
}

TEST(TestVideoOutputCoordinator, RequestReturnsExactCoordinatorLifetimeCorrelation)
{
  VideoOutputCoordinator coordinator;
  const auto request = coordinator.Request(Presentation(), Pq(), 0);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(request.correlation);
  EXPECT_TRUE(request.correlation->IsValid());
  EXPECT_EQ(request.correlation->coordinatorLifetimeIdentity, coordinator.LifetimeIdentity());
  EXPECT_EQ(request.correlation->transitionGeneration, request.transitionGeneration);
  EXPECT_EQ(coordinator.Correlate(request.transitionGeneration), request.correlation);

  VideoOutputCoordinator reconstructed{coordinator.GenerationState()};
  EXPECT_EQ(reconstructed.LifetimeIdentity(), coordinator.LifetimeIdentity());
  // GenerationState preserves the coordinator lifetime/token domains, not its pending record.
  // Reconstruction therefore cannot resurrect an old transition correlation.
  EXPECT_FALSE(reconstructed.Correlate(request.transitionGeneration));

  VideoOutputCoordinator independent;
  EXPECT_NE(independent.LifetimeIdentity(), coordinator.LifetimeIdentity());
  EXPECT_NE(independent.Correlate(request.transitionGeneration), request.correlation);
}

TEST(TestVideoOutputCoordinator, ResourceTokenSequenceExhaustionDoesNotWrap)
{
  VideoOutputCoordinator coordinator({0, 0, 0, std::numeric_limits<uint64_t>::max(), {}});
  EXPECT_FALSE(coordinator.AllocateResourceToken());
  EXPECT_EQ(coordinator.GenerationState().resourceTokenGeneration,
            std::numeric_limits<uint64_t>::max());
}

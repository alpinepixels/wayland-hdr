/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ActivationMailboxAuthorityTarget.h"
#include "windowing/wayland/ActiveOutputAuthorityTarget.h"
#include "windowing/wayland/ColorManager.h"

#include <gtest/gtest.h>

#include <iostream>
#include <type_traits>

using namespace KODI::VIDEO;
using namespace KODI::WINDOWING::WAYLAND;

namespace
{
OutputPresentationAuthorization Authorization()
{
  return {OutputAuthorizationOwner::PRESENTATION, {1, 2, 3}, {1, 4}, 5, 6, 7, std::nullopt};
}

WaylandActivationMailboxRequest SurfaceRequest()
{
  WaylandActivationMailboxRequest request;
  request.target = VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX;
  request.operation = WaylandActivationMailboxOperation::SURFACE_CURRENT;
  request.mailboxRequestGeneration = 11;
  request.surfaceLifetimeToken = 12;
  request.outputLifetimeGeneration = 13;
  request.bindingGeneration = 14;
  request.authorization = Authorization();
  return request;
}

WaylandActivationMailboxRequest ImageRequest()
{
  auto request = SurfaceRequest();
  request.target = VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX;
  request.operation = WaylandActivationMailboxOperation::IMAGE_DESCRIPTION_CURRENT;
  request.preparedResourceGeneration = 15;
  return request;
}

WaylandActivationMailboxQualification Qualification(const WaylandActivationMailboxRequest& request)
{
  return {request.mailboxRequestGeneration, request.surfaceLifetimeToken,
          request.outputLifetimeGeneration, request.bindingGeneration, request.authorization,
          request.preparedResourceGeneration, false};
}
} // namespace


namespace
{
WaylandActivationReceiverQualification TicketQualification(
    uint64_t surfaceMailboxGeneration = 101,
    uint64_t imageMailboxGeneration = 201,
    uint64_t preparedResourceGeneration = 701)
{
  WaylandActivationReceiverQualification qualification;
  qualification.surfaceMailboxRequestGeneration = surfaceMailboxGeneration;
  qualification.imageDescriptionMailboxRequestGeneration = imageMailboxGeneration;
  qualification.surfaceLifetimeToken = 301;
  qualification.outputLifetimeGeneration = 401;
  qualification.bindingGeneration = 501;
  qualification.authorization = Authorization();
  qualification.preparedResourceGeneration = preparedResourceGeneration;
  qualification.revoked = false;
  return qualification;
}

WaylandAuthoritativeActiveOutputSnapshot ActiveSnapshot(
    const WaylandActivationReceiverQualification& qualification,
    WaylandAuthoritativeActiveOutputState state =
        WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE)
{
  return {MakeWaylandAuthoritativeActiveOutputIdentity(qualification), state};
}

WaylandSdrUnsetOutputQualification SdrQualification()
{
  WaylandSdrUnsetOutputQualification qualification;
  qualification.surfaceMailboxRequestGeneration = 101;
  qualification.surfaceLifetimeToken = 301;
  qualification.outputLifetimeGeneration = 401;
  qualification.bindingGeneration = 501;
  qualification.surfaceIdentity = {601};
  qualification.drawable = {701};
  qualification.authorization = Authorization();
  return qualification;
}

WaylandAuthoritativeActiveOutputSnapshot SdrSnapshot(
    const WaylandSdrUnsetOutputQualification& qualification)
{
  return {MakeWaylandAuthoritativeSdrUnsetOutputIdentity(qualification),
          WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE};
}

CurrentOutputAuthorizationCommand CurrentOutputCommand(
    uint64_t sequence = 2,
    uint64_t mailboxGeneration = 11,
    uint64_t qualificationGeneration = 1,
    OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::PRESENTATION,
                           {1, sequence, 3},
                           {1, sequence},
                           5,
                           6,
                           7, std::nullopt};
  command.policy.desiredOutput.encoding = encoding;
  command.policy.desiredOutput.mode =
      encoding == OutputEncoding::SDR_BT709 ? VideoOutputMode::SDR : VideoOutputMode::HDR_PQ;
  if (encoding == OutputEncoding::PQ_BT2020)
  {
    command.policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
    command.policy.desiredOutput.renderTarget.luminanceSource =
        HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  }
  command.policy.rendererGeneration = command.authorization.rendererGeneration;
  command.policy.displayGeneration = command.authorization.displayGeneration;
  command.policy.settingsGeneration = command.authorization.settingsGeneration;
  command.mailboxGeneration = mailboxGeneration;
  command.qualificationGeneration = qualificationGeneration;
  return command;
}

KODI::VIDEO::GuiCompositePreparationRequest GuiRequest(
    const CurrentOutputAuthorizationCommand& command)
{
  KODI::VIDEO::OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = command.authorization.displayGeneration;
  environment.settingsGeneration = command.authorization.settingsGeneration;
  return {command.authorization, environment,
          {KODI::VIDEO::GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL}};
}

void QualifyActiveCandidate(CWaylandActiveOutputAuthorityTarget& target,
                            const WaylandActivationReceiverQualification& qualification)
{
  ASSERT_TRUE(target.QualifyCandidate(qualification, WaylandActivationReceiverStatus::READY));
}

VideoAuthorityDeferredTargetRequest ActiveRevocationRequest()
{
  return {VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY,
          {VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT,
           VideoAuthorityRevocationScope::CURRENT_OUTPUT |
               VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
               VideoAuthorityRevocationScope::PLATFORM_PREPARATION}};
}
} // namespace

TEST(TestWaylandActiveOutputAuthorityTarget, StartsAbsentAndReportsProductionTargetIdentity)
{
  CWaylandActiveOutputAuthorityTarget target;
  EXPECT_FALSE(target.GetSnapshot());
  EXPECT_EQ(target.GetTarget(),
            VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);
  EXPECT_EQ(target.GetBindingKind(), VideoAuthorityDeferredBindingKind::PRODUCTION);
}

TEST(TestWaylandActiveOutputAuthorityTarget, ExactAuthoritativeSnapshotsInstallAndReplace)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  QualifyActiveCandidate(target, first);
  EXPECT_EQ(target.Commit(ActiveSnapshot(first), first,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, second);
  EXPECT_EQ(target.Commit(ActiveSnapshot(second), second,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::REPLACED);
  const auto active = target.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      active->identity, MakeWaylandAuthoritativeActiveOutputIdentity(second)));
}

TEST(TestWaylandActiveOutputAuthorityTarget, StaleCandidateCannotReplaceCurrentQualification)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, second);
  ASSERT_EQ(target.Commit(ActiveSnapshot(second), second,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  EXPECT_EQ(target.Commit(ActiveSnapshot(first), second,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::STALE);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      target.GetSnapshot()->identity, MakeWaylandAuthoritativeActiveOutputIdentity(second)));
}

TEST(TestWaylandActiveOutputAuthorityTarget, NonAuthoritativeAndFailedCompletionsPreserveActive)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, first);
  ASSERT_EQ(target.Commit(ActiveSnapshot(first), first,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  for (const auto outcome :
       {WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE,
        WaylandActivationMutationOutcome::MUTATION_FAILED})
  {
    QualifyActiveCandidate(target, second);
    EXPECT_EQ(target.Commit(ActiveSnapshot(second), second, outcome),
              WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE);
    EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
        target.GetSnapshot()->identity, MakeWaylandAuthoritativeActiveOutputIdentity(first)));
  }
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     AbortedBeforeMutationPreservesInstalledAuthoritativeSnapshot)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, first);
  ASSERT_EQ(target.Commit(ActiveSnapshot(first), first,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  QualifyActiveCandidate(target, second);
  EXPECT_EQ(target.Commit(ActiveSnapshot(second), second,
                          WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION),
            WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE);
  const auto active = target.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      active->identity, MakeWaylandAuthoritativeActiveOutputIdentity(first)));
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE);
}

TEST(TestWaylandActiveOutputAuthorityTarget, StaleOutcomePreservesInstalledAuthoritativeSnapshot)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, first);
  ASSERT_EQ(target.Commit(ActiveSnapshot(first), first,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  QualifyActiveCandidate(target, second);
  EXPECT_EQ(target.Commit(ActiveSnapshot(second), second,
                          WaylandActivationMutationOutcome::STALE),
            WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE);
  const auto active = target.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      active->identity, MakeWaylandAuthoritativeActiveOutputIdentity(first)));
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     DuplicateOutcomePreservesInstalledAuthoritativeSnapshot)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto first = TicketQualification();
  const auto second = TicketQualification(102, 202, 702);
  QualifyActiveCandidate(target, first);
  ASSERT_EQ(target.Commit(ActiveSnapshot(first), first,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  QualifyActiveCandidate(target, second);
  EXPECT_EQ(target.Commit(ActiveSnapshot(second), second,
                          WaylandActivationMutationOutcome::DUPLICATE),
            WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE);
  const auto active = target.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      active->identity, MakeWaylandAuthoritativeActiveOutputIdentity(first)));
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE);
}

TEST(TestWaylandActiveOutputAuthorityTarget, ExplicitSdrIsDistinctFromAbsence)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto qualification = SdrQualification();
  ASSERT_TRUE(target.QualifySdrUnsetCandidate(qualification));
  ASSERT_EQ(target.CommitSdrUnset(SdrSnapshot(qualification), qualification,
                                  WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  const auto active = target.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE);
  EXPECT_TRUE(active->identity.IsSdrUnset());
  EXPECT_FALSE(active->identity.imageDescription);
}

TEST(TestWaylandActiveOutputAuthorityTarget, TypedSdrIdentityRequiresOnlyApplicableDomains)
{
  const auto sdr = SdrQualification();
  const auto identity = MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr);
  EXPECT_TRUE(identity.IsValid());
  EXPECT_TRUE(identity.IsSdrUnset());
  EXPECT_EQ(identity.GetPreparedResourceGeneration(), 0U);

  auto stale = sdr;
  ++stale.surfaceLifetimeToken;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(stale)));
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeActiveOutputIdentity(TicketQualification())));
}

TEST(TestWaylandActiveOutputAuthorityTarget, TypedIdentityRejectsEveryCommonAuthorityChange)
{
  const auto sdr = SdrQualification();
  const auto identity = MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr);
  auto changed = sdr;
  ++changed.surfaceMailboxRequestGeneration;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(changed)));
  changed = sdr;
  ++changed.surfaceLifetimeToken;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(changed)));
  changed = sdr;
  ++changed.outputLifetimeGeneration;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(changed)));
  changed = sdr;
  ++changed.bindingGeneration;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(changed)));
  changed = sdr;
  ++changed.authorization.settingsGeneration;
  EXPECT_FALSE(SameWaylandAuthoritativeActiveOutputIdentity(
      identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(changed)));
}

TEST(TestWaylandActiveOutputAuthorityTarget, HdrIdentityRetainsAllExactResourceDomains)
{
  auto qualification = TicketQualification();
  const auto identity = MakeWaylandAuthoritativeActiveOutputIdentity(qualification);
  ASSERT_TRUE(identity.imageDescription);
  EXPECT_TRUE(identity.IsImageDescription());

  qualification.imageDescriptionMailboxRequestGeneration = 0;
  EXPECT_FALSE(MakeWaylandAuthoritativeActiveOutputIdentity(qualification).IsValid());
  qualification = TicketQualification();
  qualification.preparedResourceGeneration = 0;
  EXPECT_FALSE(MakeWaylandAuthoritativeActiveOutputIdentity(qualification).IsValid());
}

TEST(TestWaylandActiveOutputAuthorityTarget, SdrRestorationClaimUsesNoFabricatedHdrIdentity)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto sdr = SdrQualification();
  ASSERT_TRUE(coordinator.QualifySdrUnsetCandidate(sdr));
  ASSERT_EQ(coordinator.CommitSdrUnsetLogicalModel(SdrSnapshot(sdr), sdr,
                                                    WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  const auto hdrCandidate = MakeWaylandAuthoritativeActiveOutputIdentity(TicketQualification());
  ASSERT_TRUE(coordinator.RecordNonAuthoritativePhysicalCompletion(
      hdrCandidate, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  WaylandActiveOutputRestorationLease lease;
  const WaylandOutputMutationQualification sdrRestore{
      WaylandActivationMutationOperation::SDR_UNSET_RESTORATION,
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr)};
  EXPECT_EQ(coordinator.ClaimRestoration(sdrRestore, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);

  const WaylandOutputMutationQualification wrongKind{
      WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr)};
  WaylandActiveOutputRestorationLease ignored;
  EXPECT_EQ(coordinator.ClaimRestoration(wrongKind, ignored),
            WaylandActiveOutputRestorationClaimStatus::INVALID);
  static_cast<void>(coordinator.RevokeTransaction());
  EXPECT_FALSE(coordinator.ValidateRestorationLease(lease, sdrRestore));
}

TEST(TestWaylandActiveOutputAuthorityTarget, RevocationClearsLogicalAuthorityExactlyOnce)
{
  CWaylandActiveOutputAuthorityTarget target;
  const auto qualification = TicketQualification();
  QualifyActiveCandidate(target, qualification);
  ASSERT_EQ(target.Commit(ActiveSnapshot(qualification), qualification,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  const auto request = ActiveRevocationRequest();
  const auto first = target.Revoke(request);
  EXPECT_EQ(first.outcome, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(first.obligation, VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_FALSE(first.cleanup);
  EXPECT_FALSE(target.GetSnapshot());

  EXPECT_EQ(target.Commit(ActiveSnapshot(qualification), qualification,
                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::STALE);
  EXPECT_FALSE(target.GetSnapshot());

  const auto duplicate = target.Revoke(request);
  EXPECT_EQ(duplicate.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_EQ(duplicate.obligation, VideoAuthorityTargetObligation::NONE);
  EXPECT_FALSE(duplicate.cleanup);
}

TEST(TestWaylandActiveOutputAuthorityTarget, MalformedAndUnmappedRevocationsFailClosed)
{
  CWaylandActiveOutputAuthorityTarget target;
  auto malformed = ActiveRevocationRequest();
  malformed.revocation.scopes = VideoAuthorityRevocationScope::NONE;
  EXPECT_EQ(target.Revoke(malformed).outcome, VideoAuthorityTargetOutcome::FAILED);

  auto unmapped = ActiveRevocationRequest();
  unmapped.revocation.event = VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION;
  unmapped.revocation.scopes = VideoAuthorityRevocationScope::CURRENT_OUTPUT |
                               VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
                               VideoAuthorityRevocationScope::OUTPUT_TRANSITION;
  EXPECT_EQ(target.Revoke(unmapped).outcome, VideoAuthorityTargetOutcome::FAILED);
}

TEST(TestWaylandActiveOutputAuthorityTarget, ProductionDeferredRegistrationBindsExactTarget)
{
  VideoAuthorityDeferredTargetRegistry registry;
  auto target = std::make_shared<CWaylandActiveOutputAuthorityTarget>();
  const auto registration = registry.Register(
      VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, target);
  ASSERT_EQ(registration.status, VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  EXPECT_TRUE(registration.binding.IsProductionBound());
  EXPECT_EQ(registry
                .Snapshot(VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY)
                .state,
            VideoAuthorityDeferredBindingState::TARGET_BOUND);
}

namespace
{
template<typename T, typename = void>
struct HasUnqualifiedGenerationMember : std::false_type
{
};

template<typename T>
struct HasUnqualifiedGenerationMember<T, std::void_t<decltype(&T::generation)>> : std::true_type
{
};

template<typename T, typename = void>
struct HasRestorationGenerationMember : std::false_type
{
};

template<typename T>
struct HasRestorationGenerationMember<T, std::void_t<decltype(&T::restorationGeneration)>>
  : std::true_type
{
};

template<typename T, typename = void>
struct HasHandoffGenerationMember : std::false_type
{
};

template<typename T>
struct HasHandoffGenerationMember<T, std::void_t<decltype(&T::handoffGeneration)>>
  : std::true_type
{
};
} // namespace

TEST(TestWaylandActiveOutputAuthorityTarget, ModelIntroducesNoUnqualifiedGenerationDomain)
{
  static_assert(!HasUnqualifiedGenerationMember<
                WaylandAuthoritativeActiveOutputIdentity>::value);
  static_assert(!HasUnqualifiedGenerationMember<
                WaylandAuthoritativeActiveOutputSnapshot>::value);
  static_assert(!HasRestorationGenerationMember<
                WaylandActiveOutputRestorationLease>::value);
  static_assert(!HasHandoffGenerationMember<WaylandPendingOutputSuccessor>::value);
  EXPECT_TRUE(std::is_copy_constructible_v<WaylandAuthoritativeActiveOutputSnapshot>);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     CurrentOutputCommandKeepsAuthorizationAndPolicyAsOneExactTransport)
{
  const auto command = CurrentOutputCommand(22, 41, 7, OutputEncoding::SDR_BT709);
  ASSERT_TRUE(command.IsTransportValid());
  EXPECT_TRUE(SameActivationAuthorization(command.authorization,
                                          CurrentOutputCommand(22, 41, 7,
                                                               OutputEncoding::SDR_BT709)
                                              .authorization));
  EXPECT_EQ(command.policy.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(ClassifyWaylandPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorKind::SDR_UNSET);
  EXPECT_EQ(ClassifyWaylandPendingOutputSuccessor(
                CurrentOutputCommand(23, 42, 7, OutputEncoding::PQ_BT2020)),
            WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     PendingSuccessorUsesExistingMailboxIdentityForReplacementAndStaleRejection)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto first = CurrentOutputCommand(2, 11, 1, OutputEncoding::SDR_BT709);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(first),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(coordinator.SubmitPendingOutputSuccessor(first),
            WaylandPendingOutputSuccessorStatus::DUPLICATE);

  const auto newer = CurrentOutputCommand(3, 12, 1, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(newer),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto stored = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(stored);
  EXPECT_EQ(stored->command.mailboxGeneration, newer.mailboxGeneration);
  EXPECT_TRUE(SameActivationAuthorization(stored->command.authorization, newer.authorization));
  EXPECT_EQ(stored->kind, WaylandPendingOutputSuccessorKind::HDR_IMAGE_DESCRIPTION);

  EXPECT_EQ(coordinator.SubmitPendingOutputSuccessor(first),
            WaylandPendingOutputSuccessorStatus::STALE);
  const auto stillNewer = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(stillNewer);
  EXPECT_EQ(stillNewer->command.mailboxGeneration, newer.mailboxGeneration);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     InitialHdrSuccessorWithoutGuiPreparationDoesNotRequireGuiParticipant)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto command = CurrentOutputCommand(2, 11, 1, OutputEncoding::PQ_BT2020);

  ASSERT_TRUE(command.IsTransportValid());
  EXPECT_FALSE(command.guiPreparation);
  EXPECT_FALSE(command.RequiresGuiParticipant());
  EXPECT_EQ(coordinator.SubmitPendingOutputSuccessor(command, command.RequiresGuiParticipant()),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_FALSE(coordinator.GetGuiParticipantSnapshot());

  // Requiring an absent participant remains fail-closed. The production
  // bridge must therefore derive this requirement from the exact command.
  CWaylandActiveOutputTransactionCoordinator rejectingCoordinator;
  EXPECT_EQ(rejectingCoordinator.SubmitPendingOutputSuccessor(command, true),
            WaylandPendingOutputSuccessorStatus::INVALID);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     GuiPreparingRequestIsBoundToPendingOutputWithoutPhysicalPromotionAuthority)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto command = CurrentOutputCommand(2, 11, 1, OutputEncoding::PQ_BT2020);
  command.guiPreparation = GuiRequest(command);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(command, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);

  const auto snapshot = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->state, KODI::VIDEO::GuiCompositeParticipantState::PREPARING);
  ASSERT_TRUE(snapshot->preparing);
  EXPECT_FALSE(snapshot->active);
  EXPECT_TRUE(snapshot->retiring.empty());

  auto newer = CurrentOutputCommand(3, 12, 2, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(newer),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_FALSE(coordinator.GetGuiParticipantSnapshot());
  EXPECT_EQ(coordinator.RequestGuiCandidate(*command.guiPreparation),
            KODI::VIDEO::GuiCompositeParticipantStatus::STALE);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     EquivalentFrameSuccessorRequalifiesReadyGuiWithoutResourceChurn)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto first = CurrentOutputCommand(2, 11, 1, OutputEncoding::PQ_BT2020);
  first.guiPreparation = GuiRequest(first);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(first, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.ReportGuiCandidatePreparation(
                *first.guiPreparation, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY,
                KODI::VIDEO::GuiCompositeResourceIdentity{71}),
            KODI::VIDEO::GuiCompositeParticipantStatus::READY);

  // Per-frame presentation and render-request identity may advance while the
  // output environment and immutable GUI contract remain physically equal.
  // That successor must adopt the exact READY bundle rather than revoke it
  // merely because its authorization sequence differs.
  auto second = CurrentOutputCommand(3, 12, 1, OutputEncoding::PQ_BT2020);
  second.guiPreparation = GuiRequest(second);
  ASSERT_NE(first.authorization.identity.sequence, second.authorization.identity.sequence);
  ASSERT_NE(first.authorization.handle, second.authorization.handle);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(second, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);

  const auto snapshot = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->ready);
  EXPECT_EQ(snapshot->state, KODI::VIDEO::GuiCompositeParticipantState::READY);
  EXPECT_EQ(snapshot->ready->resource.generation, 71U);
  EXPECT_EQ(snapshot->ready->request.authorization.identity.sequence, 3U);
  EXPECT_TRUE(snapshot->retiring.empty());

  // A late backend result carrying the superseded exact request cannot mutate
  // the retained bundle after it has been requalified for the successor.
  EXPECT_EQ(coordinator.ReportGuiCandidatePreparation(
                *first.guiPreparation, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED),
            KODI::VIDEO::GuiCompositeParticipantStatus::STALE);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     StalePendingSuccessorPreflightDoesNotMutateTheCurrentCommand)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto current = CurrentOutputCommand(2, 12, 1);
  const auto stale = CurrentOutputCommand(1, 11, 1);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(current),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);

  EXPECT_EQ(coordinator.ValidatePendingOutputSuccessor(stale),
            WaylandPendingOutputSuccessorStatus::STALE);
  const auto pending = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_TRUE(SameActivationAuthorization(pending->command.authorization, current.authorization));
  EXPECT_EQ(pending->command.mailboxGeneration, current.mailboxGeneration);
  EXPECT_EQ(pending->command.qualificationGeneration, current.qualificationGeneration);
}

TEST(TestWaylandActiveOutputAuthorityTarget, ClosingCoordinatorInvalidatesPendingSuccessor)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto command = CurrentOutputCommand(2, 11, 1, OutputEncoding::SDR_BT709);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  static_cast<void>(coordinator.CloseAndExtract());
  EXPECT_FALSE(coordinator.GetPendingOutputSuccessor());
  EXPECT_EQ(coordinator.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::CLOSED);
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     SupersessionDivergenceBlocksAdmissionUntilAnExactSuccessorIsAvailable)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto activeQualification = TicketQualification();
  ASSERT_TRUE(coordinator.QualifyCandidate(activeQualification,
                                           WaylandActivationReceiverStatus::READY));
  ASSERT_EQ(coordinator.CommitLogicalModel(ActiveSnapshot(activeQualification), activeQualification,
                                           WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);

  auto priorCommand = CurrentOutputCommand(2, 12, 1, OutputEncoding::PQ_BT2020);
  priorCommand.authorization = activeQualification.authorization;
  priorCommand.policy.rendererGeneration = priorCommand.authorization.rendererGeneration;
  priorCommand.policy.displayGeneration = priorCommand.authorization.displayGeneration;
  priorCommand.policy.settingsGeneration = priorCommand.authorization.settingsGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(priorCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);

  const WaylandOutputSupersessionDivergence divergence{
      WaylandOutputPhysicalDivergenceKind::SDR_UNSET_SUPERSEDED,
      MakeWaylandAuthoritativeActiveOutputIdentity(activeQualification), std::nullopt,
      std::nullopt, std::nullopt};
  ASSERT_TRUE(coordinator.RecordSupersessionDivergence(divergence));
  EXPECT_FALSE(coordinator.CanStartPhysicalCandidate());
  EXPECT_FALSE(coordinator.GetPendingOutputSuccessor());
  EXPECT_FALSE(coordinator.GetConvergenceSuccessor());

  const auto successor = CurrentOutputCommand(4, 13, 2, OutputEncoding::SDR_BT709);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successor),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto convergence = coordinator.GetConvergenceSuccessor();
  ASSERT_TRUE(convergence);
  EXPECT_TRUE(SameActivationAuthorization(convergence->command.authorization,
                                          successor.authorization));
  EXPECT_EQ(convergence->kind, WaylandPendingOutputSuccessorKind::SDR_UNSET);

  static_cast<void>(coordinator.RevokeTransaction());
  EXPECT_FALSE(coordinator.GetPendingOutputSuccessor());
  EXPECT_FALSE(coordinator.GetSupersessionDivergence());
}

TEST(TestWaylandActiveOutputAuthorityTarget,
     SdrTransitionModelsAbsentAndSdrPredecessorsWithoutHdrFields)
{
  const auto command = CurrentOutputCommand(8, 21, 4, OutputEncoding::SDR_BT709);
  auto desired = SdrQualification();
  desired.authorization = command.authorization;

  CWaylandActiveOutputTransactionCoordinator absent;
  ASSERT_EQ(absent.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification absentQualification{
      command, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  ASSERT_TRUE(absentQualification.IsValid());
  CWaylandActiveOutputTransactionCoordinator undelivered;
  WaylandSdrTransitionLease undeliveredLease;
  EXPECT_EQ(undelivered.ReserveSdrTransition(absentQualification, undeliveredLease),
            WaylandSdrTransitionReservationStatus::STALE);

  WaylandSdrTransitionLease absentLease;
  ASSERT_EQ(absent.ReserveSdrTransition(absentQualification, absentLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  EXPECT_TRUE(absent.ReleaseSdrTransitionLease(absentLease));

  const auto concurrentHdr = TicketQualification(102, 202, 702);
  ASSERT_TRUE(absent.QualifyCandidate(concurrentHdr, WaylandActivationReceiverStatus::READY));
  WaylandActiveOutputPromotionLease promotionLease;
  ASSERT_EQ(absent.ReservePromotion(ActiveSnapshot(concurrentHdr), concurrentHdr, promotionLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  EXPECT_EQ(absent.ReserveSdrTransition(absentQualification, absentLease),
            WaylandSdrTransitionReservationStatus::STALE);

  CWaylandActiveOutputTransactionCoordinator closed;
  ASSERT_EQ(closed.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  WaylandSdrTransitionLease closedLease;
  ASSERT_EQ(closed.ReserveSdrTransition(absentQualification, closedLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  static_cast<void>(closed.CloseAndExtract());
  EXPECT_FALSE(closed.GetSdrTransitionLease());
  EXPECT_EQ(closed.ReserveSdrTransition(absentQualification, closedLease),
            WaylandSdrTransitionReservationStatus::CLOSED);

  CWaylandActiveOutputTransactionCoordinator sdr;
  ASSERT_TRUE(sdr.QualifySdrUnsetCandidate(desired));
  const auto active = SdrSnapshot(desired);
  ASSERT_EQ(sdr.CommitSdrUnsetLogicalModel(active, desired,
                                           WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  ASSERT_EQ(sdr.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification duplicateQualification{
      command, desired, {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, active.identity}};
  WaylandSdrTransitionLease duplicateLease;
  EXPECT_EQ(sdr.ReserveSdrTransition(duplicateQualification, duplicateLease),
            WaylandSdrTransitionReservationStatus::DUPLICATE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketClaimThenRevokeBeforeMutationAbortsWithoutMutation)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);
  ASSERT_NE(claim.ticketId, 0u);
  tracker.Revoke();
  EXPECT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_TRUE(snapshot->revoked);
  EXPECT_EQ(snapshot->state, WaylandActivationMutationTicketState::COMPLETE);
  ASSERT_TRUE(snapshot->terminalOutcome.has_value());
  EXPECT_EQ(*snapshot->terminalOutcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketBeginThenRevokeThenCompleteIsPhysicalNonAuthoritative)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  tracker.Revoke();
  EXPECT_EQ(tracker.Complete(claim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_TRUE(snapshot->revoked);
  ASSERT_TRUE(snapshot->terminalOutcome.has_value());
  EXPECT_EQ(*snapshot->terminalOutcome,
            WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketBeginThenCompleteWhileCurrentIsAuthoritativeSuccess)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.Complete(claim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_FALSE(snapshot->revoked);
  EXPECT_EQ(snapshot->state, WaylandActivationMutationTicketState::COMPLETE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     RestorationTicketsReuseLifecycleWithoutCandidatePromotionSuccess)
{
  CWaylandActivationMutationTicketTracker tracker;
  for (const auto operation : {WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
                               WaylandActivationMutationOperation::SDR_UNSET_RESTORATION})
  {
    const auto claim = tracker.ClaimRestoration(operation);
    ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);
    ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
              WaylandActivationMutationOutcome::MUTATION_BEGUN);
    EXPECT_EQ(tracker.Complete(claim.ticketId, true).outcome,
              WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED);
    const auto snapshot = tracker.GetSnapshot(claim.ticketId);
    ASSERT_TRUE(snapshot);
    EXPECT_EQ(snapshot->operation, operation);
    EXPECT_EQ(*snapshot->terminalOutcome,
              WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED);
  }
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     SdrTransitionTicketRecordsPhysicalEvidenceWithoutCandidateOrRestorationSuccess)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.ClaimOutputMutation(
      WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
  ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.Complete(claim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->operation, WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
  EXPECT_EQ(*snapshot->terminalOutcome,
            WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     AbortBeforeNativeTerminatesCandidateAndOutputMutationsWithoutPhysicalFailure)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto candidate = tracker.Claim(TicketQualification());
  ASSERT_EQ(tracker.BeginMutation(candidate.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.AbortBeforeNative(candidate.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);

  const auto restoration =
      tracker.ClaimRestoration(WaylandActivationMutationOperation::HDR_LKG_RESTORATION);
  ASSERT_EQ(tracker.BeginMutation(restoration.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.AbortBeforeNative(restoration.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);

  const auto transition = tracker.ClaimOutputMutation(
      WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
  ASSERT_EQ(tracker.BeginMutation(transition.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.AbortBeforeNative(transition.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketDuplicateCompletionPreservesFirstTerminalEvidence)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  ASSERT_EQ(tracker.Complete(claim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(tracker.Complete(claim.ticketId, false).outcome,
            WaylandActivationMutationOutcome::DUPLICATE);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->terminalOutcome.has_value());
  EXPECT_EQ(*snapshot->terminalOutcome,
            WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketStaleTicketCannotMutateOrCompleteNewerTicket)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto oldClaim = tracker.Claim(TicketQualification(101, 201, 701));
  const auto newClaim = tracker.Claim(TicketQualification(102, 202, 702));
  EXPECT_EQ(tracker.BeginMutation(oldClaim.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_EQ(tracker.Complete(oldClaim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::DUPLICATE);
  ASSERT_EQ(tracker.BeginMutation(newClaim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.Complete(newClaim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(tracker.BeginMutation(999999).outcome,
            WaylandActivationMutationOutcome::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketNativeFailureIsDistinctFromAbortAndSuccess)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  EXPECT_EQ(tracker.Complete(claim.ticketId, false).outcome,
            WaylandActivationMutationOutcome::MUTATION_FAILED);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->terminalOutcome.has_value());
  EXPECT_EQ(*snapshot->terminalOutcome, WaylandActivationMutationOutcome::MUTATION_FAILED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketCopiesExactPhase6AuthorizationWithoutExtraGenerations)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto qualification = TicketQualification(111, 222, 777);
  const auto claim = tracker.Claim(qualification);
  ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->qualification.surfaceMailboxRequestGeneration, 111u);
  EXPECT_EQ(snapshot->qualification.imageDescriptionMailboxRequestGeneration, 222u);
  EXPECT_EQ(snapshot->qualification.surfaceLifetimeToken, qualification.surfaceLifetimeToken);
  EXPECT_EQ(snapshot->qualification.outputLifetimeGeneration, qualification.outputLifetimeGeneration);
  EXPECT_EQ(snapshot->qualification.bindingGeneration, qualification.bindingGeneration);
  EXPECT_EQ(snapshot->qualification.preparedResourceGeneration, 777u);
  EXPECT_TRUE(SameActivationAuthorization(snapshot->qualification.authorization,
                                          qualification.authorization));
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ActivationMutationTicketRevocationDoesNotFabricateCompletion)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);
  tracker.Revoke();
  const auto snapshot = tracker.GetSnapshot(claim.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_TRUE(snapshot->revoked);
  EXPECT_EQ(snapshot->state, WaylandActivationMutationTicketState::CLAIMED);
  EXPECT_FALSE(snapshot->terminalOutcome.has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CentralRevocationOfSurfaceMailboxClearsIndependentAuthorization)
{
  CWaylandCurrentActivationAuthorizationState authorizationState;
  ASSERT_TRUE(authorizationState.Publish(Authorization()));

  CWaylandActivationMailboxAuthorityTarget mailbox{
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};
  mailbox.SetRevocationObserver([&authorizationState]() { authorizationState.Clear(); });

  ASSERT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_TRUE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
  ASSERT_TRUE(authorizationState.GetSnapshot().has_value());

  const auto result = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
        VideoAuthorityRevocationScope::CURRENT_OUTPUT}});

  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(authorizationState.GetSnapshot().has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CentralRevocationOfImageMailboxClearsIndependentAuthorization)
{
  CWaylandCurrentActivationAuthorizationState authorizationState;
  ASSERT_TRUE(authorizationState.Publish(Authorization()));

  CWaylandActivationMailboxAuthorityTarget mailbox{
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX};
  mailbox.SetRevocationObserver([&authorizationState]() { authorizationState.Clear(); });

  ASSERT_EQ(mailbox.SubmitImageDescription(Authorization(), 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_TRUE(mailbox.GetMailboxSnapshot().currentRequest.has_value());

  const auto result = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
        VideoAuthorityRevocationScope::CURRENT_OUTPUT}});

  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(authorizationState.GetSnapshot().has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CentralRevocationWrongTargetDoesNotClearIndependentAuthorization)
{
  CWaylandCurrentActivationAuthorizationState authorizationState;
  ASSERT_TRUE(authorizationState.Publish(Authorization()));

  unsigned observerCalls{0};
  CWaylandActivationMailboxAuthorityTarget mailbox{
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};
  mailbox.SetRevocationObserver([&]()
  {
    ++observerCalls;
    authorizationState.Clear();
  });

  ASSERT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto result = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
        VideoAuthorityRevocationScope::CURRENT_OUTPUT}});

  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::FAILED);
  EXPECT_EQ(observerCalls, 0u);
  EXPECT_TRUE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_TRUE(authorizationState.GetSnapshot().has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CentralRevocationObserverRunsAfterMailboxUnlock)
{
  CWaylandActivationMailboxAuthorityTarget mailbox{
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};

  bool observedClearedRequest{false};
  mailbox.SetRevocationObserver([&]()
  {
    // This recursive snapshot would deadlock if the observer were invoked under m_mutex.
    observedClearedRequest = !mailbox.GetMailboxSnapshot().currentRequest.has_value();
  });

  ASSERT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto result = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
        VideoAuthorityRevocationScope::CURRENT_OUTPUT}});

  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_TRUE(observedClearedRequest);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CurrentActivationAuthorizationStateIsIndependentAndClearable)
{
  CWaylandCurrentActivationAuthorizationState state;
  EXPECT_FALSE(state.GetSnapshot().has_value());

  const auto authorization = Authorization();
  ASSERT_TRUE(state.Publish(authorization));
  const auto snapshot = state.GetSnapshot();
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_TRUE(SameActivationAuthorization(*snapshot, authorization));

  state.Clear();
  EXPECT_FALSE(state.GetSnapshot().has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     CurrentActivationAuthorizationStateRejectsInvalidAuthorization)
{
  CWaylandCurrentActivationAuthorizationState state;
  EXPECT_FALSE(state.Publish({}));
  EXPECT_FALSE(state.GetSnapshot().has_value());
}


TEST(TestWaylandActivationMailboxAuthorityTarget,
     QualifiedNativeAttachmentRequiresExactIndependentCurrentState)
{
  CWaylandActivationMailboxAuthorityTarget surfaceMailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  CWaylandActivationMailboxAuthorityTarget imageMailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);

  const auto authorization = Authorization();
  ASSERT_EQ(surfaceMailbox.SubmitSurface(authorization, 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_EQ(imageMailbox.SubmitImageDescription(authorization, 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  WaylandImageDescriptionPreparationOwnerSnapshot owner;
  owner.ownerIdentity = 1;
  owner.bindingGeneration = 14;
  owner.surfaceLifetimeToken = 12;
  owner.lastSurfaceLifetimeToken = 12;
  owner.revocationGeneration = 1;
  owner.preparedResourceGeneration = 15;

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 13;
  output.queryGeneration = 1;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;

  WaylandImageDescriptionPreparationSnapshot preparation;
  preparation.state = WaylandImageDescriptionPreparationState::READY;
  preparation.preparedResourceGeneration = 15;
  preparation.request.bindingGeneration = 14;
  preparation.request.surfaceLifetimeToken = 12;

  EXPECT_EQ(QualifyWaylandImageDescriptionAttachment(
                surfaceMailbox.GetMailboxSnapshot(), imageMailbox.GetMailboxSnapshot(), owner,
                output, authorization, preparation),
            WaylandActivationReceiverStatus::READY);

  ++owner.preparedResourceGeneration;
  EXPECT_EQ(QualifyWaylandImageDescriptionAttachment(
                surfaceMailbox.GetMailboxSnapshot(), imageMailbox.GetMailboxSnapshot(), owner,
                output, authorization, preparation),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     QualifiedNativeAttachmentRejectsMissingIndependentAuthorization)
{
  CWaylandActivationMailboxAuthorityTarget surfaceMailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  CWaylandActivationMailboxAuthorityTarget imageMailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);

  const auto authorization = Authorization();
  ASSERT_EQ(surfaceMailbox.SubmitSurface(authorization, 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_EQ(imageMailbox.SubmitImageDescription(authorization, 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  WaylandImageDescriptionPreparationOwnerSnapshot owner;
  owner.ownerIdentity = 1;
  owner.bindingGeneration = 14;
  owner.surfaceLifetimeToken = 12;
  owner.lastSurfaceLifetimeToken = 12;
  owner.revocationGeneration = 1;
  owner.preparedResourceGeneration = 15;

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 13;
  output.queryGeneration = 1;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;

  WaylandImageDescriptionPreparationSnapshot preparation;
  preparation.state = WaylandImageDescriptionPreparationState::READY;
  preparation.preparedResourceGeneration = 15;
  preparation.request.bindingGeneration = 14;
  preparation.request.surfaceLifetimeToken = 12;

  EXPECT_EQ(QualifyWaylandImageDescriptionAttachment(
                surfaceMailbox.GetMailboxSnapshot(), imageMailbox.GetMailboxSnapshot(), owner,
                output, std::nullopt, preparation),
            WaylandActivationReceiverStatus::INVALID);
}


namespace
{
struct ActivationExecutionHarness
{
  CWaylandActivationMailboxAuthorityTarget surfaceMailbox{VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};
  CWaylandActivationMailboxAuthorityTarget imageMailbox{VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX};
  OutputPresentationAuthorization authorization{Authorization()};
  std::optional<OutputPresentationAuthorization> currentAuthorization{authorization};
  WaylandImageDescriptionPreparationOwnerSnapshot owner;
  WaylandCurrentOutputCapabilityQuerySnapshot output;
  WaylandImageDescriptionPreparationSnapshot preparation;

  ActivationExecutionHarness()
  {
    EXPECT_EQ(CWaylandActivationMailboxAuthorityTarget::SubmitPair(
                  surfaceMailbox, imageMailbox, authorization, 12, 13, 14, 15),
              WaylandActivationMailboxSubmissionStatus::ACCEPTED);
    owner.ownerIdentity = 1; owner.bindingGeneration = 14; owner.surfaceLifetimeToken = 12;
    owner.lastSurfaceLifetimeToken = 12; owner.revocationGeneration = 1; owner.preparedResourceGeneration = 15;
    output.outputGlobalName = 77; output.outputLifetimeGeneration = 13; output.queryGeneration = 1;
    output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;
    preparation.state = WaylandImageDescriptionPreparationState::READY;
    preparation.preparedResourceGeneration = 15; preparation.request.bindingGeneration = 14;
    preparation.request.surfaceLifetimeToken = 12;
  }

  WaylandActivationExecutionProviders Providers()
  {
    return {[this]() { return surfaceMailbox.GetMailboxSnapshot(); },
            [this]() { return imageMailbox.GetMailboxSnapshot(); },
            [this]() { return owner; }, [this]() { return output; },
            [this]() { return currentAuthorization; }};
  }
};

TEST(TestWaylandActivationMailboxAuthorityTarget, Phase7GTraceSdrToHdrPolicyRouting)
{
  KODI::VIDEO::VideoOutputColorState sdr;
  sdr.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  sdr.mode = KODI::VIDEO::VideoOutputMode::SDR;

  KODI::VIDEO::VideoOutputColorState hdr;
  hdr.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  hdr.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;

  const auto before = ClassifyWaylandColorOutputSignal(sdr);
  const auto after = ClassifyWaylandColorOutputSignal(hdr);

  EXPECT_EQ(before, WaylandColorOutputSignalAction::SDR_UNSET);
  EXPECT_EQ(after, WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE);

  std::cout << "PHASE7G_TRACE_SDR_TO_HDR"
            << " before=SDR_UNSET"
            << " after=POLICY_HDR_ACKNOWLEDGE"
            << " legacySetHDR=false"
            << " roundtripQueue=false"
            << '\n';
}

TEST(TestWaylandActivationMailboxAuthorityTarget, Phase7GTraceHdrToSdrPolicyRouting)
{
  KODI::VIDEO::VideoOutputColorState hdr;
  hdr.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  hdr.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;

  KODI::VIDEO::VideoOutputColorState sdr;
  sdr.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  sdr.mode = KODI::VIDEO::VideoOutputMode::SDR;

  const auto before = ClassifyWaylandColorOutputSignal(hdr);
  const auto after = ClassifyWaylandColorOutputSignal(sdr);

  EXPECT_EQ(before, WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE);
  EXPECT_EQ(after, WaylandColorOutputSignalAction::SDR_UNSET);

  std::cout << "PHASE7G_TRACE_HDR_TO_SDR"
            << " before=POLICY_HDR_ACKNOWLEDGE"
            << " after=SDR_UNSET"
            << " legacySetHDR=false"
            << " roundtripQueue=false"
            << '\n';
}

TEST(TestWaylandActivationMailboxAuthorityTarget, Phase7GTraceOutputLifetimeChangeRejectsOldRequest)
{
  ActivationExecutionHarness harness;
  CWaylandActivationMutationTicketTracker tracker;

  const uint64_t oldOutput = harness.output.outputLifetimeGeneration;
  const auto oldPreparation = harness.preparation;

  ++harness.output.outputLifetimeGeneration;

  const auto result = ExecuteWaylandImageDescriptionActivation(
      harness.Providers(), oldPreparation, tracker, true, []() { return true; });

  EXPECT_EQ(result.firstQualification, WaylandActivationReceiverStatus::STALE);
  EXPECT_EQ(result.outcome, WaylandActivationMutationOutcome::INVALID);
  EXPECT_EQ(result.ticketId, 0U);
  EXPECT_FALSE(result.nativeInvoked);

  std::cout << "PHASE7G_TRACE_OUTPUT_LIFETIME"
            << " oldOutput=" << oldOutput
            << " currentOutput=" << harness.output.outputLifetimeGeneration
            << " firstQualification=STALE"
            << " outcome=INVALID"
            << " ticketId=0"
            << " nativeInvoked=false"
            << '\n';
}


} // namespace

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperClaimHookRevocationAbortsBeforeMutation)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  WaylandActivationExecutionHooks hooks; hooks.claimed = [&]() { tracker.Revoke(); h.currentAuthorization.reset(); };
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true,
      [&]() { ++nativeCount; return true; }, hooks);
  EXPECT_NE(r.ticketId, 0u); EXPECT_EQ(r.firstQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_NE(r.secondQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(r.nativeInvoked); EXPECT_FALSE(r.nativeSucceeded); EXPECT_EQ(nativeCount, 0u);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperMutationBegunHookRevocationCompletesNonAuthoritatively)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  WaylandActivationExecutionHooks hooks; hooks.mutationBegun = [&]() { tracker.Revoke(); h.currentAuthorization.reset(); };
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true,
      [&]() { ++nativeCount; return true; }, hooks);
  EXPECT_EQ(r.firstQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.secondQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
  EXPECT_TRUE(r.nativeInvoked); EXPECT_TRUE(r.nativeSucceeded); EXPECT_EQ(nativeCount, 1u);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ExecutionHelperNativeEdgeRejectionTerminatesWithoutNativeMutation)
{
  ActivationExecutionHarness h;
  CWaylandActivationMutationTicketTracker tracker;
  unsigned nativeCount{0};
  WaylandActivationExecutionHooks hooks;
  hooks.nativeEdgeEligible = [](const WaylandActivationReceiverQualification&) { return false; };
  const auto r = ExecuteWaylandImageDescriptionActivation(
      h.Providers(), h.preparation, tracker, true, [&]() { ++nativeCount; return true; }, hooks);
  EXPECT_NE(r.ticketId, 0U);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(r.nativeInvoked);
  EXPECT_FALSE(r.nativeSucceeded);
  EXPECT_EQ(nativeCount, 0U);
  const auto ticket = tracker.GetSnapshot(r.ticketId);
  ASSERT_TRUE(ticket);
  EXPECT_EQ(ticket->state, WaylandActivationMutationTicketState::COMPLETE);
  ASSERT_TRUE(ticket->terminalOutcome);
  EXPECT_EQ(*ticket->terminalOutcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperNormalPathIsAuthoritativeSuccess)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true,
      [&]() { ++nativeCount; return true; });
  EXPECT_EQ(r.firstQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.secondQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_TRUE(r.nativeInvoked); EXPECT_TRUE(r.nativeSucceeded); EXPECT_EQ(nativeCount, 1u);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperNativeFailureIsMutationFailed)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker;
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true, []() { return false; });
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::MUTATION_FAILED); EXPECT_TRUE(r.nativeInvoked); EXPECT_FALSE(r.nativeSucceeded);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperSecondSnapshotGenerationChangeAbortsBeforeMutation)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  WaylandActivationExecutionHooks hooks; hooks.claimed = [&]() { ++h.owner.bindingGeneration; };
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true,
      [&]() { ++nativeCount; return true; }, hooks);
  EXPECT_EQ(r.firstQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.secondQualification, WaylandActivationReceiverStatus::STALE);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION); EXPECT_EQ(nativeCount, 0u);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperSecondSnapshotPhase6AuthorizationChangeAbortsBeforeMutation)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  WaylandActivationExecutionHooks hooks; hooks.claimed = [&]() {
    h.currentAuthorization = OutputPresentationAuthorization{OutputAuthorizationOwner::PRESENTATION, {1, 2, 3}, {1, 4}, 5, 6, 8, std::nullopt}; };
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true,
      [&]() { ++nativeCount; return true; }, hooks);
  EXPECT_EQ(r.firstQualification, WaylandActivationReceiverStatus::READY);
  EXPECT_EQ(r.secondQualification, WaylandActivationReceiverStatus::STALE);
  EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION); EXPECT_EQ(nativeCount, 0u);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperPrerequisiteFailureDoesNotAllocateTicket)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker; unsigned nativeCount{0};
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, false,
      [&]() { ++nativeCount; return true; });
  EXPECT_EQ(r.ticketId, 0u); EXPECT_EQ(r.outcome, WaylandActivationMutationOutcome::INVALID);
  EXPECT_FALSE(r.nativeInvoked); EXPECT_EQ(nativeCount, 0u);
  const auto c = tracker.Claim(TicketQualification()); EXPECT_EQ(c.ticketId, 1u); EXPECT_EQ(c.outcome, WaylandActivationMutationOutcome::CLAIMED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExecutionHelperLeavesDuplicateCompletionEvidenceObservable)
{
  ActivationExecutionHarness h; CWaylandActivationMutationTicketTracker tracker;
  const auto r = ExecuteWaylandImageDescriptionActivation(h.Providers(), h.preparation, tracker, true, []() { return true; });
  ASSERT_EQ(r.outcome, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(tracker.Complete(r.ticketId, false).outcome, WaylandActivationMutationOutcome::DUPLICATE);
  const auto s = tracker.GetSnapshot(r.ticketId); ASSERT_TRUE(s.has_value()); ASSERT_TRUE(s->terminalOutcome.has_value());
  EXPECT_EQ(*s->terminalOutcome, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ProductionRevocationClearsAuthorizationAndRevokesTicket)
{
  CWaylandCurrentActivationAuthorizationState authorizationState;
  CWaylandActivationMutationTicketTracker tracker;
  ASSERT_TRUE(authorizationState.Publish(Authorization()));
  const auto claim = tracker.Claim(TicketQualification());
  ASSERT_EQ(claim.outcome, WaylandActivationMutationOutcome::CLAIMED);

  RevokeWaylandActivationExecution(authorizationState, tracker);

  EXPECT_FALSE(authorizationState.GetSnapshot().has_value());
  EXPECT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ProductionExecutionMapsOnlyAuthoritativeSuccessToTrue)
{
  WaylandActivationExecutionResult execution;
  execution.outcome = WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS;
  EXPECT_TRUE(IsWaylandActivationAuthoritativeSuccess(execution));

  for (const auto outcome : {
           WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION,
           WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE,
           WaylandActivationMutationOutcome::MUTATION_FAILED,
           WaylandActivationMutationOutcome::DUPLICATE,
           WaylandActivationMutationOutcome::STALE,
           WaylandActivationMutationOutcome::INVALID})
  {
    execution.outcome = outcome;
    EXPECT_FALSE(IsWaylandActivationAuthoritativeSuccess(execution));
  }
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     StructuredActivationTicketDiagnosticUsesPhase6GenerationFields)
{
  CWaylandActivationMutationTicketTracker tracker;
  const auto qualification = TicketQualification(111, 222, 777);
  const auto claim = tracker.Claim(qualification);
  ASSERT_EQ(tracker.BeginMutation(claim.ticketId).outcome,
            WaylandActivationMutationOutcome::MUTATION_BEGUN);
  ASSERT_EQ(tracker.Complete(claim.ticketId, true).outcome,
            WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);

  WaylandActivationExecutionResult execution;
  execution.ticketId = claim.ticketId;
  execution.firstQualification = WaylandActivationReceiverStatus::READY;
  execution.secondQualification = WaylandActivationReceiverStatus::READY;
  execution.outcome = WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS;
  execution.nativeInvoked = true;
  execution.nativeSucceeded = true;

  const auto diagnostic =
      FormatWaylandActivationTicketDiagnostic(execution, tracker.GetSnapshot(claim.ticketId));

  EXPECT_NE(diagnostic.find("outcome=AUTHORITATIVE_SUCCESS"), std::string::npos);
  EXPECT_NE(diagnostic.find("surfaceRequest=111"), std::string::npos);
  EXPECT_NE(diagnostic.find("imageRequest=222"), std::string::npos);
  EXPECT_NE(diagnostic.find("resource=777"), std::string::npos);
  EXPECT_NE(diagnostic.find("timeline=3"), std::string::npos);
  EXPECT_NE(diagnostic.find("renderer=5"), std::string::npos);
  EXPECT_NE(diagnostic.find("display=6"), std::string::npos);
  EXPECT_NE(diagnostic.find("settings=7"), std::string::npos);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     LiveTraceClaimThenCentralRevocationAbortsBeforeMutation)
{
  ActivationExecutionHarness harness;
  CWaylandActivationMutationTicketTracker tracker;

  WaylandActivationExecutionHooks hooks;
  hooks.claimed = [&]()
  {
    tracker.Revoke();
    harness.currentAuthorization.reset();
  };

  const auto result = ExecuteWaylandImageDescriptionActivation(
      harness.Providers(), harness.preparation, tracker, true, []() { return true; }, hooks);
  const auto diagnostic =
      FormatWaylandActivationTicketDiagnostic(result, tracker.GetSnapshot(result.ticketId));
  std::cout << "AMENDMENT3_TRACE_A " << diagnostic << '\n';

  EXPECT_EQ(result.outcome, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(result.nativeInvoked);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     LiveTraceMutationBegunThenCentralRevocationIsNonAuthoritative)
{
  ActivationExecutionHarness harness;
  CWaylandActivationMutationTicketTracker tracker;

  WaylandActivationExecutionHooks hooks;
  hooks.mutationBegun = [&]()
  {
    tracker.Revoke();
    harness.currentAuthorization.reset();
  };

  const auto result = ExecuteWaylandImageDescriptionActivation(
      harness.Providers(), harness.preparation, tracker, true, []() { return true; }, hooks);
  const auto diagnostic =
      FormatWaylandActivationTicketDiagnostic(result, tracker.GetSnapshot(result.ticketId));
  std::cout << "AMENDMENT3_TRACE_B " << diagnostic << '\n';

  EXPECT_EQ(result.outcome,
            WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
  EXPECT_TRUE(result.nativeInvoked);
  EXPECT_TRUE(result.nativeSucceeded);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     LiveTraceDuplicateCompletionPreservesFirstTerminalEvidence)
{
  ActivationExecutionHarness harness;
  CWaylandActivationMutationTicketTracker tracker;

  const auto result = ExecuteWaylandImageDescriptionActivation(
      harness.Providers(), harness.preparation, tracker, true, []() { return true; });
  ASSERT_EQ(result.outcome, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);

  const auto duplicate = tracker.Complete(result.ticketId, false);
  ASSERT_EQ(duplicate.outcome, WaylandActivationMutationOutcome::DUPLICATE);
  const auto snapshot = tracker.GetSnapshot(result.ticketId);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->terminalOutcome.has_value());
  ASSERT_EQ(*snapshot->terminalOutcome, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);

  const auto diagnostic =
      FormatWaylandActivationTicketDiagnostic(result, snapshot, duplicate.outcome);
  std::cout << "AMENDMENT3_TRACE_C " << diagnostic << '\n';

  EXPECT_NE(diagnostic.find("outcome=DUPLICATE"), std::string::npos);
  EXPECT_NE(diagnostic.find("firstTerminal=AUTHORITATIVE_SUCCESS"), std::string::npos);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ColorOutputSignalCoexistenceAcknowledgesPolicyOwnedPQ)
{
  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  EXPECT_EQ(ClassifyWaylandColorOutputSignal(output),
            WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ColorOutputSignalCoexistenceAcknowledgesPolicyOwnedHLG)
{
  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::HLG_BT2020;
  EXPECT_EQ(ClassifyWaylandColorOutputSignal(output),
            WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ColorOutputSignalCoexistenceRetainsSdrUnset)
{
  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  EXPECT_EQ(ClassifyWaylandColorOutputSignal(output),
            WaylandColorOutputSignalAction::SDR_UNSET);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ColorOutputSignalCoexistenceRejectsUnknownEncoding)
{
  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = static_cast<KODI::VIDEO::OutputEncoding>(255);
  EXPECT_EQ(ClassifyWaylandColorOutputSignal(output),
            WaylandColorOutputSignalAction::REJECT);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExactSurfaceRequestIsAccepted)
{
  const auto request = SurfaceRequest();
  const auto result = ValidateActivationMailboxRequest(request, Qualification(request));
  EXPECT_TRUE(request.IsValid());
  EXPECT_TRUE(result.IsValid());
  EXPECT_EQ(result.status, WaylandActivationMailboxStatus::ACCEPTED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     SubmitSurfaceAcceptsMissingOutputLifetimeGeneration)
{
  CWaylandActivationMailboxAuthorityTarget mailbox{
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};

  EXPECT_EQ(mailbox.SubmitSurface(Authorization(), 12, 0, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto snapshot = mailbox.GetMailboxSnapshot();
  ASSERT_TRUE(snapshot.currentRequest.has_value());
  EXPECT_EQ(snapshot.currentRequest->surfaceLifetimeToken, 12U);
  EXPECT_EQ(snapshot.currentRequest->outputLifetimeGeneration, 0U);
  EXPECT_EQ(snapshot.currentRequest->bindingGeneration, 14U);
  EXPECT_TRUE(snapshot.currentRequest->IsValid());
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ExactImageDescriptionRequestIsAccepted)
{
  const auto request = ImageRequest();
  const auto result = ValidateActivationMailboxRequest(request, Qualification(request));
  EXPECT_TRUE(request.IsValid());
  EXPECT_EQ(result.status, WaylandActivationMailboxStatus::ACCEPTED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, WrongMailboxOperationFailsClosed)
{
  auto request = ImageRequest();
  request.operation = WaylandActivationMailboxOperation::SURFACE_CURRENT;
  EXPECT_FALSE(request.IsValid());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     SurfaceRequestDoesNotRequireOutputLifetimeGeneration)
{
  auto request = SurfaceRequest();
  request.outputLifetimeGeneration = 0;

  auto current = Qualification(request);
  current.outputLifetimeGeneration = 0;

  EXPECT_TRUE(request.IsValid());
  EXPECT_TRUE(current.IsValidFor(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX));

  const auto result = ValidateActivationMailboxRequest(request, current);
  EXPECT_TRUE(result.IsValid());
  EXPECT_EQ(result.status, WaylandActivationMailboxStatus::ACCEPTED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ImageDescriptionRequestStillRequiresOutputLifetimeGeneration)
{
  auto request = ImageRequest();
  request.outputLifetimeGeneration = 0;

  EXPECT_FALSE(request.IsValid());

  auto current = Qualification(ImageRequest());
  current.outputLifetimeGeneration = 0;

  EXPECT_FALSE(current.IsValidFor(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX));
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StaleMailboxRequestGenerationIsRejected)
{
  const auto request = SurfaceRequest();
  auto current = Qualification(request);
  ++current.mailboxRequestGeneration;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StaleSurfaceLifetimeIsRejected)
{
  const auto request = SurfaceRequest();
  auto current = Qualification(request);
  ++current.surfaceLifetimeToken;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StaleOutputLifetimeIsRejected)
{
  const auto request = SurfaceRequest();
  auto current = Qualification(request);
  ++current.outputLifetimeGeneration;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StaleBindingGenerationIsRejected)
{
  const auto request = SurfaceRequest();
  auto current = Qualification(request);
  ++current.bindingGeneration;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StalePreparedResourceIsRejected)
{
  const auto request = ImageRequest();
  auto current = Qualification(request);
  ++current.preparedResourceGeneration;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, StaleAuthorizationIsRejected)
{
  const auto request = SurfaceRequest();
  auto current = Qualification(request);
  ++current.authorization.rendererGeneration;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, RevocationWinsOverOtherwiseExactRequest)
{
  const auto request = ImageRequest();
  auto current = Qualification(request);
  current.revoked = true;
  EXPECT_EQ(ValidateActivationMailboxRequest(request, current).status,
            WaylandActivationMailboxStatus::REVOKED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, PhysicalResourceGenerationIsIndependentOfMailboxOrdering)
{
  const auto first = ImageRequest();
  auto second = first;
  ++second.mailboxRequestGeneration;

  EXPECT_EQ(first.preparedResourceGeneration, second.preparedResourceGeneration);
  EXPECT_NE(first.mailboxRequestGeneration, second.mailboxRequestGeneration);

  auto current = Qualification(second);
  EXPECT_EQ(ValidateActivationMailboxRequest(first, current).status,
            WaylandActivationMailboxStatus::STALE);
  EXPECT_EQ(ValidateActivationMailboxRequest(second, current).status,
            WaylandActivationMailboxStatus::ACCEPTED);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, SurfaceRequestCannotClaimPreparedResource)
{
  auto request = SurfaceRequest();
  request.preparedResourceGeneration = 99;
  EXPECT_FALSE(request.IsValid());
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ImageDescriptionRequestRequiresPreparedResource)
{
  auto request = ImageRequest();
  request.preparedResourceGeneration = 0;
  EXPECT_FALSE(request.IsValid());
}


TEST(TestWaylandActivationMailboxAuthorityTarget,
     ImageDescriptionMailboxAllocatesIndependentRequestGenerations)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);

  EXPECT_EQ(mailbox.SubmitImageDescription(Authorization(), 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  const auto first = mailbox.GetMailboxSnapshot();
  ASSERT_TRUE(first.currentRequest.has_value());
  EXPECT_EQ(first.currentRequest->mailboxRequestGeneration, 1U);
  EXPECT_EQ(first.currentRequest->preparedResourceGeneration, 15U);

  auto newerAuthorization = Authorization();
  ++newerAuthorization.identity.sequence;
  ++newerAuthorization.handle.generation;
  EXPECT_EQ(mailbox.SubmitImageDescription(newerAuthorization, 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  const auto second = mailbox.GetMailboxSnapshot();
  ASSERT_TRUE(second.currentRequest.has_value());
  EXPECT_EQ(second.currentRequest->mailboxRequestGeneration, 2U);
  EXPECT_EQ(second.currentRequest->preparedResourceGeneration, 15U);
  EXPECT_NE(first.currentRequest->mailboxRequestGeneration,
            second.currentRequest->mailboxRequestGeneration);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, SurfaceMailboxRejectsImageDescriptionSubmission)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  EXPECT_EQ(mailbox.SubmitImageDescription(Authorization(), 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::WRONG_TARGET);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget, RevocationClearsCurrentLogicalRequest)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  ASSERT_EQ(mailbox.SubmitImageDescription(Authorization(), 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_TRUE(mailbox.GetMailboxSnapshot().currentRequest.has_value());

  const auto revoked = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
        VideoAuthorityRevocationScope::PLATFORM_PREPARATION}});
  EXPECT_EQ(revoked.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget, InvalidRoutingInputDoesNotAdvanceGeneration)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  EXPECT_EQ(mailbox.SubmitImageDescription(Authorization(), 12, 0, 14, 15),
            WaylandActivationMailboxSubmissionStatus::INVALID);
  const auto snapshot = mailbox.GetMailboxSnapshot();
  EXPECT_EQ(snapshot.lastMailboxRequestGeneration, 0U);
  EXPECT_FALSE(snapshot.currentRequest.has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     PairSubmissionInstallsExactRequestsWithIndependentGenerations)
{
  CWaylandActivationMailboxAuthorityTarget surfaceMailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  CWaylandActivationMailboxAuthorityTarget imageMailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  ASSERT_EQ(surfaceMailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  auto authorization = Authorization();
  ++authorization.identity.sequence;
  ++authorization.handle.generation;
  ASSERT_EQ(CWaylandActivationMailboxAuthorityTarget::SubmitPair(
                surfaceMailbox, imageMailbox, authorization, 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto surface = surfaceMailbox.GetMailboxSnapshot();
  const auto image = imageMailbox.GetMailboxSnapshot();
  ASSERT_TRUE(surface.currentRequest);
  ASSERT_TRUE(image.currentRequest);
  EXPECT_EQ(surface.currentRequest->mailboxRequestGeneration, 2U);
  EXPECT_EQ(image.currentRequest->mailboxRequestGeneration, 1U);
  EXPECT_NE(surface.currentRequest->mailboxRequestGeneration,
            image.currentRequest->mailboxRequestGeneration);
  EXPECT_EQ(surface.currentRequest->preparedResourceGeneration, 0U);
  EXPECT_EQ(image.currentRequest->preparedResourceGeneration, 15U);
  EXPECT_TRUE(SameActivationAuthorization(surface.currentRequest->authorization, authorization));
  EXPECT_TRUE(SameActivationAuthorization(image.currentRequest->authorization, authorization));
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     PairSubmissionFailureLeavesBothMailboxesUnchanged)
{
  CWaylandActivationMailboxAuthorityTarget surfaceMailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  CWaylandActivationMailboxAuthorityTarget wrongImageMailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  EXPECT_EQ(CWaylandActivationMailboxAuthorityTarget::SubmitPair(
                surfaceMailbox, wrongImageMailbox, Authorization(), 12, 13, 14, 15),
            WaylandActivationMailboxSubmissionStatus::WRONG_TARGET);
  EXPECT_FALSE(surfaceMailbox.GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(wrongImageMailbox.GetMailboxSnapshot().currentRequest.has_value());

  CWaylandActivationMailboxAuthorityTarget imageMailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  EXPECT_EQ(CWaylandActivationMailboxAuthorityTarget::SubmitPair(
                surfaceMailbox, imageMailbox, Authorization(), 12, 13, 14, 0),
            WaylandActivationMailboxSubmissionStatus::INVALID);
  EXPECT_FALSE(surfaceMailbox.GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(imageMailbox.GetMailboxSnapshot().currentRequest.has_value());
}


TEST(TestWaylandActivationMailboxAuthorityTarget,
     SurfaceMailboxAllocatesIndependentRequestGenerations)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);

  EXPECT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  const auto first = mailbox.GetMailboxSnapshot();
  ASSERT_TRUE(first.currentRequest.has_value());
  EXPECT_EQ(first.currentRequest->operation, WaylandActivationMailboxOperation::SURFACE_CURRENT);
  EXPECT_EQ(first.currentRequest->mailboxRequestGeneration, 1U);
  EXPECT_EQ(first.currentRequest->surfaceLifetimeToken, 12U);
  EXPECT_EQ(first.currentRequest->outputLifetimeGeneration, 13U);
  EXPECT_EQ(first.currentRequest->bindingGeneration, 14U);
  EXPECT_EQ(first.currentRequest->preparedResourceGeneration, 0U);

  auto newerAuthorization = Authorization();
  ++newerAuthorization.identity.sequence;
  ++newerAuthorization.handle.generation;
  EXPECT_EQ(mailbox.SubmitSurface(newerAuthorization, 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  const auto second = mailbox.GetMailboxSnapshot();
  ASSERT_TRUE(second.currentRequest.has_value());
  EXPECT_EQ(second.currentRequest->mailboxRequestGeneration, 2U);
  EXPECT_EQ(second.currentRequest->preparedResourceGeneration, 0U);
  EXPECT_NE(first.currentRequest->mailboxRequestGeneration,
            second.currentRequest->mailboxRequestGeneration);
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     ImageDescriptionMailboxRejectsSurfaceSubmission)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  EXPECT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::WRONG_TARGET);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
}

TEST(TestWaylandActivationMailboxAuthorityTarget,
     SurfaceRevocationClearsCurrentLogicalRequest)
{
  CWaylandActivationMailboxAuthorityTarget mailbox(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  ASSERT_EQ(mailbox.SubmitSurface(Authorization(), 12, 13, 14),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);
  ASSERT_TRUE(mailbox.GetMailboxSnapshot().currentRequest.has_value());

  const auto revoked = mailbox.Revoke(
      {VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX,
       {VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
        VideoAuthorityRevocationScope::PLATFORM_PREPARATION}});
  EXPECT_EQ(revoked.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_FALSE(mailbox.GetMailboxSnapshot().currentRequest.has_value());
}


TEST(TestWaylandActivationMailboxAuthorityTarget, ExactReceiverPairIsReady)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();
  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::READY);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverAllowsIndependentMailboxGenerations)
{
  auto surface = SurfaceRequest();
  auto image = ImageRequest();
  surface.mailboxRequestGeneration = 17;
  image.mailboxRequestGeneration = 93;

  WaylandActivationReceiverQualification current{
      17,
      93,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::READY);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRejectsMismatchedPresentationAuthorization)
{
  const auto surface = SurfaceRequest();
  auto image = ImageRequest();
  ++image.authorization.identity.sequence;

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRejectsStaleSurfaceMailboxGeneration)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration + 1,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRejectsStaleImageMailboxGeneration)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration + 1,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRejectsStalePreparedResource)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration + 1,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRejectsChangedSurfaceLifetime)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken + 1,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      false};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::STALE);
}

TEST(TestWaylandActivationMailboxAuthorityTarget, ReceiverRevocationWinsOverExactPair)
{
  const auto surface = SurfaceRequest();
  const auto image = ImageRequest();

  WaylandActivationReceiverQualification current{
      surface.mailboxRequestGeneration,
      image.mailboxRequestGeneration,
      surface.surfaceLifetimeToken,
      surface.outputLifetimeGeneration,
      surface.bindingGeneration,
      surface.authorization,
      image.preparedResourceGeneration,
      true};

  EXPECT_EQ(ValidateActivationReceiver(surface, image, current),
            WaylandActivationReceiverStatus::REVOKED);
}

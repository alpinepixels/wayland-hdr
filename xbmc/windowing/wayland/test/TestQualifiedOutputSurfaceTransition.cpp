/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/QualifiedOutputSurfaceTransition.h"
#include "windowing/wayland/ColorManager.h"

#include <chrono>
#include <future>
#include <mutex>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::WINDOWING::WAYLAND;

namespace
{
CurrentOutputAuthorizationCommand Command(OutputEncoding encoding,
                                          VideoOutputMode mode,
                                          uint64_t mailbox,
                                          uint64_t qualification)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::PRESENTATION,
                           {1, mailbox, 1},
                           {1, mailbox},
                           11,
                           12,
                           13, std::nullopt};
  command.policy.desiredOutput.encoding = encoding;
  command.policy.desiredOutput.mode = mode;
  if (encoding != OutputEncoding::SDR_BT709)
  {
    command.policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
    command.policy.desiredOutput.renderTarget.luminanceSource =
        HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  }
  command.policy.rendererGeneration = 11;
  command.policy.displayGeneration = 12;
  command.policy.settingsGeneration = 13;
  command.mailboxGeneration = mailbox;
  command.qualificationGeneration = qualification;
  return command;
}

OutputSurfacePreparationProducerSnapshot Surface(OutputSurfaceEncoding encoding)
{
  OutputSurfacePreparationProducerOwner owner;
  EXPECT_EQ(owner.BeginPhysicalLifetime(encoding).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(owner.PublishAvailable(encoding, 10, OutputColorRange::FULL).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  return owner.GetSnapshot();
}

CurrentOutputAuthorizationCommand SuccessorOf(const CurrentOutputAuthorizationCommand& command,
                                              uint64_t mailbox,
                                              uint64_t qualification)
{
  auto successor = command;
  successor.mailboxGeneration = mailbox;
  successor.qualificationGeneration = qualification;
  return successor;
}

QualifiedOutputSurfaceLifetime ReplacementLifetime(
    const CurrentOutputAuthorizationCommand& command,
    const OutputSurfacePreparationProducerSnapshot& surface)
{
  return {command, surface.publicationGeneration, surface.facts.encoding,
          QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR};
}

WaylandAuthoritativeActiveOutputSnapshot ActiveFor(
    const CurrentOutputAuthorizationCommand& command,
    OutputSurfaceEncoding encoding)
{
  WaylandAuthoritativeActiveOutputIdentity identity;
  identity.kind = encoding == OutputSurfaceEncoding::SDR
                      ? WaylandAuthoritativeActiveOutputIdentityKind::SDR_UNSET
                      : WaylandAuthoritativeActiveOutputIdentityKind::IMAGE_DESCRIPTION;
  identity.surfaceMailboxRequestGeneration = 101;
  identity.surfaceLifetimeToken = 301;
  identity.outputLifetimeGeneration = 401;
  identity.bindingGeneration = 501;
  identity.authorization = command.authorization;
  if (encoding != OutputSurfaceEncoding::SDR)
  {
    identity.imageDescription = WaylandAuthoritativeImageDescriptionIdentity{201, 701};
  }
  return {identity, encoding == OutputSurfaceEncoding::SDR
                       ? WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE
                       : WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
}

KODI::VIDEO::QualifiedOutputPresentationReadiness Qualify(
    const CurrentOutputAuthorizationCommand& command,
    OutputPresentationAdmission admission,
    const std::optional<CurrentOutputAuthorizationCommand>& currentCommand,
    const std::optional<WaylandAuthoritativeActiveOutputSnapshot>& active,
    const OutputSurfacePreparationProducerSnapshot& surface,
    const std::optional<QualifiedOutputSurfaceLifetime>& lifetime = std::nullopt)
{
  return QualifyQualifiedOutputPresentationReadiness(
      command, admission, currentCommand, active, surface, lifetime);
}
} // namespace

TEST(TestQualifiedOutputSurfaceTransition,
     QualifiedPqContractRequiresSuccessorWhenBootstrapSurfaceIsSdr)
{
  // DV5's source transfer is intentionally absent from this boundary. The
  // already-qualified PQ contract alone drives the SDR -> PQ request.
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  EXPECT_EQ(ClassifyWaylandColorOutputSignal(command.policy.desiredOutput),
            WaylandColorOutputSignalAction::POLICY_HDR_ACKNOWLEDGE);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(
      command, Surface(OutputSurfaceEncoding::SDR), std::nullopt);
  // Logical signal acknowledgement does not manufacture an active physical
  // surface; the separate transition remains pending.
  EXPECT_EQ(decision.status, QualifiedOutputSurfaceTransitionStatus::PENDING);
  EXPECT_EQ(decision.requiredEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition,
     ExistingStartupSdrSurfaceIsAdoptedWithoutAnSdrToSdrReplacement)
{
  const auto sdr = Command(OutputEncoding::SDR_BT709, VideoOutputMode::SDR, 21, 31);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(
      sdr, Surface(OutputSurfaceEncoding::SDR), std::nullopt);
  EXPECT_EQ(decision.status, QualifiedOutputSurfaceTransitionStatus::ACCEPTED);
  EXPECT_EQ(decision.requiredEncoding, OutputSurfaceEncoding::SDR);
}

TEST(TestQualifiedOutputSurfaceTransition,
     GuiControlAndStopPresentationRemainAvailableWithoutVideoAuthority)
{
  EXPECT_FALSE(AllowsGuiPresentation(OutputPresentationAdmission::NONE));
  EXPECT_FALSE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::NONE));

  EXPECT_TRUE(AllowsGuiPresentation(OutputPresentationAdmission::GUI_CONTROL));
  EXPECT_FALSE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::GUI_CONTROL));

  EXPECT_TRUE(AllowsGuiPresentation(OutputPresentationAdmission::VIDEO_AND_GUI));
  EXPECT_TRUE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::VIDEO_AND_GUI));
}

TEST(TestQualifiedOutputSurfaceTransition,
     RecoveredGuiControlSurfaceRemainsPresentableWithoutVideoAuthority)
{
  EXPECT_TRUE(AllowsPhysicalSurfacePresentation(OutputPresentationAdmission::GUI_CONTROL,
                                                std::nullopt));
  EXPECT_FALSE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::GUI_CONTROL));
}

TEST(TestQualifiedOutputSurfaceTransition, QualifiedVideoCandidateRequiresEveryExactObservation)
{
  const auto accepted = QualifiedOutputSurfaceTransitionStatus::ACCEPTED;
  const auto allValid = [&]
  {
    return IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                            true, accepted, true, true, true);
  };

  EXPECT_TRUE(allValid());
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(false, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                true, accepted, true, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::GUI_CONTROL,
                                                true, accepted, true, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                false, accepted, true, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(
      true, OutputPresentationAdmission::VIDEO_AND_GUI, true,
      QualifiedOutputSurfaceTransitionStatus::REJECTED, true, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                true, accepted, false, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                true, accepted, true, false, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                true, accepted, true, true, false));
}

TEST(TestQualifiedOutputSurfaceTransition, QualifiedVideoCandidateRequiresVideoAdmission)
{
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::NONE, true,
                                                QualifiedOutputSurfaceTransitionStatus::ACCEPTED,
                                                true, true, true));
}

TEST(TestQualifiedOutputSurfaceTransition, QualifiedVideoCandidateAcceptsAdoptedOrAbsentLifetime)
{
  EXPECT_TRUE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                               true,
                                               QualifiedOutputSurfaceTransitionStatus::ACCEPTED,
                                               true, true, true));
  EXPECT_FALSE(IsQualifiedVideoPresentCandidate(true, OutputPresentationAdmission::VIDEO_AND_GUI,
                                                true,
                                                QualifiedOutputSurfaceTransitionStatus::ACCEPTED,
                                                false, true, true));
}

TEST(TestQualifiedOutputSurfaceTransition, ExactOutputCommandComparisonRejectsMaterialChanges)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  EXPECT_TRUE(HasSameQualifiedOutputCommand(command, command));

  auto changed = command;
  changed.mailboxGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.qualificationGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.authorization.identity.sequence++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.authorization.handle.generation++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.authorization.rendererGeneration++;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.authorization.owner = OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
  changed = command;
  changed.policy.desiredOutput.mode = VideoOutputMode::HDR_HLG;
  EXPECT_FALSE(HasSameQualifiedOutputCommand(command, changed));
}

TEST(TestQualifiedOutputSurfaceTransition,
     ReplacementAwaitingExactSuccessorRejectsAllPhysicalPresentation)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  const auto lifetime = ReplacementLifetime(command, surface);

  EXPECT_FALSE(
      AllowsPhysicalSurfacePresentation(OutputPresentationAdmission::GUI_CONTROL, lifetime));
  EXPECT_FALSE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::GUI_CONTROL));
}

TEST(TestQualifiedOutputSurfaceTransition,
     ExactSuccessorActivationAllowsGuiAndQualifiedVideoPresentation)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  auto lifetime = ReplacementLifetime(command, surface);
  lifetime.successorState = QualifiedOutputSurfaceSuccessorState::ADOPTED;

  EXPECT_TRUE(AllowsPhysicalSurfacePresentation(OutputPresentationAdmission::VIDEO_AND_GUI,
                                                lifetime));
  EXPECT_TRUE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::VIDEO_AND_GUI));
}

TEST(TestQualifiedOutputSurfaceTransition,
     StalePqSuccessorCannotOverwriteGuiRecoveryButFreshPlaybackMayReserveAgain)
{
  const auto rejectedPq = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 41, 51);
  const auto recoveredSdr = Surface(OutputSurfaceEncoding::SDR);

  const auto stale = SuccessorOf(rejectedPq, 40, 50);
  const auto staleDecision = ClassifyQualifiedOutputSurfaceTransition(stale, recoveredSdr, rejectedPq);
  EXPECT_EQ(staleDecision.status, QualifiedOutputSurfaceTransitionStatus::STALE);
  EXPECT_EQ(recoveredSdr.facts.encoding, OutputSurfaceEncoding::SDR);
  EXPECT_TRUE(AllowsGuiPresentation(OutputPresentationAdmission::GUI_CONTROL));
  EXPECT_FALSE(AllowsQualifiedVideoPresentation(OutputPresentationAdmission::GUI_CONTROL));

  const auto fresh = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 42, 52);
  const auto freshDecision = ClassifyQualifiedOutputSurfaceTransition(fresh, recoveredSdr, rejectedPq);
  EXPECT_EQ(freshDecision.status, QualifiedOutputSurfaceTransitionStatus::PENDING);
  EXPECT_EQ(freshDecision.requiredEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition,
     CanonicalSdrFromPreviousPlaybackDoesNotMakeFreshHdrAuthorizationStale)
{
  // The physical Wayland lifetime survives player/render-manager teardown.
  // Its retained canonical SDR command therefore has higher local mailbox
  // counters than the newly constructed playback's first command. They are
  // different authorization lifetimes, not an ordering relation.
  auto canonicalSdr = Command(OutputEncoding::SDR_BT709, VideoOutputMode::SDR, 4, 4);
  canonicalSdr.authorization = {OutputAuthorizationOwner::SYSTEM_NEUTRAL,
                                {},
                                RenderFrameHandle::ReservedPresentation(),
                                11,
                                12,
                                13, std::nullopt};
  ASSERT_TRUE(canonicalSdr.IsTransportValid());

  const auto freshHdr = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 1, 1);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(
      freshHdr, Surface(OutputSurfaceEncoding::SDR), canonicalSdr);

  EXPECT_EQ(decision.status, QualifiedOutputSurfaceTransitionStatus::PENDING);
  EXPECT_EQ(decision.requiredEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition, ExactSuccessorAcceptsOnlyMatchingNewSurfaceLifetime)
{
  const auto original = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto successor = SuccessorOf(original, 32, 42);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(
      successor, Surface(OutputSurfaceEncoding::PQ), original);
  EXPECT_EQ(decision.status, QualifiedOutputSurfaceTransitionStatus::ACCEPTED);
  EXPECT_EQ(decision.requiredEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition,
     ExactSuccessorAdoptsOnlyThePublishedReplacementPhysicalLifetime)
{
  const auto original = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 1, 1);
  const auto successor = SuccessorOf(original, 2, 2);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  const auto lifetime = ReplacementLifetime(original, surface);

  EXPECT_EQ(ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                successor, surface, lifetime, OutputPresentationAdmission::GUI_CONTROL),
            QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED);
}

TEST(TestQualifiedOutputSurfaceTransition,
     WrongLifetimeOrStaleCommandCannotAdoptAlreadyCurrentPhysicalSurface)
{
  const auto original = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 10, 10);
  const auto successor = SuccessorOf(original, 11, 11);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  auto lifetime = ReplacementLifetime(original, surface);

  ++lifetime.surfacePublicationGeneration;
  EXPECT_EQ(ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                successor, surface, lifetime, OutputPresentationAdmission::GUI_CONTROL),
            QualifiedOutputSurfaceAlreadyCurrentStatus::STALE);

  lifetime = ReplacementLifetime(original, surface);
  const auto stale = SuccessorOf(original, 10, 10);
  EXPECT_EQ(ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                stale, surface, lifetime, OutputPresentationAdmission::GUI_CONTROL),
            QualifiedOutputSurfaceAlreadyCurrentStatus::STALE);
}

TEST(TestQualifiedOutputSurfaceTransition, PqAndHlgAlreadyCurrentLifetimesDoNotAlias)
{
  const auto pq = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 20, 20);
  const auto pqSuccessor = SuccessorOf(pq, 21, 21);
  const auto hlgSurface = Surface(OutputSurfaceEncoding::HLG);
  const auto hlgLifetime = ReplacementLifetime(pq, hlgSurface);

  EXPECT_EQ(ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                pqSuccessor, hlgSurface, hlgLifetime, OutputPresentationAdmission::GUI_CONTROL),
            QualifiedOutputSurfaceAlreadyCurrentStatus::STALE);
}

TEST(TestQualifiedOutputSurfaceTransition, StaleReservationCannotMutateNewerSurfaceLifetime)
{
  const auto newer = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 32, 42);
  const auto stale = SuccessorOf(newer, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(stale, surface, newer);
  EXPECT_EQ(decision.status, QualifiedOutputSurfaceTransitionStatus::STALE);
  // Classification is side-effect free: the newer physical snapshot remains
  // exactly the one the caller supplied.
  EXPECT_EQ(surface.facts.encoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition, HlgAndQualifiedHlgToPqRemainDistinct)
{
  const auto hlg = Command(OutputEncoding::HLG_BT2020, VideoOutputMode::HDR_HLG, 41, 51);
  const auto nativeHlg = ClassifyQualifiedOutputSurfaceTransition(
      hlg, Surface(OutputSurfaceEncoding::SDR), std::nullopt);
  EXPECT_EQ(nativeHlg.status, QualifiedOutputSurfaceTransitionStatus::PENDING);
  EXPECT_EQ(nativeHlg.requiredEncoding, OutputSurfaceEncoding::HLG);

  const auto pq = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 42, 52);
  const auto hlgToPq = ClassifyQualifiedOutputSurfaceTransition(
      pq, Surface(OutputSurfaceEncoding::HLG), hlg);
  EXPECT_EQ(hlgToPq.status, QualifiedOutputSurfaceTransitionStatus::PENDING);
  EXPECT_EQ(hlgToPq.requiredEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestQualifiedOutputSurfaceTransition, ExactSdrActiveOutputIsReady)
{
  const auto command = Command(OutputEncoding::SDR_BT709, VideoOutputMode::SDR, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::SDR);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::SDR), surface),
            QualifiedOutputPresentationReadiness::READY);
}

TEST(TestQualifiedOutputSurfaceTransition, ExactHdrActiveOutputIsReady)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::PQ), surface),
            QualifiedOutputPresentationReadiness::READY);
}

TEST(TestQualifiedOutputSurfaceTransition,
     PendingLogicalRequestCanCorrelateOnlyWhenPhysicalOutputIsReady)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  // The shadow's REQUESTED state is intentionally not an input here: this is
  // the physical qualification consulted after logical correlation.
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::PQ), surface),
            QualifiedOutputPresentationReadiness::READY);
}

TEST(TestQualifiedOutputSurfaceTransition, WrongAuthorizationIsNotReady)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  auto active = ActiveFor(command, OutputSurfaceEncoding::PQ);
  active.identity.authorization.identity.sequence++;
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command, active,
                    Surface(OutputSurfaceEncoding::PQ)),
            QualifiedOutputPresentationReadiness::NOT_READY);
}

TEST(TestQualifiedOutputSurfaceTransition, WrongCurrentCommandIsNotReady)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto current = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 32, 42);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, current,
                    ActiveFor(command, OutputSurfaceEncoding::PQ),
                    Surface(OutputSurfaceEncoding::PQ)),
            QualifiedOutputPresentationReadiness::NOT_READY);
}

TEST(TestQualifiedOutputSurfaceTransition, NonVideoAdmissionIsNotReady)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  const auto active = ActiveFor(command, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::NONE, command, active, surface),
            QualifiedOutputPresentationReadiness::NOT_READY);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::GUI_CONTROL, command, active, surface),
            QualifiedOutputPresentationReadiness::NOT_READY);
}

TEST(TestQualifiedOutputSurfaceTransition, WrongActiveEncodingKindIsNotReady)
{
  const auto sdr = Command(OutputEncoding::SDR_BT709, VideoOutputMode::SDR, 31, 41);
  EXPECT_EQ(Qualify(sdr, OutputPresentationAdmission::VIDEO_AND_GUI, sdr,
                    ActiveFor(sdr, OutputSurfaceEncoding::PQ),
                    Surface(OutputSurfaceEncoding::SDR)),
            QualifiedOutputPresentationReadiness::NOT_READY);

  const auto hdr = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 32, 42);
  EXPECT_EQ(Qualify(hdr, OutputPresentationAdmission::VIDEO_AND_GUI, hdr,
                    ActiveFor(hdr, OutputSurfaceEncoding::SDR),
                    Surface(OutputSurfaceEncoding::PQ)),
            QualifiedOutputPresentationReadiness::NOT_READY);
}

TEST(TestQualifiedOutputSurfaceTransition, MissingOrIncoherentAuthorityIsUnknown)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, std::nullopt,
                    std::nullopt, surface),
            QualifiedOutputPresentationReadiness::NOT_READY);

  auto invalid = ActiveFor(command, OutputSurfaceEncoding::PQ);
  invalid.identity.surfaceLifetimeToken = 0;
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command, invalid, surface),
            QualifiedOutputPresentationReadiness::UNKNOWN);

  auto invalidCommand = command;
  invalidCommand.mailboxGeneration = 0;
  EXPECT_EQ(Qualify(invalidCommand, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::PQ), surface),
            QualifiedOutputPresentationReadiness::UNKNOWN);
}

TEST(TestQualifiedOutputSurfaceTransition, ReplacementLifetimeMustBeAdopted)
{
  const auto command = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 31, 41);
  const auto surface = Surface(OutputSurfaceEncoding::PQ);
  auto lifetime = ReplacementLifetime(command, surface);
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::PQ), surface, lifetime),
            QualifiedOutputPresentationReadiness::NOT_READY);
  lifetime.successorState = QualifiedOutputSurfaceSuccessorState::ADOPTED;
  EXPECT_EQ(Qualify(command, OutputPresentationAdmission::VIDEO_AND_GUI, command,
                    ActiveFor(command, OutputSurfaceEncoding::PQ), surface, lifetime),
            QualifiedOutputPresentationReadiness::READY);
}

TEST(TestQualifiedOutputSurfaceTransition,
     ProductionColorManagerHandoffAllowsSynchronousSurfaceReplacementSuccessor)
{
  using Delivery = CurrentOutputAuthorizationCommandDeliveryStatus;
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  std::mutex commandMutex;
  std::mutex physicalMutex;
  QualifiedOutputSurfaceTransitionHandler handler;
  const auto first = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 1, 1);
  const auto successor = SuccessorOf(first, 2, 2);

  const auto deliveryFromCoordinator = [](WaylandPendingOutputSuccessorStatus status)
  {
    switch (status)
    {
      case WaylandPendingOutputSuccessorStatus::ACCEPTED:
        return Delivery::ACCEPTED;
      case WaylandPendingOutputSuccessorStatus::DUPLICATE:
        return Delivery::DUPLICATE;
      case WaylandPendingOutputSuccessorStatus::STALE:
        return Delivery::STALE;
      case WaylandPendingOutputSuccessorStatus::CLOSED:
        return Delivery::UNAVAILABLE;
      case WaylandPendingOutputSuccessorStatus::INVALID:
        return Delivery::INVALID;
    }
    return Delivery::INVALID;
  };
  std::function<Delivery(const CurrentOutputAuthorizationCommand&)> deliver;
  Delivery nestedSuccessorStatus{Delivery::INVALID};
  std::optional<OutputSurfacePreparationProducerSnapshot> replacementSurface;
  std::optional<QualifiedOutputSurfaceLifetime> replacementLifetime;
  deliver = [&](const CurrentOutputAuthorizationCommand& command)
  {
    const auto physical = ExecuteWaylandQualifiedSurfaceTransitionHandoff(
        commandMutex, coordinator, handler, command);
    if (!physical.continueCoordinatorAdmission)
      return physical.status;
    return deliveryFromCoordinator(
        coordinator->SubmitPendingOutputSuccessor(command, command.RequiresGuiParticipant()));
  };

  handler = [&](const CurrentOutputAuthorizationCommand& command)
  {
    if (command.mailboxGeneration == first.mailboxGeneration)
    {
      // The physical mutation ends before it publishes the successor. This is
      // the production rule: the successor may re-enter physical validation,
      // but cannot acquire a mutex held by mailbox=1.
      {
        std::scoped_lock physicalLock(physicalMutex);
        replacementSurface = Surface(OutputSurfaceEncoding::PQ);
        replacementLifetime = ReplacementLifetime(first, *replacementSurface);
      }

      // This is the exact production shape: physical replacement emits the
      // successor synchronously before mailbox=1 returns from the callback.
      nestedSuccessorStatus = deliver(successor);
      return QualifiedOutputSurfaceTransitionStatus::PENDING;
    }

    std::scoped_lock physicalLock(physicalMutex);
    if (!replacementSurface || !replacementLifetime)
      return QualifiedOutputSurfaceTransitionStatus::REJECTED;
    return ClassifyQualifiedOutputSurfaceAlreadyCurrent(
               command, *replacementSurface, *replacementLifetime,
               OutputPresentationAdmission::GUI_CONTROL) ==
                   QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED
               ? QualifiedOutputSurfaceTransitionStatus::ACCEPTED
               : QualifiedOutputSurfaceTransitionStatus::STALE;
  };

  auto operation = std::async(std::launch::async, [&] { return deliver(first); });
  EXPECT_EQ(operation.wait_for(std::chrono::seconds{1}), std::future_status::ready);
  EXPECT_EQ(operation.get(), Delivery::PENDING);
  EXPECT_EQ(nestedSuccessorStatus, Delivery::ACCEPTED);
  const auto pending = coordinator->GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, successor.mailboxGeneration);
  EXPECT_EQ(pending->command.qualificationGeneration, successor.qualificationGeneration);
}

TEST(TestQualifiedOutputSurfaceTransition,
     ProductionColorManagerHandoffReconcilesExternalSupersessionAsStale)
{
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  std::mutex commandMutex;
  const auto first = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 1, 1);
  const auto newer = Command(OutputEncoding::PQ_BT2020, VideoOutputMode::HDR_PQ, 2, 2);
  QualifiedOutputSurfaceTransitionHandler handler =
      [&](const CurrentOutputAuthorizationCommand& command)
  {
    EXPECT_EQ(command.mailboxGeneration, first.mailboxGeneration);
    EXPECT_EQ(coordinator->SubmitPendingOutputSuccessor(newer),
              WaylandPendingOutputSuccessorStatus::ACCEPTED);
    return QualifiedOutputSurfaceTransitionStatus::ACCEPTED;
  };

  const auto result = ExecuteWaylandQualifiedSurfaceTransitionHandoff(
      commandMutex, coordinator, handler, first);
  EXPECT_FALSE(result.continueCoordinatorAdmission);
  EXPECT_EQ(result.status, CurrentOutputAuthorizationCommandDeliveryStatus::STALE);
  const auto pending = coordinator->GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, newer.mailboxGeneration);
}

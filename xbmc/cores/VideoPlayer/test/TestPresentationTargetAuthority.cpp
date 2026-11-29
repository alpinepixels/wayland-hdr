#include "PresentationTargetAuthority.h"

#include <gtest/gtest.h>

#include <initializer_list>

using namespace KODI::VIDEO;

namespace
{
PresentationTargetOutputProjection SdrProjection()
{
  return {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
          OutputColorRange::FULL, OutputEncoding::SDR_BT709};
}

PresentationTargetOutputProjection PqProjection()
{
  return {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
          OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
}

PresentationTargetFormatAlphaRequirements Requirements()
{
  return {PresentationTargetComponentModel::RGB,
          PresentationTargetPrecisionRequirement::UNKNOWN,
          PresentationTargetAlphaRequirement::UNKNOWN};
}

PresentationTargetIdentity Identity(uint64_t value)
{
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{value},
      KODI::WINDOWING::PresentationDrawableGeneration{value}, SdrProjection(), Requirements());
}

PresentationTargetIdentity PqIdentity(uint64_t value)
{
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{value},
      KODI::WINDOWING::PresentationDrawableGeneration{value}, PqProjection(), Requirements());
}

PresentationTargetCoordinatorResult ActivateReadyTarget(PresentationTargetAuthority& authority,
                                                          PresentationTargetGeneration generation)
{
  const auto snapshot = authority.Snapshot();
  const auto target = snapshot.preparing;
  if (!target || target->generation != generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  const PresentationTargetActivationEvidence evidence{
      generation, target->identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(evidence, snapshot.active
                                                               ? std::optional{snapshot.active->generation}
                                                               : std::nullopt);
  if (!ticket)
    return PresentationTargetCoordinatorResult::INVALID_STATE;
  return authority.CommitActivation(*ticket);
}
} // namespace

TEST(TestPresentationTargetAuthority, ExistsBeforeRenderManagerParticipation)
{
  PresentationTargetAuthority authority;
  EXPECT_TRUE(authority.Snapshot().IsUnavailable());

  const auto generation = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(generation);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);
}

TEST(TestPresentationTargetAuthority, GenerationContinuesAcrossOwnerParticipation)
{
  PresentationTargetAuthority authority;
  const auto first = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(first);
  ASSERT_EQ(ActivateReadyTarget(authority, *first),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.BeginRetirement(*first), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.MarkTerminal(*first), PresentationTargetCoordinatorResult::ACCEPTED);

  const auto successor = authority.BeginPreparing(Identity(2));
  ASSERT_TRUE(successor);
  EXPECT_GT(successor->value, first->value);
}

TEST(TestPresentationTargetAuthority, DestructionOfParticipantDoesNotResetAuthority)
{
  PresentationTargetAuthority authority;
  const auto generation = authority.BeginPreparing(Identity(1));
  ASSERT_TRUE(generation);
  {
    // Models a RenderManager lifetime borrowing, rather than owning, the authority.
    auto snapshot = authority.Snapshot();
    ASSERT_TRUE(snapshot.preparing);
  }
  EXPECT_TRUE(authority.Snapshot().preparing);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);
}

TEST(TestPresentationTargetAuthority, PublishesInitialSemanticTarget)
{
  PresentationTargetAuthority authority;

  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto snapshot = authority.Snapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->generation.value, 1);
  EXPECT_EQ(snapshot.active->identity, Identity(1));
  EXPECT_TRUE(snapshot.active->AdmitsNewUse());
}

TEST(TestPresentationTargetAuthority, ReusesGenerationForIdenticalSemanticTarget)
{
  PresentationTargetAuthority authority;

  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto first = authority.Snapshot();
  ASSERT_TRUE(first.active);

  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = authority.Snapshot();
  ASSERT_TRUE(second.active);
  EXPECT_EQ(second.active->generation, first.active->generation);
  EXPECT_FALSE(second.preparing);
}

TEST(TestPresentationTargetAuthority, ChangedSemanticTargetGetsSuccessorGeneration)
{
  PresentationTargetAuthority authority;

  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto first = authority.Snapshot();
  ASSERT_TRUE(first.active);
  ASSERT_EQ(authority.BeginRetirement(first.active->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.CompleteRetirement(
                {first.active->generation,
                 first.active->identity,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE}),
            PresentationTargetCoordinatorResult::ACCEPTED);

  ASSERT_EQ(authority.PublishSemanticTarget(Identity(2)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto second = authority.Snapshot();
  ASSERT_TRUE(second.active);
  EXPECT_GT(second.active->generation.value, first.active->generation.value);
  EXPECT_EQ(second.active->identity, Identity(2));
}

TEST(TestPresentationTargetAuthority, InvalidSemanticTargetDoesNotAllocate)
{
  PresentationTargetAuthority authority;

  EXPECT_EQ(authority.PublishSemanticTarget({}),
            PresentationTargetCoordinatorResult::INVALID_IDENTITY);
  EXPECT_TRUE(authority.Snapshot().IsUnavailable());
}

TEST(TestPresentationTargetAuthority, ExactActivationTicketFreezesRolesUntilCommit)
{
  PresentationTargetAuthority authority;
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, Identity(1)}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);

  const PresentationTargetActivationEvidence ready{
      initial.preparing->generation, initial.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(ready, std::nullopt);
  ASSERT_TRUE(ticket);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));
  EXPECT_FALSE(authority.Snapshot().active);
  EXPECT_TRUE(authority.Snapshot().preparing);

  EXPECT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, Identity(2)}),
            PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  EXPECT_FALSE(authority.BeginPreparing(Identity(2)));
  EXPECT_EQ(authority.CommitActivation(*ticket),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto committed = authority.Snapshot();
  ASSERT_TRUE(committed.active);
  EXPECT_EQ(committed.active->generation, ticket->generation);
  EXPECT_EQ(committed.active->identity, ticket->identity);
  EXPECT_FALSE(committed.preparing);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticket));
}

TEST(TestPresentationTargetAuthority,
     UnpresentedDrawableSupersessionUsesFreshGenerationsAndRejectsStaleTickets)
{
  PresentationTargetAuthority authority;
  const auto d1 = Identity(101);
  const auto d2 = Identity(102);
  const auto d3 = Identity(103);

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, d1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto first = authority.Snapshot();
  ASSERT_TRUE(first.preparing);
  const PresentationTargetActivationEvidence readyD1{
      first.preparing->generation, first.preparing->identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticketD1 = authority.PrepareActivation(readyD1, std::nullopt);
  ASSERT_TRUE(ticketD1);

  EXPECT_EQ(authority.SupersedeUnpresentedActivation(*ticketD1, d2),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto second = authority.Snapshot();
  ASSERT_TRUE(second.preparing);
  ASSERT_TRUE(second.terminal);
  EXPECT_GT(second.preparing->generation.value, first.preparing->generation.value);
  EXPECT_EQ(second.preparing->identity, d2);
  EXPECT_EQ(second.terminal->generation, first.preparing->generation);
  EXPECT_EQ(second.terminal->identity, d1);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticketD1));
  EXPECT_EQ(authority.SupersedeUnpresentedActivation(*ticketD1, d3),
            PresentationTargetCoordinatorResult::STALE_GENERATION);

  const PresentationTargetActivationEvidence readyD2{
      second.preparing->generation, second.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticketD2 = authority.PrepareActivation(readyD2, std::nullopt);
  ASSERT_TRUE(ticketD2);
  EXPECT_EQ(authority.SupersedeUnpresentedActivation(*ticketD2, d3),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto third = authority.Snapshot();
  ASSERT_TRUE(third.preparing);
  ASSERT_TRUE(third.terminal);
  EXPECT_GT(third.preparing->generation.value, second.preparing->generation.value);
  EXPECT_EQ(third.preparing->identity, d3);
  EXPECT_EQ(third.terminal->identity, d2);
  EXPECT_FALSE(third.active);
  EXPECT_FALSE(third.retiring);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticketD2));
}

TEST(TestPresentationTargetAuthority,
     UnpresentedGeometryReplacementSupersessionPreservesExactActivePredecessor)
{
  PresentationTargetAuthority authority;
  const auto identityFor = [](uint64_t surface, uint64_t drawable,
                              const PresentationTargetOutputProjection& output) {
    return *BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{surface},
        KODI::WINDOWING::PresentationDrawableGeneration{drawable}, output, Requirements());
  };
  const auto target3 = identityFor(7, 3, SdrProjection());
  const auto target4 = identityFor(7, 4, SdrProjection());
  const auto target5 = identityFor(7, 5, SdrProjection());

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target3}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);
  const PresentationTargetActivationEvidence ready3{
      initial.preparing->generation, initial.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto initialTicket = authority.PrepareActivation(ready3, std::nullopt);
  ASSERT_TRUE(initialTicket);
  ASSERT_EQ(authority.CommitActivation(*initialTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  initial = authority.Snapshot();
  ASSERT_TRUE(initial.active);
  const auto active3 = *initial.active;

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target4, true}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto preparing4 = authority.Snapshot();
  ASSERT_TRUE(preparing4.preparing);
  ASSERT_EQ(preparing4.preparing->identity, target4);
  const PresentationTargetActivationEvidence ready4{
      preparing4.preparing->generation, target4, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticket4 = authority.PrepareActivation(ready4, active3.generation);
  ASSERT_TRUE(ticket4);
  // The execution-current successor has closed only the predecessor's new-use lane. It remains
  // the exact ACTIVE physical target while the drawable-4 presentation is still unsubmitted.
  ASSERT_EQ(authority.CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
                *ticket4, active3.identity),
            PresentationTargetCoordinatorResult::ACCEPTED);

  auto wrongTicket = *ticket4;
  wrongTicket.expectedActive = PresentationTargetGeneration{active3.generation.value + 1};
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(wrongTicket, target5),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  const auto pqTarget5 = identityFor(7, 5, PqProjection());
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket4, pqTarget5),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH)
      << "a geometry replacement cannot change output colour or alpha requirements";
  const auto crossSurface5 = identityFor(8, 5, SdrProjection());
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket4, crossSurface5),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);
  auto changedAlpha5 = target5;
  changedAlpha5.formatAlpha.alpha = PresentationTargetAlphaRequirement::REQUIRED;
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket4, changedAlpha5),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket4));

  ASSERT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket4, target5),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto superseded = authority.Snapshot();
  ASSERT_TRUE(superseded.active);
  ASSERT_TRUE(superseded.preparing);
  ASSERT_TRUE(superseded.terminal);
  EXPECT_EQ(superseded.active->generation, active3.generation);
  EXPECT_EQ(superseded.active->identity, target3);
  EXPECT_EQ(superseded.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(superseded.preparing->identity, target5);
  EXPECT_GT(superseded.preparing->generation.value, preparing4.preparing->generation.value);
  EXPECT_EQ(superseded.terminal->generation, preparing4.preparing->generation);
  EXPECT_EQ(superseded.terminal->identity, target4);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticket4));
  EXPECT_EQ(authority.CommitActivation(*ticket4),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
}

TEST(TestPresentationTargetAuthority, ExactGeometrySupersessionReceiptCannotAuthorizeNewActivation)
{
  PresentationTargetAuthority authority;
  const auto activeIdentity = Identity(10);
  ASSERT_EQ(authority.PublishSemanticTarget(activeIdentity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = authority.Snapshot().active;
  ASSERT_TRUE(active);
  ASSERT_EQ(authority.CloseActiveUseAdmission(active->generation, active->identity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto oldIdentity = activeIdentity;
  oldIdentity.drawable.value += 1;
  auto newIdentity = oldIdentity;
  newIdentity.drawable.value += 1;
  const auto oldGeneration = authority.BeginPreparing(oldIdentity);
  ASSERT_TRUE(oldGeneration);
  const auto ticket = authority.PrepareActivation(
      {*oldGeneration, oldIdentity, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      active->generation);
  ASSERT_TRUE(ticket);
  ASSERT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket, newIdentity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto successor = authority.Snapshot().preparing;
  ASSERT_TRUE(successor);
  ASSERT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket, newIdentity),
            PresentationTargetCoordinatorResult::ACCEPTED)
      << "GEOMETRY_SUPERSESSION_RECEIPT_REPLAY: exact retry must not allocate another target";
  ASSERT_TRUE(authority.Snapshot().preparing);
  EXPECT_EQ(authority.Snapshot().preparing->generation, successor->generation);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticket));
  EXPECT_EQ(authority.CommitActivation(*ticket), PresentationTargetCoordinatorResult::STALE_GENERATION);
  auto foreign = *ticket;
  ++foreign.serial;
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(foreign, newIdentity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  auto other = newIdentity;
  other.drawable.value += 1;
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket, other),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  const auto nextTicket = authority.PrepareActivation(
      {successor->generation, newIdentity, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY}, active->generation);
  ASSERT_TRUE(nextTicket);
  ASSERT_TRUE(authority.CancelActivation(*nextTicket));
  EXPECT_EQ(authority.SupersedeUnpresentedGeometryReplacementActivation(*ticket, newIdentity),
            PresentationTargetCoordinatorResult::STALE_GENERATION)
      << "a newer ticket invalidates the old receipt even if that newer ticket is cancelled";
}

TEST(TestPresentationTargetAuthority, AbandonsExactPreparingActivationAndPreservesActivePredecessor)
{
  PresentationTargetAuthority authority;
  ASSERT_EQ(authority.PublishSemanticTarget(Identity(10)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessor = authority.Snapshot().active;
  ASSERT_TRUE(predecessor);
  ASSERT_EQ(authority.CloseActiveUseAdmission(predecessor->generation, predecessor->identity),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto candidateGeneration = authority.BeginPreparing(PqIdentity(11));
  ASSERT_TRUE(candidateGeneration);
  const PresentationTargetActivationEvidence evidence{
      *candidateGeneration, PqIdentity(11), PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(evidence, predecessor->generation);
  ASSERT_TRUE(ticket);
  const auto before = authority.Snapshot();
  ASSERT_TRUE(before.active);
  ASSERT_TRUE(before.preparing);

  auto wrongTicket = *ticket;
  ++wrongTicket.serial;
  EXPECT_EQ(authority.AbandonActivation(wrongTicket),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));
  EXPECT_EQ(authority.Snapshot().preparing->generation, *candidateGeneration);

  EXPECT_EQ(authority.AbandonActivation(*ticket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto after = authority.Snapshot();
  ASSERT_TRUE(after.active);
  EXPECT_EQ(after.active->generation, predecessor->generation);
  EXPECT_EQ(after.active->identity, predecessor->identity);
  EXPECT_EQ(after.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(after.active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_FALSE(after.preparing);
  ASSERT_TRUE(after.terminal);
  EXPECT_EQ(after.terminal->generation, *candidateGeneration);
  EXPECT_EQ(after.terminal->identity, PqIdentity(11));
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*ticket));
}

TEST(TestPresentationTargetAuthority, CancelsOnlyExactPreparingTarget)
{
  PresentationTargetAuthority authority;
  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto activeBefore = authority.Snapshot().active;
  ASSERT_TRUE(activeBefore);
  EXPECT_EQ(authority.CancelPreparing(activeBefore->generation, activeBefore->identity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);

  const auto generation = authority.BeginPreparing(PqIdentity(2));
  ASSERT_TRUE(generation);
  ASSERT_EQ(authority.CancelPreparing(*generation, Identity(2)),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);

  ASSERT_EQ(authority.CancelPreparing({generation->value + 1}, PqIdentity(2)),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(authority.Snapshot().preparing->generation, *generation);

  ASSERT_EQ(authority.CancelPreparing(*generation, PqIdentity(2)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto after = authority.Snapshot();
  EXPECT_FALSE(after.preparing);
  ASSERT_TRUE(after.terminal);
  EXPECT_EQ(after.terminal->generation, *generation);
  EXPECT_EQ(after.terminal->identity, PqIdentity(2));
  ASSERT_TRUE(after.active);
  EXPECT_EQ(after.active->generation, activeBefore->generation);
  EXPECT_EQ(after.active->identity, activeBefore->identity);

  ASSERT_EQ(authority.BeginRetirement(activeBefore->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto retiring = authority.Snapshot().retiring;
  ASSERT_TRUE(retiring);
  EXPECT_EQ(authority.CancelPreparing(retiring->generation, retiring->identity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(authority.Snapshot().retiring->generation, retiring->generation);
}

TEST(TestPresentationTargetAuthority, ExactPreparingCancellationWaitsForActivationTicket)
{
  PresentationTargetAuthority authority;
  ASSERT_EQ(authority.PublishSemanticTarget(Identity(1)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = authority.Snapshot().active;
  ASSERT_TRUE(active);
  const auto generation = authority.BeginPreparing(PqIdentity(2));
  ASSERT_TRUE(generation);
  const auto ticket = authority.PrepareActivation(
      {*generation, PqIdentity(2), PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      active->generation);
  ASSERT_TRUE(ticket);

  EXPECT_EQ(authority.CancelPreparing(*generation, PqIdentity(2)),
            PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  ASSERT_TRUE(authority.CancelActivation(*ticket));
  EXPECT_EQ(authority.CancelPreparing(*generation, PqIdentity(2)),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(authority.Snapshot().active->generation, active->generation);
}

TEST(TestPresentationTargetAuthority, CancelledOrMismatchedTicketCannotPromoteCandidate)
{
  PresentationTargetAuthority authority;
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, Identity(1)}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto preparing = authority.Snapshot().preparing;
  ASSERT_TRUE(preparing);
  const PresentationTargetActivationEvidence ready{
      preparing->generation, preparing->identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(ready, std::nullopt);
  ASSERT_TRUE(ticket);

  auto forged = *ticket;
  forged.serial++;
  EXPECT_EQ(authority.CommitActivation(forged),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_TRUE(authority.CancelActivation(*ticket));
  EXPECT_EQ(authority.CommitActivation(*ticket),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_TRUE(authority.Snapshot().preparing);
  EXPECT_FALSE(authority.Snapshot().active);
}

TEST(TestPresentationTargetAuthority,
     GuiOnlySdrReplacementClosesPredecessorUseWithoutPrematurePhysicalPromotion)
{
  PresentationTargetAuthority authority;
  const auto identity = Identity(901);
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, identity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);
  ASSERT_EQ(ActivateReadyTarget(authority, initial.preparing->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessor = authority.Snapshot();
  ASSERT_TRUE(predecessor.active);
  ASSERT_EQ(predecessor.active->useAdmission, PresentationTargetUseAdmission::OPEN);

  // Output-transition-less GUI_ONLY SDR still needs a distinct physical successor target.
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, identity, true}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto staged = authority.Snapshot();
  ASSERT_TRUE(staged.active);
  ASSERT_TRUE(staged.preparing);
  EXPECT_FALSE(staged.retiring);
  ASSERT_EQ(staged.active->generation, predecessor.active->generation);
  ASSERT_EQ(staged.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  const PresentationTargetActivationEvidence ready{
      staged.preparing->generation, staged.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto successorTicket = authority.PrepareActivation(ready, staged.active->generation);
  ASSERT_TRUE(successorTicket);
  ASSERT_TRUE(authority.IsActivationTicketCurrent(*successorTicket));

  // The native runtime execution handoff closes new predecessor uses, but cannot itself
  // turn the PREPARING successor into the compositor's physically ACTIVE target.
  EXPECT_EQ(authority.CloseActiveUseAdmission(staged.active->generation, staged.active->identity),
            PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  // A forged or mismatched ticket must not close the predecessor while it is still ACTIVE.
  auto forgedTicket = *successorTicket;
  ++forgedTicket.serial;
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                forgedTicket, staged.active->identity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                *successorTicket, Identity(902)),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);
  EXPECT_EQ(authority.Snapshot().active->useAdmission, PresentationTargetUseAdmission::OPEN);
  ASSERT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                *successorTicket, staged.active->identity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto held = authority.Snapshot();
  ASSERT_TRUE(held.active);
  ASSERT_TRUE(held.preparing);
  EXPECT_EQ(held.active->generation, predecessor.active->generation);
  EXPECT_EQ(held.active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(held.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*successorTicket));
  // The ordinary API remains blocked by the outstanding ticket, even for a wrong generation.
  EXPECT_EQ(authority.CloseActiveUseAdmission(staged.preparing->generation, staged.preparing->identity),
            PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  EXPECT_EQ(authority.Snapshot().active->generation, predecessor.active->generation);

  // Only an independently authorized physical PRESENTED event may consume the exact PTA ticket.
  ASSERT_EQ(authority.CommitActivation(*successorTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto promoted = authority.Snapshot();
  ASSERT_TRUE(promoted.active);
  ASSERT_TRUE(promoted.retiring);
  EXPECT_EQ(promoted.active->generation, staged.preparing->generation);
  EXPECT_EQ(promoted.retiring->generation, predecessor.active->generation);
  EXPECT_EQ(promoted.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_FALSE(authority.IsActivationTicketCurrent(*successorTicket));
}

TEST(TestPresentationTargetAuthority, GuiOnlySdrClosureRejectsPqSuccessorAndDifferentDrawable)
{
  for (const auto& successor : {PqIdentity(903), Identity(904)})
  {
    PresentationTargetAuthority authority;
    ASSERT_EQ(authority.ReconcileCandidate(
                  {PresentationTargetCandidateAvailability::AVAILABLE, Identity(903)}),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto initial = authority.Snapshot().preparing;
    ASSERT_TRUE(initial);
    ASSERT_EQ(ActivateReadyTarget(authority, initial->generation),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto predecessor = authority.Snapshot().active;
    ASSERT_TRUE(predecessor);

    ASSERT_EQ(authority.ReconcileCandidate(
                  {PresentationTargetCandidateAvailability::AVAILABLE, successor, true}),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto preparing = authority.Snapshot().preparing;
    ASSERT_TRUE(preparing);
    const PresentationTargetActivationEvidence ready{
        preparing->generation, preparing->identity, PresentationTargetReadiness::READY,
        PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
    const auto ticket = authority.PrepareActivation(ready, predecessor->generation);
    ASSERT_TRUE(ticket);

    EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                  *ticket, predecessor->identity),
              PresentationTargetCoordinatorResult::INVALID_STATE);
    EXPECT_EQ(authority.Snapshot().active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));
  }
}

TEST(TestPresentationTargetAuthority, GuiOnlySdrClosureAcceptsExactPqVideoPredecessor)
{
  PresentationTargetAuthority authority;
  const auto predecessorIdentity = PqIdentity(905);
  const auto successorIdentity = Identity(905);

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, predecessorIdentity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);
  ASSERT_EQ(ActivateReadyTarget(authority, initial.preparing->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessor = authority.Snapshot().active;
  ASSERT_TRUE(predecessor);
  ASSERT_EQ(predecessor->useAdmission, PresentationTargetUseAdmission::OPEN);

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, successorIdentity, true}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto staged = authority.Snapshot();
  ASSERT_TRUE(staged.preparing);
  const PresentationTargetActivationEvidence ready{
      staged.preparing->generation, staged.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(ready, predecessor->generation);
  ASSERT_TRUE(ticket);

  auto forged = *ticket;
  ++forged.serial;
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                forged, predecessorIdentity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                *ticket, Identity(906)),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);
  EXPECT_EQ(authority.Snapshot().active->useAdmission, PresentationTargetUseAdmission::OPEN);

  ASSERT_EQ(authority.CloseActiveUseAdmissionForGuiSdrSuccessor(
                *ticket, predecessorIdentity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto held = authority.Snapshot();
  ASSERT_TRUE(held.active);
  ASSERT_TRUE(held.preparing);
  EXPECT_EQ(held.active->identity, predecessorIdentity);
  EXPECT_EQ(held.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(held.active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(held.preparing->identity, successorIdentity);
  EXPECT_EQ(held.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));

  ASSERT_EQ(authority.CommitActivation(*ticket), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto promoted = authority.Snapshot();
  ASSERT_TRUE(promoted.active);
  ASSERT_TRUE(promoted.retiring);
  EXPECT_EQ(promoted.active->identity, successorIdentity);
  EXPECT_EQ(promoted.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(promoted.retiring->identity, predecessorIdentity);
  EXPECT_EQ(promoted.retiring->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(promoted.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
}

TEST(TestPresentationTargetAuthority, GuiOnlySdrGeometryClosureRequiresExactDrawableOnlySuccessor)
{
  PresentationTargetAuthority authority;
  const auto predecessorIdentity = Identity(1001);
  auto successorIdentity = predecessorIdentity;
  successorIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{1002};

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, predecessorIdentity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);
  ASSERT_EQ(ActivateReadyTarget(authority, initial.preparing->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessor = authority.Snapshot().active;
  ASSERT_TRUE(predecessor);
  ASSERT_EQ(predecessor->useAdmission, PresentationTargetUseAdmission::OPEN);

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, successorIdentity, true}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto staged = authority.Snapshot();
  ASSERT_TRUE(staged.preparing);
  const PresentationTargetActivationEvidence ready{
      staged.preparing->generation, staged.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(ready, predecessor->generation);
  ASSERT_TRUE(ticket);

  auto forged = *ticket;
  ++forged.serial;
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
                forged, predecessor->identity),
            PresentationTargetCoordinatorResult::STALE_GENERATION);
  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
                *ticket, Identity(1003)),
            PresentationTargetCoordinatorResult::IDENTITY_MISMATCH);

  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
                *ticket, predecessor->identity),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(authority.Snapshot().active->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(authority.Snapshot().preparing->identity, successorIdentity);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));
  EXPECT_EQ(authority.CommitActivation(*ticket), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto promoted = authority.Snapshot();
  ASSERT_TRUE(promoted.active);
  ASSERT_TRUE(promoted.retiring);
  EXPECT_EQ(promoted.active->identity, successorIdentity);
  EXPECT_EQ(promoted.retiring->identity, predecessorIdentity);
}

TEST(TestPresentationTargetAuthority, GuiOnlySdrGeometryClosureRejectsOutputContractChange)
{
  PresentationTargetAuthority authority;
  const auto predecessorIdentity = Identity(1011);
  auto successorIdentity = predecessorIdentity;
  successorIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{1012};
  successorIdentity.output.range = OutputColorRange::LIMITED;

  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, predecessorIdentity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto initial = authority.Snapshot();
  ASSERT_TRUE(initial.preparing);
  ASSERT_EQ(ActivateReadyTarget(authority, initial.preparing->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto predecessor = authority.Snapshot().active;
  ASSERT_TRUE(predecessor);
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, successorIdentity, true}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto staged = authority.Snapshot();
  ASSERT_TRUE(staged.preparing);
  const PresentationTargetActivationEvidence ready{
      staged.preparing->generation, staged.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = authority.PrepareActivation(ready, predecessor->generation);
  ASSERT_TRUE(ticket);

  EXPECT_EQ(authority.CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
                *ticket, predecessor->identity),
            PresentationTargetCoordinatorResult::INVALID_STATE);
  EXPECT_EQ(authority.Snapshot().active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_TRUE(authority.IsActivationTicketCurrent(*ticket));
}

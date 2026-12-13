#include "VulkanPqSurfaceActivationTestSupport.h"

using namespace KODI::RENDERING::VULKAN;

TEST_F(VulkanPqSurfaceActivationTest,
     OwnerTaskAcceptanceIsNotMarshalAndExactMarshalGatesFirstPresent)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  EXPECT_FALSE(activation.CanArm(identity, false, true));
  EXPECT_FALSE(activation.CanArm(identity, true, false));
  EXPECT_TRUE(activation.CanArm(identity, true, true));
  ASSERT_TRUE(activation.Arm(identity));

  EXPECT_EQ(activation.Phase(), VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED);
  EXPECT_FALSE(activation.CanPresentFirst(identity, true));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(
      KODI::WINDOWING::PresentationSurfaceIdentity{identity.target.surface.generation + 1}));

  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  EXPECT_FALSE(activation.CanPresentFirst(identity, false));
  EXPECT_TRUE(activation.CanPresentFirst(identity, true));

  auto staleTarget = identity;
  ++staleTarget.target.swapchainGeneration;
  EXPECT_FALSE(activation.CanPresentFirst(staleTarget, true));
  EXPECT_TRUE(activation.MarkFirstPresentationSubmitted(identity));
  EXPECT_FALSE(activation.MarkFirstPresentationSubmitted(identity));
  EXPECT_EQ(activation.Phase(), VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED);
  EXPECT_TRUE(activation.HasFirstPresentation(identity));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(
      KODI::WINDOWING::PresentationSurfaceIdentity{identity.target.surface.generation + 1}));
  EXPECT_FALSE(activation.CanArm(identity, true, true)); // Steady-state frame: no reattachment.
}

TEST_F(VulkanPqSurfaceActivationTest, SdrSuccessorUnsetsCommittedPqDescriptionExactlyOnce)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  const VulkanSdrDescriptionSettlementIdentity settlement{
      identity.description.runtimeCandidate, identity.description.runtimeGeneration,
      identity.target.surface, identity.target.drawable,
      identity.target.presentationGeneration, identity.target.swapchainGeneration, 44, 55};
  const auto otherSurface =
      KODI::WINDOWING::PresentationSurfaceIdentity{identity.target.surface.generation + 1};

  // Nothing has been committed yet: an SDR runtime has no description to retire.
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.RecordDescriptionUnsetIssued(settlement));
  EXPECT_FALSE(activation.MarkDescriptionUnset(settlement));

  ASSERT_TRUE(activation.Arm(identity));
  // A pending attachment owns the next commit; an SDR unset must not race it.
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.RecordDescriptionUnsetIssued(settlement));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(identity));

  EXPECT_TRUE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(otherSurface));
  auto wrongSurfaceSettlement = settlement;
  wrongSurfaceSettlement.surface = otherSurface;
  EXPECT_FALSE(activation.RecordDescriptionUnsetIssued(wrongSurfaceSettlement));

  ASSERT_TRUE(activation.RecordDescriptionUnsetIssued(settlement));
  EXPECT_TRUE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_TRUE(activation.HasOpenSdrDescriptionSettlement(identity.target.surface));
  EXPECT_FALSE(activation.MarkDescriptionUnset(wrongSurfaceSettlement));
  ASSERT_TRUE(activation.MarkDescriptionUnset(settlement));
  EXPECT_EQ(activation.Phase(), VulkanPqSurfaceActivationPhase::IDLE);
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.MarkDescriptionUnset(settlement)); // once only
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(identity.target.surface));

  // The untagged surface needs a fresh attachment before PQ is presented again.
  EXPECT_FALSE(activation.HasFirstPresentation(identity));
  EXPECT_TRUE(activation.CanArm(identity, true, true));
}

TEST_F(VulkanPqSurfaceActivationTest,
       RetiredSdrTargetTransfersOnlyExactSurfaceSettlement)
{
  using namespace KODI::VIDEO;

  VulkanPqSurfaceActivation activation;
  const auto pq = MakePqSurfaceActivationIdentity();

  ASSERT_TRUE(activation.Arm(pq));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(pq));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(pq));

  const VulkanSdrDescriptionSettlementIdentity previous{
      pq.description.runtimeCandidate, pq.description.runtimeGeneration,
      pq.target.surface, pq.target.drawable,
      pq.target.presentationGeneration + 1,
      pq.target.swapchainGeneration + 1, 44, 55};

  ASSERT_TRUE(activation.RecordDescriptionUnsetIssued(previous));

  const PresentationTargetIdentity target{
      previous.surface,
      previous.drawable,
      {OutputSurfaceEncoding::SDR,
       OutputColorPrimaries::BT709,
       OutputColorTransfer::SDR,
       OutputColorRange::FULL,
       OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};

  const PresentationTargetInstance retired{
      target,
      {previous.targetGeneration},
      PresentationTargetLifecycle::TERMINAL,
      PresentationTargetUseAdmission::CLOSED};

  ASSERT_TRUE(retired.IsStructurallyValid());

  auto successor = previous;
  ++successor.runtimeOwner.value;
  ++successor.runtimeGeneration;
  ++successor.targetGeneration;
  ++successor.swapchainGeneration;
  ++successor.feedbackId;
  ++successor.imageGeneration;

  // The ordinary same-runtime rebind must still reject this successor.
  EXPECT_FALSE(activation.CanRecordDescriptionUnsetIssued(successor));
  EXPECT_FALSE(activation.RebindDescriptionUnsetFeedback(successor));

  auto wrong = retired;
  wrong.lifecycle = PresentationTargetLifecycle::PREPARING;
  EXPECT_FALSE(activation.RebindRetiredDescriptionUnsetFeedback(successor, wrong));

  wrong = retired;
  wrong.useAdmission = PresentationTargetUseAdmission::OPEN;
  EXPECT_FALSE(activation.RebindRetiredDescriptionUnsetFeedback(successor, wrong));

  wrong = retired;
  ++wrong.generation.value;
  EXPECT_FALSE(activation.RebindRetiredDescriptionUnsetFeedback(successor, wrong));

  auto foreign = successor;
  ++foreign.surface.generation;
  EXPECT_FALSE(activation.RebindRetiredDescriptionUnsetFeedback(foreign, retired));

  foreign = successor;
  ++foreign.drawable.value;
  EXPECT_FALSE(activation.RebindRetiredDescriptionUnsetFeedback(foreign, retired));

  EXPECT_EQ(activation.SdrDescriptionSettlement(), previous);
  EXPECT_TRUE(activation.SurfaceCarriesCommittedDescription(previous.surface));

  ASSERT_TRUE(activation.RebindRetiredDescriptionUnsetFeedback(successor, retired));

  EXPECT_EQ(activation.SdrDescriptionSettlement(), successor);
  EXPECT_FALSE(activation.MarkDescriptionUnset(previous));
  EXPECT_TRUE(activation.SurfaceCarriesCommittedDescription(previous.surface));

  ASSERT_TRUE(activation.MarkDescriptionUnset(successor));

  EXPECT_FALSE(activation.HasOpenSdrDescriptionSettlement(previous.surface));
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(previous.surface));
  EXPECT_FALSE(activation.MarkDescriptionUnset(successor));
}

TEST_F(VulkanPqSurfaceActivationTest, PoisonedSurfaceIsNeverUnsetBySdrSuccessor)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  const VulkanSdrDescriptionSettlementIdentity settlement{
      identity.description.runtimeCandidate, identity.description.runtimeGeneration,
      identity.target.surface, identity.target.drawable,
      identity.target.presentationGeneration, identity.target.swapchainGeneration, 44, 55};
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(identity));
  activation.PoisonSurface(identity.target.surface);
  EXPECT_FALSE(activation.RecordDescriptionUnsetIssued(settlement));
  EXPECT_FALSE(activation.MarkDescriptionUnset(settlement));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
}

TEST_F(VulkanPqSurfaceActivationTest, StaleCandidateBeforeMarshalCanBeCanceledAndReplaced)
{
  VulkanPqSurfaceActivation activation;
  const auto oldIdentity = MakePqSurfaceActivationIdentity(1, 2, 3, 4, 5, 6);
  const auto replacement = MakePqSurfaceActivationIdentity(2, 3, 3, 4, 7, 8);

  ASSERT_TRUE(activation.Arm(oldIdentity));
  ASSERT_TRUE(activation.CancelBeforeMarshal(oldIdentity));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(oldIdentity.target.surface));
  ASSERT_TRUE(activation.Arm(replacement));
  EXPECT_FALSE(activation.CanPresentFirst(oldIdentity, true));
  EXPECT_FALSE(activation.CanPresentFirst(replacement, true));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(replacement.target.surface));
}

TEST_F(VulkanPqSurfaceActivationTest,
     PostMarshalFailurePoisonsOnlyExactSurfaceUntilSurfaceDestruction)
{
  VulkanPqSurfaceActivation activation;
  const auto oldIdentity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(oldIdentity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(oldIdentity));
  ASSERT_TRUE(activation.PoisonAfterMarshal(oldIdentity));

  EXPECT_TRUE(activation.IsPoisonedSurface(oldIdentity.target.surface));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(oldIdentity.target.surface));
  EXPECT_FALSE(activation.Arm(oldIdentity));

  const auto newSurfaceIdentity = MakePqSurfaceActivationIdentity(2, 3, 30, 31, 32, 33);
  ASSERT_TRUE(activation.Arm(newSurfaceIdentity));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(oldIdentity.target.surface));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(newSurfaceIdentity.target.surface));
  activation.ForgetDestroyedSurface(oldIdentity.target.surface);
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(oldIdentity.target.surface));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(newSurfaceIdentity.target.surface));
}

TEST_F(VulkanPqSurfaceActivationTest, UncertainAttachmentMutationFailsClosedForExactSurface)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.PoisonUncertainMutation(identity));
  EXPECT_EQ(activation.Phase(), VulkanPqSurfaceActivationPhase::POISONED);
  EXPECT_FALSE(activation.CanPresentFirst(identity, true));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(
      KODI::WINDOWING::PresentationSurfaceIdentity{identity.target.surface.generation + 1}));
}

TEST_F(VulkanPqSurfaceActivationTest, SubmittedButUnreconciledTransitionFailsClosed)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));

  // Models the production guard when queue presentation was accepted but the exact transition
  // could not be advanced to its PQ first-present-submitted state.
  activation.PoisonSurface(identity.target.surface);
  EXPECT_EQ(activation.Phase(), VulkanPqSurfaceActivationPhase::POISONED);
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
  EXPECT_FALSE(activation.HasFirstPresentation(identity));
}

TEST_F(VulkanPqSurfaceActivationTest, StaleDrawableAfterMarshalBlocksThatSurface)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));

  auto replacementTarget = identity;
  ++replacementTarget.target.drawable.value;
  ++replacementTarget.target.presentationGeneration;
  ++replacementTarget.target.swapchainGeneration;
  EXPECT_FALSE(activation.CanPresentFirst(replacementTarget, true));
  activation.PoisonSurface(identity.target.surface);
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(identity.target.surface));
  EXPECT_FALSE(activation.CanArm(replacementTarget, true, true));
}

// F10: linear SDR reuses this activation authority. Its first commit records the explicit
// reference white so only an equivalent committed linear SDR description can be reused, and a
// nonlinear SDR successor still sees a committed description that it must unset.
TEST_F(VulkanPqSurfaceActivationTest, LinearSdrFirstPresentRecordsReferenceWhiteAndRequiresUnset)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  EXPECT_FALSE(activation.MarkFirstPresentationSubmitted(identity, 0U)); // never a zero white
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(identity, 203U));

  EXPECT_TRUE(activation.HasFirstPresentation(identity));
  EXPECT_TRUE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_EQ(activation.CommittedLinearSdrReferenceWhiteNits(identity.target.surface),
            std::optional<uint32_t>{203U});

  // A nonlinear SDR successor must still unset the committed linear description.
  const VulkanSdrDescriptionSettlementIdentity settlement{
      identity.description.runtimeCandidate, identity.description.runtimeGeneration + 1,
      identity.target.surface, identity.target.drawable,
      identity.target.presentationGeneration + 1, identity.target.swapchainGeneration + 1, 70,
      71};
  ASSERT_TRUE(activation.CanRecordDescriptionUnsetIssued(settlement));
  ASSERT_TRUE(activation.RecordDescriptionUnsetIssued(settlement));
  ASSERT_TRUE(activation.MarkDescriptionUnset(settlement));
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.CommittedLinearSdrReferenceWhiteNits(identity.target.surface).has_value());
}

TEST_F(VulkanPqSurfaceActivationTest, CommittedLinearSdrDescriptionReuseIsExactAndFailsClosed)
{
  VulkanPqSurfaceActivation activation;
  const auto committed = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(committed));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(committed));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(committed, 203U));

  // Same runtime, later swapchain realization of the same surface/drawable.
  auto realization = committed;
  ++realization.target.swapchainGeneration;
  ++realization.target.presentationGeneration;
  EXPECT_FALSE(activation.HasFirstPresentation(realization));
  EXPECT_TRUE(activation.CanReuseCommittedLinearSdrDescription(realization, 203U));

  // A retained linear predecessor resuming over an equivalent committed description.
  const auto predecessor = MakePqSurfaceActivationIdentity(9, 10);
  EXPECT_TRUE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 203U));
  // Different reference white: pixels would be misinterpreted.
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 100U));
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 0U));
  // Different drawable or surface never reuses.
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(
      MakePqSurfaceActivationIdentity(1, 2, 3, 99), 203U));
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(
      MakePqSurfaceActivationIdentity(1, 2, 98, 4), 203U));

  // A pending description transition owns the next commit.
  const auto successor = MakePqSurfaceActivationIdentity(11, 12);
  ASSERT_TRUE(activation.Arm(successor));
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 203U));
  ASSERT_TRUE(activation.CancelBeforeMarshal(successor));
  EXPECT_TRUE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 203U));

  // An issued unset owns the surface description until settled.
  const VulkanSdrDescriptionSettlementIdentity settlement{
      committed.description.runtimeCandidate, committed.description.runtimeGeneration,
      committed.target.surface, committed.target.drawable,
      committed.target.presentationGeneration, committed.target.swapchainGeneration, 44, 55};
  ASSERT_TRUE(activation.RecordDescriptionUnsetIssued(settlement));
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(predecessor, 203U));
}

TEST_F(VulkanPqSurfaceActivationTest, PqCommitNeverQualifiesAsReusableLinearSdrDescription)
{
  VulkanPqSurfaceActivation activation;
  const auto linear = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(linear));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(linear));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(linear, 203U));

  // A PQ successor replaces the committed description; the linear predecessor cannot resume.
  const auto pq = MakePqSurfaceActivationIdentity(7, 8);
  ASSERT_TRUE(activation.Arm(pq));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(pq));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(pq));
  EXPECT_FALSE(activation.CommittedLinearSdrReferenceWhiteNits(pq.target.surface).has_value());
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(linear, 203U));
}

TEST_F(VulkanPqSurfaceActivationTest, RuntimeUnsetWitnessReleaseAllowsExactRebindOnly)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(identity, 203U));

  const VulkanSdrDescriptionSettlementIdentity issued{
      KODI::VIDEO::OutputOwnerInstanceIdentity{20}, 21, identity.target.surface,
      identity.target.drawable, 22, 23, 100, 101};
  ASSERT_TRUE(activation.RecordDescriptionUnsetIssued(issued));
  EXPECT_FALSE(activation.HasReleasedDescriptionUnsetWitness(identity.target.surface));

  auto other = issued;
  other.feedbackId = 999;
  EXPECT_FALSE(activation.ReleaseDescriptionUnsetWitness(other));
  ASSERT_TRUE(activation.ReleaseDescriptionUnsetWitness(issued));
  EXPECT_TRUE(activation.HasReleasedDescriptionUnsetWitness(identity.target.surface));

  // The next exact submission of the same runtime/target becomes the witness, no second unset.
  auto next = issued;
  next.feedbackId = 102;
  next.imageGeneration = 103;
  ASSERT_TRUE(activation.RebindDescriptionUnsetFeedback(next));
  EXPECT_FALSE(activation.HasReleasedDescriptionUnsetWitness(identity.target.surface));
  EXPECT_FALSE(activation.MarkDescriptionUnset(issued)); // released witness cannot settle
  ASSERT_TRUE(activation.MarkDescriptionUnset(next));
  EXPECT_FALSE(activation.SurfaceCarriesCommittedDescription(identity.target.surface));
  EXPECT_FALSE(activation.HasReleasedDescriptionUnsetWitness(identity.target.surface));
}

TEST_F(VulkanPqSurfaceActivationTest, DestroyedSurfaceForgetsLinearSdrCommitFacts)
{
  VulkanPqSurfaceActivation activation;
  const auto identity = MakePqSurfaceActivationIdentity();
  ASSERT_TRUE(activation.Arm(identity));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(identity));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(identity, 203U));
  activation.ForgetDestroyedSurface(identity.target.surface);
  EXPECT_FALSE(activation.CommittedLinearSdrReferenceWhiteNits(identity.target.surface).has_value());
  EXPECT_FALSE(activation.CanReuseCommittedLinearSdrDescription(identity, 203U));
}

TEST_F(VulkanPqSurfaceActivationTest,
       InitialDescriptionReplacementRetainsCommitBarrierUntilNewMarshal)
{
  VulkanPqSurfaceActivation activation;
  const auto previous = MakePqSurfaceActivationIdentity();
  auto successor = previous;
  ++successor.description.runtimeCandidate.value;
  ++successor.description.drawable.value;
  ++successor.target.drawable.value;
  ++successor.target.presentationGeneration;
  ++successor.target.swapchainGeneration;
  ASSERT_TRUE(activation.Arm(previous));
  EXPECT_FALSE(activation.CanReplaceUncommittedDescription(previous, successor));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(previous));
  EXPECT_FALSE(activation.CanReplaceUncommittedDescription(previous, previous));
  auto wrongSurface = successor;
  ++wrongSurface.target.surface.generation;
  ++wrongSurface.description.surface.generation;
  EXPECT_FALSE(activation.CanReplaceUncommittedDescription(previous, wrongSurface));
  ASSERT_TRUE(activation.ReplaceUncommittedDescription(previous, successor));
  EXPECT_TRUE(activation.ReplacingUncommittedDescription());
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
  EXPECT_FALSE(activation.CanPresentFirst(previous, true));
  EXPECT_FALSE(activation.CanPresentFirst(successor, true));
  EXPECT_FALSE(activation.MarkDescriptionMarshalled(previous));
  EXPECT_FALSE(activation.CancelBeforeMarshal(successor));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(successor));
  EXPECT_FALSE(activation.ReplacingUncommittedDescription());
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
  ASSERT_TRUE(activation.MarkFirstPresentationSubmitted(successor, 220U));
  EXPECT_TRUE(activation.HasFirstPresentation(successor));
  EXPECT_FALSE(activation.HasFirstPresentation(previous));
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
}

TEST_F(VulkanPqSurfaceActivationTest,
       InitialDescriptionReplacementFailureNeverReleasesPendingSurface)
{
  VulkanPqSurfaceActivation activation;
  const auto previous = MakePqSurfaceActivationIdentity();
  auto successor = previous;
  ++successor.description.runtimeCandidate.value;
  ++successor.description.drawable.value;
  ++successor.target.drawable.value;
  ++successor.target.presentationGeneration;
  ++successor.target.swapchainGeneration;
  ASSERT_TRUE(activation.Arm(previous));
  ASSERT_TRUE(activation.MarkDescriptionMarshalled(previous));
  ASSERT_TRUE(activation.ReplaceUncommittedDescription(previous, successor));
  EXPECT_FALSE(activation.CancelBeforeMarshal(successor));
  ASSERT_TRUE(activation.PoisonUncertainMutation(successor));
  EXPECT_TRUE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
  EXPECT_FALSE(activation.CanPresentFirst(successor, true));
  activation.ForgetDestroyedSurface(previous.target.surface);
  EXPECT_FALSE(activation.ReplacingUncommittedDescription());
  EXPECT_FALSE(activation.ShouldDeferSurfaceCommit(previous.target.surface));
}

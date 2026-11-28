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

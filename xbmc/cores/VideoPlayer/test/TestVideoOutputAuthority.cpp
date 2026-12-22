/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoOutputAuthority.h"

#include <algorithm>
#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace KODI::VIDEO
{
class VideoOutputAuthorityTestAccess
{
public:
  static VideoOutputCoordinator& Coordinator(VideoOutputAuthority& authority)
  {
    return authority.m_coordinator;
  }

  static void SetMailboxGenerations(CurrentOutputAuthorizationMailbox& mailbox,
                                    uint64_t mailboxGeneration,
                                    uint64_t qualificationGeneration)
  {
    mailbox.m_mailboxGeneration = mailboxGeneration;
    mailbox.m_qualificationGeneration = qualificationGeneration;
  }

  static void SetObservationGeneration(VideoOutputAuthority& authority, uint64_t generation)
  {
    authority.m_observationGeneration = generation;
  }

  static void InjectAbandonedGuiOwner(VideoOutputAuthority& authority,
                                     OutputTransitionCorrelation correlation,
                                     OutputOwnerInstanceIdentity owner,
                                     uint64_t resourceGeneration,
                                     OutputResourceToken token,
                                     OutputOwnerBindingLifecycle lifecycle =
                                         OutputOwnerBindingLifecycle::PENDING,
                                     OutputActiveOwnerIdentity current = {})
  {
    authority.m_ownerBindings.push_back(
        {correlation, current, OutputResourceKind::GUI_COMPOSITE,
         OutputResourceRequirement::Ready(token), resourceGeneration,
         owner, owner, lifecycle});
  }

  static void InjectAbandonedMetadataOwner(
      VideoOutputAuthority& authority,
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity owner,
      uint64_t resourceGeneration,
      OutputResourceToken token,
      OutputOwnerBindingLifecycle lifecycle = OutputOwnerBindingLifecycle::PENDING,
      OutputActiveOwnerIdentity current = {})
  {
    authority.m_ownerBindings.push_back(
        {correlation, current, OutputResourceKind::METADATA,
         OutputResourceRequirement::Ready(token), resourceGeneration,
         owner, owner, lifecycle});
  }

  static OutputOwnerBindingLifecycle BindingLifecycle(const VideoOutputAuthority& authority,
                                                     size_t index = 0)
  {
    return authority.m_ownerBindings.at(index).lifecycle;
  }

  static void AdvanceOwnerBindingRevision(VideoOutputAuthority& authority)
  {
    authority.BumpOwnerBindingRevision();
  }

  static bool RemoveOwnerBinding(VideoOutputAuthority& authority,
                                 OutputActiveOwnerIdentity owner,
                                 OutputResourceKind kind)
  {
    const auto found = std::find_if(authority.m_ownerBindings.begin(), authority.m_ownerBindings.end(),
                                    [&](const auto& binding)
                                    {
                                      return binding.currentOwner == owner &&
                                             binding.kind == kind &&
                                             binding.lifecycle ==
                                                 OutputOwnerBindingLifecycle::ACTIVE;
                                    });
    if (found == authority.m_ownerBindings.end())
      return false;
    authority.m_ownerBindings.erase(found);
    authority.BumpOwnerBindingRevision();
    return true;
  }

  static void RestoreSealedBinding(VideoOutputAuthority& authority,
                                  const OutputOwnerBindingPromotionTicket::SealedBinding& sealed)
  {
    authority.m_ownerBindings.at(sealed.index) = sealed.binding;
  }

  static void ChangeSealedBindingLifecycle(VideoOutputAuthority& authority,
                                           const OutputOwnerBindingPromotionTicket::SealedBinding& sealed,
                                           OutputOwnerBindingLifecycle lifecycle)
  {
    authority.m_ownerBindings.at(sealed.index).lifecycle = lifecycle;
  }

  static void SetActiveSurfaceBindingResourceGeneration(
      VideoOutputAuthority& authority,
      OutputActiveOwnerIdentity owner,
      std::optional<uint64_t> resourceGeneration)
  {
    for (auto& binding : authority.m_ownerBindings)
    {
      if (binding.currentOwner == owner && binding.kind == OutputResourceKind::SURFACE &&
          binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE)
        binding.ownerResourceGeneration = resourceGeneration;
    }
  }

  static OutputCoordinatorResult BeginDestructiveActivation(
      VideoOutputAuthority& authority, uint64_t transitionGeneration)
  {
    return authority.m_coordinator.BeginDestructiveActivation(transitionGeneration);
  }

  static OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      VideoOutputAuthority& authority,
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition)
  {
    return authority.m_coordinator.RecordPreviousSurfaceDisposition(
        transitionGeneration, activationAttemptGeneration, disposition);
  }

  static OutputCoordinatorResult Activate(VideoOutputAuthority& authority,
                                          uint64_t transitionGeneration,
                                          OutputResourceToken surfaceToken,
                                          uint64_t activationAttemptGeneration)
  {
    return authority.m_coordinator.Activate(transitionGeneration, surfaceToken,
                                           activationAttemptGeneration);
  }

  static OutputCoordinatorResult PrepareActivation(
      VideoOutputAuthority& authority,
      uint64_t transitionGeneration,
      OutputResourceToken surfaceToken,
      uint64_t activationAttemptGeneration,
      OutputCoordinatorActivationTicket& ticket)
  {
    return authority.m_coordinator.PrepareActivation(transitionGeneration, surfaceToken,
                                                     activationAttemptGeneration, ticket);
  }

  static void CommitActivation(VideoOutputAuthority& authority,
                               OutputCoordinatorActivationTicket ticket)
  {
    authority.m_coordinator.CommitActivation(ticket);
  }

  static OutputCoordinatorResult AdoptBaseline(VideoOutputAuthority& authority,
                                                const OutputExistingPhysicalBaselineFacts& facts,
                                                const VideoOutputContracts& contracts)
  {
    return authority.AdoptExistingPhysicalBaseline(facts, contracts);
  }

  static OutputCoordinatorResult AdoptVideoGuiBaseline(
      VideoOutputAuthority& authority,
      const OutputExistingPhysicalBaselineFacts& facts,
      const VideoOutputContracts& contracts,
      uint64_t metadataGeneration,
      uint64_t targetGeneration,
      uint64_t guiGeneration)
  {
    const auto surface = authority.m_coordinator.AllocateResourceToken();
    const auto metadata = authority.m_coordinator.AllocateResourceToken();
    const auto target = authority.m_coordinator.AllocateResourceToken();
    const auto runtimeTarget = authority.m_coordinator.AllocateResourceToken();
    const auto gui = authority.m_coordinator.AllocateResourceToken();
    const auto outputGeneration = authority.m_coordinator.AllocateOutputGeneration();
    const auto owner = authority.m_coordinator.AllocateActiveOwnerIdentity();
    if (!surface || !metadata || !target || !runtimeTarget || !gui || !outputGeneration || !owner)
      return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};

    OutputResourceTokens resources;
    resources.surface = *surface;
    resources.metadata = OutputResourceRequirement::Ready(*metadata);
    resources.target = OutputResourceRequirement::Ready(*target);
    resources.runtimeOutputTarget = OutputResourceRequirement::Ready(*runtimeTarget);
    resources.gui = OutputResourceRequirement::Ready(*gui);

    ActiveOutputRecord active;
    active.outputGeneration = *outputGeneration;
    active.transitionGeneration = 0;
    active.targetUse = facts.targetUse;
    active.contracts = contracts;
    active.resources = resources;
    active.physicalAvailability = ActiveOutputRecord::PhysicalAvailability::DRAWABLE;
    active.ownerIdentity = *owner;
    active.transitionProvenance.reset();
    authority.m_coordinator.m_active = std::move(active);

    authority.m_ownerBindings.push_back(
        {std::nullopt, *owner, OutputResourceKind::SURFACE,
         OutputResourceRequirement::Ready(*surface), facts.swapchainGeneration,
         facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
    authority.m_ownerBindings.push_back(
        {std::nullopt, *owner, OutputResourceKind::METADATA,
         OutputResourceRequirement::Ready(*metadata), metadataGeneration,
         facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
    authority.m_ownerBindings.push_back(
        {std::nullopt, *owner, OutputResourceKind::RENDER_TARGET,
         OutputResourceRequirement::Ready(*target), targetGeneration,
         facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
    authority.m_ownerBindings.push_back(
        {std::nullopt, *owner, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
         OutputResourceRequirement::Ready(*runtimeTarget), std::nullopt,
         facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
    authority.m_ownerBindings.push_back(
        {std::nullopt, *owner, OutputResourceKind::GUI_COMPOSITE,
         OutputResourceRequirement::Ready(*gui), guiGeneration,
         facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
    authority.BumpOwnerBindingRevision();
    return {OutputCoordinatorResultCode::ADOPTED_BASELINE, 0, *outputGeneration};
  }
};
} // namespace KODI::VIDEO

namespace
{
VideoOutputPolicyContract Policy(OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  VideoOutputPolicyContract policy;
  policy.desiredOutput.encoding = encoding;
  policy.desiredOutput.mode =
      encoding == OutputEncoding::SDR_BT709 ? VideoOutputMode::SDR : VideoOutputMode::HDR_PQ;
  if (encoding == OutputEncoding::PQ_BT2020)
  {
    policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
    policy.desiredOutput.renderTarget.luminanceSource =
        HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  }
  policy.rendererGeneration = 1;
  policy.displayGeneration = 2;
  policy.settingsGeneration = 3;
  return policy;
}

VideoOutputAdapterPreparation Preparation(OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  VideoOutputAdapterPreparation preparation;
  const bool sdr = encoding == OutputEncoding::SDR_BT709;
  preparation.surface = {4, sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                         static_cast<uint8_t>(sdr ? 8 : 10), OutputColorRange::FULL,
                         OutputPreparationSupport::UNSUPPORTED};
  preparation.metadata = {5,
                          sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                          sdr ? OutputColorPrimaries::BT709 : OutputColorPrimaries::BT2020,
                          sdr ? OutputColorTransfer::SDR : OutputColorTransfer::PQ,
                          OutputColorRange::FULL,
                          OutputPreparationSupport::SUPPORTED,
                          OutputPreparationSupport::UNSUPPORTED,
                          15};
  preparation.target = {6,
                        7,
                        encoding,
                        OutputColorRange::FULL,
                        1920,
                        1080,
                        VideoRenderTargetFormat::RGBA16_FLOAT,
                        OutputPreparationSupport::UNSUPPORTED};
  preparation.gui = {8, sdr ? GuiCompositeEncoding::SDR_DIRECT : GuiCompositeEncoding::SDR_IN_PQ,
                     203.0F, OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  return preparation;
}

CurrentOutputAuthorizationCommand Command(uint64_t sequence = 1,
                                          OutputEncoding encoding = OutputEncoding::PQ_BT2020)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = {
      OutputAuthorizationOwner::PRESENTATION, {1, sequence, 9}, {1, sequence}, 1, 2, 3,
      std::nullopt};
  command.policy = Policy(encoding);
  command.preparation = Preparation(encoding);
  return command;
}

CurrentOutputAuthorizationCommand NativeSdrCommand(uint64_t sequence = 1)
{
  auto command = Command(sequence, OutputEncoding::SDR_BT709);
  command.preparation->metadata.kind = OutputMetadataPreparationKind::NATIVE_SDR;
  command.preparation->metadata.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
  command.preparation->metadata.preparedResourceGeneration = 0;
  return command;
}

PresentationTargetIdentity RuntimeTarget(uint64_t surface, uint64_t drawable, bool pq);

CurrentOutputAuthorizationCommand GamescopeWsiPqCandidateCommand()
{
  auto command = Command();
  command.policy.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  command.policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::NOT_PROVEN;
  command.policy.desiredOutput.outputSignal.staticMetadata = {};
  command.preparation->metadata.kind = OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10;
  command.preparation->metadata.preparedResourceGeneration = 0;
  command.preparation->gui.preparedResourceGeneration = 7;

  VideoOutputPreparationCandidateScope scope;
  scope.sourceIdentity = command.authorization.identity;
  scope.intentGeneration = 5;
  scope.rendererGeneration = command.policy.rendererGeneration;
  scope.displayGeneration = command.policy.displayGeneration;
  scope.settingsGeneration = command.policy.settingsGeneration;
  scope.presentationGeneration = {40};
  scope.presentationIdentity = RuntimeTarget(20, 30, true);
  scope.runtimeCandidateOwner = {8101};
  scope.runtimeGeneration = 7;
  scope.outputPolicy = {90, 1};
  scope.outputEnvironment = {2, 3};
  scope.executionContextGeneration = 4;
  scope.imageDescriptionResourceGeneration = 0;
  scope.desiredOutputState = command.policy.desiredOutput;
  auto& witness = scope.gamescopeWsiHdr10.emplace();
  witness.connectionGeneration = 1;
  witness.outputGeneration = 2;
  witness.controlBindingGeneration = 3;
  witness.controlDisplayInfoGeneration = 4;
  witness.transportSurfaceGeneration = 5;
  witness.surfaceGeneration = scope.presentationIdentity.surface.generation;
  witness.drawableGeneration = scope.presentationIdentity.drawable.value;
  witness.runtimeOwner = scope.runtimeCandidateOwner;
  witness.runtimeGeneration = scope.runtimeGeneration;
  witness.executionContextGeneration = scope.executionContextGeneration;
  witness.outputPolicy = scope.outputPolicy;
  witness.outputEnvironment = scope.outputEnvironment;

  command.authorization.targetUse =
      PresentationTargetUseCorrelation{scope.presentationGeneration, scope.presentationIdentity};
  command.candidatePreparationScope = scope;
  return command;
}

PresentationTargetIdentity RuntimeTarget(uint64_t surface, uint64_t drawable, bool pq)
{
  const auto projection = PresentationTargetOutputProjection{
      pq ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR,
      pq ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709,
      pq ? OutputColorTransfer::PQ : OutputColorTransfer::SDR,
      OutputColorRange::FULL,
      pq ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}

VideoOutputContracts RuntimeContracts(bool pq, uint32_t width = 1920, uint32_t height = 1080,
                                      uint64_t executionContext = 4)
{
  VideoOutputContracts contracts;
  contracts.surface = {pq ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR,
                       static_cast<uint8_t>(pq ? 10 : 8), OutputColorRange::FULL};
  contracts.metadata.encoding = contracts.surface.encoding;
  contracts.metadata.primaries = pq ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709;
  contracts.metadata.transfer = pq ? OutputColorTransfer::PQ : OutputColorTransfer::SDR;
  contracts.gui = {pq ? GuiCompositeEncoding::SDR_IN_PQ : GuiCompositeEncoding::SDR_DIRECT,
                   203.0F, OutputColorRange::FULL};
  contracts.participants = OutputParticipantComposition::GUI_ONLY;
  contracts.videoRenderTargetRequired = false;
  contracts.outputWidth = width;
  contracts.outputHeight = height;
  contracts.executionContextGeneration = executionContext;
  return contracts;
}

VideoOutputContracts SdrVideoGuiContracts(uint32_t width = 4096, uint32_t height = 2160)
{
  auto policy = Policy(OutputEncoding::SDR_BT709);
  auto preparation = Preparation(OutputEncoding::SDR_BT709);
  preparation.target.allocationWidth = width;
  preparation.target.allocationHeight = height;
  const auto built = BuildVideoOutputContracts(policy, preparation);
  return built.contracts;
}

CurrentOutputAuthorizationCommand SdrVideoGuiCandidateCommand(uint64_t sequence = 2)
{
  auto command = NativeSdrCommand(sequence);
  command.preparation->target.allocationWidth = 4096;
  command.preparation->target.allocationHeight = 2160;

  VideoOutputPreparationCandidateScope scope;
  scope.sourceIdentity = command.authorization.identity;
  scope.intentGeneration = 5;
  scope.rendererGeneration = command.policy.rendererGeneration;
  scope.displayGeneration = command.policy.displayGeneration;
  scope.settingsGeneration = command.policy.settingsGeneration;
  scope.presentationGeneration = {41};
  scope.presentationIdentity = RuntimeTarget(20, 31, false);
  scope.runtimeCandidateOwner = {5};
  scope.runtimeGeneration = 8;
  scope.outputPolicy = {90, 1};
  scope.outputEnvironment = {2, 3};
  scope.executionContextGeneration = 4;
  scope.imageDescriptionResourceGeneration = 0;
  scope.desiredOutputState = command.policy.desiredOutput;
  command.authorization.targetUse =
      PresentationTargetUseCorrelation{scope.presentationGeneration, scope.presentationIdentity};
  command.candidatePreparationScope = scope;
  return command;
}

OutputExistingPhysicalBaselineFacts PhysicalBaseline()
{
  OutputExistingPhysicalBaselineFacts facts;
  facts.targetUse = {{40}, RuntimeTarget(20, 30, false)};
  facts.runtimeOwner = {100};
  facts.runtimeGeneration = 7;
  facts.swapchainGeneration = 11;
  facts.executionContextGeneration = 4;
  facts.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR, 8,
                   OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  return facts;
}

CurrentOutputAuthorizationCommand RuntimeOutputCommand(
    uint64_t requestGeneration = 10, OutputOwnerInstanceIdentity runtimeOwner = {101},
    uint64_t runtimeGeneration = 7, uint64_t surface = 20, uint64_t drawable = 30,
    uint64_t presentationGeneration = 40, uint64_t policyGeneration = 50,
    uint64_t environmentSettingsGeneration = 60, uint64_t imageGeneration = 70,
    uint64_t guiGeneration = 80, bool pq = true)
{
  CurrentOutputAuthorizationCommand command;
  const auto target = RuntimeTarget(surface, drawable, pq);
  RuntimeOutputCandidateScope scope;
  scope.request = {requestGeneration, pq ? KODI::WINDOWING::RuntimeOutputDomain::HDR
                                         : KODI::WINDOWING::RuntimeOutputDomain::SDR,
                   KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  scope.presentationGeneration = {presentationGeneration};
  scope.presentationIdentity = target;
  scope.runtimeCandidateOwner = runtimeOwner;
  scope.runtimeGeneration = runtimeGeneration;
  scope.outputPolicy = {90, policyGeneration};
  scope.outputEnvironment = {100, environmentSettingsGeneration};
  scope.surfaceResourceGeneration = 110;
  scope.imageDescriptionResourceGeneration = imageGeneration;
  scope.guiResourceGeneration = guiGeneration;
  scope.outputWidth = 1920;
  scope.outputHeight = 1080;
  scope.executionContextGeneration = 4;
  command.authorization.owner = OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST;
  command.authorization.targetUse =
      PresentationTargetUseCorrelation{scope.presentationGeneration, target};
  command.authorization.runtimeOutputRequest = scope.request;
  command.runtimeOutputCandidateScope = scope;
  command.runtimeOutputContracts = RuntimeContracts(pq);
  command.mailboxGeneration = 1;
  command.qualificationGeneration = 1;
  return command;
}
} // namespace

TEST(TestVideoOutputAuthority, MailboxQualifiesCommandsAndInvalidatesUndrainedWork)
{
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  const auto stale = mailbox.Take();
  ASSERT_TRUE(stale);
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);

  VideoOutputAuthority authority;
  const auto rejected = authority.Observe(*stale, mailbox.QualificationGeneration());
  EXPECT_EQ(rejected.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(rejected.reason, VideoOutputAuthorityReason::STALE_MAILBOX_GENERATION);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  EXPECT_FALSE(authority.Coordinator().GetActive());
}

TEST(TestVideoOutputAuthority, ExternalOutputActivationRequiresExactPhysicalEvidence)
{
  CurrentOutputAuthorizationMailbox mailbox;
  auto command = Command();
  command.preparation->gui.preparedResourceGeneration = 22;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  VideoOutputAuthority authority;
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_TRUE(authority.CurrentCommand());
  const auto qualified = *authority.CurrentCommand();
  ExternalOutputActivationEvidence evidence{{42}, 33,
      {OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL}, 15,
      GuiCompositeResourceIdentity{22}, 0};
  auto wrong = evidence;
  wrong.metadataGeneration = 16;
  EXPECT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, qualified, wrong),
            OutputOwnerBindingStatus::INVALID);
  wrong = evidence;
  wrong.gui = GuiCompositeResourceIdentity{23};
  EXPECT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, qualified, wrong),
            OutputOwnerBindingStatus::INVALID);
  wrong = evidence;
  wrong.surface.channelDepth = 8;
  EXPECT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, qualified, wrong),
            OutputOwnerBindingStatus::INVALID);
  auto stale = qualified;
  ++stale.mailboxGeneration;
  EXPECT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, stale, evidence),
            OutputOwnerBindingStatus::STALE_TRANSITION);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_FALSE(authority.Coordinator().GetActive());
  ASSERT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, qualified, evidence),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  const auto& active = authority.Coordinator().GetActive();
  ASSERT_TRUE(active);
  ASSERT_TRUE(active->resources.runtimeOutputTarget);
  EXPECT_EQ(active->resources.runtimeOutputTarget->state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_TRUE(active->resources.metadata.HasToken());
  EXPECT_TRUE(active->resources.gui.HasToken());
  EXPECT_TRUE(active->resources.surface.has_value());
  const auto bindings = authority.OwnerBindingsFor(active->ownerIdentity);
  EXPECT_TRUE(std::any_of(bindings.begin(), bindings.end(), [](const auto& b)
  {
    return b.kind == OutputResourceKind::SURFACE && b.ownerResourceGeneration == 33 &&
           b.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  }));
  EXPECT_EQ(authority.ReconcileExternalOutputActivation(*observed.correlation, qualified, evidence),
            OutputOwnerBindingStatus::STALE_TRANSITION);
}

TEST(TestVideoOutputAuthority, RuntimeGuiCandidateUsesCanonicalServiceAndPreservesActivePredecessor)
{
  VideoOutputTransitionService service;
  auto baseline = VideoOutputContracts{};
  baseline.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  baseline.metadata = {};
  baseline.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL};
  baseline.participants = OutputParticipantComposition::GUI_ONLY;
  baseline.videoRenderTargetRequired = false;
  baseline.outputWidth = 1920;
  baseline.outputHeight = 1080;
  baseline.executionContextGeneration = 4;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptBaseline(service.Authority(),
                                                       PhysicalBaseline(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  auto command = RuntimeOutputCommand();
  const auto first = service.AdmitRuntimeOutputCandidate(command);
  ASSERT_EQ(first.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(first.correlation);
  ASSERT_TRUE(first.coordinatorRequest);
  ASSERT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->state, PendingOutputState::READY);
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->authorization.runtimeOutputRequest,
            command.authorization.runtimeOutputRequest);
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->preparedResources.metadata.state,
            OutputResourceRequirementState::READY);
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->preparedResources.gui.state,
            OutputResourceRequirementState::READY);
  const auto& guiOwner = service.Authority().GuiOwnerBinding();
  ASSERT_TRUE(guiOwner);
  EXPECT_EQ(guiOwner->ownerResourceGeneration,
            command.runtimeOutputCandidateScope->runtimeGeneration);
  EXPECT_NE(guiOwner->ownerResourceGeneration,
            command.runtimeOutputCandidateScope->guiResourceGeneration)
      << "the candidate owner binding identifies the runtime-owned composition graph, not its "
         "pool-local generation";

  const auto duplicate = service.AdmitRuntimeOutputCandidate(command);
  EXPECT_EQ(duplicate.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_EQ(duplicate.correlation, first.correlation);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->transitionGeneration,
            first.transitionGeneration);
}

TEST(TestVideoOutputAuthority, RuntimeGuiOnlySdrCandidateUsesNoImageDescriptionResource)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(PhysicalBaseline(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  auto command = RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 51, 61, 0, 81, false);
  ASSERT_TRUE(command.runtimeOutputCandidateScope);
  EXPECT_TRUE(command.runtimeOutputCandidateScope->IsValid());
  EXPECT_EQ(command.runtimeOutputCandidateScope->imageDescriptionResourceGeneration, 0U);
  EXPECT_TRUE(command.IsTransportValid());

  const auto admitted = service.AdmitRuntimeOutputCandidate(command);
  ASSERT_EQ(admitted.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(admitted.correlation);
  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, activeOwner);
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  EXPECT_EQ(coordinator.GetPending()->authorization.runtimeOutputRequest,
            command.authorization.runtimeOutputRequest);
  EXPECT_EQ(coordinator.GetPending()->contracts.surface.encoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(coordinator.GetPending()->contracts.gui.encoding, GuiCompositeEncoding::SDR_DIRECT);
  EXPECT_FALSE(coordinator.GetPending()->contracts.videoRenderTargetRequired);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata.state,
            OutputResourceRequirementState::NOT_REQUIRED);
}

TEST(TestVideoOutputAuthority,
     PreservedSurfacePromotionTransfersExactSuccessorSwapchainGeneration)
{
  VideoOutputTransitionService service;
  auto facts = PhysicalBaseline();
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const auto commitPhysicalPromotion = [](void* context) noexcept
  {
    ++*static_cast<unsigned int*>(context);
    return true;
  };
  unsigned int physicalCommits{};
  auto predecessorOwner = facts.runtimeOwner;
  auto predecessorRuntime = facts.runtimeGeneration;
  auto nextTargetGeneration = facts.targetUse.targetGeneration.value + 1;
  auto nextSwapchainGeneration = facts.swapchainGeneration + 1;

  // Repeated SDR GUI successors model successive SDR playback-stop ownership transfers. Each
  // physical surface remains the same, while the successor runtime owns a new swapchain.
  for (uint64_t cycle = 0; cycle < 4; ++cycle)
  {
    const OutputOwnerInstanceIdentity candidateOwner{102 + cycle};
    const uint64_t candidateRuntime = predecessorRuntime + 1;
    const uint64_t candidatePresentationGeneration = nextTargetGeneration;
    const uint64_t candidateSwapchainGeneration = nextSwapchainGeneration;
    auto command = RuntimeOutputCommand(11 + cycle, candidateOwner, candidateRuntime, 20, 30,
                                        candidatePresentationGeneration, 51 + cycle, 61, 0,
                                        81 + cycle, false);
    const auto admitted = service.AdmitRuntimeOutputCandidate(std::move(command));
    ASSERT_EQ(admitted.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
    ASSERT_TRUE(admitted.correlation);
    ASSERT_EQ(service.BeginActivationDeferral(*admitted.correlation),
              OutputActivationDeferralResult::BEGUN);

    PhysicalActivationPlan plan;
    const PhysicalActivationPlanContext context{
        PhysicalActivationRuntimeIdentity{predecessorOwner, predecessorRuntime},
        PhysicalActivationRuntimeIdentity{candidateOwner, candidateRuntime}};
    ASSERT_EQ(service.PreparePhysicalActivationPlan(*admitted.correlation, plan, context).code,
              OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
    ASSERT_TRUE(plan.IsValid());
    ASSERT_FALSE(plan.destructiveActivationRequired);
    ASSERT_EQ(plan.expectedDisposition, PreviousSurfaceDisposition::PRESERVED);

    OutputActivationTransaction reservation;
    ASSERT_EQ(service.PrepareOutputActivation(plan, std::nullopt, std::nullopt, reservation,
                                               nullptr, candidateSwapchainGeneration),
              OutputOwnerBindingStatus::BOUND);
    ASSERT_TRUE(service.IsOutputActivationCurrent(reservation));

    auto staleSuccessorGeneration = reservation;
    staleSuccessorGeneration.ownerBindings.successorSurfaceResourceGeneration =
        candidateSwapchainGeneration + 1;
    EXPECT_FALSE(service.IsOutputActivationCurrent(staleSuccessorGeneration));
    EXPECT_EQ(service.CommitOutputActivation(staleSuccessorGeneration,
                                              commitPhysicalPromotion, &physicalCommits),
              OutputActivationCommitGateResult::STALE);
    EXPECT_EQ(physicalCommits, cycle)
        << "a changed successor generation cannot reach the physical promotion callback";

    const auto& coordinator = service.Authority().Coordinator();
    ASSERT_TRUE(coordinator.GetActive());
    ASSERT_TRUE(coordinator.GetPending());
    const auto oldActiveOwner = coordinator.GetActive()->ownerIdentity;
    const auto oldSurface = coordinator.GetActive()->resources.surface;

    // A failed host/physical promotion cannot consume the correlated transition or transfer its
    // surface lease. The same still-current reservation remains available for its real commit.
    auto failPhysicalPromotion = [](void*) noexcept { return false; };
    EXPECT_EQ(service.CommitOutputActivation(reservation, failPhysicalPromotion, nullptr),
              OutputActivationCommitGateResult::STALE);
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity, oldActiveOwner);
    ASSERT_TRUE(coordinator.GetPending());
    EXPECT_EQ(coordinator.GetPending()->transitionGeneration,
              admitted.correlation->transitionGeneration);
    EXPECT_TRUE(service.IsOutputActivationCurrent(reservation));

    EXPECT_EQ(service.CommitOutputActivation(reservation, commitPhysicalPromotion,
                                              &physicalCommits),
              OutputActivationCommitGateResult::COMMITTED);
    ASSERT_TRUE(service.EndActivationDeferral(*admitted.correlation));
    EXPECT_EQ(physicalCommits, cycle + 1);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_FALSE(coordinator.GetPending());
    EXPECT_FALSE(coordinator.HasPreparedActivation());
    EXPECT_FALSE(coordinator.GetPhysicalActivationPlan());
    EXPECT_NE(coordinator.GetActive()->ownerIdentity, oldActiveOwner);
    EXPECT_EQ(coordinator.GetActive()->resources.surface, oldSurface);

    const auto activeBindings =
        service.Authority().OwnerBindingsFor(coordinator.GetActive()->ownerIdentity);
    const auto surfaceBinding = std::find_if(
        activeBindings.begin(), activeBindings.end(), [](const auto& binding)
        {
          return binding.kind == OutputResourceKind::SURFACE &&
                 binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
        });
    ASSERT_NE(surfaceBinding, activeBindings.end());
    EXPECT_EQ(surfaceBinding->currentOwner, coordinator.GetActive()->ownerIdentity);
    EXPECT_EQ(surfaceBinding->ownerInstanceIdentity, candidateOwner);
    EXPECT_EQ(surfaceBinding->ownerResourceGeneration, candidateSwapchainGeneration);

    ASSERT_TRUE(coordinator.GetActive()->targetUse);
    facts.targetUse = *coordinator.GetActive()->targetUse;
    facts.runtimeOwner = candidateOwner;
    facts.runtimeGeneration = candidateRuntime;
    facts.swapchainGeneration = candidateSwapchainGeneration;
    EXPECT_EQ(service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
              OutputCoordinatorResultCode::ADOPTED_BASELINE)
        << "the exact promoted same-surface baseline must be revalidatable for the next owner "
           "request";

    predecessorOwner = candidateOwner;
    predecessorRuntime = candidateRuntime;
    nextTargetGeneration = candidatePresentationGeneration + 1;
    nextSwapchainGeneration = candidateSwapchainGeneration + 1;
  }
}

TEST(TestVideoOutputAuthority,
     RuntimeScopedGuiCompositeIsReplacedWhenSemanticsMatchButCandidateOwnerChanges)
{
  VideoOutputTransitionService service;
  auto baseline = PhysicalBaseline();
  baseline.targetUse.targetIdentity = RuntimeTarget(20, 30, true);
  baseline.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::PQ, 10,
                      OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(baseline, RuntimeContracts(true)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  auto& authority = service.Authority();

  const auto firstCommand = RuntimeOutputCommand(10, {101}, 7, 20, 30, 40, 50, 60, 70, 80);
  const auto first = service.AdmitRuntimeOutputCandidate(firstCommand);
  ASSERT_TRUE(first.correlation);
  ASSERT_EQ(first.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  OutputCoordinatorActivationTicket firstActivation;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(*first.correlation, std::nullopt,
                                                  std::nullopt, firstActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket firstPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*first.correlation, firstActivation,
                                                  firstPromotion),
            OutputOwnerBindingStatus::BOUND);
  authority.CommitCoordinatorActivation(firstActivation);
  authority.CommitOwnerBindingPromotion(std::move(firstPromotion));

  const auto firstActive = authority.Coordinator().GetActive();
  ASSERT_TRUE(firstActive);
  const auto firstGuiToken = firstActive->resources.gui.token;
  ASSERT_TRUE(firstGuiToken);
  const auto firstActiveGui = authority.OwnerBindingsFor(firstActive->ownerIdentity);
  const auto firstGui = std::find_if(firstActiveGui.begin(), firstActiveGui.end(),
                                     [](const auto& binding)
  {
    return binding.kind == OutputResourceKind::GUI_COMPOSITE &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  });
  ASSERT_NE(firstGui, firstActiveGui.end());
  EXPECT_EQ(firstGui->ownerInstanceIdentity,
            firstCommand.runtimeOutputCandidateScope->runtimeCandidateOwner);
  EXPECT_EQ(firstGui->ownerResourceGeneration,
            firstCommand.runtimeOutputCandidateScope->runtimeGeneration);

  // The GUI color contract remains byte-for-byte equivalent, but this new runtime candidate owns
  // a different composition graph and therefore a distinct physical GUI_COMPOSITE resource.
  const auto secondCommand = RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 50, 60, 71, 81);
  const auto second = service.AdmitRuntimeOutputCandidate(secondCommand);
  ASSERT_TRUE(second.correlation);
  ASSERT_EQ(second.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->ownerIdentity, firstActive->ownerIdentity);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);
  EXPECT_EQ(ClassifyVideoOutputContractChange(firstActive->contracts,
                                              authority.Coordinator().GetPending()->contracts)
                .gui,
            OutputContractAction::NONE);

  const auto candidateBindings = authority.OwnerBindingsFor(*second.correlation);
  const auto secondGui = std::find_if(candidateBindings.begin(), candidateBindings.end(),
                                      [](const auto& binding)
  {
    return binding.kind == OutputResourceKind::GUI_COMPOSITE &&
           binding.lifecycle == OutputOwnerBindingLifecycle::PENDING;
  });
  ASSERT_NE(secondGui, candidateBindings.end());
  EXPECT_EQ(secondGui->ownerInstanceIdentity,
            secondCommand.runtimeOutputCandidateScope->runtimeCandidateOwner);
  EXPECT_EQ(secondGui->ownerResourceGeneration,
            secondCommand.runtimeOutputCandidateScope->runtimeGeneration);
  ASSERT_TRUE(secondGui->requirement.token);
  EXPECT_NE(secondGui->requirement.token, firstGuiToken);

  OutputCoordinatorActivationTicket secondActivation;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(*second.correlation, std::nullopt,
                                                   std::nullopt, secondActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket secondPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*second.correlation, secondActivation,
                                                  secondPromotion),
            OutputOwnerBindingStatus::BOUND);
  authority.CommitCoordinatorActivation(secondActivation);
  authority.CommitOwnerBindingPromotion(std::move(secondPromotion));

  const auto promotedBindings = authority.OwnerBindingsFor(
      authority.Coordinator().GetActive()->ownerIdentity);
  const auto activeGui = std::find_if(promotedBindings.begin(), promotedBindings.end(),
                                      [](const auto& binding)
  {
    return binding.kind == OutputResourceKind::GUI_COMPOSITE &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  });
  ASSERT_NE(activeGui, promotedBindings.end());
  EXPECT_EQ(activeGui->ownerInstanceIdentity,
            secondCommand.runtimeOutputCandidateScope->runtimeCandidateOwner);
  EXPECT_EQ(activeGui->ownerResourceGeneration,
            secondCommand.runtimeOutputCandidateScope->runtimeGeneration);
  EXPECT_NE(activeGui->requirement.token, firstGuiToken);
  const auto allBindings = authority.OwnerBindings();
  const auto retiredFirstGui = std::find_if(allBindings.begin(), allBindings.end(),
                                            [&firstGuiToken](const auto& binding)
  {
    return binding.kind == OutputResourceKind::GUI_COMPOSITE &&
           binding.requirement.token == firstGuiToken;
  });
  ASSERT_NE(retiredFirstGui, allBindings.end());
  EXPECT_EQ(retiredFirstGui->lifecycle, OutputOwnerBindingLifecycle::RETIRING);
}

TEST(TestVideoOutputAuthority, RuntimeGuiOnlySdrRejectsFabricatedImageDescriptionGeneration)
{
  auto command = RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 51, 61, 70, 81, false);
  ASSERT_TRUE(command.runtimeOutputCandidateScope);
  EXPECT_FALSE(command.runtimeOutputCandidateScope->IsValid());
  EXPECT_FALSE(command.IsTransportValid());

  command = RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 51, 61, 0, 81, false);
  ASSERT_TRUE(command.runtimeOutputCandidateScope);
  command.runtimeOutputCandidateScope->presentationIdentity.output.targetEncoding =
      OutputEncoding::PQ_BT2020;
  EXPECT_FALSE(command.runtimeOutputCandidateScope->IsValid());
  EXPECT_FALSE(command.IsTransportValid());
}

TEST(TestVideoOutputAuthority, PostExecutionAbandonmentCommitsCoordinatorAndOwnerBindingsTogether)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  const auto baselineFacts = PhysicalBaseline();
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(baselineFacts, baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto predecessorOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  constexpr OutputOwnerInstanceIdentity candidateOwner{101};
  auto command = RuntimeOutputCommand(10, candidateOwner, 8, 20, 30, 40, 50, 60, 70, 80);
  const auto admitted = service.AdmitRuntimeOutputCandidate(command);
  ASSERT_TRUE(admitted.correlation);
  ASSERT_EQ(admitted.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  const auto registration = service.RegisterRuntimeOutputOwnersCandidate(
      *admitted.correlation, candidateOwner);
  EXPECT_TRUE(registration == OutputOwnerBindingStatus::BOUND ||
              registration == OutputOwnerBindingStatus::DUPLICATE);

  // A ready pending tuple and valid correlation are insufficient while the exact mailbox
  // activation deferral is absent. This is the INVALID_PREREQUISITES boundary observed in the
  // native host log; coordinator correlation itself is not mismatched.
  PhysicalActivationPlan unDeferredPlan;
  const PhysicalActivationPlanContext context{
      PhysicalActivationRuntimeIdentity{baselineFacts.runtimeOwner,
                                        baselineFacts.runtimeGeneration},
      PhysicalActivationRuntimeIdentity{candidateOwner, 8}};
  const auto unDeferred =
      service.PreparePhysicalActivationPlan(*admitted.correlation, unDeferredPlan, context);
  EXPECT_EQ(unDeferred.code, OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_FALSE(unDeferredPlan.IsValid());

  ASSERT_EQ(service.BeginActivationDeferral(*admitted.correlation),
            OutputActivationDeferralResult::BEGUN);
  PhysicalActivationPlan plan;
  ASSERT_EQ(service.PreparePhysicalActivationPlan(*admitted.correlation, plan, context).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  const auto destructive = service.BeginDestructiveActivation(plan);
  ASSERT_EQ(destructive.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(destructive.activationAttemptGeneration);
  ASSERT_EQ(service.RecordPreviousSurfaceDisposition(
                plan, *destructive.activationAttemptGeneration,
                PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);

  OutputActivationTransaction reservation;
  const auto surfaceToken = service.PreparedSurfaceOwnerToken(*admitted.correlation);
  ASSERT_TRUE(surfaceToken);
  ASSERT_EQ(service.PrepareOutputActivation(plan, surfaceToken,
                                            destructive.activationAttemptGeneration,
                                            reservation),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_TRUE(service.IsOutputActivationCurrent(reservation));
  const auto ticket = service.PrepareOutputActivationAbandonment(reservation, candidateOwner);
  ASSERT_TRUE(ticket);

  auto stale = *ticket;
  ++stale.correlation.transitionGeneration;
  bool ptaAbandonInvoked = false;
  auto shouldNotAbandon = [](void* opaque) noexcept {
    *static_cast<bool*>(opaque) = true;
    return true;
  };
  EXPECT_EQ(service.CommitOutputActivationAbandonment(stale, shouldNotAbandon,
                                                       &ptaAbandonInvoked),
            OutputActivationCommitGateResult::STALE);
  EXPECT_TRUE(service.IsOutputActivationCurrent(reservation));
  EXPECT_TRUE(service.Mailbox().ActivationDeferred());
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->state,
            PendingOutputState::PREVIOUS_SURFACE_DESTROYED);

  auto staleOwnerPlan = *ticket;
  ++staleOwnerPlan.ownerBindings.bindingRevision;
  EXPECT_EQ(service.CommitOutputActivationAbandonment(staleOwnerPlan, shouldNotAbandon,
                                                       &ptaAbandonInvoked),
            OutputActivationCommitGateResult::STALE);
  auto staleCoordinatorPlan = *ticket;
  ++staleCoordinatorPlan.coordinator.activation.value;
  EXPECT_EQ(service.CommitOutputActivationAbandonment(staleCoordinatorPlan, shouldNotAbandon,
                                                       &ptaAbandonInvoked),
            OutputActivationCommitGateResult::STALE);
  auto wrongCandidateOwner = *ticket;
  ++wrongCandidateOwner.candidateRuntimeOwner.value;
  EXPECT_EQ(service.CommitOutputActivationAbandonment(wrongCandidateOwner, shouldNotAbandon,
                                                       &ptaAbandonInvoked),
            OutputActivationCommitGateResult::STALE);
  EXPECT_TRUE(service.IsOutputActivationCurrent(reservation));
  EXPECT_TRUE(service.Mailbox().ActivationDeferred());
  EXPECT_FALSE(ptaAbandonInvoked);

  auto abandon = [](void* opaque) noexcept {
    *static_cast<bool*>(opaque) = true;
    return true;
  };
  EXPECT_EQ(service.CommitOutputActivationAbandonment(*ticket, abandon, &ptaAbandonInvoked),
            OutputActivationCommitGateResult::COMMITTED);
  EXPECT_TRUE(ptaAbandonInvoked);
  EXPECT_FALSE(service.Mailbox().ActivationDeferred());
  EXPECT_FALSE(service.IsOutputActivationCurrent(reservation));

  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, predecessorOwner);
  EXPECT_EQ(coordinator.GetActive()->physicalAvailability,
            ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_EQ(coordinator.GetPending()->destructiveActivation->previousSurface,
            PreviousSurfaceDisposition::DESTROYED);
  const auto candidateBindings = service.Authority().OwnerBindingsFor(*admitted.correlation);
  ASSERT_FALSE(candidateBindings.empty());
  const auto runtimeTarget = std::find_if(
      candidateBindings.begin(), candidateBindings.end(), [candidateOwner](const auto& binding)
      {
        return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
               binding.ownerInstanceIdentity == std::optional{candidateOwner};
      });
  ASSERT_NE(runtimeTarget, candidateBindings.end());
  EXPECT_EQ(runtimeTarget->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
  EXPECT_FALSE(std::any_of(candidateBindings.begin(), candidateBindings.end(), [](const auto& binding)
                           {
                             return binding.lifecycle == OutputOwnerBindingLifecycle::PREPARED;
                           })) << "no candidate resource may retain prepared promotion authority";
}

TEST(TestVideoOutputAuthority, FinalShutdownRetiresExactActiveOwnerWithoutSuccessor)
{
  VideoOutputTransitionService service;
  const auto facts = PhysicalBaseline();
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto& active = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(active);
  const auto physicalOwner = active->ownerIdentity;
  const auto surfaceToken = *active->resources.surface;
  const auto outputToken = *active->resources.runtimeOutputTarget->token;
  const auto targetUse = active->targetUse;

  EXPECT_NE(service.BeginFinalShutdownRetirement({facts.runtimeOwner.value + 1}).code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  ASSERT_TRUE(service.Authority().Coordinator().GetActive());
  ASSERT_TRUE(service.Authority().Coordinator().GetRetiring().empty());

  ASSERT_EQ(service.BeginFinalShutdownRetirement(facts.runtimeOwner).code,
            OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  EXPECT_FALSE(service.Authority().Coordinator().GetActive());
  ASSERT_EQ(service.Authority().Coordinator().GetRetiring().size(), 1U);
  const auto& retiring = service.Authority().Coordinator().GetRetiring().front();
  EXPECT_EQ(retiring.ownerIdentity, physicalOwner);
  EXPECT_EQ(retiring.targetUse, targetUse);
  EXPECT_EQ(retiring.surface.token, surfaceToken);
  EXPECT_EQ(retiring.runtimeOutputTarget.token, outputToken);

  const auto bindings = service.OwnerBindingsFor(physicalOwner);
  for (const auto& binding : bindings)
  {
    if (binding.requirement.HasToken())
    {
      EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::RETIRING);
    }
  }
  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                physicalOwner, OutputResourceKind::SURFACE, surfaceToken,
                OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::UPDATED);
  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                physicalOwner, OutputResourceKind::RUNTIME_OUTPUT_TARGET, outputToken,
                OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::COMPLETE);
  EXPECT_TRUE(service.Authority().Coordinator().GetRetiring().empty());
  EXPECT_TRUE(service.Authority().Coordinator().GetActive() == std::nullopt);
}

TEST(TestVideoOutputAuthority, PhysicalStartupBaselineAdoptionIsIdempotentAndFailClosed)
{
  VideoOutputTransitionService service;
  const auto facts = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);

  const auto first = service.AdoptExistingPhysicalBaseline(facts, contracts);
  ASSERT_EQ(first.code, OutputCoordinatorResultCode::ADOPTED_BASELINE);
  ASSERT_TRUE(service.Authority().Coordinator().GetActive());
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;
  const auto bindingCount = service.Authority().OwnerBindingsFor(activeOwner).size();
  ASSERT_EQ(bindingCount, 5U);
  EXPECT_FALSE(service.Authority().Coordinator().GetPending());

  const auto duplicate = service.AdoptExistingPhysicalBaseline(facts, contracts);
  EXPECT_EQ(duplicate.code, OutputCoordinatorResultCode::ADOPTED_BASELINE);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_EQ(service.Authority().OwnerBindingsFor(activeOwner).size(), bindingCount);

  auto conflictingFacts = facts;
  conflictingFacts.targetUse.targetIdentity = RuntimeTarget(21, 31, false);
  const auto conflict = service.AdoptExistingPhysicalBaseline(conflictingFacts, contracts);
  EXPECT_EQ(conflict.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->targetUse, facts.targetUse);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementTransfersSemanticOwnerAndRetiresPredecessor)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto old = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(old);
  ASSERT_TRUE(old->resources.surface);
  ASSERT_TRUE(old->resources.runtimeOutputTarget);
  ASSERT_TRUE(old->resources.runtimeOutputTarget->token);

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};

  // The successor is already PRESENTED in the host. This semantic operation
  // transfers no physical PTA authority; it preserves old tokens for retirement.
  const auto adopted = service.AdoptPresentedGuiSdrReplacement(proof, successor, contracts);
  ASSERT_EQ(adopted.code, OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  const auto newOwner = coordinator.GetActive()->ownerIdentity;
  EXPECT_NE(newOwner, old->ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
  EXPECT_EQ(coordinator.GetActive()->contracts.participants,
            OutputParticipantComposition::GUI_ONLY);
  EXPECT_FALSE(coordinator.GetActive()->transitionProvenance);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().ownerIdentity, old->ownerIdentity);
  EXPECT_EQ(coordinator.GetRetiring().front().targetUse, predecessor.targetUse);
  EXPECT_NE(coordinator.GetActive()->resources.surface, old->resources.surface);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());

  const auto oldBindings = service.OwnerBindingsFor(old->ownerIdentity);
  ASSERT_EQ(oldBindings.size(), 5U);
  for (const auto& binding : oldBindings)
  {
    if (binding.requirement.HasToken())
    {
      EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::RETIRING);
    }
  }
  EXPECT_EQ(service.OwnerBindingsFor(newOwner).size(), 5U);

  // Revalidation is now exact against the new physical target, not the old one.
  EXPECT_EQ(service.AdoptExistingPhysicalBaseline(successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  EXPECT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);

  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                old->ownerIdentity, OutputResourceKind::SURFACE,
                *old->resources.surface, OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::UPDATED);
  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                old->ownerIdentity, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                *old->resources.runtimeOutputTarget->token,
                OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::COMPLETE);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, newOwner);
}

TEST(TestVideoOutputAuthority,
     PresentedSdrGuiReplacementTransfersCompletePqVideoPredecessorResourceSet)
{
  VideoOutputAuthority authority;
  auto predecessor = PhysicalBaseline();
  predecessor.drawableWidth = 1920;
  predecessor.drawableHeight = 1080;
  predecessor.targetUse.targetIdentity = RuntimeTarget(20, 30, true);
  predecessor.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::PQ, 10,
                         OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  const auto pqBuild = BuildVideoOutputContracts(Policy(OutputEncoding::PQ_BT2020),
                                                 Preparation(OutputEncoding::PQ_BT2020));
  const auto pqContracts = pqBuild.contracts;
  predecessor.executionContextGeneration = pqContracts.executionContextGeneration;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptVideoGuiBaseline(
                authority, predecessor, pqContracts, 15, 7, predecessor.runtimeGeneration).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const auto old = authority.Coordinator().GetActive();
  ASSERT_TRUE(old);
  ASSERT_EQ(old->contracts.participants, OutputParticipantComposition::VIDEO_GUI);
  ASSERT_TRUE(old->resources.metadata.HasToken());
  ASSERT_TRUE(old->resources.target.HasToken());
  ASSERT_TRUE(old->resources.gui.HasToken());
  ASSERT_TRUE(old->resources.runtimeOutputTarget->HasToken());
  ASSERT_EQ(authority.OwnerBindingsFor(old->ownerIdentity).size(), 5U);

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};

  ASSERT_TRUE(predecessor.IsValid());
  ASSERT_EQ(successor.drawableWidth, 1920U);
  ASSERT_EQ(successor.drawableHeight, 1080U);
  successor.targetUse.targetIdentity = RuntimeTarget(20, 30, false);
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  successor.executionContextGeneration = pqContracts.executionContextGeneration;
  successor.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR, 8,
                       OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  const auto successorContracts =
      RuntimeContracts(false, 1920, 1080, pqContracts.executionContextGeneration);
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};

  const auto adopted = authority.AdoptPresentedGuiSdrReplacement(
      proof, successor, successorContracts);
  ASSERT_EQ(adopted.code, OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);

  const auto& coordinator = authority.Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  const auto newOwner = coordinator.GetActive()->ownerIdentity;
  EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
  EXPECT_EQ(coordinator.GetActive()->contracts.participants,
            OutputParticipantComposition::GUI_ONLY);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  const auto& retiring = coordinator.GetRetiring().front();
  EXPECT_EQ(retiring.ownerIdentity, old->ownerIdentity);
  EXPECT_EQ(retiring.targetUse, predecessor.targetUse);
  EXPECT_EQ(retiring.metadata.token, old->resources.metadata.token);
  EXPECT_EQ(retiring.target.token, old->resources.target.token);
  EXPECT_EQ(retiring.gui.token, old->resources.gui.token);
  EXPECT_EQ(retiring.runtimeOutputTarget.token,
            old->resources.runtimeOutputTarget->token);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());

  const auto oldBindings = authority.OwnerBindingsFor(old->ownerIdentity);
  ASSERT_EQ(oldBindings.size(), 5U);
  EXPECT_EQ(std::count_if(oldBindings.begin(), oldBindings.end(), [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::RETIRING; }),
            5);
  const auto newBindings = authority.OwnerBindingsFor(newOwner);
  ASSERT_EQ(newBindings.size(), 5U);
  EXPECT_EQ(std::count_if(newBindings.begin(), newBindings.end(), [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE; }),
            2);

  const auto retire = [&](OutputResourceKind kind, const OutputResourceRequirement& requirement)
  {
    ASSERT_TRUE(requirement.HasToken());
    const auto result = authority.CompleteOwnerResourceRetirement(
        old->ownerIdentity, kind, *requirement.token,
        OutputResourceCompletion::TERMINAL_SUCCESS);
    EXPECT_TRUE(result.status == OutputOwnerRetirementStatus::UPDATED ||
                result.status == OutputOwnerRetirementStatus::COMPLETE);
  };
  ASSERT_TRUE(old->resources.surface);
  EXPECT_EQ(authority.CompleteOwnerResourceRetirement(
                old->ownerIdentity, OutputResourceKind::SURFACE, *old->resources.surface,
                OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::UPDATED);
  retire(OutputResourceKind::METADATA, old->resources.metadata);
  retire(OutputResourceKind::RENDER_TARGET, old->resources.target);
  retire(OutputResourceKind::GUI_COMPOSITE, old->resources.gui);
  retire(OutputResourceKind::RUNTIME_OUTPUT_TARGET, *old->resources.runtimeOutputTarget);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, newOwner);
}

TEST(TestVideoOutputAuthority,
     PresentedSdrGuiReplacementRejectsIncompletePqVideoPredecessorBindings)
{
  VideoOutputAuthority authority;
  auto predecessor = PhysicalBaseline();
  predecessor.drawableWidth = 1920;
  predecessor.drawableHeight = 1080;
  predecessor.targetUse.targetIdentity = RuntimeTarget(20, 30, true);
  predecessor.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::PQ, 10,
                         OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  const auto pqContracts = BuildVideoOutputContracts(
      Policy(OutputEncoding::PQ_BT2020), Preparation(OutputEncoding::PQ_BT2020)).contracts;
  predecessor.executionContextGeneration = pqContracts.executionContextGeneration;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptVideoGuiBaseline(
                authority, predecessor, pqContracts, 15, 7, predecessor.runtimeGeneration).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto old = authority.Coordinator().GetActive();
  ASSERT_TRUE(old);
  ASSERT_TRUE(VideoOutputAuthorityTestAccess::RemoveOwnerBinding(
      authority, old->ownerIdentity, OutputResourceKind::RENDER_TARGET));

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};

  ASSERT_TRUE(predecessor.IsValid());
  ASSERT_EQ(successor.drawableWidth, 1920U);
  ASSERT_EQ(successor.drawableHeight, 1080U);
  successor.targetUse.targetIdentity = RuntimeTarget(20, 30, false);
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  successor.executionContextGeneration = pqContracts.executionContextGeneration;
  successor.surface = {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR, 8,
                       OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};

  EXPECT_EQ(authority.AdoptPresentedGuiSdrReplacement(
                proof, successor,
                RuntimeContracts(false, 1920, 1080, pqContracts.executionContextGeneration)).code,
            OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->ownerIdentity, old->ownerIdentity);
  EXPECT_TRUE(authority.Coordinator().GetRetiring().empty());
}

TEST(TestVideoOutputAuthority,
     PresentedGuiGeometryReplacementTransfersExactDrawableSuccessorAndRetiresPredecessor)
{
  VideoOutputTransitionService service;
  auto predecessor = PhysicalBaseline();
  predecessor.drawableWidth = 3840;
  predecessor.drawableHeight = 2160;
  const auto contracts = RuntimeContracts(false, 3840, 2160);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto old = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(old);

  auto successor = predecessor;
  successor.targetUse.targetIdentity = RuntimeTarget(20, 31, false);
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  successor.drawableWidth = 4096;
  successor.drawableHeight = 2160;
  const auto successorContracts = RuntimeContracts(false, 4096, 2160);
  const OutputPresentedGuiGeometryPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};

  const auto adopted =
      service.AdoptPresentedGuiGeometryReplacement(proof, successor, successorContracts);
  ASSERT_EQ(adopted.code, OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  const auto newOwner = coordinator.GetActive()->ownerIdentity;
  EXPECT_NE(newOwner, old->ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
  EXPECT_EQ(coordinator.GetActive()->contracts.participants,
            OutputParticipantComposition::GUI_ONLY);
  EXPECT_EQ(coordinator.GetActive()->contracts.outputWidth, 4096U);
  EXPECT_EQ(coordinator.GetActive()->contracts.outputHeight, 2160U);
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().ownerIdentity, old->ownerIdentity);
  EXPECT_EQ(coordinator.GetRetiring().front().targetUse, predecessor.targetUse);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
  const auto successorBindings = service.OwnerBindingsFor(newOwner);
  ASSERT_EQ(successorBindings.size(), 5U);
  EXPECT_EQ(std::count_if(successorBindings.begin(), successorBindings.end(), [](const auto& binding)
                         { return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE; }),
            2);
  const auto newSurface = coordinator.GetActive()->resources.surface;
  const auto newRuntimeTarget = coordinator.GetActive()->resources.runtimeOutputTarget->token;
  ASSERT_TRUE(newSurface);
  ASSERT_TRUE(newRuntimeTarget);
  EXPECT_NE(newSurface, old->resources.surface);
  EXPECT_NE(newRuntimeTarget, old->resources.runtimeOutputTarget->token);
  for (const auto& binding : service.OwnerBindingsFor(old->ownerIdentity))
  {
    if (binding.requirement.HasToken())
    {
      EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::RETIRING);
    }
  }

  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                old->ownerIdentity, OutputResourceKind::SURFACE,
                *old->resources.surface, OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::UPDATED);
  EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                old->ownerIdentity, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                *old->resources.runtimeOutputTarget->token,
                OutputResourceCompletion::TERMINAL_SUCCESS).status,
            OutputOwnerRetirementStatus::COMPLETE);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, newOwner);
  EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
}

TEST(TestVideoOutputAuthority, PresentedGuiReplacementRetiresCorrelatedSdrGuiGraph)
{
  // Exercise the real correlated promotion path, not a fabricated two-token baseline.
  // Both geometry-only and same-drawable SDR replacement use the same owner handoff.
  for (const bool geometryOnly : {true, false})
  {
    SCOPED_TRACE(geometryOnly);
    VideoOutputTransitionService service;
    auto baseline = PhysicalBaseline();
    baseline.drawableWidth = 1920;
    baseline.drawableHeight = 1080;
    const auto contracts = RuntimeContracts(false);
    ASSERT_EQ(service.AdoptExistingPhysicalBaseline(baseline, contracts).code,
              OutputCoordinatorResultCode::ADOPTED_BASELINE);
    const auto command = RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 51, 61, 0, 81, false);
    const auto admitted = service.AdmitRuntimeOutputCandidate(command);
    ASSERT_TRUE(admitted.correlation);
    ASSERT_EQ(service.BeginActivationDeferral(*admitted.correlation),
              OutputActivationDeferralResult::BEGUN);
    PhysicalActivationPlan plan;
    const PhysicalActivationPlanContext context{
        PhysicalActivationRuntimeIdentity{baseline.runtimeOwner, baseline.runtimeGeneration},
        PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{102}, 8}};
    ASSERT_EQ(service.PreparePhysicalActivationPlan(*admitted.correlation, plan, context).code,
              OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
    OutputActivationTransaction reservation;
    ASSERT_EQ(service.PrepareOutputActivation(plan, std::nullopt, std::nullopt, reservation,
                                               nullptr, 12),
              OutputOwnerBindingStatus::BOUND);
    const auto commit = [](void*) noexcept { return true; };
    ASSERT_EQ(service.CommitOutputActivation(reservation, commit, nullptr),
              OutputActivationCommitGateResult::COMMITTED);
    ASSERT_TRUE(service.EndActivationDeferral(*admitted.correlation));

    const auto& coordinator = service.Authority().Coordinator();
    const auto old = coordinator.GetActive();
    ASSERT_TRUE(old);
    ASSERT_TRUE(old->targetUse);
    ASSERT_TRUE(old->resources.surface);
    ASSERT_TRUE(old->resources.runtimeOutputTarget);
    ASSERT_TRUE(old->resources.runtimeOutputTarget->HasToken());
    ASSERT_TRUE(old->resources.gui.HasToken());
    ASSERT_FALSE(coordinator.GetPending());
    const auto oldBindings = service.OwnerBindingsFor(old->ownerIdentity);
    ASSERT_EQ(std::count_if(oldBindings.begin(), oldBindings.end(), [](const auto& binding)
                           { return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE; }),
              3);

    auto successor = baseline;
    successor.targetUse = {{42}, RuntimeTarget(20, geometryOnly ? 31 : 30, false)};
    successor.runtimeOwner = {103};
    successor.runtimeGeneration = 9;
    successor.swapchainGeneration = 13;
    successor.drawableWidth = geometryOnly ? 720 : 1920;
    successor.drawableHeight = geometryOnly ? 480 : 1080;
    const auto successorContracts =
        RuntimeContracts(false, successor.drawableWidth, successor.drawableHeight);
    const auto replace = [&]
    {
      if (geometryOnly)
        return service.AdoptPresentedGuiGeometryReplacement(
            {*old->targetUse, {102}, 8, 12}, successor, successorContracts);
      return service.AdoptPresentedGuiSdrReplacement(
          {*old->targetUse, {102}, 8, 12}, successor, successorContracts);
    };
    const auto retiringBefore = coordinator.GetRetiring().size();

    // A token in the coordinator alone is not proof of live GUI resource ownership.
    auto& observer = service.Authority();
    ASSERT_TRUE(VideoOutputAuthorityTestAccess::RemoveOwnerBinding(
        observer, old->ownerIdentity, OutputResourceKind::GUI_COMPOSITE));
    EXPECT_EQ(replace().code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity, old->ownerIdentity);
    EXPECT_EQ(coordinator.GetRetiring().size(), retiringBefore);
    VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
        observer, *admitted.correlation, {102}, 99, *old->resources.gui.token,
        OutputOwnerBindingLifecycle::ACTIVE, old->ownerIdentity);
    EXPECT_EQ(replace().code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity, old->ownerIdentity);
    EXPECT_EQ(coordinator.GetRetiring().size(), retiringBefore);
    ASSERT_TRUE(VideoOutputAuthorityTestAccess::RemoveOwnerBinding(
        observer, old->ownerIdentity, OutputResourceKind::GUI_COMPOSITE));
    VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
        observer, *admitted.correlation, {102}, 8, *old->resources.gui.token,
        OutputOwnerBindingLifecycle::ACTIVE, old->ownerIdentity);

    ASSERT_EQ(replace().code, OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
    const auto newOwner = coordinator.GetActive()->ownerIdentity;
    EXPECT_NE(newOwner, old->ownerIdentity);
    EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
    const auto& retiring = coordinator.GetRetiring();
    const auto record = std::find_if(retiring.begin(), retiring.end(), [&](const auto& item)
                                     { return item.ownerIdentity == old->ownerIdentity; });
    ASSERT_NE(record, retiring.end());
    EXPECT_EQ(record->targetUse, old->targetUse);
    EXPECT_EQ(record->surface.token, old->resources.surface);
    EXPECT_EQ(record->runtimeOutputTarget.token, old->resources.runtimeOutputTarget->token);
    EXPECT_EQ(record->gui.token, old->resources.gui.token);
    const auto retiredBindings = service.OwnerBindingsFor(old->ownerIdentity);
    for (const auto& binding : retiredBindings)
    {
      if (binding.requirement.HasToken())
      {
        EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::RETIRING);
      }
    }
    EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                  old->ownerIdentity, OutputResourceKind::SURFACE, *old->resources.surface,
                  OutputResourceCompletion::TERMINAL_SUCCESS).status,
              OutputOwnerRetirementStatus::UPDATED);
    EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                  old->ownerIdentity, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                  *old->resources.runtimeOutputTarget->token,
                  OutputResourceCompletion::TERMINAL_SUCCESS).status,
              OutputOwnerRetirementStatus::UPDATED);
    EXPECT_EQ(service.CompleteOwnerResourceRetirement(
                  old->ownerIdentity, OutputResourceKind::GUI_COMPOSITE,
                  *old->resources.gui.token, OutputResourceCompletion::TERMINAL_SUCCESS).status,
              OutputOwnerRetirementStatus::COMPLETE);
    EXPECT_TRUE(std::none_of(coordinator.GetRetiring().begin(), coordinator.GetRetiring().end(),
                             [&](const auto& item) { return item.ownerIdentity == old->ownerIdentity; }));
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity, newOwner);
  }
}

TEST(TestVideoOutputAuthority, PresentedGuiGeometryReplacementRejectsNonGeometryAuthority)
{
  VideoOutputTransitionService service;
  auto predecessor = PhysicalBaseline();
  predecessor.drawableWidth = 3840;
  predecessor.drawableHeight = 2160;
  const auto contracts = RuntimeContracts(false, 3840, 2160);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto oldOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;
  const auto bindingCount = service.Authority().OwnerBindings().size();

  auto successor = predecessor;
  successor.targetUse.targetIdentity = RuntimeTarget(20, 31, false);
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  successor.drawableWidth = 4096;
  successor.drawableHeight = 2160;
  const auto successorContracts = RuntimeContracts(false, 4096, 2160);
  const OutputPresentedGuiGeometryPredecessor exact{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  const auto rejected = [&](OutputPresentedGuiGeometryPredecessor proof,
                            OutputExistingPhysicalBaselineFacts next,
                            VideoOutputContracts nextContracts)
  {
    EXPECT_NE(service.AdoptPresentedGuiGeometryReplacement(proof, next, nextContracts).code,
              OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
    ASSERT_TRUE(service.Authority().Coordinator().GetActive());
    EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, oldOwner);
    EXPECT_EQ(service.Authority().Coordinator().GetActive()->targetUse, predecessor.targetUse);
    EXPECT_TRUE(service.Authority().Coordinator().GetRetiring().empty());
    EXPECT_EQ(service.Authority().OwnerBindings().size(), bindingCount);
  };

  auto forged = exact;
  forged.runtimeOwner = {500};
  rejected(forged, successor, contracts);
  forged = exact;
  forged.runtimeGeneration++;
  rejected(forged, successor, contracts);
  forged = exact;
  forged.swapchainGeneration++;
  rejected(forged, successor, contracts);
  forged = exact;
  forged.targetUse.targetGeneration = {39};
  rejected(forged, successor, contracts);

  auto mixed = successor;
  mixed.targetUse.targetIdentity = RuntimeTarget(21, 31, false);
  rejected(exact, mixed, successorContracts);
  mixed = successor;
  mixed.targetUse.targetIdentity = RuntimeTarget(20, 30, false);
  rejected(exact, mixed, successorContracts);
  mixed = successor;
  mixed.targetUse.targetIdentity = RuntimeTarget(20, 31, true);
  rejected(exact, mixed, successorContracts);
  mixed = successor;
  mixed.swapchainGeneration = predecessor.swapchainGeneration;
  rejected(exact, mixed, successorContracts);
  auto videoContracts = successorContracts;
  videoContracts.participants = OutputParticipantComposition::VIDEO_GUI;
  videoContracts.videoRenderTargetRequired = true;
  videoContracts.target = {OutputEncoding::SDR_BT709, OutputColorPrimaries::BT709,
                           OutputColorTransfer::SDR, OutputColorRange::FULL, std::nullopt,
                           std::nullopt, HdrOutputLuminanceSource::NONE, 4096, 2160,
                           VideoRenderTargetFormat::RGBA16_FLOAT, 4};
  rejected(exact, successor, videoContracts);

  auto sameDrawable = successor;
  sameDrawable.targetUse.targetIdentity = predecessor.targetUse.targetIdentity;
  sameDrawable.drawableWidth = 3840;
  rejected(exact, sameDrawable, contracts);

  auto wrongExtent = successorContracts;
  wrongExtent.outputWidth = 4095;
  rejected(exact, successor, wrongExtent);
  auto zeroExtent = successor;
  zeroExtent.drawableWidth = 0;
  rejected(exact, zeroExtent, successorContracts);

  auto changedContextFacts = successor;
  changedContextFacts.executionContextGeneration = 5;
  auto changedContext = RuntimeContracts(false, 4096, 2160, 5);
  rejected(exact, changedContextFacts, changedContext);

  auto changedDepthFacts = successor;
  changedDepthFacts.surface.channelDepth = 10;
  auto changedDepth = successorContracts;
  changedDepth.surface.channelDepth = 10;
  rejected(exact, changedDepthFacts, changedDepth);

  auto changedRangeFacts = successor;
  changedRangeFacts.surface.range = OutputColorRange::LIMITED;
  auto changedRange = successorContracts;
  changedRange.surface.range = OutputColorRange::LIMITED;
  changedRange.metadata.range = OutputColorRange::LIMITED;
  changedRange.gui.range = OutputColorRange::LIMITED;
  rejected(exact, changedRangeFacts, changedRange);

  auto changedGuiWhite = successorContracts;
  changedGuiWhite.gui.sdrReferenceWhiteNits = 250.0F;
  rejected(exact, successor, changedGuiWhite);

  auto changedMetadataPrimaries = successorContracts;
  changedMetadataPrimaries.metadata.primaries = OutputColorPrimaries::BT2020;
  rejected(exact, successor, changedMetadataPrimaries);
  auto changedMetadataTransfer = successorContracts;
  changedMetadataTransfer.metadata.transfer = OutputColorTransfer::PQ;
  rejected(exact, successor, changedMetadataTransfer);
  auto changedGuiEncoding = successorContracts;
  changedGuiEncoding.gui.encoding = GuiCompositeEncoding::SDR_IN_PQ;
  rejected(exact, successor, changedGuiEncoding);
  auto missingExtent = successorContracts;
  missingExtent.outputHeight = 0;
  rejected(exact, successor, missingExtent);

  EXPECT_EQ(service.AdoptPresentedGuiSdrReplacement(
                OutputPresentedGuiSdrPredecessor{predecessor.targetUse,
                                                  predecessor.runtimeOwner,
                                                  predecessor.runtimeGeneration,
                                                  predecessor.swapchainGeneration},
                successor, successorContracts)
                .code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES)
      << "the same-drawable route must remain strict when the target changed geometry";

  VideoOutputTransitionService missingBindingService;
  auto missingBindingPredecessor = PhysicalBaseline();
  missingBindingPredecessor.drawableWidth = 3840;
  missingBindingPredecessor.drawableHeight = 2160;
  ASSERT_EQ(missingBindingService.AdoptExistingPhysicalBaseline(
                missingBindingPredecessor, RuntimeContracts(false, 3840, 2160)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto missingBindingOwner =
      missingBindingService.Authority().Coordinator().GetActive()->ownerIdentity;
  ASSERT_TRUE(VideoOutputAuthorityTestAccess::RemoveOwnerBinding(
      missingBindingService.Authority(), missingBindingOwner, OutputResourceKind::SURFACE));
  auto missingBindingSuccessor = missingBindingPredecessor;
  missingBindingSuccessor.targetUse.targetIdentity = RuntimeTarget(20, 31, false);
  missingBindingSuccessor.targetUse.targetGeneration = {41};
  missingBindingSuccessor.runtimeOwner = {101};
  missingBindingSuccessor.runtimeGeneration = 8;
  missingBindingSuccessor.swapchainGeneration = 12;
  missingBindingSuccessor.drawableWidth = 4096;
  missingBindingSuccessor.drawableHeight = 2160;
  const OutputPresentedGuiGeometryPredecessor missingBindingProof{
      missingBindingPredecessor.targetUse, missingBindingPredecessor.runtimeOwner,
      missingBindingPredecessor.runtimeGeneration,
      missingBindingPredecessor.swapchainGeneration};
  EXPECT_NE(missingBindingService.AdoptPresentedGuiGeometryReplacement(
                missingBindingProof, missingBindingSuccessor,
                RuntimeContracts(false, 4096, 2160)).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  ASSERT_TRUE(missingBindingService.Authority().Coordinator().GetActive());
  EXPECT_EQ(missingBindingService.Authority().Coordinator().GetActive()->targetUse,
            missingBindingPredecessor.targetUse);
  EXPECT_TRUE(missingBindingService.Authority().Coordinator().GetRetiring().empty());
}

TEST(TestVideoOutputAuthority, CoordinatorGeometryReplacementPermitsOnlyQualifiedExtentChange)
{
  const auto predecessor = PhysicalBaseline();
  const auto oldContracts = RuntimeContracts(false, 3840, 2160);
  auto successor = predecessor.targetUse;
  successor.targetGeneration = {41};
  successor.targetIdentity = RuntimeTarget(20, 31, false);
  const OutputResourceTokens baselineResources{
      .surface = OutputResourceToken{201},
      .metadata = OutputResourceRequirement::NotRequired(),
      .target = OutputResourceRequirement::NotRequired(),
      .gui = OutputResourceRequirement::NotRequired(),
      .runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{202})};
  const OutputResourceTokens replacementResources{
      .surface = OutputResourceToken{203},
      .metadata = OutputResourceRequirement::NotRequired(),
      .target = OutputResourceRequirement::NotRequired(),
      .gui = OutputResourceRequirement::NotRequired(),
      .runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{204})};

  const auto run = [&](const VideoOutputContracts& nextContracts)
  {
    VideoOutputCoordinator coordinator;
    EXPECT_EQ(coordinator.AdoptExistingOutputBaseline(predecessor.targetUse, oldContracts,
                                                       baselineResources).code,
              OutputCoordinatorResultCode::ADOPTED_BASELINE);
    return coordinator.ReplacePresentedGuiGeometryBaseline(predecessor.targetUse, successor,
                                                            nextContracts, replacementResources);
  };

  const auto resized = RuntimeContracts(false, 4096, 2160);
  EXPECT_EQ(run(resized).code, OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);

  const auto rejected = [&](const VideoOutputContracts& nextContracts)
  {
    EXPECT_EQ(run(nextContracts).code, OutputCoordinatorResultCode::INVALID_CONTRACT);
  };
  auto changed = resized;
  changed.surface.channelDepth = 10;
  rejected(changed);

  changed = resized;
  changed.surface.range = OutputColorRange::LIMITED;
  changed.metadata.range = OutputColorRange::LIMITED;
  changed.gui.range = OutputColorRange::LIMITED;
  rejected(changed);

  changed = resized;
  changed.metadata.primaries = OutputColorPrimaries::BT2020;
  rejected(changed);
  changed = resized;
  changed.metadata.transfer = OutputColorTransfer::PQ;
  rejected(changed);

  changed = resized;
  changed.gui.sdrReferenceWhiteNits = 250.0F;
  rejected(changed);
  changed = resized;
  changed.gui.encoding = GuiCompositeEncoding::SDR_IN_PQ;
  rejected(changed);

  changed = resized;
  changed.participants = OutputParticipantComposition::VIDEO_GUI;
  changed.videoRenderTargetRequired = true;
  changed.target = {OutputEncoding::SDR_BT709, OutputColorPrimaries::BT709,
                    OutputColorTransfer::SDR, OutputColorRange::FULL, std::nullopt,
                    std::nullopt, HdrOutputLuminanceSource::NONE, 4096, 2160,
                    VideoRenderTargetFormat::RGBA16_FLOAT, 4};
  rejected(changed);

  changed = RuntimeContracts(true, 4096, 2160);
  rejected(changed);
  changed = resized;
  changed.executionContextGeneration = 5;
  rejected(changed);
  changed = resized;
  changed.outputWidth = 0;
  rejected(changed);
  changed = resized;
  changed.outputHeight = 0;
  rejected(changed);
}

TEST(TestVideoOutputAuthority, GeometryReplacementCannotDisplacePreparedCorrelatedActivation)
{
  VideoOutputCoordinator coordinator;
  const auto predecessor = PhysicalBaseline();
  ASSERT_EQ(coordinator.AdoptExistingOutputBaseline(
                predecessor.targetUse, RuntimeContracts(false, 3840, 2160),
                OutputResourceTokens{
                    .surface = OutputResourceToken{201},
                    .metadata = OutputResourceRequirement::NotRequired(),
                    .target = OutputResourceRequirement::NotRequired(),
                    .gui = OutputResourceRequirement::NotRequired(),
                    .runtimeOutputTarget =
                        OutputResourceRequirement::Ready(OutputResourceToken{202})})
                .code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  auto command = RuntimeOutputCommand(11, {101}, 8, 20, 31, 41, 50, 60, 0, 80, false);
  const PresentationTargetUseCorrelation successor{{41}, RuntimeTarget(20, 31, false)};
  command.authorization.targetUse = successor;
  const auto candidateContracts = RuntimeContracts(false, 4096, 2160);
  const auto request = coordinator.Request(command.authorization, candidateContracts, 0, true);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(request.correlation);

  OutputResourceTokens ready;
  ready.metadata = OutputResourceRequirement::NotRequired();
  ready.target = OutputResourceRequirement::NotRequired();
  ready.gui = OutputResourceRequirement::Ready(OutputResourceToken{205});
  ready.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{206});
  ASSERT_EQ(coordinator.MarkReady(request.transitionGeneration, ready).code,
            OutputCoordinatorResultCode::READY);
  PhysicalActivationPlan plan;
  const PhysicalActivationPlanContext context{
      PhysicalActivationRuntimeIdentity{predecessor.runtimeOwner, predecessor.runtimeGeneration},
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{101}, 8}};
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*request.correlation, plan, context).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);

  const auto activeBefore = coordinator.GetActive();
  const auto pendingBefore = coordinator.GetPending();
  ASSERT_TRUE(activeBefore);
  ASSERT_TRUE(pendingBefore);
  const auto result = coordinator.ReplacePresentedGuiGeometryBaseline(
      predecessor.targetUse, successor, candidateContracts,
      OutputResourceTokens{
          .surface = OutputResourceToken{207},
          .metadata = OutputResourceRequirement::NotRequired(),
          .target = OutputResourceRequirement::NotRequired(),
          .gui = OutputResourceRequirement::NotRequired(),
          .runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{208})});
  EXPECT_EQ(result.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  const auto activeAfter = coordinator.GetActive();
  ASSERT_TRUE(activeAfter);
  EXPECT_EQ(activeAfter->outputGeneration, activeBefore->outputGeneration);
  EXPECT_EQ(activeAfter->ownerIdentity, activeBefore->ownerIdentity);
  EXPECT_EQ(activeAfter->targetUse, activeBefore->targetUse);
  EXPECT_EQ(activeAfter->resources, activeBefore->resources);
  const auto pendingAfter = coordinator.GetPending();
  ASSERT_TRUE(pendingAfter);
  EXPECT_EQ(pendingAfter->transitionGeneration, pendingBefore->transitionGeneration);
  EXPECT_EQ(pendingAfter->state, pendingBefore->state);
  EXPECT_EQ(pendingAfter->preparedResources, pendingBefore->preparedResources);
  ASSERT_TRUE(coordinator.GetPhysicalActivationPlan());
  EXPECT_EQ(coordinator.GetPhysicalActivationPlan()->generation, plan.generation);
  EXPECT_TRUE(coordinator.GetRetiring().empty());
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementRequiresExactSdrPredecessor)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto oldOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;
  const auto oldBindingCount = service.Authority().OwnerBindings().size();

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor exact{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  const auto rejected = [&](OutputPresentedGuiSdrPredecessor proof,
                            OutputExistingPhysicalBaselineFacts next,
                            VideoOutputContracts nextContracts)
  {
    EXPECT_NE(service.AdoptPresentedGuiSdrReplacement(proof, next, nextContracts).code,
              OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
    const auto& coordinator = service.Authority().Coordinator();
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity, oldOwner);
    EXPECT_EQ(coordinator.GetActive()->targetUse, predecessor.targetUse);
    EXPECT_TRUE(coordinator.GetRetiring().empty());
    EXPECT_EQ(service.Authority().OwnerBindings().size(), oldBindingCount);
  };

  auto forged = exact;
  forged.runtimeOwner = {500};
  rejected(forged, successor, contracts);
  forged = exact;
  forged.runtimeGeneration++;
  rejected(forged, successor, contracts);
  forged = exact;
  forged.swapchainGeneration++;
  rejected(forged, successor, contracts);
  forged = exact;
  forged.targetUse.targetGeneration = {39};
  rejected(forged, successor, contracts);
  auto mixedSuccessor = successor;
  mixedSuccessor.targetUse.targetIdentity = RuntimeTarget(21, 30, false);
  rejected(exact, mixedSuccessor, contracts);
  mixedSuccessor = successor;
  mixedSuccessor.swapchainGeneration = predecessor.swapchainGeneration;
  rejected(exact, mixedSuccessor, contracts);
  rejected(exact, successor, RuntimeContracts(true));
  auto video = contracts;
  video.participants = OutputParticipantComposition::VIDEO_GUI;
  video.videoRenderTargetRequired = true;
  rejected(exact, successor, video);

  EXPECT_EQ(service.AdoptPresentedGuiSdrReplacement(exact, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  // Stale and repeated feedback cannot shift the new semantic owner again.
  const auto activeAfter = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(activeAfter);
  const auto ownerAfter = activeAfter->ownerIdentity;
  EXPECT_NE(service.AdoptPresentedGuiSdrReplacement(exact, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, ownerAfter);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementPreservesRequestedVideoSuccessor)
{
  VideoOutputTransitionService service;
  const auto baseline = PhysicalBaseline();
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(baseline, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto admission = service.AdmitRuntimeOutputCandidate(
      RuntimeOutputCommand(10, {102}, 8, 20, 30, 41, 50, 60, 0, 80, false));
  ASSERT_NE(admission.classification, VideoOutputAuthorityClassification::REJECTED);
  ASSERT_TRUE(admission.correlation);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  const auto pendingGeneration =
      service.Authority().Coordinator().GetPending()->transitionGeneration;
  ASSERT_EQ(service.BeginActivationDeferral(*admission.correlation),
            OutputActivationDeferralResult::BEGUN);
  PhysicalActivationPlan plan;
  const PhysicalActivationPlanContext context{
      PhysicalActivationRuntimeIdentity{baseline.runtimeOwner, baseline.runtimeGeneration},
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{102}, 8}};
  ASSERT_EQ(service.PreparePhysicalActivationPlan(*admission.correlation, plan, context).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  ASSERT_TRUE(plan.IsValid());
  const auto& prepared = service.Authority().Coordinator().GetPending()->preparedResources;
  const auto token = prepared.runtimeOutputTarget &&
                             prepared.runtimeOutputTarget->HasToken()
                         ? prepared.runtimeOutputTarget->token
                         : std::nullopt;
  ASSERT_TRUE(VideoOutputAuthorityTestAccess::Coordinator(service.Authority())
                  .DiscardPreparedRuntimeCandidate(pendingGeneration, token));
  ASSERT_TRUE(service.Authority().Coordinator().GetPhysicalActivationPlan());
  ASSERT_EQ(service.Authority().Coordinator().GetPending()->state,
            PendingOutputState::REQUESTED);

  auto successor = baseline;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {101};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      baseline.targetUse, baseline.runtimeOwner, baseline.runtimeGeneration,
      baseline.swapchainGeneration};
  ASSERT_EQ(service.AdoptPresentedGuiSdrReplacement(
                proof, successor, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->transitionGeneration,
            pendingGeneration);
  EXPECT_FALSE(service.Authority().Coordinator().GetPhysicalActivationPlan())
      << "discarded correlated candidate must not retain a live activation plan";
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->targetUse, successor.targetUse);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementCompletesExactCancelledRuntimeRequest)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const OutputOwnerInstanceIdentity cancelledOwner{102};
  const auto command = RuntimeOutputCommand(10, cancelledOwner, 8, 20, 30, 41,
                                            50, 60, 0, 80, false);
  const auto admitted = service.AdmitRuntimeOutputCandidate(command);
  ASSERT_TRUE(admitted.correlation);
  ASSERT_EQ(service.CancelRuntimeOutputOwnersCandidate(*admitted.correlation, cancelledOwner),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  ASSERT_EQ(service.Authority().Coordinator().GetPending()->state,
            PendingOutputState::REQUESTED);

  const auto cancelledBindings = service.Authority().OwnerBindingsFor(*admitted.correlation);
  for (const auto& binding : cancelledBindings)
  {
    if (binding.kind == OutputResourceKind::GUI_COMPOSITE &&
        binding.lifecycle == OutputOwnerBindingLifecycle::PENDING && binding.requirement.token)
    {
      ASSERT_EQ(service.CancelAbandonedGuiCandidateBinding(
                    *admitted.correlation, cancelledOwner,
                    GuiCompositeResourceIdentity{8, cancelledOwner}, *binding.requirement.token),
                OutputOwnerBindingStatus::BOUND);
    }
  }

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {103};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  ASSERT_EQ(service.AdoptPresentedGuiSdrReplacement(proof, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->targetUse, successor.targetUse);
  EXPECT_FALSE(coordinator.GetPending());
  ASSERT_EQ(coordinator.GetRetiring().size(), 1U);
  EXPECT_EQ(coordinator.GetRetiring().front().targetUse, predecessor.targetUse);
  EXPECT_FALSE(coordinator.HasDuplicateResourceOwnership());
  // A cancelled correlation cannot subsequently be reused as a new candidate.
  EXPECT_NE(service.RegisterRuntimeOutputOwnersCandidate(*admitted.correlation, cancelledOwner),
            OutputOwnerBindingStatus::BOUND);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementWaitsForCancelledGuiBindingTerminal)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const OutputOwnerInstanceIdentity cancelledOwner{102};
  const auto admitted = service.AdmitRuntimeOutputCandidate(
      RuntimeOutputCommand(10, cancelledOwner, 8, 20, 30, 41, 50, 60, 0, 80, false));
  ASSERT_TRUE(admitted.correlation);
  ASSERT_EQ(service.CancelRuntimeOutputOwnersCandidate(*admitted.correlation, cancelledOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto candidateBindings = service.Authority().OwnerBindingsFor(*admitted.correlation);
  auto gui = std::find_if(candidateBindings.begin(), candidateBindings.end(), [](const auto& b)
  {
    return b.kind == OutputResourceKind::GUI_COMPOSITE &&
           b.lifecycle == OutputOwnerBindingLifecycle::PENDING && b.requirement.HasToken();
  });
  ASSERT_NE(gui, candidateBindings.end());
  const auto token = *gui->requirement.token;

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {103};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  ASSERT_EQ(service.AdoptPresentedGuiSdrReplacement(proof, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending())
      << "live GUI resource prevents premature coordinator cleanup";
  ASSERT_EQ(service.CancelAbandonedGuiCandidateBinding(
                *admitted.correlation, cancelledOwner,
                GuiCompositeResourceIdentity{8, cancelledOwner}, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_FALSE(service.Authority().Coordinator().GetPending())
      << "terminal GUI evidence permits exact cleanup after C4 promotion";
  ASSERT_TRUE(service.Authority().Coordinator().GetActive());
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->targetUse, successor.targetUse);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementKeepsReissuedRuntimeCandidate)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const OutputOwnerInstanceIdentity discardedOwner{102};
  const auto admitted = service.AdmitRuntimeOutputCandidate(
      RuntimeOutputCommand(10, discardedOwner, 8, 20, 30, 41, 50, 60, 0, 80, false));
  ASSERT_TRUE(admitted.correlation);
  ASSERT_EQ(service.CancelRuntimeOutputOwnersCandidate(*admitted.correlation, discardedOwner),
            OutputOwnerBindingStatus::BOUND);
  // The same transition is still live: a new runtime owner prepared resources.
  const OutputOwnerInstanceIdentity liveOwner{104};
  ASSERT_EQ(service.RegisterRuntimeOutputOwnersCandidate(*admitted.correlation, liveOwner),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  ASSERT_EQ(service.Authority().Coordinator().GetPending()->state,
            PendingOutputState::READY);

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {41};
  successor.runtimeOwner = {103};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  ASSERT_EQ(service.AdoptPresentedGuiSdrReplacement(proof, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().Correlate(
                service.Authority().Coordinator().GetPending()->transitionGeneration),
            admitted.correlation);
}

TEST(TestVideoOutputAuthority, PresentedGuiSdrReplacementKeepsCancelledDifferentTarget)
{
  VideoOutputTransitionService service;
  const auto predecessor = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(predecessor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const OutputOwnerInstanceIdentity cancelledOwner{102};
  const auto admitted = service.AdmitRuntimeOutputCandidate(
      RuntimeOutputCommand(10, cancelledOwner, 8, 20, 30, 41, 50, 60, 0, 80, false));
  ASSERT_TRUE(admitted.correlation);
  ASSERT_EQ(service.CancelRuntimeOutputOwnersCandidate(*admitted.correlation, cancelledOwner),
            OutputOwnerBindingStatus::BOUND);

  auto successor = predecessor;
  successor.targetUse.targetGeneration = {42}; // not the cancelled request's target
  successor.runtimeOwner = {103};
  successor.runtimeGeneration = 8;
  successor.swapchainGeneration = 12;
  const OutputPresentedGuiSdrPredecessor proof{
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration};
  ASSERT_EQ(service.AdoptPresentedGuiSdrReplacement(proof, successor, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().Correlate(
                service.Authority().Coordinator().GetPending()->transitionGeneration),
            admitted.correlation);
}

TEST(TestVideoOutputAuthority, TerminalBaselineRejectsMismatchedPhysicalTargetIdentity)
{
  VideoOutputTransitionService service;
  const auto exactFacts = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(exactFacts, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeBefore = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(activeBefore);

  auto staleFacts = exactFacts;
  staleFacts.targetUse.targetIdentity = RuntimeTarget(21, 31, false);
  ASSERT_NE(staleFacts.targetUse, exactFacts.targetUse);
  const auto result = service.AdoptExistingPhysicalBaseline(staleFacts, contracts);
  EXPECT_EQ(result.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS)
      << "terminal-baseline facts for another physical target cannot replace the exact ACTIVE "
         "target";
  const auto activeAfter = service.Authority().Coordinator().GetActive();
  ASSERT_TRUE(activeAfter);
  EXPECT_EQ(activeAfter->ownerIdentity, activeBefore->ownerIdentity);
  EXPECT_EQ(activeAfter->targetUse, exactFacts.targetUse);
  EXPECT_FALSE(service.Authority().Coordinator().GetPending());
}

TEST(TestVideoOutputAuthority, PhysicalBaselineRevalidationAllowsExactActiveWithSuccessorPending)
{
  VideoOutputTransitionService service;
  const auto facts = PhysicalBaseline();
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;
  ASSERT_NE(service.AdmitRuntimeOutputCandidate(RuntimeOutputCommand()).classification,
            VideoOutputAuthorityClassification::REJECTED);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  const auto pendingGeneration =
      service.Authority().Coordinator().GetPending()->transitionGeneration;

  const auto revalidated =
      service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false));
  EXPECT_EQ(revalidated.code, OutputCoordinatorResultCode::ADOPTED_BASELINE);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->transitionGeneration,
            pendingGeneration);
}

TEST(TestVideoOutputAuthority, PhysicalBaselineRevalidationRejectsStaleSurfaceResourceGeneration)
{
  VideoOutputTransitionService service;
  const auto facts = PhysicalBaseline();
  const auto contracts = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(facts, contracts).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  VideoOutputAuthorityTestAccess::SetActiveSurfaceBindingResourceGeneration(
      service.Authority(), activeOwner, facts.swapchainGeneration + 1);
  const auto rejected = service.AdoptExistingPhysicalBaseline(facts, contracts);
  EXPECT_EQ(rejected.code, OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->targetUse, facts.targetUse)
      << "a stale physical binding cannot displace or rewrite the exact ACTIVE target";
}

TEST(TestVideoOutputAuthority,
     ExactPhysicalBaselineCanBeAdoptedAfterPendingSuccessorWithoutPromotingIt)
{
  VideoOutputTransitionService service;
  const auto request = RuntimeOutputCommand();
  ASSERT_FALSE(request.preparation)
      << "runtime-output requests carry logical contracts, not adapter preparation snapshots";
  ASSERT_TRUE(request.runtimeOutputContracts);
  const auto pendingAdmission = service.AdmitRuntimeOutputCandidate(request);
  ASSERT_NE(pendingAdmission.classification, VideoOutputAuthorityClassification::REJECTED);
  ASSERT_TRUE(pendingAdmission.correlation);
  const auto pendingBefore = service.Authority().Coordinator().GetPending();
  ASSERT_TRUE(pendingBefore);
  const auto pendingGeneration = pendingBefore->transitionGeneration;
  const auto pendingCorrelation = *pendingAdmission.correlation;
  const auto pendingRequest = pendingBefore->authorization.runtimeOutputRequest;
  const auto pendingState = pendingBefore->state;
  const auto pendingSurfaceEncoding = pendingBefore->contracts.surface.encoding;

  const auto facts = PhysicalBaseline();
  const auto adopted = service.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false));
  ASSERT_EQ(adopted.code, OutputCoordinatorResultCode::ADOPTED_BASELINE);

  const auto& coordinator = service.Authority().Coordinator();
  ASSERT_TRUE(coordinator.GetActive());
  EXPECT_EQ(coordinator.GetActive()->targetUse, facts.targetUse);
  EXPECT_EQ(coordinator.GetActive()->contracts.surface.encoding, OutputSurfaceEncoding::SDR);
  ASSERT_TRUE(coordinator.GetPending());
  EXPECT_EQ(coordinator.GetPending()->transitionGeneration, pendingGeneration);
  EXPECT_EQ(coordinator.Correlate(pendingGeneration), pendingCorrelation);
  EXPECT_EQ(coordinator.GetPending()->state, pendingState);
  EXPECT_EQ(coordinator.GetPending()->contracts.surface.encoding, pendingSurfaceEncoding);
  EXPECT_EQ(coordinator.GetPending()->authorization.runtimeOutputRequest, pendingRequest);
  EXPECT_EQ(coordinator.GetPending()->authorization.targetUse->targetIdentity.output.surfaceEncoding,
            OutputSurfaceEncoding::PQ);
}

TEST(TestVideoOutputAuthority, RuntimeGuiCandidateSupersessionKeepsExactActivePredecessor)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  baseline.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  baseline.metadata = {};
  baseline.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL};
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptBaseline(service.Authority(),
                                                       PhysicalBaseline(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  const auto first = service.AdmitRuntimeOutputCandidate(RuntimeOutputCommand());
  ASSERT_TRUE(first.correlation);
  ASSERT_TRUE(first.transitionGeneration);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());

  auto replacementCommand = RuntimeOutputCommand(
      11, {102}, 8, 21, 31, 41, 51, 61, 71, 81);
  replacementCommand.runtimeOutputCandidateScope->outputWidth = 1280;
  replacementCommand.runtimeOutputContracts->outputWidth = 1280;
  const auto replacement =
      service.AdmitRuntimeOutputCandidate(std::move(replacementCommand));
  ASSERT_EQ(replacement.classification, VideoOutputAuthorityClassification::CONTRACT_CHANGED);
  ASSERT_TRUE(replacement.correlation);
  EXPECT_NE(replacement.correlation, first.correlation);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->transitionGeneration,
            replacement.transitionGeneration);
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  const auto supersededBindings = service.Authority().OwnerBindingsFor(*first.correlation);
  ASSERT_FALSE(supersededBindings.empty());
  EXPECT_TRUE(std::all_of(supersededBindings.begin(), supersededBindings.end(), [](const auto& b)
  { return b.lifecycle == OutputOwnerBindingLifecycle::RETIRING; }));
  EXPECT_EQ(VideoOutputAuthorityTestAccess::Activate(service.Authority(),
                                                  *first.transitionGeneration,
                                                  OutputResourceToken{999}, 1)
                .code,
            OutputCoordinatorResultCode::STALE_TRANSITION);
}

TEST(TestVideoOutputAuthority,
     RuntimeGuiCandidateOwnerReplacementDoesNotReusePendingCorrelation)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  ASSERT_EQ(service.AdoptExistingPhysicalBaseline(PhysicalBaseline(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  auto& authority = service.Authority();
  const auto activeOwner = authority.Coordinator().GetActive()->ownerIdentity;

  auto firstCommand =
      RuntimeOutputCommand(11, {102}, 8, 20, 30, 41, 51, 61, 0, 81, false);
  const auto first = service.AdmitRuntimeOutputCandidate(firstCommand);
  ASSERT_NE(first.classification, VideoOutputAuthorityClassification::REJECTED);
  ASSERT_TRUE(first.correlation);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  // Same application request, same physical presentation target, same
  // semantic output contracts, but a different concrete runtime owner.
  auto secondCommand = firstCommand;
  secondCommand.runtimeOutputCandidateScope->runtimeCandidateOwner = {103};
  ASSERT_TRUE(secondCommand.IsTransportValid());

  const auto second = service.AdmitRuntimeOutputCandidate(secondCommand);
  ASSERT_NE(second.classification, VideoOutputAuthorityClassification::REJECTED);
  ASSERT_TRUE(second.correlation);
  EXPECT_NE(second.correlation, first.correlation);

  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->ownerIdentity, activeOwner);

  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  const auto previousBindings = authority.OwnerBindingsFor(*first.correlation);
  ASSERT_FALSE(previousBindings.empty());
  for (const auto& binding : previousBindings)
  {
    EXPECT_TRUE(binding.lifecycle == OutputOwnerBindingLifecycle::RETIRING ||
                binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL);
  }

  const auto successorBindings = authority.OwnerBindingsFor(*second.correlation);
  ASSERT_FALSE(successorBindings.empty());
  for (const auto& binding : successorBindings)
  {
    if (binding.ownerInstanceIdentity)
    {
      EXPECT_EQ(binding.ownerInstanceIdentity,
                secondCommand.runtimeOutputCandidateScope->runtimeCandidateOwner);
    }
  }

  const auto duplicate = service.AdmitRuntimeOutputCandidate(secondCommand);
  EXPECT_EQ(duplicate.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_EQ(duplicate.correlation, second.correlation);
}

TEST(TestVideoOutputAuthority, RuntimeGuiCandidateRequalificationCancelsPendingOnly)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  baseline.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  baseline.metadata = {};
  baseline.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL};
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptBaseline(service.Authority(),
                                                       PhysicalBaseline(), baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;

  const auto admitted = service.AdmitRuntimeOutputCandidate(RuntimeOutputCommand());
  ASSERT_TRUE(admitted.correlation);
  ASSERT_TRUE(admitted.transitionGeneration);
  ASSERT_TRUE(service.Authority().Coordinator().GetPending());
  ASSERT_EQ(service.Mailbox().Invalidate(
                CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT),
            CurrentOutputMailboxResult::INVALIDATED);
  const auto invalidation = service.Mailbox().Peek();
  ASSERT_TRUE(invalidation);
  const auto cancelled = service.Authority().Observe(
      *invalidation, service.Mailbox().QualificationGeneration(),
      PhysicalBaseline().targetUse);
  ASSERT_TRUE(service.Mailbox().Consume(*invalidation));

  EXPECT_EQ(cancelled.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(service.Authority().Coordinator().GetPending());
  ASSERT_TRUE(service.Authority().Coordinator().GetActive());
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
  EXPECT_FALSE(service.Authority().Coordinator().Correlate(*admitted.transitionGeneration));
}

TEST(TestVideoOutputAuthority, RequalificationRejectsCoordinatorForDifferentPhysicalTarget)
{
  VideoOutputTransitionService service;
  auto baseline = RuntimeContracts(false);
  baseline.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  baseline.metadata = {};
  baseline.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL};
  ASSERT_EQ(VideoOutputAuthorityTestAccess::AdoptBaseline(service.Authority(), PhysicalBaseline(),
                                                       baseline).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeOwner = service.Authority().Coordinator().GetActive()->ownerIdentity;
  ASSERT_EQ(service.Mailbox().Invalidate(
                CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT),
            CurrentOutputMailboxResult::INVALIDATED);
  const auto invalidation = service.Mailbox().Peek();
  ASSERT_TRUE(invalidation);
  auto wrongTarget = PhysicalBaseline().targetUse;
  ++wrongTarget.targetGeneration.value;
  const auto observed = service.Authority().Observe(
      *invalidation, service.Mailbox().QualificationGeneration(), wrongTarget);
  ASSERT_TRUE(service.Mailbox().Consume(*invalidation));
  EXPECT_EQ(observed.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
  ASSERT_TRUE(service.Authority().Coordinator().GetActive())
      << "failed exact requalification must preserve committed ownership";
  EXPECT_EQ(service.Authority().Coordinator().GetActive()->ownerIdentity, activeOwner);
}

TEST(TestVideoOutputAuthority, RuntimeGuiCandidateRejectsMixedRequestAndCandidateIdentity)
{
  VideoOutputTransitionService service;
  auto command = RuntimeOutputCommand();
  command.runtimeOutputCandidateScope->request.generation += 1;
  EXPECT_FALSE(command.IsTransportValid());
  const auto rejected = service.AdmitRuntimeOutputCandidate(std::move(command));
  EXPECT_EQ(rejected.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_FALSE(service.Authority().Coordinator().GetPending());
  EXPECT_TRUE(service.Mailbox().Empty());
}

TEST(TestVideoOutputAuthority, ActivationDeferralPreservesOrderedMailboxEvents)
{
  CurrentOutputAuthorizationMailbox mailbox;
  const OutputTransitionCorrelation correlation{{77}, 19};
  ASSERT_TRUE(mailbox.BeginActivationDeferral(correlation));

  auto first = NativeSdrCommand();
  auto second = NativeSdrCommand();
  auto third = NativeSdrCommand();
  second.authorization.settingsGeneration += 1;
  second.policy.settingsGeneration += 1;
  third.authorization.settingsGeneration += 2;
  third.policy.settingsGeneration += 2;

  ASSERT_EQ(mailbox.Publish(first), CurrentOutputMailboxResult::DEFERRED);
  const auto firstEvent = mailbox.Peek();
  ASSERT_TRUE(firstEvent);
  ASSERT_EQ(firstEvent->type, CurrentOutputMailboxEventType::COMMAND);
  EXPECT_TRUE(firstEvent->requiresPlatformHandoff);
  ASSERT_EQ(mailbox.Publish(second), CurrentOutputMailboxResult::DEFERRED);
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::DEFERRED);
  ASSERT_EQ(mailbox.Publish(third), CurrentOutputMailboxResult::DEFERRED);

  EXPECT_TRUE(mailbox.ActivationDeferred());
  EXPECT_FALSE(mailbox.Consume(*firstEvent));
  EXPECT_FALSE(mailbox.Take());
  EXPECT_EQ(mailbox.PendingCount(), 4U);
  ASSERT_TRUE(mailbox.LatestCommand());
  EXPECT_EQ(mailbox.LatestCommand()->authorization.settingsGeneration,
            third.authorization.settingsGeneration);

  EXPECT_FALSE(mailbox.EndActivationDeferral(OutputTransitionCorrelation{{77}, 20}));
  ASSERT_TRUE(mailbox.EndActivationDeferral(correlation));
  const auto consumeNext = [&mailbox]()
  {
    auto event = mailbox.Peek();
    if (event)
    {
      EXPECT_TRUE(mailbox.Consume(*event));
    }
    return event;
  };
  const auto firstCommitted = consumeNext();
  const auto secondCommitted = consumeNext();
  const auto invalidation = consumeNext();
  const auto thirdCommitted = consumeNext();
  ASSERT_TRUE(firstCommitted);
  ASSERT_TRUE(secondCommitted);
  ASSERT_TRUE(invalidation);
  ASSERT_TRUE(thirdCommitted);
  EXPECT_TRUE(firstCommitted->requiresPlatformHandoff);
  EXPECT_TRUE(secondCommitted->requiresPlatformHandoff);
  EXPECT_FALSE(invalidation->requiresPlatformHandoff);
  EXPECT_TRUE(thirdCommitted->requiresPlatformHandoff);
  EXPECT_EQ(firstCommitted->command->mailboxGeneration,
            secondCommitted->command->mailboxGeneration - 1);
  EXPECT_EQ(invalidation->type, CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(thirdCommitted->type, CurrentOutputMailboxEventType::COMMAND);
  EXPECT_TRUE(mailbox.Empty());
}

TEST(TestVideoOutputAuthority, QualifiedVideoDrawTokenPreservesValidDrawTuple)
{
  auto command = Command(4, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedVideoDrawToken token{command.authorization.identity, command.authorization.handle,
                               command.authorization.rendererGeneration, command};
  ASSERT_TRUE(token.IsValid());

  auto stale = token;
  stale.handle.generation++;
  EXPECT_TRUE(stale.IsValid());
  stale = token;
  stale.identity.sequence++;
  EXPECT_TRUE(stale.IsValid());
}

TEST(TestVideoOutputAuthority, QualifiedVideoDrawTokenSeparatesDrawAndOutputContractIdentity)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  const VideoPictureIdentity drawIdentity{3, 20, 9};
  const RenderFrameHandle drawHandle{2, 20};
  const QualifiedVideoDrawToken token{drawIdentity, drawHandle, 1, command};

  EXPECT_TRUE(token.IsValid());
  EXPECT_NE(token.identity.sequence, token.outputCommand.authorization.identity.sequence);
  EXPECT_NE(token.handle, token.outputCommand.authorization.handle);
}

TEST(TestVideoOutputAuthority, QualifiedVideoDrawTokenRetainsStableContractAcrossDrawFrames)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  const QualifiedVideoDrawToken first{{3, 20, 9}, {2, 20}, 1, command};
  const QualifiedVideoDrawToken second{{3, 21, 9}, {2, 21}, 1, command};
  const QualifiedVideoDrawToken third{{3, 22, 9}, {2, 22}, 1, command};

  EXPECT_TRUE(first.IsValid());
  EXPECT_TRUE(second.IsValid());
  EXPECT_TRUE(third.IsValid());
  EXPECT_EQ(first.outputCommand.mailboxGeneration, second.outputCommand.mailboxGeneration);
  EXPECT_EQ(second.outputCommand.qualificationGeneration,
            third.outputCommand.qualificationGeneration);
  EXPECT_NE(first.identity.sequence, second.identity.sequence);
  EXPECT_NE(second.handle, third.handle);
}

TEST(TestVideoOutputAuthority, QualifiedVideoDrawTokenRejectsIncompatibleRendererContract)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;
  command.authorization.rendererGeneration = 2;

  const QualifiedVideoDrawToken token{{3, 20, 9}, {2, 20}, 1, command};
  EXPECT_FALSE(token.IsValid());
}

TEST(TestVideoOutputAuthority, QualifiedOutputCommandEqualityIsPlatformNeutral)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  ASSERT_TRUE(command.IsTransportValid());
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

TEST(TestVideoOutputAuthority, QualifiedNativePresentationRequiresCommonCorrelationFacts)
{
  auto command = Command(4, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedNativePresentationSubmissionObservation observation;
  observation.publicationGeneration = 3;
  observation.identity = {3, 20, 9};
  observation.handle = {2, 20};
  observation.rendererExecutionGeneration = 11;
  observation.outputCommand = command;

  ASSERT_TRUE(observation.IsValid());

  auto invalid = observation;
  invalid.publicationGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.identity = {};
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.handle = {2, 0};
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.rendererExecutionGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());

  invalid = observation;
  invalid.outputCommand.mailboxGeneration = 0;
  EXPECT_FALSE(invalid.IsValid());
}

TEST(TestVideoOutputAuthority,
     QualifiedNativePresentationKeepsDrawAndOutputAuthoritiesIndependent)
{
  auto command = Command(1, OutputEncoding::PQ_BT2020);
  command.mailboxGeneration = 7;
  command.qualificationGeneration = 8;

  QualifiedNativePresentationSubmissionObservation observation;
  observation.publicationGeneration = 3;
  observation.identity = {3, 20, 9};
  observation.handle = {2, 20};
  observation.rendererExecutionGeneration = 11;
  observation.outputCommand = command;

  ASSERT_TRUE(observation.IsValid());

  EXPECT_NE(observation.identity.sequence,
            observation.outputCommand.authorization.identity.sequence);
  EXPECT_NE(observation.handle,
            observation.outputCommand.authorization.handle);

  // Renderer execution and output-contract renderer generations are separate
  // authority domains and must never be required to share a generation.
  EXPECT_NE(observation.rendererExecutionGeneration,
            observation.outputCommand.authorization.rendererGeneration);
}

TEST(TestVideoOutputAuthority, PublishedCommandIsImmutableCompleteTransport)
{
  CurrentOutputAuthorizationMailbox mailbox;
  auto produced = Command(17, OutputEncoding::SDR_BT709);
  const auto authorization = produced.authorization;
  ASSERT_EQ(mailbox.Publish(produced), CurrentOutputMailboxResult::PUBLISHED);

  // The producer may disappear or mutate its stack copy immediately after publication; the
  // mailbox keeps the complete command value, including policy and existing mailbox identity.
  produced.policy.desiredOutput.encoding = OutputEncoding::INVALID;
  const auto event = mailbox.Peek();
  ASSERT_TRUE(event);
  ASSERT_TRUE(event->command);
  const auto delivered = *event->command;
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_EQ(delivered.policy.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(delivered.authorization.identity.sequence, authorization.identity.sequence);
  EXPECT_NE(delivered.mailboxGeneration, 0U);
  EXPECT_NE(delivered.qualificationGeneration, 0U);

  // A consumer may drain the mailbox after the publisher took its immutable assigned copy. That
  // copy remains the exact transport command; it must not be re-read from the consumed mailbox.
  ASSERT_TRUE(mailbox.Consume(*event));
  EXPECT_FALSE(mailbox.Peek());
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_EQ(delivered.mailboxGeneration, event->command->mailboxGeneration);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  auto replacement = Command(18, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(mailbox.Publish(replacement), CurrentOutputMailboxResult::PUBLISHED);
  ASSERT_TRUE(mailbox.Peek());
  EXPECT_EQ(mailbox.Peek()->type, CurrentOutputMailboxEventType::INVALIDATION);
  const auto latest = mailbox.LatestCommand();
  ASSERT_TRUE(latest);
  EXPECT_TRUE(latest->IsTransportValid());
  EXPECT_EQ(latest->authorization.identity.sequence, 18U);
}

TEST(TestVideoOutputAuthority, IdenticalContractsRemainUnchangedWithoutNewPendingGeneration)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_EQ(first.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(first.transitionGeneration);

  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto unchanged = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(unchanged.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_EQ(unchanged.transitionGeneration, first.transitionGeneration);
  EXPECT_FALSE(unchanged.shouldLog);
  ASSERT_TRUE(authority.Authorization());
  EXPECT_EQ(authority.Authorization()->identity.sequence, 2U);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(authority.Coordinator().GetActive());
  EXPECT_TRUE(authority.Coordinator().GetRetiring().empty());
}

TEST(TestVideoOutputAuthority, DifferentContractsReplaceOnlyRequestedAuthorityIntent)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.transitionGeneration);
  ASSERT_TRUE(first.correlation);

  ASSERT_EQ(mailbox.Publish(Command(2, OutputEncoding::SDR_BT709)),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto changed = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(changed.classification, VideoOutputAuthorityClassification::CONTRACT_CHANGED);
  ASSERT_TRUE(changed.transitionGeneration);
  EXPECT_NE(changed.transitionGeneration, first.transitionGeneration);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(authority.Coordinator().GetActive());
  EXPECT_TRUE(authority.Coordinator().GetRetiring().empty());
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.surface);
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.metadata);
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.target);
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.gui);
}

TEST(TestVideoOutputAuthority, MissingPreparationIsTypedAndTransitionOnly)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation.reset();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  ASSERT_TRUE(event->command);
  const auto delivered = *event->command;
  EXPECT_TRUE(delivered.IsTransportValid());
  EXPECT_TRUE(mailbox.Empty());
  const auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(first.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(first.reason, VideoOutputAuthorityReason::MISSING_ADAPTER_PREPARATION);
  EXPECT_TRUE(first.shouldLog);
  ASSERT_TRUE(authority.Authorization());
  ASSERT_TRUE(authority.CurrentCommand());
  EXPECT_EQ(authority.Authorization()->identity.epoch, delivered.authorization.identity.epoch);
  EXPECT_EQ(authority.Authorization()->identity.sequence, delivered.authorization.identity.sequence);
  EXPECT_EQ(authority.Authorization()->identity.timelineGeneration,
            delivered.authorization.identity.timelineGeneration);
  EXPECT_EQ(authority.Authorization()->handle, delivered.authorization.handle);
  EXPECT_EQ(authority.Authorization()->rendererGeneration, delivered.authorization.rendererGeneration);
  EXPECT_EQ(authority.Authorization()->displayGeneration, delivered.authorization.displayGeneration);
  EXPECT_EQ(authority.Authorization()->settingsGeneration, delivered.authorization.settingsGeneration);
  EXPECT_EQ(authority.CurrentCommand()->mailboxGeneration, delivered.mailboxGeneration);
  EXPECT_EQ(authority.CurrentCommand()->qualificationGeneration,
            delivered.qualificationGeneration);
  EXPECT_EQ(authority.CurrentCommand()->policy.desiredOutput.encoding,
            delivered.policy.desiredOutput.encoding);
  EXPECT_EQ(authority.CurrentCommand()->policy.desiredOutput.mode,
            delivered.policy.desiredOutput.mode);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  EXPECT_FALSE(authority.Coordinator().GetActive());
  EXPECT_TRUE(authority.Coordinator().GetRetiring().empty());

  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto repeated = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(repeated.reason, first.reason);
  EXPECT_FALSE(repeated.shouldLog);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_EQ(authority.Observe(*event, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(authority.Authorization());
  EXPECT_FALSE(authority.CurrentCommand());
}

TEST(TestVideoOutputAuthority, MissingPreparationMalformedCommandDoesNotRetainAuthority)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation.reset();
  command.policy.rendererGeneration = 0;
  ASSERT_FALSE(command.IsTransportValid());
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);

  const auto observation = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(observation.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(observation.reason, VideoOutputAuthorityReason::INVALID_COMMAND_TRANSPORT);
  EXPECT_FALSE(authority.Authorization());
  EXPECT_FALSE(authority.CurrentCommand());
  EXPECT_FALSE(authority.Coordinator().GetPending());
}

TEST(TestVideoOutputAuthority, ThousandsOfPublicationsCoalesceToLatestCommand)
{
  CurrentOutputAuthorizationMailbox mailbox;
  for (uint64_t sequence = 1; sequence <= 10000; ++sequence)
  {
    ASSERT_EQ(mailbox.Publish(Command(sequence)), CurrentOutputMailboxResult::PUBLISHED);
    EXPECT_LE(mailbox.PendingCount(), 1U);
  }

  const auto event = mailbox.Take();
  ASSERT_TRUE(event && event->command);
  EXPECT_EQ(event->command->authorization.identity.sequence, 10000U);
  EXPECT_TRUE(mailbox.Empty());
}

TEST(TestVideoOutputAuthority, InvalidationOfTakenCommandWinsBeforeObservation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  const auto command = mailbox.Take();
  ASSERT_TRUE(command);
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);

  const auto rejected = authority.Observe(*command, mailbox.QualificationGeneration());
  EXPECT_EQ(rejected.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(rejected.reason, VideoOutputAuthorityReason::STALE_MAILBOX_GENERATION);
  EXPECT_FALSE(authority.Coordinator().GetPending());

  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  const auto cleared = authority.Observe(*invalidation, mailbox.QualificationGeneration());
  EXPECT_EQ(cleared.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
}

TEST(TestVideoOutputAuthority, MetadataReadyBindsExactOwnerToSeparateCoordinatorToken)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation->metadata.preparedResourceGeneration = 47;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);
  ASSERT_TRUE(observed.correlation);

  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto& binding = authority.MetadataOwnerBinding();
  ASSERT_TRUE(binding);
  EXPECT_EQ(binding->correlation, *observed.correlation);
  EXPECT_EQ(binding->kind, OutputResourceKind::METADATA);
  EXPECT_EQ(binding->ownerResourceGeneration, 47U);
  ASSERT_TRUE(binding->requirement.HasToken());
  EXPECT_EQ(binding->requirement.token->generation, 1U);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
}

TEST(TestVideoOutputAuthority, CandidateScopedMetadataBindingRetainsExactRuntimeOwner)
{
  const auto makeCandidateScopedCommand = [](uint64_t metadataGeneration)
  {
    auto command = Command();
    VideoOutputPreparationCandidateScope scope;
    scope.sourceIdentity = command.authorization.identity;
    scope.intentGeneration = 5;
    scope.rendererGeneration = command.policy.rendererGeneration;
    scope.displayGeneration = command.policy.displayGeneration;
    scope.settingsGeneration = command.policy.settingsGeneration;
    scope.presentationGeneration = {40};
    scope.presentationIdentity = RuntimeTarget(20, 30, true);
    scope.runtimeCandidateOwner = {8101};
    scope.runtimeGeneration = 7;
    scope.outputPolicy = {90, 1};
    scope.outputEnvironment = {2, 3};
    scope.executionContextGeneration = 4;
    scope.imageDescriptionResourceGeneration = 47;
    scope.desiredOutputState = command.policy.desiredOutput;
    command.authorization.targetUse =
        PresentationTargetUseCorrelation{scope.presentationGeneration,
                                         scope.presentationIdentity};
    command.preparation->metadata.preparedResourceGeneration = metadataGeneration;
    command.candidatePreparationScope = scope;
    return command;
  };

  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(makeCandidateScopedCommand(47)), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto bindings = authority.OwnerBindingsFor(*observed.correlation);
  const auto metadata = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
  {
    return binding.kind == OutputResourceKind::METADATA;
  });
  ASSERT_NE(metadata, bindings.end());
  EXPECT_EQ(metadata->ownerResourceGeneration, 47U);
  EXPECT_EQ(metadata->ownerInstanceIdentity, OutputOwnerInstanceIdentity{8101});

  CurrentOutputAuthorizationMailbox staleMailbox;
  VideoOutputAuthority staleObserver;
  ASSERT_EQ(staleMailbox.Publish(makeCandidateScopedCommand(48)),
            CurrentOutputMailboxResult::PUBLISHED);
  const auto staleEvent = staleMailbox.Take();
  ASSERT_TRUE(staleEvent);
  const auto staleObserved =
      staleObserver.Observe(*staleEvent, staleMailbox.QualificationGeneration());
  ASSERT_TRUE(staleObserved.correlation);
  EXPECT_EQ(staleObserver.ReportMetadataOwnerReady(*staleObserved.correlation, 48),
            OutputOwnerBindingStatus::INVALID)
      << "candidate scope generation 47 must not authorize metadata resource generation 48";
}

TEST(TestVideoOutputAuthority, GamescopeB1eExactWsiMetadataAdvancesCoordinatorToReady)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  const auto command = GamescopeWsiPqCandidateCommand();
  ASSERT_TRUE(command.candidatePreparationScope->IsValid());
  EXPECT_FALSE(command.IsTransportValid()); // Not yet assigned mailbox generations.
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  ASSERT_TRUE(event->command);
  ASSERT_TRUE(event->command->IsTransportValid());
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_EQ(observed.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(observed.correlation);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);

  const auto owner = command.candidatePreparationScope->runtimeCandidateOwner;
  const auto runtimeGeneration = command.candidatePreparationScope->runtimeGeneration;
  EXPECT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, owner),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  EXPECT_EQ(authority.ReportGuiOwnerReady(
                *observed.correlation, GuiCompositeResourceIdentity{runtimeGeneration, owner}),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::NOT_REQUIRED);
  const auto& pending = authority.Coordinator().GetPending();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, PendingOutputState::READY);
  EXPECT_EQ(pending->preparedResources.metadata.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_FALSE(pending->preparedResources.metadata.token);
  EXPECT_EQ(pending->preparedResources.gui.state, OutputResourceRequirementState::READY);
  ASSERT_TRUE(pending->preparedResources.runtimeOutputTarget);
  EXPECT_EQ(pending->preparedResources.runtimeOutputTarget->state,
            OutputResourceRequirementState::READY);

  const auto bindings = authority.OwnerBindingsFor(*observed.correlation);
  const auto metadata = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
  { return binding.kind == OutputResourceKind::METADATA; });
  ASSERT_NE(metadata, bindings.end());
  EXPECT_EQ(metadata->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
  EXPECT_EQ(metadata->ownerInstanceIdentity, owner);
  EXPECT_FALSE(metadata->ownerResourceGeneration);
}

TEST(TestVideoOutputAuthority, GamescopeB1eRejectsInventedMetadataAndWrongCorrelation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  const auto command = GamescopeWsiPqCandidateCommand();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  const auto correlation = *observed.correlation;
  auto wrongCorrelation = correlation;
  ++wrongCorrelation.transitionGeneration;
  EXPECT_EQ(authority.ReportMetadataOwnerReady(wrongCorrelation, std::nullopt),
            OutputOwnerBindingStatus::STALE_TRANSITION);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(correlation, 47),
            OutputOwnerBindingStatus::INVALID);
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_TRUE(authority.OwnerBindingsFor(correlation).empty());
}

TEST(TestVideoOutputAuthority, GamescopeB1eRejectsUnwitnessedAndWrongDomainMetadata)
{
  const auto base = GamescopeWsiPqCandidateCommand();
  ASSERT_TRUE(base.candidatePreparationScope);
  ASSERT_TRUE(base.preparation);
  EXPECT_TRUE(IsGamescopeWsiHdr10MetadataWithoutDescription(
      *base.candidatePreparationScope, base.preparation->metadata));

  auto noWitness = *base.candidatePreparationScope;
  noWitness.gamescopeWsiHdr10.reset();
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(noWitness,
                                                               base.preparation->metadata));
  auto wrongOwner = *base.candidatePreparationScope;
  wrongOwner.gamescopeWsiHdr10->runtimeOwner = {9999};
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(wrongOwner,
                                                               base.preparation->metadata));
  auto wrongDescriptionGeneration = *base.candidatePreparationScope;
  wrongDescriptionGeneration.imageDescriptionResourceGeneration = 47;
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(
      wrongDescriptionGeneration, base.preparation->metadata));
  auto wrongDomain = base.preparation->metadata;
  wrongDomain.encoding = OutputSurfaceEncoding::SDR;
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(*base.candidatePreparationScope,
                                                               wrongDomain));
  wrongDomain = base.preparation->metadata;
  wrongDomain.kind = OutputMetadataPreparationKind::NATIVE_SDR;
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(*base.candidatePreparationScope,
                                                               wrongDomain));
  wrongDomain = base.preparation->metadata;
  wrongDomain.preparedResourceGeneration = 47;
  EXPECT_FALSE(IsGamescopeWsiHdr10MetadataWithoutDescription(*base.candidatePreparationScope,
                                                               wrongDomain));
}

TEST(TestVideoOutputAuthority,
     CandidateScopedNativeSdrRegistersNoDescriptionAndExactDirectGraphOwners)
{
  constexpr OutputOwnerInstanceIdentity candidateOwner{8101};
  constexpr uint64_t candidateRuntimeGeneration{7};
  const auto makeCommand = [] {
    auto command = NativeSdrCommand();
    VideoOutputPreparationCandidateScope scope;
    scope.sourceIdentity = command.authorization.identity;
    scope.intentGeneration = 5;
    scope.rendererGeneration = command.policy.rendererGeneration;
    scope.displayGeneration = command.policy.displayGeneration;
    scope.settingsGeneration = command.policy.settingsGeneration;
    scope.presentationGeneration = {40};
    scope.presentationIdentity = RuntimeTarget(20, 30, false);
    scope.runtimeCandidateOwner = {8101};
    scope.runtimeGeneration = 7;
    scope.outputPolicy = {90, 1};
    scope.outputEnvironment = {2, 3};
    scope.executionContextGeneration = 4;
    scope.imageDescriptionResourceGeneration = 0;
    scope.desiredOutputState = command.policy.desiredOutput;
    command.authorization.targetUse =
        PresentationTargetUseCorrelation{scope.presentationGeneration,
                                         scope.presentationIdentity};
    command.candidatePreparationScope = scope;
    return command;
  };

  VideoOutputTransitionService service;
  auto command = makeCommand();
  ASSERT_EQ(service.Mailbox().Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = service.Mailbox().Take();
  ASSERT_TRUE(event);
  const auto observed = service.Authority().Observe(
      *event, service.Mailbox().QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(observed.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);

  const GuiCompositeResourceIdentity graphOwner{candidateRuntimeGeneration, candidateOwner};
  EXPECT_EQ(service.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, candidateOwner,
                                                         graphOwner),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE)
      << "surface, target and exact SDR_DIRECT graph registration are valid while the native-SDR "
         "metadata owner is still outstanding";
  EXPECT_EQ(service.Authority().Coordinator().GetPending()->state, PendingOutputState::REQUESTED);

  EXPECT_EQ(service.Authority().ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::NOT_REQUIRED)
      << "candidate-scoped native SDR records the absence of an image-description resource";
  const auto pending = service.Authority().Coordinator().GetPending();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, PendingOutputState::READY);
  EXPECT_EQ(pending->preparedResources.metadata.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(pending->preparedResources.gui.state, OutputResourceRequirementState::READY);
  ASSERT_TRUE(pending->preparedResources.runtimeOutputTarget);
  EXPECT_EQ(pending->preparedResources.runtimeOutputTarget->state,
            OutputResourceRequirementState::READY);

  const auto bindings = service.Authority().OwnerBindingsFor(*observed.correlation);
  const auto exactBinding = [&bindings](OutputResourceKind kind,
                                        OutputOwnerBindingLifecycle lifecycle)
      -> const OutputOwnerResourceBinding* {
    const auto it = std::find_if(bindings.begin(), bindings.end(), [kind, lifecycle](const auto& b) {
      return b.kind == kind && b.lifecycle == lifecycle;
    });
    return it == bindings.end() ? nullptr : &*it;
  };
  const auto* metadata = exactBinding(OutputResourceKind::METADATA,
                                      OutputOwnerBindingLifecycle::TERMINAL);
  ASSERT_NE(metadata, nullptr);
  EXPECT_EQ(metadata->requirement.state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(metadata->ownerInstanceIdentity, candidateOwner);
  const auto* gui = exactBinding(OutputResourceKind::GUI_COMPOSITE,
                                 OutputOwnerBindingLifecycle::PENDING);
  ASSERT_NE(gui, nullptr);
  EXPECT_EQ(gui->ownerResourceGeneration, candidateRuntimeGeneration);
  EXPECT_EQ(gui->ownerInstanceIdentity, candidateOwner);
  const auto* target = exactBinding(OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                    OutputOwnerBindingLifecycle::PREPARED);
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(target->ownerInstanceIdentity, candidateOwner);
  const auto* surface = exactBinding(OutputResourceKind::SURFACE,
                                     OutputOwnerBindingLifecycle::PREPARED);
  ASSERT_NE(surface, nullptr);
  EXPECT_EQ(surface->ownerInstanceIdentity, candidateOwner);

  VideoOutputTransitionService staleService;
  auto staleCommand = makeCommand();
  ASSERT_EQ(staleService.Mailbox().Publish(staleCommand),
            CurrentOutputMailboxResult::PUBLISHED);
  const auto staleEvent = staleService.Mailbox().Take();
  ASSERT_TRUE(staleEvent);
  const auto staleObserved = staleService.Authority().Observe(
      *staleEvent, staleService.Mailbox().QualificationGeneration());
  ASSERT_TRUE(staleObserved.correlation);
  EXPECT_EQ(staleService.RegisterRuntimeOutputOwnersCandidate(
                *staleObserved.correlation, candidateOwner,
                GuiCompositeResourceIdentity{candidateRuntimeGeneration + 1, candidateOwner}),
            OutputOwnerBindingStatus::INVALID)
      << "a different graph generation cannot satisfy the candidate's GUI owner";
  EXPECT_TRUE(staleService.Authority().OwnerBindingsFor(*staleObserved.correlation).empty())
      << "reject mismatched owner evidence before partially registering candidate resources";
}

TEST(TestVideoOutputAuthority, ActiveRebindPreservesExactTargetUseForTheNextActivationPlan)
{
  VideoOutputCoordinator coordinator;
  const auto baselineFacts = PhysicalBaseline();
  const auto baselineContracts = RuntimeContracts(false);
  ASSERT_EQ(coordinator.AdoptExistingOutputBaseline(baselineFacts.targetUse, baselineContracts,
                                                    OutputResourceTokens{
                                                        .surface = OutputResourceToken{201},
                                                        .metadata = OutputResourceRequirement::NotRequired(),
                                                        .target = OutputResourceRequirement::NotRequired(),
                                                        .gui = OutputResourceRequirement::NotRequired(),
                                                        .runtimeOutputTarget =
                                                            OutputResourceRequirement::Ready(
                                                                OutputResourceToken{202})})
                .code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto originalTargetUse = coordinator.GetActive()->targetUse;
  ASSERT_TRUE(originalTargetUse);

  auto noTargetUseCommand = Command(2, OutputEncoding::SDR_BT709);
  ASSERT_FALSE(noTargetUseCommand.authorization.targetUse);
  EXPECT_EQ(coordinator.Request(noTargetUseCommand.authorization, baselineContracts, 0).code,
            OutputCoordinatorResultCode::REBOUND_ACTIVE);
  EXPECT_EQ(coordinator.GetActive()->targetUse, originalTargetUse)
      << "same-contract rebind without target identity must preserve the physically active one";

  auto targetUseCommand = Command(3, OutputEncoding::SDR_BT709);
  const PresentationTargetUseCorrelation reboundTargetUse{{41}, RuntimeTarget(21, 31, false)};
  targetUseCommand.authorization.targetUse = reboundTargetUse;
  EXPECT_EQ(coordinator.Request(targetUseCommand.authorization, baselineContracts, 0).code,
            OutputCoordinatorResultCode::REBOUND_ACTIVE);
  EXPECT_EQ(coordinator.GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{reboundTargetUse})
      << "an explicit target use replaces the active record's exact target identity";

  auto successorCommand = Command(4, OutputEncoding::PQ_BT2020);
  const PresentationTargetUseCorrelation successorTargetUse{{42}, RuntimeTarget(22, 32, true)};
  successorCommand.authorization.targetUse = successorTargetUse;
  const auto successorRequest =
      coordinator.Request(successorCommand.authorization, RuntimeContracts(true), 0);
  ASSERT_EQ(successorRequest.code, OutputCoordinatorResultCode::REQUESTED);
  OutputResourceTokens ready;
  ready.metadata = OutputResourceRequirement::Ready(OutputResourceToken{203});
  ready.target = OutputResourceRequirement::NotRequired();
  ready.gui = OutputResourceRequirement::Ready(OutputResourceToken{204});
  ready.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{205});
  ASSERT_EQ(coordinator.MarkReady(successorRequest.transitionGeneration, ready).code,
            OutputCoordinatorResultCode::READY);

  PhysicalActivationPlan plan;
  const PhysicalActivationPlanContext context{
      PhysicalActivationRuntimeIdentity{baselineFacts.runtimeOwner,
                                        baselineFacts.runtimeGeneration},
      PhysicalActivationRuntimeIdentity{OutputOwnerInstanceIdentity{8110}, 8}};
  ASSERT_EQ(coordinator.PreparePhysicalActivationPlan(*successorRequest.correlation, plan,
                                                      context)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  EXPECT_EQ(plan.predecessorTargetUse,
            std::optional<PresentationTargetUseCorrelation>{reboundTargetUse});
  EXPECT_EQ(plan.candidateTargetUse,
            std::optional<PresentationTargetUseCorrelation>{successorTargetUse});
}

TEST(TestVideoOutputAuthority, SameContractVideoGuiGeometryCandidateRequiresCorrelatedSuccessor)
{
  VideoOutputAuthority authority;
  const auto contracts = SdrVideoGuiContracts();
  ASSERT_EQ(contracts.participants, OutputParticipantComposition::VIDEO_GUI);
  ASSERT_TRUE(contracts.videoRenderTargetRequired);

  const PresentationTargetUseCorrelation activeTargetUse{{40}, RuntimeTarget(20, 30, false)};
  OutputResourceTokens activeResources{
      .surface = OutputResourceToken{201},
      .metadata = OutputResourceRequirement::NotRequired(),
      .target = OutputResourceRequirement::NotRequired(),
      .gui = OutputResourceRequirement::NotRequired(),
      .runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{202})};
  ASSERT_EQ(VideoOutputAuthorityTestAccess::Coordinator(authority)
                .AdoptExistingOutputBaseline(activeTargetUse, contracts, activeResources)
                .code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto activeBefore = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeBefore);

  auto ordinary = NativeSdrCommand(1);
  ordinary.preparation->target.allocationWidth = 4096;
  ordinary.preparation->target.allocationHeight = 2160;
  ordinary.authorization.targetUse = activeTargetUse;
  VideoOutputCoordinator sameTargetControl;
  ASSERT_EQ(sameTargetControl.AdoptExistingOutputBaseline(activeTargetUse, contracts,
                                                          activeResources)
                .code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  EXPECT_EQ(sameTargetControl.Request(ordinary.authorization, contracts, 0).code,
            OutputCoordinatorResultCode::REBOUND_ACTIVE);
  CurrentOutputAuthorizationMailbox ordinaryMailbox;
  ASSERT_EQ(ordinaryMailbox.Publish(ordinary), CurrentOutputMailboxResult::PUBLISHED);
  const auto ordinaryEvent = ordinaryMailbox.Take();
  ASSERT_TRUE(ordinaryEvent);
  const auto ordinaryObservation = authority.CommitPrepared(
      PrepareVideoOutputAuthorityEvent(*ordinaryEvent), ordinaryMailbox.QualificationGeneration());
  EXPECT_EQ(ordinaryObservation.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_FALSE(ordinaryObservation.correlation);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  // Advancing the source frame while keeping the exact ACTIVE physical target lease does not
  // request a new output transition. Frame identity and physical target-use identity are
  // independent; only the latter changes for the geometry successor below.
  auto ordinaryAdvance = NativeSdrCommand(2);
  ordinaryAdvance.preparation->target.allocationWidth = 4096;
  ordinaryAdvance.preparation->target.allocationHeight = 2160;
  ordinaryAdvance.authorization.targetUse = activeTargetUse;
  CurrentOutputAuthorizationMailbox ordinaryAdvanceMailbox;
  ASSERT_EQ(ordinaryAdvanceMailbox.Publish(ordinaryAdvance), CurrentOutputMailboxResult::PUBLISHED);
  const auto ordinaryAdvanceEvent = ordinaryAdvanceMailbox.Take();
  ASSERT_TRUE(ordinaryAdvanceEvent);
  const auto ordinaryAdvanceObservation = authority.CommitPrepared(
      PrepareVideoOutputAuthorityEvent(*ordinaryAdvanceEvent),
      ordinaryAdvanceMailbox.QualificationGeneration());
  EXPECT_EQ(ordinaryAdvanceObservation.classification,
            VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_FALSE(ordinaryAdvanceObservation.correlation);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  auto candidate = SdrVideoGuiCandidateCommand();
  const auto frameScope = *candidate.candidatePreparationScope;
  candidate.candidateFrameAuthorization = CandidateFrameExecutionAuthorization{
      frameScope,
      {frameScope.runtimeCandidateOwner, frameScope.runtimeGeneration, frameScope.outputPolicy,
       frameScope.outputEnvironment, frameScope.executionContextGeneration,
       frameScope.presentationGeneration, frameScope.presentationIdentity,
       frameScope.imageDescriptionResourceGeneration},
      candidate.authorization.identity, candidate.authorization.handle, 1,
      frameScope.rendererGeneration, 1, std::nullopt};
  ASSERT_TRUE(candidate.candidateFrameAuthorization->IsValid());
  // The accepted first frame must remain protected when the collector's preparation
  // frontier is newer than the immutable frame authorization.
  ++candidate.candidatePreparationScope->sourceIdentity.sequence;
  ++candidate.candidatePreparationScope->intentGeneration;
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(candidate), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto prepared = PrepareVideoOutputAuthorityEvent(*event);
  ASSERT_TRUE(prepared.build);
  ASSERT_TRUE(prepared.build->IsValid());
  ASSERT_TRUE(candidate.authorization.targetUse);
  EXPECT_NE(*candidate.authorization.targetUse, activeTargetUse);

  const auto exactCandidateTarget = *candidate.authorization.targetUse;
  const auto observed = authority.CommitPrepared(
      prepared, mailbox.QualificationGeneration(), std::nullopt, exactCandidateTarget);
  EXPECT_EQ(observed.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(observed.coordinatorRequest)
      << "a different exact candidate PTA target must create a pending transition";
  ASSERT_EQ(observed.coordinatorRequest->code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(observed.correlation);
  ASSERT_TRUE(observed.transitionGeneration);
  ASSERT_TRUE(observed.correlation->IsValid());
  EXPECT_NE(observed.transitionGeneration.value_or(0), 0U);
  EXPECT_FALSE(activeBefore->transitionProvenance);
  EXPECT_EQ(authority.Coordinator().Correlate(*observed.transitionGeneration),
            observed.correlation);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_EQ(authority.Coordinator().GetPending()->authorization.targetUse,
            candidate.authorization.targetUse);
  EXPECT_EQ(authority.Coordinator().GetActive()->ownerIdentity, activeBefore->ownerIdentity);
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  // Once the exact candidate command owns a pending VIDEO_GUI correlation, an ordinary
  // predecessor frame may still arrive with the old target contract. It advances the source
  // stream, but it must not replace the candidate's output handoff or current command.
  auto predecessorAdvance = NativeSdrCommand(3);
  predecessorAdvance.preparation->target.allocationWidth = 3840;
  predecessorAdvance.preparation->target.allocationHeight = 2160;
  predecessorAdvance.authorization.targetUse = activeTargetUse;
  CurrentOutputAuthorizationMailbox predecessorMailbox;
  ASSERT_EQ(predecessorMailbox.Publish(predecessorAdvance),
            CurrentOutputMailboxResult::PUBLISHED);
  const auto predecessorEvent = predecessorMailbox.Take();
  ASSERT_TRUE(predecessorEvent);
  const auto predecessorObservation = authority.CommitPrepared(
      PrepareVideoOutputAuthorityEvent(*predecessorEvent),
      predecessorMailbox.QualificationGeneration());
  EXPECT_EQ(predecessorObservation.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_EQ(predecessorObservation.reason,
            VideoOutputAuthorityReason::ROUTINE_PREDECESSOR_FRAME_DEFERRED);
  EXPECT_EQ(predecessorObservation.correlation, observed.correlation);
  EXPECT_FALSE(predecessorObservation.coordinatorRequest);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().Correlate(
                authority.Coordinator().GetPending()->transitionGeneration),
            observed.correlation);
  EXPECT_EQ(authority.Coordinator().GetPending()->authorization.targetUse,
            candidate.authorization.targetUse);
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});
  ASSERT_TRUE(authority.CurrentCommand());
  EXPECT_EQ(authority.CurrentCommand()->candidatePreparationScope,
            candidate.candidatePreparationScope);
  EXPECT_EQ(authority.CurrentCommand()->authorization.targetUse,
            candidate.authorization.targetUse);

  VideoOutputPreparationAuthority preparationAuthority;
  ASSERT_TRUE(preparationAuthority.BeginCandidate(*candidate.candidatePreparationScope));
  EXPECT_TRUE(preparationAuthority.BindCandidateCorrelation(
      *candidate.candidatePreparationScope, *observed.correlation));
  EXPECT_EQ(preparationAuthority.CandidateCorrelation(*candidate.candidatePreparationScope),
            observed.correlation);
  auto wrongCorrelation = *observed.correlation;
  ++wrongCorrelation.transitionGeneration;
  EXPECT_FALSE(preparationAuthority.BindCandidateCorrelation(
      *candidate.candidatePreparationScope, wrongCorrelation));

  const auto repeated = authority.CommitPrepared(
      prepared, mailbox.QualificationGeneration(), std::nullopt, exactCandidateTarget);
  EXPECT_EQ(repeated.correlation, observed.correlation);
  EXPECT_EQ(repeated.transitionGeneration, observed.transitionGeneration);
  EXPECT_EQ(authority.Coordinator().GetPending()->transitionGeneration,
            observed.transitionGeneration);
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  auto& coordinator = VideoOutputAuthorityTestAccess::Coordinator(authority);
  if (coordinator.GetPending()->state == PendingOutputState::REQUESTED)
  {
    EXPECT_EQ(coordinator.MarkReady(observed.transitionGeneration.value(), {}).code,
              OutputCoordinatorResultCode::READY);
  }
  ASSERT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
  ASSERT_TRUE(coordinator.DiscardPreparedRuntimeCandidate(
      observed.transitionGeneration.value(), std::nullopt));
  EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_EQ(coordinator.GetActive()->ownerIdentity, activeBefore->ownerIdentity);
  EXPECT_EQ(coordinator.GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  VideoOutputAuthority staleObserver;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::Coordinator(staleObserver)
                .AdoptExistingOutputBaseline(activeTargetUse, contracts, activeResources)
                .code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  CurrentOutputAuthorizationMailbox staleMailbox;
  ASSERT_EQ(staleMailbox.Publish(SdrVideoGuiCandidateCommand(3)),
            CurrentOutputMailboxResult::PUBLISHED);
  const auto staleEvent = staleMailbox.Take();
  ASSERT_TRUE(staleEvent);
  const auto stalePrepared = PrepareVideoOutputAuthorityEvent(*staleEvent);
  const auto staleWitness = PresentationTargetUseCorrelation{{42}, RuntimeTarget(20, 31, false)};
  const auto stale = staleObserver.CommitPrepared(
      stalePrepared, staleMailbox.QualificationGeneration(), std::nullopt, staleWitness);
  EXPECT_EQ(stale.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(stale.reason, VideoOutputAuthorityReason::STALE_CANDIDATE_PRESENTATION_TARGET);
  EXPECT_FALSE(staleObserver.Coordinator().GetPending());
  EXPECT_EQ(staleObserver.Coordinator().GetActive()->targetUse,
            std::optional<PresentationTargetUseCorrelation>{activeTargetUse});

  auto mismatched = SdrVideoGuiCandidateCommand(4);
  mismatched.authorization.targetUse->targetGeneration = {42};
  EXPECT_FALSE(mismatched.IsTransportValid());
  CurrentOutputAuthorizationMailbox mismatchedMailbox;
  ASSERT_EQ(mismatchedMailbox.Publish(mismatched), CurrentOutputMailboxResult::PUBLISHED);
  const auto mismatchedEvent = mismatchedMailbox.Take();
  ASSERT_TRUE(mismatchedEvent);
  const auto rejectedMismatch = staleObserver.CommitPrepared(
      PrepareVideoOutputAuthorityEvent(*mismatchedEvent),
      mismatchedMailbox.QualificationGeneration(), std::nullopt,
      mismatched.authorization.targetUse);
  EXPECT_EQ(rejectedMismatch.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(rejectedMismatch.reason, VideoOutputAuthorityReason::INVALID_COMMAND_TRANSPORT);
  EXPECT_FALSE(staleObserver.Coordinator().GetPending());
}

TEST(TestVideoOutputAuthority,
     UnchangedImageDescriptionTransfersOnlyTheExactExternalPhysicalOwner)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto firstCommand = Command();
  firstCommand.preparation->metadata.preparedResourceGeneration = 47;
  firstCommand.preparation->gui.preparedResourceGeneration = 81;
  ASSERT_EQ(mailbox.Publish(firstCommand), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*first.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*first.correlation, GuiCompositeResourceIdentity{81}),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity firstRuntimeOwner{8101};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*first.correlation, firstRuntimeOwner),
            OutputOwnerBindingStatus::BOUND);

  const auto firstSurface = authority.PendingSurfaceOwnerToken(*first.correlation);
  ASSERT_TRUE(firstSurface);
  const auto firstAttempt = authority.BeginCoordinatorDestructiveActivation(*first.correlation);
  ASSERT_EQ(firstAttempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(firstAttempt.activationAttemptGeneration);
  ASSERT_EQ(authority.RecordCoordinatorSurfaceDisposition(
                *first.correlation, *firstAttempt.activationAttemptGeneration,
                PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  OutputCoordinatorActivationTicket firstActivation;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::PrepareActivation(
                authority, first.correlation->transitionGeneration, *firstSurface,
                *firstAttempt.activationAttemptGeneration, firstActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket firstPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*first.correlation, firstActivation,
                                                  firstPromotion),
            OutputOwnerBindingStatus::BOUND);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, firstActivation);
  authority.CommitOwnerBindingPromotion(std::move(firstPromotion));

  const auto originalMetadataToken = authority.MetadataOwnerBinding()->requirement.token;
  const auto originalRuntimeTarget = authority.Coordinator().GetActive()->resources.runtimeOutputTarget;
  ASSERT_TRUE(originalMetadataToken);
  ASSERT_TRUE(originalRuntimeTarget && originalRuntimeTarget->token);
  const auto originalMetadataBindingCorrelation = authority.MetadataOwnerBinding()->correlation;

  auto successorCommand = Command(2);
  successorCommand.preparation->metadata.preparedResourceGeneration = 47;
  successorCommand.preparation->gui.preparedResourceGeneration = 82;
  successorCommand.preparation->gui.sdrReferenceWhiteNits = 250.0F;
  ASSERT_EQ(mailbox.Publish(successorCommand), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto successor = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(successor.correlation);
  ASSERT_NE(*successor.correlation, *first.correlation);

  ASSERT_EQ(authority.ReportGuiOwnerReady(*successor.correlation,
                                        GuiCompositeResourceIdentity{82}),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity successorRuntimeOwner{8102};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*successor.correlation,
                                                           successorRuntimeOwner),
            OutputOwnerBindingStatus::BOUND);

  OutputCoordinatorActivationTicket successorActivation;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(*successor.correlation, std::nullopt,
                                                   std::nullopt, successorActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket successorPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*successor.correlation,
                                                   successorActivation, successorPromotion),
            OutputOwnerBindingStatus::BOUND);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, successorActivation);
  authority.CommitOwnerBindingPromotion(std::move(successorPromotion));

  const auto* metadata = authority.MetadataOwnerBinding();
  ASSERT_NE(metadata, nullptr);
  EXPECT_EQ(metadata->requirement.token, originalMetadataToken);
  EXPECT_EQ(metadata->ownerResourceGeneration, 47U);
  EXPECT_EQ(metadata->correlation, originalMetadataBindingCorrelation);
  EXPECT_EQ(metadata->currentOwner,
            authority.Coordinator().GetActive()->ownerIdentity);
  EXPECT_EQ(metadata->lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
  EXPECT_FALSE(metadata->ownerInstanceIdentity);

  const auto bindings = authority.OwnerBindings();
  const auto oldRuntimeTarget = std::find_if(
      bindings.begin(), bindings.end(), [&](const auto& binding)
      {
        return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
               binding.ownerInstanceIdentity == firstRuntimeOwner;
      });
  const auto newRuntimeTarget = std::find_if(
      bindings.begin(), bindings.end(), [&](const auto& binding)
      {
        return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
               binding.ownerInstanceIdentity == successorRuntimeOwner;
      });
  ASSERT_NE(oldRuntimeTarget, bindings.end());
  ASSERT_NE(newRuntimeTarget, bindings.end());
  EXPECT_EQ(oldRuntimeTarget->lifecycle, OutputOwnerBindingLifecycle::RETIRING);
  EXPECT_EQ(newRuntimeTarget->lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
  EXPECT_NE(oldRuntimeTarget->requirement.token, newRuntimeTarget->requirement.token);
}

TEST(TestVideoOutputAuthority,
     ChangedImageDescriptionPhysicalGenerationReplacesAndRetiresOwner)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto initial = Command();
  initial.preparation->metadata.preparedResourceGeneration = 47;
  initial.preparation->gui.preparedResourceGeneration = 81;
  ASSERT_EQ(mailbox.Publish(initial), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*first.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*first.correlation, GuiCompositeResourceIdentity{81}),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity firstOwner{8201};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*first.correlation, firstOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto firstSurface = authority.PendingSurfaceOwnerToken(*first.correlation);
  ASSERT_TRUE(firstSurface);
  const auto firstAttempt = authority.BeginCoordinatorDestructiveActivation(*first.correlation);
  ASSERT_TRUE(firstAttempt.activationAttemptGeneration);
  ASSERT_EQ(authority.RecordCoordinatorSurfaceDisposition(
                *first.correlation, *firstAttempt.activationAttemptGeneration,
                PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  OutputCoordinatorActivationTicket firstActivation;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::PrepareActivation(
                authority, first.correlation->transitionGeneration, *firstSurface,
                *firstAttempt.activationAttemptGeneration, firstActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket firstPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*first.correlation, firstActivation,
                                                  firstPromotion),
            OutputOwnerBindingStatus::BOUND);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, firstActivation);
  authority.CommitOwnerBindingPromotion(std::move(firstPromotion));
  const auto firstActive = authority.Coordinator().GetActive();
  ASSERT_TRUE(firstActive);
  const auto oldMetadataToken = firstActive->resources.metadata.token;
  ASSERT_TRUE(oldMetadataToken);

  auto replacement = Command(2);
  replacement.preparation->metadata.preparedResourceGeneration = 48;
  replacement.preparation->gui.preparedResourceGeneration = 81;
  ASSERT_EQ(mailbox.Publish(replacement), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto next = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(next.correlation);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(ClassifyVideoOutputContractChange(
                firstActive->contracts, authority.Coordinator().GetPending()->contracts)
                .metadata,
            OutputContractAction::NONE);
  EXPECT_FALSE(authority.RequiresCoordinatorDestructiveSurfaceActivation(*next.correlation));
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*next.correlation, 48),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity nextOwner{8202};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*next.correlation, nextOwner),
            OutputOwnerBindingStatus::BOUND);

  OutputCoordinatorActivationTicket activation;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(*next.correlation, std::nullopt,
                                                   std::nullopt, activation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket promotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*next.correlation, activation, promotion),
            OutputOwnerBindingStatus::BOUND);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, activation);
  authority.CommitOwnerBindingPromotion(std::move(promotion));

  const auto nextActive = authority.Coordinator().GetActive();
  ASSERT_TRUE(nextActive);
  ASSERT_TRUE(nextActive->resources.metadata.token);
  EXPECT_NE(nextActive->resources.metadata.token, oldMetadataToken);
  const auto oldOwnerBindings = authority.OwnerBindingsFor(firstActive->ownerIdentity);
  const auto oldMetadata = std::find_if(oldOwnerBindings.begin(), oldOwnerBindings.end(),
                                        [](const auto& binding)
  { return binding.kind == OutputResourceKind::METADATA; });
  ASSERT_NE(oldMetadata, oldOwnerBindings.end());
  EXPECT_EQ(oldMetadata->lifecycle, OutputOwnerBindingLifecycle::RETIRING);
  EXPECT_EQ(oldMetadata->ownerResourceGeneration, 47U);
  const auto newMetadata = authority.MetadataOwnerBinding();
  ASSERT_NE(newMetadata, nullptr);
  EXPECT_EQ(newMetadata->ownerResourceGeneration, 48U);
  EXPECT_EQ(newMetadata->lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
}

TEST(TestVideoOutputAuthority, NativeSdrMetadataBindsNotRequiredWithoutToken)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = NativeSdrCommand();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto& binding = authority.MetadataOwnerBinding();
  ASSERT_TRUE(binding);
  EXPECT_EQ(binding->requirement.state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_FALSE(binding->requirement.token);
  EXPECT_FALSE(binding->ownerResourceGeneration);
}

TEST(TestVideoOutputAuthority, GuiReadyBindsExactResourceIdentityToCoordinatorToken)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation->gui.preparedResourceGeneration = 81;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  const GuiCompositeResourceIdentity owner{81};
  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, owner),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto& binding = authority.GuiOwnerBinding();
  ASSERT_TRUE(binding);
  EXPECT_EQ(binding->kind, OutputResourceKind::GUI_COMPOSITE);
  EXPECT_EQ(binding->ownerResourceGeneration, owner.generation);
  ASSERT_TRUE(binding->requirement.HasToken());
  EXPECT_EQ(binding->requirement.token->generation, 1U);
}

TEST(TestVideoOutputAuthority, NoResourceGuiBindsNotRequiredWithoutToken)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = NativeSdrCommand();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto& binding = authority.GuiOwnerBinding();
  ASSERT_TRUE(binding);
  EXPECT_EQ(binding->requirement.state, OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_FALSE(binding->requirement.token);
  EXPECT_FALSE(binding->ownerResourceGeneration);
  EXPECT_EQ(authority.Coordinator().GenerationState().resourceTokenGeneration, 0U);
}

TEST(TestVideoOutputAuthority, OwnerGenerationMayNumericallyEqualCoordinatorToken)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation->metadata.preparedResourceGeneration = 1;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 1),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  const auto& binding = authority.MetadataOwnerBinding();
  ASSERT_TRUE(binding);
  ASSERT_TRUE(binding->requirement.token);
  EXPECT_EQ(binding->ownerResourceGeneration, 1U);
  EXPECT_EQ(binding->requirement.token->generation, 1U);
  EXPECT_NE(binding->ownerResourceGeneration.has_value(), false);
}

TEST(TestVideoOutputAuthority, StaleOwnerReadyCannotMutateSupersedingTransition)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto initial = Command();
  initial.preparation->metadata.preparedResourceGeneration = 47;
  ASSERT_EQ(mailbox.Publish(initial), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto first = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.transitionGeneration);

  ASSERT_EQ(mailbox.Publish(Command(2, OutputEncoding::SDR_BT709)),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto second = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(second.transitionGeneration);
  ASSERT_TRUE(second.correlation);
  ASSERT_NE(*first.transitionGeneration, *second.transitionGeneration);
  EXPECT_EQ(first.correlation->coordinatorLifetimeIdentity,
            second.correlation->coordinatorLifetimeIdentity);
  EXPECT_NE(first.correlation, second.correlation);

  ASSERT_TRUE(first.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*first.correlation, 47),
            OutputOwnerBindingStatus::STALE_TRANSITION);
  EXPECT_FALSE(authority.MetadataOwnerBinding());
  EXPECT_EQ(authority.Coordinator().GetPending()->transitionGeneration,
            *second.transitionGeneration);
}

TEST(TestVideoOutputAuthority, DuplicateOwnerReadyIsIdempotentAndConflictFailsClosed)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation->metadata.preparedResourceGeneration = 47;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_TRUE(authority.MetadataOwnerBinding()->requirement.token);
  const auto originalToken = authority.MetadataOwnerBinding()->requirement.token->generation;
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 47),
            OutputOwnerBindingStatus::DUPLICATE);
  EXPECT_EQ(authority.MetadataOwnerBinding()->requirement.token->generation, originalToken);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 48),
            OutputOwnerBindingStatus::CONFLICT);
  EXPECT_EQ(authority.MetadataOwnerBinding()->requirement.token->generation, originalToken);
}

TEST(TestVideoOutputAuthority, MetadataAndGuiReadyLeaveChangedTargetRequiredAndPending)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = Command();
  command.preparation->metadata.preparedResourceGeneration = 47;
  command.preparation->gui.preparedResourceGeneration = 81;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 47),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  EXPECT_EQ(authority.ReportGuiOwnerReady(*observed.correlation,
                                         GuiCompositeResourceIdentity{81}),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const auto& pending = authority.Coordinator().GetPending();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, PendingOutputState::REQUESTED);
  EXPECT_EQ(pending->preparedResources.metadata.state,
            OutputResourceRequirementState::REQUIRED_NOT_READY);
  EXPECT_EQ(pending->preparedResources.target.state,
            OutputResourceRequirementState::REQUIRED_NOT_READY);
  EXPECT_FALSE(pending->preparedResources.runtimeOutputTarget);
  EXPECT_EQ(pending->preparedResources.gui.state,
            OutputResourceRequirementState::REQUIRED_NOT_READY);
  EXPECT_TRUE(authority.MetadataOwnerBinding()->requirement.HasToken());
  EXPECT_TRUE(authority.GuiOwnerBinding()->requirement.HasToken());
}

TEST(TestVideoOutputAuthority, NotRequiredOwnerBindingsNeverAllocateTokens)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = NativeSdrCommand();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.transitionGeneration);

  ASSERT_TRUE(observed.correlation);
  static_cast<void>(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt));
  static_cast<void>(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt));
  EXPECT_FALSE(authority.MetadataOwnerBinding()->requirement.token);
  EXPECT_FALSE(authority.GuiOwnerBinding()->requirement.token);
  EXPECT_EQ(authority.Coordinator().GenerationState().resourceTokenGeneration, 0U);
}

TEST(TestVideoOutputAuthority,
     PreparedCandidateTargetAndSurfaceMakeTransitionReadyBeforeRuntimePublication)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  auto command = NativeSdrCommand();
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);

  EXPECT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  EXPECT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity candidateOwner{1001};
  EXPECT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, candidateOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto& pending = authority.Coordinator().GetPending();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, PendingOutputState::READY);
  EXPECT_EQ(pending->preparedResources.target.state, OutputResourceRequirementState::NOT_REQUIRED);
  ASSERT_TRUE(pending->preparedResources.runtimeOutputTarget);
  EXPECT_EQ(pending->preparedResources.runtimeOutputTarget->state,
            OutputResourceRequirementState::READY);

  const auto surfaceToken = authority.PendingSurfaceOwnerToken(*observed.correlation);
  ASSERT_TRUE(surfaceToken);

  auto bindings = authority.OwnerBindings();
  ASSERT_EQ(bindings.size(), 4u);
  const auto targetBeforePublication = std::find_if(
      bindings.begin(), bindings.end(), [](const auto& binding)
      { return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET; });
  ASSERT_NE(targetBeforePublication, bindings.end());
  ASSERT_TRUE(targetBeforePublication->requirement.token);
  EXPECT_NE(surfaceToken->generation, targetBeforePublication->requirement.token->generation);
  EXPECT_EQ(targetBeforePublication->lifecycle, OutputOwnerBindingLifecycle::PREPARED);

  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);
  ASSERT_EQ(authority.Coordinator().GetPending()->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  ASSERT_TRUE(authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget);
  ASSERT_EQ(authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget->state,
            OutputResourceRequirementState::READY);
  ASSERT_TRUE(authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget->token);
  bindings = authority.OwnerBindings();
  const auto surface = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
                                    { return binding.kind == OutputResourceKind::SURFACE; });
  const auto target = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
                                   { return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET; });
  ASSERT_NE(surface, bindings.end());
  ASSERT_NE(target, bindings.end());
  EXPECT_EQ(surface->correlation, *observed.correlation);
  EXPECT_EQ(target->correlation, *observed.correlation);
  EXPECT_EQ(surface->ownerInstanceIdentity, candidateOwner);
  EXPECT_EQ(target->ownerInstanceIdentity, candidateOwner);
  EXPECT_EQ(surface->lifecycle, OutputOwnerBindingLifecycle::PREPARED);
  EXPECT_EQ(target->lifecycle, OutputOwnerBindingLifecycle::PREPARED);

  const auto activation = VideoOutputAuthorityTestAccess::BeginDestructiveActivation(
      authority, observed.correlation->transitionGeneration);
  ASSERT_EQ(activation.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(activation.activationAttemptGeneration);
  ASSERT_EQ(VideoOutputAuthorityTestAccess::RecordPreviousSurfaceDisposition(
                authority, observed.correlation->transitionGeneration,
                *activation.activationAttemptGeneration, PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  OutputCoordinatorActivationTicket activationTicket;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::PrepareActivation(
                authority, observed.correlation->transitionGeneration, *surfaceToken,
                *activation.activationAttemptGeneration, activationTicket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket promotionTicket;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*observed.correlation, activationTicket,
                                                   promotionTicket),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_TRUE(authority.IsOwnerBindingPromotionCurrent(promotionTicket));
  ASSERT_FALSE(promotionTicket.sealedBindings.empty());

  // A global registry revision can change for unrelated retirement work while presentation
  // feedback is outstanding. Exact referenced bindings, not that unrelated revision, govern
  // this sealed promotion plan.
  VideoOutputAuthorityTestAccess::AdvanceOwnerBindingRevision(authority);
  EXPECT_TRUE(authority.IsOwnerBindingPromotionCurrent(promotionTicket));

  const auto sealedBinding = promotionTicket.sealedBindings.front();
  VideoOutputAuthorityTestAccess::ChangeSealedBindingLifecycle(
      authority, sealedBinding, OutputOwnerBindingLifecycle::FAILED);
  EXPECT_FALSE(authority.IsOwnerBindingPromotionCurrent(promotionTicket));
  VideoOutputAuthorityTestAccess::RestoreSealedBinding(authority, sealedBinding);
  EXPECT_TRUE(authority.IsOwnerBindingPromotionCurrent(promotionTicket));
  bindings = authority.OwnerBindings();
  EXPECT_EQ(std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
                         { return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET; })
                ->lifecycle,
            OutputOwnerBindingLifecycle::PREPARED);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, activationTicket);
  authority.CommitOwnerBindingPromotion(std::move(promotionTicket));
  bindings = authority.OwnerBindings();
  const auto activeSurface = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
                                          { return binding.kind == OutputResourceKind::SURFACE; });
  const auto activeTarget = std::find_if(bindings.begin(), bindings.end(), [](const auto& binding)
                                         { return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET; });
  ASSERT_NE(activeSurface, bindings.end());
  ASSERT_NE(activeTarget, bindings.end());
  EXPECT_EQ(activeSurface->lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
  EXPECT_EQ(activeTarget->lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
  EXPECT_EQ(authority.MetadataOwnerBinding()->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
  EXPECT_EQ(authority.GuiOwnerBinding()->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
}

TEST(TestVideoOutputAuthority,
     CancelledCandidateAfterSurfaceDispositionCanBeReplacedForSameTransition)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity firstOwner{2001};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, firstOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto firstTarget =
      authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget->token;
  ASSERT_TRUE(firstTarget);

  const auto destructive = authority.BeginCoordinatorDestructiveActivation(*observed.correlation);
  ASSERT_EQ(destructive.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(destructive.activationAttemptGeneration);
  ASSERT_EQ(authority.RecordCoordinatorSurfaceDisposition(
                *observed.correlation, *destructive.activationAttemptGeneration,
                PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);

  ASSERT_EQ(authority.CancelRuntimeOutputOwnersCandidate(*observed.correlation, firstOwner),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_EQ(authority.Coordinator().GetPending()->state,
            PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget);
  const auto firstBindings = authority.OwnerBindingsFor(*observed.correlation);
  ASSERT_EQ(firstBindings.size(), 4U);
  for (const auto& binding : firstBindings)
  {
    if (binding.ownerInstanceIdentity == firstOwner)
    {
      EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
    }
  }

  const OutputOwnerInstanceIdentity secondOwner{2002};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, secondOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto& pending = authority.Coordinator().GetPending();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_TRUE(pending->preparedResources.runtimeOutputTarget);
  ASSERT_TRUE(pending->preparedResources.runtimeOutputTarget->token);
  EXPECT_NE(pending->preparedResources.runtimeOutputTarget->token, firstTarget);

  OutputCoordinatorActivationTicket activationTicket;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(
                *observed.correlation, authority.PreparedSurfaceOwnerToken(*observed.correlation),
                destructive.activationAttemptGeneration, activationTicket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket promotion;
  EXPECT_EQ(authority.PrepareOwnerBindingPromotion(*observed.correlation, activationTicket,
                                                  promotion),
            OutputOwnerBindingStatus::BOUND);
}

TEST(TestVideoOutputAuthority, DiscardedPreparedCandidateWithdrawsReadinessAndCanBeReplaced)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity discardedCandidate{2001};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation,
                                                          discardedCandidate),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_EQ(authority.CancelRuntimeOutputOwnersCandidate(*observed.correlation,
                                                        discardedCandidate),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);

  const OutputOwnerInstanceIdentity publishedCandidate{2002};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation,
                                                          publishedCandidate),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  const auto bindings = authority.OwnerBindings();
  const auto discarded = std::find_if(bindings.begin(), bindings.end(), [&](const auto& binding)
  {
    return binding.ownerInstanceIdentity == discardedCandidate &&
           binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET;
  });
  ASSERT_NE(discarded, bindings.end());
  EXPECT_EQ(discarded->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
}

TEST(TestVideoOutputAuthority,
     CancelCandidateAfterAbortingDestructiveAttemptBeforeSurfaceDisposition)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity candidate{2401};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, candidate),
            OutputOwnerBindingStatus::BOUND);
  const auto attempt = authority.BeginCoordinatorDestructiveActivation(*observed.correlation);
  ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(attempt.activationAttemptGeneration);
  ASSERT_TRUE(authority.AbortCoordinatorDestructiveActivationBeforeDisposition(
      *observed.correlation, *attempt.activationAttemptGeneration));
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  ASSERT_EQ(authority.CancelRuntimeOutputOwnersCandidate(*observed.correlation, candidate),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget);
  const auto bindings = authority.OwnerBindingsFor(*observed.correlation);
  ASSERT_EQ(bindings.size(), 4U);
  EXPECT_TRUE(std::all_of(bindings.begin(), bindings.end(), [](const auto& binding)
  {
    return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL;
  }));
}

TEST(TestVideoOutputAuthority,
     DestructiveReplacementPromotionAcceptsAlreadyTerminalPredecessorSurface)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;

  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  const auto firstCorrelation = *observed.correlation;
  ASSERT_EQ(authority.ReportMetadataOwnerReady(firstCorrelation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(firstCorrelation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity firstOwner{4101};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(firstCorrelation, firstOwner),
            OutputOwnerBindingStatus::BOUND);

  const auto firstSurface = authority.PendingSurfaceOwnerToken(firstCorrelation);
  ASSERT_TRUE(firstSurface);
  const auto firstAttempt =
      authority.BeginCoordinatorDestructiveActivation(firstCorrelation);
  ASSERT_EQ(firstAttempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(firstAttempt.activationAttemptGeneration);
  ASSERT_EQ(authority.RecordCoordinatorSurfaceDisposition(
                firstCorrelation, *firstAttempt.activationAttemptGeneration,
                PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  OutputCoordinatorActivationTicket firstActivation;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::PrepareActivation(
                authority, firstCorrelation.transitionGeneration, *firstSurface,
                *firstAttempt.activationAttemptGeneration, firstActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket firstPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(firstCorrelation, firstActivation,
                                                  firstPromotion),
            OutputOwnerBindingStatus::BOUND);
  VideoOutputAuthorityTestAccess::CommitActivation(authority, firstActivation);
  authority.CommitOwnerBindingPromotion(std::move(firstPromotion));

  auto replacementCommand = Command(2);
  replacementCommand.preparation->gui.preparedResourceGeneration = 8;
  ASSERT_EQ(mailbox.Publish(replacementCommand), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_NE(*observed.correlation, firstCorrelation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, 15),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, GuiCompositeResourceIdentity{8}),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
  const OutputOwnerInstanceIdentity secondOwner{4102};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, secondOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto secondSurface = authority.PendingSurfaceOwnerToken(*observed.correlation);
  ASSERT_TRUE(secondSurface);
  ASSERT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  const auto secondAttempt =
      authority.BeginCoordinatorDestructiveActivation(*observed.correlation);
  ASSERT_EQ(secondAttempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(secondAttempt.activationAttemptGeneration);
  ASSERT_EQ(authority.RecordCoordinatorSurfaceDisposition(
                *observed.correlation, *secondAttempt.activationAttemptGeneration,
                PreviousSurfaceDisposition::DESTROYED)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  const auto bindings = authority.OwnerBindings();
  const auto oldSurface = std::find_if(bindings.begin(), bindings.end(),
                                       [&firstSurface, &firstCorrelation](const auto& binding)
  {
    return binding.correlation == firstCorrelation &&
           binding.kind == OutputResourceKind::SURFACE &&
           binding.requirement.token == firstSurface;
  });
  ASSERT_NE(oldSurface, bindings.end());
  EXPECT_EQ(oldSurface->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);

  OutputCoordinatorActivationTicket secondActivation;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::PrepareActivation(
                authority, observed.correlation->transitionGeneration, *secondSurface,
                *secondAttempt.activationAttemptGeneration, secondActivation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket secondPromotion;
  EXPECT_EQ(authority.PrepareOwnerBindingPromotion(*observed.correlation, secondActivation,
                                                  secondPromotion),
            OutputOwnerBindingStatus::BOUND);
}

TEST(TestVideoOutputAuthority,
     RequalificationInvalidationPreservesCommittedPhysicalOutput)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;

  auto initialCommand = NativeSdrCommand();
  initialCommand.authorization.targetUse =
      PresentationTargetUseCorrelation{{40}, RuntimeTarget(20, 30, false)};
  ASSERT_EQ(mailbox.Publish(std::move(initialCommand)),
            CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);

  const auto first =
      authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(first.correlation);

  ASSERT_EQ(authority.ReportMetadataOwnerReady(*first.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*first.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity firstOwner{2999};
  ASSERT_EQ(
      authority.RegisterRuntimeOutputOwnersCandidate(*first.correlation,
                                                    firstOwner),
      OutputOwnerBindingStatus::BOUND);

  const auto firstSurface =
      authority.PendingSurfaceOwnerToken(*first.correlation);
  ASSERT_TRUE(firstSurface);

  const auto firstActivation =
      VideoOutputAuthorityTestAccess::BeginDestructiveActivation(
          authority, first.correlation->transitionGeneration);
  ASSERT_EQ(firstActivation.code,
            OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(firstActivation.activationAttemptGeneration);

  ASSERT_EQ(
      VideoOutputAuthorityTestAccess::RecordPreviousSurfaceDisposition(
          authority, first.correlation->transitionGeneration,
          *firstActivation.activationAttemptGeneration,
          PreviousSurfaceDisposition::NOT_PRESENT)
          .code,
      OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);

  ASSERT_EQ(
      VideoOutputAuthorityTestAccess::Activate(
          authority, first.correlation->transitionGeneration, *firstSurface,
          *firstActivation.activationAttemptGeneration)
          .code,
      OutputCoordinatorResultCode::ACTIVATED);

  ASSERT_EQ(authority.MarkOwnerBindingsActive(*first.correlation),
            OutputOwnerBindingStatus::BOUND);

  const auto activeBefore = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeBefore);
  ASSERT_TRUE(activeBefore->IsDrawable());
  ASSERT_TRUE(activeBefore->resources.surface);
  const auto committedSurface = *activeBefore->resources.surface;

  ASSERT_EQ(
      mailbox.Invalidate(
          CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT),
      CurrentOutputMailboxResult::INVALIDATED);

  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  EXPECT_EQ(invalidation->type,
            CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(invalidation->invalidationMode,
            CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT);

  EXPECT_EQ(
      authority.Observe(*invalidation, mailbox.QualificationGeneration(), activeBefore->targetUse)
          .classification,
      VideoOutputAuthorityClassification::STALE_INVALIDATION);

  EXPECT_FALSE(authority.Authorization());
  EXPECT_FALSE(authority.CurrentCommand());

  const auto activeAfterInvalidation = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeAfterInvalidation);
  ASSERT_TRUE(activeAfterInvalidation->IsDrawable());
  ASSERT_TRUE(activeAfterInvalidation->resources.surface);
  EXPECT_EQ(activeAfterInvalidation->resources.surface->generation,
            committedSurface.generation);

  // Same physical SDR surface, but a new exact render-target execution
  // lifetime. The successor must rebuild T without fabricating a new S.
  auto successor = NativeSdrCommand(2);
  successor.authorization.targetUse = activeBefore->targetUse;
  successor.preparation->target.executionContextGeneration += 1;

  ASSERT_EQ(mailbox.Publish(successor),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);

  const auto second =
      authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(second.correlation);
  ASSERT_TRUE(authority.Coordinator().GetPending());

  EXPECT_FALSE(
      authority.RequiresCoordinatorDestructiveSurfaceActivation(
          *second.correlation));
  EXPECT_FALSE(authority.PendingSurfaceOwnerToken(*second.correlation));

  const auto activeDuringSuccessor = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeDuringSuccessor);
  ASSERT_TRUE(activeDuringSuccessor->IsDrawable());
  ASSERT_TRUE(activeDuringSuccessor->resources.surface);
  EXPECT_EQ(activeDuringSuccessor->resources.surface->generation,
            committedSurface.generation);

  const OutputOwnerInstanceIdentity secondOwner{3002};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*second.correlation, secondOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto secondTargetRequirement =
      authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget;
  ASSERT_TRUE(secondTargetRequirement);
  ASSERT_TRUE(secondTargetRequirement->token);
  EXPECT_NE(secondTargetRequirement->token, activeBefore->resources.runtimeOutputTarget->token);

  // The platform activation plan must be constructible from the exact requalified physical
  // predecessor while the successor is pending. Runtime identities are the actual output-owner
  // identities/generations; this preflight creates no reservation and changes no physical state.
  PhysicalActivationPlan exactPlan;
  const PhysicalActivationPlanContext exactPlanContext{
      PhysicalActivationRuntimeIdentity{firstOwner, 1},
      PhysicalActivationRuntimeIdentity{secondOwner, 2}};
  EXPECT_EQ(authority.PreparePhysicalActivationPlan(*second.correlation, exactPlan,
                                                    exactPlanContext).code,
            OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED);
  ASSERT_TRUE(exactPlan.IsValid());
  EXPECT_EQ(exactPlan.predecessorRuntimeIdentity, exactPlanContext.predecessorRuntime);
  EXPECT_EQ(exactPlan.candidateRuntimeIdentity, exactPlanContext.candidateRuntime);
  EXPECT_FALSE(exactPlan.destructiveActivationRequired);

  PhysicalActivationPlan mismatchedPlan;
  auto wrongPredecessor = exactPlanContext;
  wrongPredecessor.predecessorRuntime->owner.value++;
  EXPECT_EQ(authority.PreparePhysicalActivationPlan(*second.correlation, mismatchedPlan,
                                                    wrongPredecessor).code,
            OutputCoordinatorResultCode::INVALID_PREREQUISITES);
  EXPECT_TRUE(authority.Coordinator().GetActive()->IsDrawable());
  EXPECT_EQ(authority.Coordinator().GetPending()->state, PendingOutputState::READY);

  OutputCoordinatorActivationTicket secondTicket;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(exactPlan, std::nullopt, std::nullopt,
                                                   secondTicket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket secondPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*second.correlation, secondTicket,
                                                   secondPromotion),
            OutputOwnerBindingStatus::BOUND);
  ASSERT_TRUE(authority.IsOwnerBindingPromotionCurrent(secondPromotion));
  authority.CommitCoordinatorActivation(secondTicket);
  authority.CommitOwnerBindingPromotion(secondPromotion);

  const auto activeAfterSuccessor = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeAfterSuccessor);
  ASSERT_EQ(activeAfterSuccessor->resources.surface, activeBefore->resources.surface);
  ASSERT_TRUE(activeAfterSuccessor->resources.runtimeOutputTarget);
  ASSERT_EQ(activeAfterSuccessor->resources.runtimeOutputTarget->token,
            secondTargetRequirement->token);

  const auto inheritedBindings = authority.OwnerBindingsFor(activeAfterSuccessor->ownerIdentity);
  const auto inheritedSurface = std::find_if(
      inheritedBindings.begin(), inheritedBindings.end(), [](const auto& binding)
      { return binding.kind == OutputResourceKind::SURFACE; });
  ASSERT_NE(inheritedSurface, inheritedBindings.end());
  EXPECT_EQ(inheritedSurface->correlation, first.correlation);
  EXPECT_EQ(inheritedSurface->currentOwner, activeAfterSuccessor->ownerIdentity);
  EXPECT_EQ(inheritedSurface->ownerInstanceIdentity, secondOwner);
  EXPECT_EQ(inheritedSurface->creationOwnerInstanceIdentity, firstOwner);

  const auto predecessorBindings = authority.OwnerBindingsFor(activeBefore->ownerIdentity);
  const auto retiredOutputTarget = std::find_if(
      predecessorBindings.begin(), predecessorBindings.end(), [](const auto& binding)
      { return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET; });
  ASSERT_NE(retiredOutputTarget, predecessorBindings.end());
  ASSERT_TRUE(retiredOutputTarget->requirement.token);
  EXPECT_EQ(retiredOutputTarget->lifecycle, OutputOwnerBindingLifecycle::RETIRING);
  EXPECT_EQ(authority.CompleteOwnerResourceRetirement(
                activeBefore->ownerIdentity,
                OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                *retiredOutputTarget->requirement.token,
                OutputResourceCompletion::TERMINAL_SUCCESS)
                .status,
            OutputOwnerRetirementStatus::COMPLETE);

  // A second environment-only successor transfers the inherited S binding again, while its
  // runtime-local output graph receives a third distinct coordinator token.
  ASSERT_EQ(mailbox.Invalidate(CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT),
            CurrentOutputMailboxResult::INVALIDATED);
  auto nextEvent = mailbox.Take();
  ASSERT_TRUE(nextEvent);
  EXPECT_EQ(authority.Observe(*nextEvent, mailbox.QualificationGeneration(),
                             activeAfterSuccessor->targetUse).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);
  auto thirdCommand = NativeSdrCommand(3);
  thirdCommand.authorization.targetUse = activeAfterSuccessor->targetUse;
  ASSERT_EQ(mailbox.Publish(std::move(thirdCommand)), CurrentOutputMailboxResult::PUBLISHED);
  nextEvent = mailbox.Take();
  ASSERT_TRUE(nextEvent);
  const auto third = authority.Observe(*nextEvent, mailbox.QualificationGeneration());
  ASSERT_TRUE(third.correlation);
  EXPECT_FALSE(authority.RequiresCoordinatorDestructiveSurfaceActivation(*third.correlation));
  const OutputOwnerInstanceIdentity thirdOwner{3003};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*third.correlation, thirdOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto thirdTargetRequirement =
      authority.Coordinator().GetPending()->preparedResources.runtimeOutputTarget;
  ASSERT_TRUE(thirdTargetRequirement);
  ASSERT_TRUE(thirdTargetRequirement->token);
  EXPECT_NE(thirdTargetRequirement->token, secondTargetRequirement->token);
  OutputCoordinatorActivationTicket thirdTicket;
  ASSERT_EQ(authority.PrepareCoordinatorActivation(*third.correlation, std::nullopt, std::nullopt,
                                                   thirdTicket)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  OutputOwnerBindingPromotionTicket thirdPromotion;
  ASSERT_EQ(authority.PrepareOwnerBindingPromotion(*third.correlation, thirdTicket,
                                                   thirdPromotion),
            OutputOwnerBindingStatus::BOUND);
  authority.CommitCoordinatorActivation(thirdTicket);
  authority.CommitOwnerBindingPromotion(thirdPromotion);
  const auto activeAfterThird = authority.Coordinator().GetActive();
  ASSERT_TRUE(activeAfterThird);
  const auto thirdBindings = authority.OwnerBindingsFor(activeAfterThird->ownerIdentity);
  const auto twiceInheritedSurface = std::find_if(
      thirdBindings.begin(), thirdBindings.end(), [](const auto& binding)
      { return binding.kind == OutputResourceKind::SURFACE; });
  ASSERT_NE(twiceInheritedSurface, thirdBindings.end());
  EXPECT_EQ(twiceInheritedSurface->correlation, first.correlation);
  EXPECT_EQ(twiceInheritedSurface->currentOwner, activeAfterThird->ownerIdentity);
  EXPECT_EQ(twiceInheritedSurface->ownerInstanceIdentity, thirdOwner);

  ASSERT_EQ(mailbox.Publish(NativeSdrCommand(4)), CurrentOutputMailboxResult::PUBLISHED);
  nextEvent = mailbox.Take();
  ASSERT_TRUE(nextEvent);
  const auto rebound = authority.Observe(*nextEvent, mailbox.QualificationGeneration());
  EXPECT_EQ(rebound.classification, VideoOutputAuthorityClassification::UNCHANGED);
  EXPECT_FALSE(rebound.correlation);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  ASSERT_TRUE(authority.Authorization());
  EXPECT_EQ(authority.Authorization()->identity.sequence, 4U);
}

TEST(TestVideoOutputAuthority, CoalescedInvalidationWithdrawsTimelineRebindException)
{
  using Mode = CurrentOutputInvalidationMode;
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Invalidate(Mode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE),
            CurrentOutputMailboxResult::INVALIDATED);
  const auto first = mailbox.Peek();
  ASSERT_TRUE(first);
  mailbox.DisallowPendingTimelineRebind();
  const auto conservative = mailbox.Peek();
  ASSERT_TRUE(conservative);
  EXPECT_EQ(conservative->qualificationGeneration, first->qualificationGeneration);
  EXPECT_EQ(conservative->invalidationMode, Mode::REQUALIFY_COMMITTED_OUTPUT);
  EXPECT_FALSE(mailbox.Matches(*first));
  EXPECT_TRUE(mailbox.Consume(*conservative));
  EXPECT_TRUE(mailbox.Empty());
}

TEST(TestVideoOutputAuthority, TimelineRebindRequiresExactUnchangedNativeSdrPredecessor)
{
  enum class Case
  {
    NO_FRAME_TARGET,
    EXACT_FRAME_TARGET,
    GENERIC_INVALIDATION,
    WRONG_INVALIDATION_TARGET,
    MISSING_COMMIT_TARGET,
    WRONG_COMMIT_TARGET,
    WRONG_FRAME_TARGET,
    CHANGED_EXECUTION,
    CHANGED_POLICY,
    SAME_TIMELINE,
    MISSING_INVALIDATION_PROVENANCE,
  };
  for (const auto scenario : {Case::NO_FRAME_TARGET, Case::EXACT_FRAME_TARGET,
                              Case::GENERIC_INVALIDATION, Case::WRONG_INVALIDATION_TARGET,
                              Case::MISSING_COMMIT_TARGET, Case::WRONG_COMMIT_TARGET,
                              Case::WRONG_FRAME_TARGET, Case::CHANGED_EXECUTION,
                              Case::CHANGED_POLICY, Case::SAME_TIMELINE,
                              Case::MISSING_INVALIDATION_PROVENANCE})
  {
    SCOPED_TRACE(static_cast<int>(scenario));
    CurrentOutputAuthorizationMailbox mailbox;
    VideoOutputAuthority authority;
    auto initialCommand = NativeSdrCommand();
    initialCommand.authorization.targetUse =
        PresentationTargetUseCorrelation{{40}, RuntimeTarget(20, 30, false)};
    ASSERT_EQ(mailbox.Publish(std::move(initialCommand)),
              CurrentOutputMailboxResult::PUBLISHED);
    auto event = mailbox.Take();
    ASSERT_TRUE(event);

    const auto first =
        authority.Observe(*event, mailbox.QualificationGeneration());
    ASSERT_TRUE(first.correlation);

    ASSERT_EQ(authority.ReportMetadataOwnerReady(*first.correlation, std::nullopt),
              OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
    ASSERT_EQ(authority.ReportGuiOwnerReady(*first.correlation, std::nullopt),
              OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

    const OutputOwnerInstanceIdentity firstOwner{2999};
    ASSERT_EQ(
        authority.RegisterRuntimeOutputOwnersCandidate(*first.correlation,
                                                      firstOwner),
        OutputOwnerBindingStatus::BOUND);

    const auto firstSurface =
        authority.PendingSurfaceOwnerToken(*first.correlation);
    ASSERT_TRUE(firstSurface);

    const auto firstActivation =
        VideoOutputAuthorityTestAccess::BeginDestructiveActivation(
            authority, first.correlation->transitionGeneration);
    ASSERT_EQ(firstActivation.code,
              OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
    ASSERT_TRUE(firstActivation.activationAttemptGeneration);

    ASSERT_EQ(
        VideoOutputAuthorityTestAccess::RecordPreviousSurfaceDisposition(
            authority, first.correlation->transitionGeneration,
            *firstActivation.activationAttemptGeneration,
            PreviousSurfaceDisposition::NOT_PRESENT)
            .code,
        OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);

    ASSERT_EQ(
        VideoOutputAuthorityTestAccess::Activate(
            authority, first.correlation->transitionGeneration, *firstSurface,
            *firstActivation.activationAttemptGeneration)
            .code,
        OutputCoordinatorResultCode::ACTIVATED);

    ASSERT_EQ(authority.MarkOwnerBindingsActive(*first.correlation),
              OutputOwnerBindingStatus::BOUND);

    const auto active = authority.Coordinator().GetActive();
    ASSERT_TRUE(active && active->targetUse && active->resources.runtimeOutputTarget);
    const auto exactTarget = active->targetUse;
    auto wrongTarget = exactTarget;
    ++wrongTarget->targetGeneration.value;
    auto provenance = std::optional{CurrentOutputInvalidationProvenance::Capture(
        authority.Coordinator())};
    if (scenario == Case::MISSING_INVALIDATION_PROVENANCE)
      provenance.reset();
    const auto mode = scenario == Case::GENERIC_INVALIDATION
                          ? CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT
                          : CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE;
    ASSERT_EQ(mailbox.Invalidate(mode, provenance), CurrentOutputMailboxResult::INVALIDATED);
    const auto invalidation = mailbox.Take();
    ASSERT_TRUE(invalidation);
    EXPECT_EQ(authority.Observe(*invalidation, mailbox.QualificationGeneration(),
                               scenario == Case::WRONG_INVALIDATION_TARGET ? wrongTarget
                                                                           : exactTarget)
                  .classification,
              VideoOutputAuthorityClassification::STALE_INVALIDATION);
    EXPECT_FALSE(authority.Authorization());
    EXPECT_FALSE(authority.CurrentCommand());

    auto next = NativeSdrCommand(2);
    if (scenario != Case::SAME_TIMELINE)
      ++next.authorization.identity.timelineGeneration;
    if (scenario == Case::EXACT_FRAME_TARGET)
      next.authorization.targetUse = exactTarget;
    if (scenario == Case::WRONG_FRAME_TARGET)
      next.authorization.targetUse = wrongTarget;
    if (scenario == Case::CHANGED_EXECUTION)
      ++next.preparation->target.executionContextGeneration;
    if (scenario == Case::CHANGED_POLICY)
    {
      ++next.authorization.rendererGeneration;
      ++next.policy.rendererGeneration;
    }
    ASSERT_EQ(mailbox.Publish(next), CurrentOutputMailboxResult::PUBLISHED);
    event = mailbox.Take();
    ASSERT_TRUE(event);
    auto commitTarget = exactTarget;
    if (scenario == Case::MISSING_COMMIT_TARGET)
      commitTarget.reset();
    else if (scenario == Case::WRONG_COMMIT_TARGET)
      commitTarget = wrongTarget;
    const auto rebound = authority.Observe(*event, mailbox.QualificationGeneration(), commitTarget);
    const auto after = authority.Coordinator().GetActive();
    ASSERT_TRUE(after);
    EXPECT_EQ(after->ownerIdentity, active->ownerIdentity);
    EXPECT_EQ(after->outputGeneration, active->outputGeneration);
    EXPECT_EQ(after->resources, active->resources);
    EXPECT_EQ(after->targetUse, exactTarget);
    EXPECT_EQ(after->transitionProvenance, active->transitionProvenance);
    if (scenario == Case::NO_FRAME_TARGET || scenario == Case::EXACT_FRAME_TARGET)
    {
      EXPECT_EQ(rebound.classification, VideoOutputAuthorityClassification::UNCHANGED);
      EXPECT_FALSE(rebound.correlation);
      EXPECT_FALSE(rebound.coordinatorRequest);
      EXPECT_FALSE(authority.Coordinator().GetPending());
      ASSERT_TRUE(authority.Authorization());
      EXPECT_EQ(authority.Authorization()->identity.timelineGeneration,
                next.authorization.identity.timelineGeneration);
      EXPECT_EQ(after->authorization.targetUse, next.authorization.targetUse);
      EXPECT_FALSE(authority.NeedsTimelineRebindWitness());
    }
    else
    {
      EXPECT_TRUE(rebound.correlation);
      EXPECT_TRUE(authority.Coordinator().GetPending());
    }
  }
}

TEST(TestVideoOutputAuthority, OwnerTerminalEventsSurviveCoordinatorInvalidation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  const auto observed = authority.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity candidateOwner{3001};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, candidateOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto surfaceToken = authority.PendingSurfaceOwnerToken(*observed.correlation);
  ASSERT_TRUE(surfaceToken);
  const auto ready = authority.Coordinator().GetPending();
  ASSERT_TRUE(ready);
  ASSERT_TRUE(ready->preparedResources.runtimeOutputTarget);
  ASSERT_TRUE(ready->preparedResources.runtimeOutputTarget->token);
  const auto targetToken = *ready->preparedResources.runtimeOutputTarget->token;

  const auto activation = VideoOutputAuthorityTestAccess::BeginDestructiveActivation(
      authority, observed.correlation->transitionGeneration);
  ASSERT_EQ(activation.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
  ASSERT_TRUE(activation.activationAttemptGeneration);
  ASSERT_EQ(VideoOutputAuthorityTestAccess::RecordPreviousSurfaceDisposition(
                authority, observed.correlation->transitionGeneration,
                *activation.activationAttemptGeneration, PreviousSurfaceDisposition::NOT_PRESENT)
                .code,
            OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
  ASSERT_EQ(VideoOutputAuthorityTestAccess::Activate(
                authority, observed.correlation->transitionGeneration, *surfaceToken,
                *activation.activationAttemptGeneration)
                .code,
            OutputCoordinatorResultCode::ACTIVATED);
  ASSERT_EQ(authority.MarkOwnerBindingsActive(*observed.correlation),
            OutputOwnerBindingStatus::BOUND);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  EXPECT_EQ(authority.Observe(*invalidation, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(authority.Coordinator().GetActive());

  const auto completedTarget = authority.CompleteOwnerResourceRetirement(
      observed.correlation->transitionGeneration, OutputResourceKind::RUNTIME_OUTPUT_TARGET, targetToken,
      OutputResourceCompletion::TERMINAL_SUCCESS);
  EXPECT_EQ(completedTarget.status,
            OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION);
  const auto completedSurface = authority.CompleteOwnerResourceRetirement(
      observed.correlation->transitionGeneration, OutputResourceKind::SURFACE, *surfaceToken,
      OutputResourceCompletion::TERMINAL_SUCCESS);
  EXPECT_EQ(completedSurface.status,
            OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION);

  const auto bindings = authority.OwnerBindings();
  for (const auto kind : {OutputResourceKind::RUNTIME_OUTPUT_TARGET, OutputResourceKind::SURFACE})
  {
    const auto binding = std::find_if(bindings.begin(), bindings.end(), [kind](const auto& value)
    { return value.kind == kind; });
    ASSERT_NE(binding, bindings.end());
    EXPECT_EQ(binding->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
  }
}

TEST(TestVideoOutputAuthority, UnarmedCandidateRetiresByCreationCorrelationAfterInvalidation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(NativeSdrCommand()), CurrentOutputMailboxResult::PUBLISHED);
  const auto command = mailbox.Take();
  ASSERT_TRUE(command);
  const auto observed = authority.Observe(*command, mailbox.QualificationGeneration());
  ASSERT_TRUE(observed.correlation);
  ASSERT_EQ(authority.ReportMetadataOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
  ASSERT_EQ(authority.ReportGuiOwnerReady(*observed.correlation, std::nullopt),
            OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);

  const OutputOwnerInstanceIdentity candidateOwner{3002};
  ASSERT_EQ(authority.RegisterRuntimeOutputOwnersCandidate(*observed.correlation, candidateOwner),
            OutputOwnerBindingStatus::BOUND);
  const auto unarmed = authority.OwnerBindingsFor(*observed.correlation);
  const auto candidateBinding = [&](OutputResourceKind kind)
      -> std::optional<OutputOwnerResourceBinding>
  {
    const auto it = std::find_if(unarmed.begin(), unarmed.end(), [&](const auto& binding)
    {
      return binding.kind == kind && binding.ownerInstanceIdentity == candidateOwner &&
             binding.requirement.HasToken();
    });
    return it == unarmed.end() ? std::nullopt : std::optional{*it};
  };
  const auto surface = candidateBinding(OutputResourceKind::SURFACE);
  const auto target = candidateBinding(OutputResourceKind::RUNTIME_OUTPUT_TARGET);
  ASSERT_TRUE(surface);
  ASSERT_TRUE(target);
  for (const auto& binding : {*surface, *target})
  {
    EXPECT_FALSE(binding.currentOwner.IsValid()) << "candidate was never armed";
    EXPECT_EQ(binding.correlation, observed.correlation);
    EXPECT_EQ(binding.creationOwnerInstanceIdentity, candidateOwner);
    EXPECT_EQ(binding.ownerInstanceIdentity, candidateOwner);
  }

  // Revoke the pending coordinator without ever activating or promoting the candidate.
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  EXPECT_EQ(authority.Observe(*invalidation, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(authority.Coordinator().GetPending());
  EXPECT_FALSE(authority.Coordinator().GetActive());

  for (const auto& binding : {*surface, *target})
  {
    const auto retiring = authority.OwnerBindingsFor(*observed.correlation);
    const auto exact = std::find_if(retiring.begin(), retiring.end(), [&](const auto& entry)
    {
      return entry.kind == binding.kind && entry.requirement.token == binding.requirement.token;
    });
    ASSERT_NE(exact, retiring.end());
    EXPECT_EQ(exact->lifecycle, OutputOwnerBindingLifecycle::RETIRING);

    // The immutable creation correlation and exact token remain usable after invalidation.
    const auto completed = authority.CompleteOwnerResourceRetirement(
        observed.correlation->transitionGeneration, binding.kind, *binding.requirement.token,
        OutputResourceCompletion::TERMINAL_SUCCESS);
    EXPECT_EQ(completed.status,
              OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION);
    EXPECT_EQ(authority.CompleteOwnerResourceRetirement(
                  observed.correlation->transitionGeneration, binding.kind,
                  *binding.requirement.token, OutputResourceCompletion::TERMINAL_SUCCESS).status,
              OutputOwnerRetirementStatus::STALE)
        << "exact retirement must be idempotent";
  }
  const auto terminal = authority.OwnerBindingsFor(*observed.correlation);
  for (const auto& binding : terminal)
  {
    if (binding.ownerInstanceIdentity == candidateOwner && binding.requirement.HasToken())
    {
      EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
    }
  }
}

TEST(TestVideoOutputAuthority, BaselineOwnerTerminalEventsSurviveCoordinatorInvalidation)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  const auto facts = PhysicalBaseline();
  ASSERT_EQ(authority.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto active = authority.Coordinator().GetActive();
  ASSERT_TRUE(active);
  const auto activeOwner = active->ownerIdentity;
  const auto bindings = authority.OwnerBindingsFor(activeOwner);
  const auto findToken = [&bindings](OutputResourceKind kind)
      -> std::optional<OutputResourceToken>
  {
    const auto binding = std::find_if(bindings.begin(), bindings.end(), [kind](const auto& value)
    { return value.kind == kind && value.requirement.HasToken(); });
    return binding == bindings.end() ? std::nullopt : binding->requirement.token;
  };
  const auto surface = findToken(OutputResourceKind::SURFACE);
  const auto runtimeTarget = findToken(OutputResourceKind::RUNTIME_OUTPUT_TARGET);
  ASSERT_TRUE(surface);
  ASSERT_TRUE(runtimeTarget);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  const auto invalidation = mailbox.Take();
  ASSERT_TRUE(invalidation);
  EXPECT_EQ(authority.Observe(*invalidation, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(authority.Coordinator().GetActive());

  const auto completedTarget = authority.CompleteOwnerResourceRetirement(
      activeOwner, OutputResourceKind::RUNTIME_OUTPUT_TARGET, *runtimeTarget,
      OutputResourceCompletion::TERMINAL_SUCCESS);
  EXPECT_EQ(completedTarget.status,
            OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION);
  const auto completedSurface = authority.CompleteOwnerResourceRetirement(
      activeOwner, OutputResourceKind::SURFACE, *surface,
      OutputResourceCompletion::TERMINAL_SUCCESS);
  EXPECT_EQ(completedSurface.status,
            OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION);

  const auto retiredBindings = authority.OwnerBindingsFor(activeOwner);
  for (const auto kind : {OutputResourceKind::RUNTIME_OUTPUT_TARGET, OutputResourceKind::SURFACE})
  {
    const auto binding = std::find_if(retiredBindings.begin(), retiredBindings.end(),
                                      [kind](const auto& value)
                                      { return value.kind == kind; });
    ASSERT_NE(binding, retiredBindings.end());
    EXPECT_EQ(binding->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
  }
}

TEST(TestVideoOutputAuthority, StaleInvalidationCannotClearNewerIntent)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  const auto oldInvalidation = mailbox.Take();
  ASSERT_TRUE(oldInvalidation);
  ASSERT_EQ(authority.Observe(*oldInvalidation, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::STALE_INVALIDATION);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  auto currentInvalidation = mailbox.Take();
  ASSERT_TRUE(currentInvalidation);
  ASSERT_EQ(
      authority.Observe(*currentInvalidation, mailbox.QualificationGeneration()).classification,
      VideoOutputAuthorityClassification::STALE_INVALIDATION);
  ASSERT_EQ(mailbox.Publish(Command(7)), CurrentOutputMailboxResult::PUBLISHED);
  auto command = mailbox.Take();
  ASSERT_TRUE(command);
  ASSERT_EQ(authority.Observe(*command, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::NEW_AUTHORIZATION);

  const auto stale = authority.Observe(*oldInvalidation, mailbox.QualificationGeneration());
  EXPECT_EQ(stale.classification, VideoOutputAuthorityClassification::REJECTED);
  EXPECT_EQ(stale.reason, VideoOutputAuthorityReason::STALE_MAILBOX_GENERATION);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Authorization()->identity.sequence, 7U);
}

TEST(TestVideoOutputAuthority, QueuedInvalidationCannotDiscardChangedCoordinatorAuthority)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  const auto facts = PhysicalBaseline();
  ASSERT_EQ(authority.AdoptExistingPhysicalBaseline(facts, RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto predecessor = authority.Coordinator().GetActive();
  ASSERT_TRUE(predecessor);

  const auto provenance = CurrentOutputInvalidationProvenance::Capture(authority.Coordinator());
  ASSERT_EQ(mailbox.Invalidate(CurrentOutputInvalidationMode::DISCARD_COORDINATOR, provenance),
            CurrentOutputMailboxResult::INVALIDATED);

  // A later coordinator request represents successor authority created after the invalidation
  // was enqueued. The old invalidation must not discard that unrelated newer state at drain.
  const auto successor = Command(2);
  const auto requested = VideoOutputAuthorityTestAccess::Coordinator(authority).Request(
      successor.authorization, RuntimeContracts(false), 0, true);
  ASSERT_EQ(requested.code, OutputCoordinatorResultCode::REQUESTED);
  const auto pendingBeforeDrain = authority.Coordinator().GetPending();
  ASSERT_TRUE(pendingBeforeDrain);

  const auto invalidation = mailbox.Peek();
  ASSERT_TRUE(invalidation);
  const auto observed = authority.Observe(*invalidation, mailbox.QualificationGeneration());
  ASSERT_TRUE(mailbox.Consume(*invalidation));
  EXPECT_EQ(observed.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->ownerIdentity, predecessor->ownerIdentity);
  ASSERT_TRUE(authority.Coordinator().GetPending());
  EXPECT_EQ(authority.Coordinator().GetPending()->transitionGeneration,
            pendingBeforeDrain->transitionGeneration);
}

TEST(TestVideoOutputAuthority, MatchingQueuedInvalidationStillDiscardsItsCoordinatorAuthority)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(authority.AdoptExistingPhysicalBaseline(PhysicalBaseline(), RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);
  const auto provenance = CurrentOutputInvalidationProvenance::Capture(authority.Coordinator());
  ASSERT_EQ(mailbox.Invalidate(CurrentOutputInvalidationMode::DISCARD_COORDINATOR, provenance),
            CurrentOutputMailboxResult::INVALIDATED);

  const auto invalidation = mailbox.Peek();
  ASSERT_TRUE(invalidation);
  const auto observed = authority.Observe(*invalidation, mailbox.QualificationGeneration());
  ASSERT_TRUE(mailbox.Consume(*invalidation));
  EXPECT_EQ(observed.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
  EXPECT_FALSE(authority.Coordinator().GetActive());
}

TEST(TestVideoOutputAuthority, QueuedInvalidationCannotDiscardPromotedPendingCoordinatorRecord)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(authority.AdoptExistingPhysicalBaseline(PhysicalBaseline(), RuntimeContracts(false)).code,
            OutputCoordinatorResultCode::ADOPTED_BASELINE);

  auto successor = NativeSdrCommand(2);
  successor.authorization.targetUse = PresentationTargetUseCorrelation{
      PresentationTargetGeneration{2}, RuntimeTarget(1, 2, false)};
  const auto request = VideoOutputAuthorityTestAccess::Coordinator(authority).Request(
      successor.authorization, RuntimeContracts(false), 0, true);
  ASSERT_EQ(request.code, OutputCoordinatorResultCode::REQUESTED);
  const auto correlation = authority.Coordinator().Correlate(request.transitionGeneration);
  ASSERT_TRUE(correlation);

  // Capture the exact predecessor ACTIVE + this transition PENDING, as the production
  // revocation enqueue does. Promotion consumes PENDING and installs that same correlation as
  // ACTIVE; coordinator-wide generations alone do not encode this role change.
  const auto provenance = CurrentOutputInvalidationProvenance::Capture(authority.Coordinator());
  ASSERT_EQ(mailbox.Invalidate(CurrentOutputInvalidationMode::DISCARD_COORDINATOR, provenance),
            CurrentOutputMailboxResult::INVALIDATED);

  ASSERT_EQ(VideoOutputAuthorityTestAccess::Coordinator(authority)
                .MarkReady(correlation->transitionGeneration, {})
                .code,
            OutputCoordinatorResultCode::READY);
  OutputCoordinatorActivationTicket activation;
  ASSERT_EQ(VideoOutputAuthorityTestAccess::Coordinator(authority)
                .PrepareActivation(correlation->transitionGeneration, std::nullopt, std::nullopt,
                                   activation)
                .code,
            OutputCoordinatorResultCode::ACTIVATION_PREPARED);
  const auto generationsBeforePromotion = authority.Coordinator().GenerationState();
  VideoOutputAuthorityTestAccess::Coordinator(authority).CommitActivation(activation);
  const auto generationsAfterPromotion = authority.Coordinator().GenerationState();
  EXPECT_EQ(generationsAfterPromotion.transitionGeneration,
            generationsBeforePromotion.transitionGeneration);
  EXPECT_EQ(generationsAfterPromotion.outputGeneration, generationsBeforePromotion.outputGeneration);
  EXPECT_EQ(generationsAfterPromotion.activationAttemptGeneration,
            generationsBeforePromotion.activationAttemptGeneration);
  EXPECT_EQ(generationsAfterPromotion.resourceTokenGeneration,
            generationsBeforePromotion.resourceTokenGeneration);
  EXPECT_EQ(generationsAfterPromotion.activeOwnerGeneration,
            generationsBeforePromotion.activeOwnerGeneration);
  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->transitionProvenance, correlation);
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse, successor.authorization.targetUse);
  EXPECT_FALSE(authority.Coordinator().GetPending());

  const auto invalidation = mailbox.Peek();
  ASSERT_TRUE(invalidation);
  const auto observed = authority.Observe(*invalidation, mailbox.QualificationGeneration());
  ASSERT_TRUE(mailbox.Consume(*invalidation));
  EXPECT_EQ(observed.classification, VideoOutputAuthorityClassification::STALE_INVALIDATION);
  ASSERT_TRUE(authority.Coordinator().GetActive());
  EXPECT_EQ(authority.Coordinator().GetActive()->transitionProvenance, correlation);
  EXPECT_EQ(authority.Coordinator().GetActive()->targetUse, successor.authorization.targetUse);
}

TEST(TestVideoOutputAuthority, GenerationExhaustionIsFailureAtomic)
{
  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  VideoOutputAuthorityTestAccess::SetMailboxGenerations(
      mailbox, std::numeric_limits<uint64_t>::max() - 1, std::numeric_limits<uint64_t>::max());
  const auto pendingBefore = mailbox.PendingCount();
  EXPECT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::GENERATION_EXHAUSTED);
  EXPECT_EQ(mailbox.QualificationGeneration(), std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(mailbox.PendingCount(), pendingBefore);

  VideoOutputAuthorityTestAccess::SetMailboxGenerations(mailbox, std::numeric_limits<uint64_t>::max(),
                                                     std::numeric_limits<uint64_t>::max() - 1);
  EXPECT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::GENERATION_EXHAUSTED);
  EXPECT_EQ(mailbox.PendingCount(), pendingBefore);
}

TEST(TestVideoOutputAuthority, ObservationGenerationExhaustionPreservesIntentAndDiagnostics)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(Command()), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  ASSERT_EQ(authority.Observe(*event, mailbox.QualificationGeneration()).classification,
            VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  const auto authorization = authority.Authorization();
  const auto transition = authority.Coordinator().GetPending()->transitionGeneration;

  VideoOutputAuthorityTestAccess::SetObservationGeneration(authority,
                                                        std::numeric_limits<uint64_t>::max());
  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Peek();
  ASSERT_TRUE(event);
  const auto exhausted = authority.Observe(*event, mailbox.QualificationGeneration());
  EXPECT_EQ(exhausted.reason, VideoOutputAuthorityReason::GENERATION_EXHAUSTED);
  EXPECT_FALSE(exhausted.shouldLog);
  ASSERT_TRUE(authority.Authorization());
  EXPECT_EQ(authority.Authorization()->identity.sequence, authorization->identity.sequence);
  EXPECT_EQ(authority.Coordinator().GetPending()->transitionGeneration, transition);
  EXPECT_EQ(mailbox.PendingCount(), 1U);
}

TEST(TestVideoOutputAuthority, DiagnosticsAreTransitionOnlyAcrossChangeInvalidationAndRecovery)
{
  CurrentOutputAuthorizationMailbox mailbox;
  VideoOutputAuthority authority;
  ASSERT_EQ(mailbox.Publish(Command(1)), CurrentOutputMailboxResult::PUBLISHED);
  auto event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(authority.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(2)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_FALSE(authority.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(3, OutputEncoding::SDR_BT709)),
            CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(authority.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Invalidate(), CurrentOutputMailboxResult::INVALIDATED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(authority.Observe(*event, mailbox.QualificationGeneration()).shouldLog);

  ASSERT_EQ(mailbox.Publish(Command(4)), CurrentOutputMailboxResult::PUBLISHED);
  event = mailbox.Take();
  ASSERT_TRUE(event);
  EXPECT_TRUE(authority.Observe(*event, mailbox.QualificationGeneration()).shouldLog);
}

TEST(TestVideoOutputAuthority, PresentationRetirementLedgerRequiresExactTargetIdentity)
{
  VideoOutputTransitionService service;
  const PresentationTargetGeneration generation{31};
  const auto identity = RuntimeTarget(20, 30, false);
  const PresentationTargetRealizationParticipantIdentity participant{
      generation, identity, 41};

  service.RecordPresentationTargetRealization(participant);
  service.RecordPresentationTargetRealization(participant);
  service.RecordPresentationTargetRealizationTerminality(
      {PresentationTargetGeneration{32}, identity, 41});
  service.RecordPresentationTargetRealizationTerminality(
      {generation, RuntimeTarget(21, 30, false), 41});
  service.RecordPresentationTargetFrameReferencesComplete(PresentationTargetGeneration{32},
                                                           identity);

  auto observed = service.ObservePresentationTargetVideoRetirement(generation, identity);
  EXPECT_EQ(observed.generation, generation);
  EXPECT_EQ(observed.identity, identity);
  EXPECT_FALSE(observed.frameReferences);
  ASSERT_EQ(observed.realizations.size(), 1U);
  EXPECT_TRUE(observed.terminalities.empty());
  EXPECT_TRUE(service.ObservePresentationTargetVideoRetirement(PresentationTargetGeneration{32},
                                                                identity)
                  .realizations.empty());

  service.RecordPresentationTargetRealizationTerminality(participant);
  service.RecordPresentationTargetFrameReferencesComplete(generation, identity);
  observed = service.ObservePresentationTargetVideoRetirement(generation, identity);
  ASSERT_TRUE(observed.frameReferences);
  EXPECT_EQ(*observed.frameReferences, PresentationTargetRetirementEvidenceState::COMPLETE);
  ASSERT_EQ(observed.terminalities.size(), 1U);
  EXPECT_EQ(observed.terminalities.front(), participant);

  const PresentationTargetRealizationParticipantIdentity nextRenderer{
      generation, identity, 42};
  service.RecordPresentationTargetRealization(nextRenderer);
  observed = service.ObservePresentationTargetVideoRetirement(generation, identity);
  EXPECT_FALSE(observed.frameReferences)
      << "a later renderer's target use invalidates an earlier detach drain snapshot";
  ASSERT_EQ(observed.realizations.size(), 2U);
  EXPECT_EQ(observed.terminalities.size(), 1U);

  service.ForgetPresentationTargetVideoRetirement(generation, identity);
  observed = service.ObservePresentationTargetVideoRetirement(generation, identity);
  EXPECT_TRUE(observed.realizations.empty());
  EXPECT_TRUE(observed.terminalities.empty());
  EXPECT_FALSE(observed.frameReferences);
}

TEST(TestVideoOutputAuthority, AbandonedUnactivatedGuiOwnerCancelsOnlyExactPendingBinding)
{
  VideoOutputAuthority authority;
  const OutputTransitionCorrelation correlation{{71}, 12};
  const OutputOwnerInstanceIdentity owner{14};
  const GuiCompositeResourceIdentity resource{3, owner};
  const OutputResourceToken token{901};
  VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
      authority, correlation, owner, resource.generation, token);
  EXPECT_EQ(authority.CancelAbandonedGuiCandidateBinding(
                correlation, owner, resource, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority),
            OutputOwnerBindingLifecycle::TERMINAL);
  EXPECT_NE(authority.CancelAbandonedGuiCandidateBinding(
                correlation, owner, resource, token),
            OutputOwnerBindingStatus::BOUND);
}

TEST(TestVideoOutputAuthority, AbandonedGuiOwnerRefusesWrongIdentityOrActiveBinding)
{
  VideoOutputAuthority authority;
  const OutputTransitionCorrelation correlation{{71}, 12};
  const OutputOwnerInstanceIdentity owner{14};
  const GuiCompositeResourceIdentity resource{3, owner};
  const OutputResourceToken token{901};
  VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
      authority, correlation, owner, resource.generation, token);
  EXPECT_NE(authority.CancelAbandonedGuiCandidateBinding(
                correlation, owner, {4, owner}, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_NE(authority.CancelAbandonedGuiCandidateBinding(
                correlation, owner, resource, {902}),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority),
            OutputOwnerBindingLifecycle::PENDING);

  VideoOutputAuthority active;
  VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
      active, correlation, owner, resource.generation, token,
      OutputOwnerBindingLifecycle::ACTIVE, OutputActiveOwnerIdentity{22});
  EXPECT_NE(active.CancelAbandonedGuiCandidateBinding(
                correlation, owner, resource, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(active),
            OutputOwnerBindingLifecycle::ACTIVE);
}

TEST(TestVideoOutputAuthority, AbandonedGuiOwnerRejectsDuplicateCandidateToken)
{
  VideoOutputAuthority authority;
  const OutputTransitionCorrelation correlation{{71}, 12};
  const OutputOwnerInstanceIdentity owner{14};
  const GuiCompositeResourceIdentity resource{3, owner};
  const OutputResourceToken token{901};
  VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
      authority, correlation, owner, resource.generation, token);
  VideoOutputAuthorityTestAccess::InjectAbandonedGuiOwner(
      authority, correlation, owner, resource.generation, token);
  EXPECT_EQ(authority.CancelAbandonedGuiCandidateBinding(
                correlation, owner, resource, token),
            OutputOwnerBindingStatus::CONFLICT);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority),
            OutputOwnerBindingLifecycle::PENDING);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority, 1),
            OutputOwnerBindingLifecycle::PENDING);
}

TEST(TestVideoOutputAuthority, AbandonedMetadataOwnerCancelsOnlyExactPendingBinding)
{
  VideoOutputAuthority authority;
  const OutputTransitionCorrelation correlation{{71}, 12};
  const OutputOwnerInstanceIdentity owner{14};
  const OutputResourceToken token{901};
  VideoOutputAuthorityTestAccess::InjectAbandonedMetadataOwner(
      authority, correlation, owner, 3, token);
  EXPECT_NE(authority.CancelAbandonedMetadataCandidateBinding(correlation, owner, 4, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_NE(authority.CancelAbandonedMetadataCandidateBinding(correlation, {15}, 3, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_NE(authority.CancelAbandonedMetadataCandidateBinding(correlation, owner, 3, {902}),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_NE(authority.CancelAbandonedMetadataCandidateBinding({{71}, 13}, owner, 3, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority),
            OutputOwnerBindingLifecycle::PENDING);
  ASSERT_EQ(authority.CancelAbandonedMetadataCandidateBinding(correlation, owner, 3, token),
            OutputOwnerBindingStatus::BOUND);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority),
            OutputOwnerBindingLifecycle::TERMINAL);
}

TEST(TestVideoOutputAuthority, AbandonedMetadataOwnerRejectsActiveRetiringAndDuplicateBindings)
{
  const OutputTransitionCorrelation correlation{{71}, 12};
  const OutputOwnerInstanceIdentity owner{14};
  const OutputResourceToken token{901};
  for (const auto lifecycle : {OutputOwnerBindingLifecycle::ACTIVE,
                               OutputOwnerBindingLifecycle::RETIRING})
  {
    VideoOutputAuthority authority;
    VideoOutputAuthorityTestAccess::InjectAbandonedMetadataOwner(
        authority, correlation, owner, 3, token, lifecycle, {22});
    EXPECT_NE(authority.CancelAbandonedMetadataCandidateBinding(correlation, owner, 3, token),
              OutputOwnerBindingStatus::BOUND);
    EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(authority), lifecycle);
  }
  VideoOutputAuthority duplicate;
  for (unsigned int i = 0; i < 2; ++i)
    VideoOutputAuthorityTestAccess::InjectAbandonedMetadataOwner(
        duplicate, correlation, owner, 3, token);
  EXPECT_EQ(duplicate.CancelAbandonedMetadataCandidateBinding(correlation, owner, 3, token),
            OutputOwnerBindingStatus::CONFLICT);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(duplicate),
            OutputOwnerBindingLifecycle::PENDING);
  EXPECT_EQ(VideoOutputAuthorityTestAccess::BindingLifecycle(duplicate, 1),
            OutputOwnerBindingLifecycle::PENDING);
}

// C4-R3: a candidate already carries an immutable physical metadata owner.
// A newer frame with the same semantic output must not overwrite that owner
// merely because the producer's resource-generation number differs.
TEST(TestVideoOutputAuthority, CandidateOwnedMetadataFrameAdvanceRetainsExactOwner)
{
  using namespace KODI::VIDEO;
  CurrentOutputAuthorizationCommand stable;
  stable.authorization.owner = OutputAuthorizationOwner::PRESENTATION;
  stable.authorization.identity = {12, 3, 17};
  stable.candidatePreparationScope.emplace();
  stable.candidateFrameAuthorization.emplace();
  stable.candidatePreparationScope->runtimeCandidateOwner.value = 7;
  stable.candidatePreparationScope->runtimeGeneration = 1;
  stable.candidatePreparationScope->imageDescriptionResourceGeneration = 1;
  stable.preparation.emplace();
  stable.preparation->metadata.kind = OutputMetadataPreparationKind::PREPARED_RESOURCE;
  stable.preparation->metadata.preparedResourceGeneration = 1;

  auto next = stable;
  next.authorization.identity.sequence = 4;
  next.candidatePreparationScope.reset();
  next.preparation->target.generation++;
  next.preparation->metadata.preparedResourceGeneration = 4;
  EXPECT_TRUE(IsCandidateMetadataResourceOnlyFrameAdvance(stable, next));
  EXPECT_EQ(stable.preparation->metadata.preparedResourceGeneration, 1U);
  EXPECT_EQ(next.preparation->metadata.preparedResourceGeneration, 4U);

  auto changedMetadata = next;
  changedMetadata.preparation->metadata.primaries = OutputColorPrimaries::BT709;
  if (changedMetadata.preparation->metadata.primaries == stable.preparation->metadata.primaries)
    changedMetadata.preparation->metadata.primaries = OutputColorPrimaries::BT2020;
  EXPECT_FALSE(IsCandidateMetadataResourceOnlyFrameAdvance(stable, changedMetadata));

  auto newTimeline = next;
  ++newTimeline.authorization.identity.timelineGeneration;
  EXPECT_FALSE(IsCandidateMetadataResourceOnlyFrameAdvance(stable, newTimeline));

  auto newOwner = next;
  newOwner.candidatePreparationScope = stable.candidatePreparationScope;
  ++newOwner.candidatePreparationScope->runtimeCandidateOwner.value;
  EXPECT_FALSE(IsCandidateMetadataResourceOnlyFrameAdvance(stable, newOwner));

  auto unowned = stable;
  unowned.candidatePreparationScope.reset();
  EXPECT_FALSE(IsCandidateMetadataResourceOnlyFrameAdvance(unowned, next));

  auto changedTarget = next;
  changedTarget.preparation->target.allocationWidth++;
  EXPECT_FALSE(IsCandidateMetadataResourceOnlyFrameAdvance(stable, changedTarget));
}

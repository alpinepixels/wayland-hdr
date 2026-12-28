#include "rendering/vulkan/CRenderSystemVulkan.h"

#include "VulkanNativeRuntimeTestSupport.h"

TEST_F(VulkanNativeRuntimeBuilderTest, AcceptedGuiCompletesAndDrainsAfterQuiesceBegins)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  state.autoComplete = false;
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  auto& guiFrame = bundle.GuiGraph()->Frame();
  ASSERT_EQ(guiFrame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(guiFrame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().gui);
  EXPECT_FALSE(bundle.IsQuiescent());

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(bundle.BeginFrame());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_FALSE(bundle.IsQuiescent());

  // Release only the oldest submitted marker each turn. Newly submitted
  // downstream work therefore remains pending until a later drain poll.
  for (unsigned int i = 0; i < 64 && !bundle.IsQuiescent(); ++i)
  {
    state.completedValue =
        std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(bundle.ProgressQuiesce());
  }

  EXPECT_TRUE(bundle.IsQuiescent());
  EXPECT_EQ(state.acquisitions, 0u)
      << "DRAIN must not acquire a Wayland image for output first published during drain";
  EXPECT_EQ(state.presents, 0u)
      << "DRAIN must not submit a new native presentation";
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());

  const auto drainedSignals = state.lastTimelineSignalValue;
  const auto drainedPresents = state.presents;
  const auto drainedAcquisitions = state.acquisitions;
  const auto drainedOutputDraws = state.outputDrawCalls;
  for (unsigned int i = 0; i < 2; ++i)
  {
    TEST::VulkanRuntimeBundleTestAccess::ProgressDrain(bundle);
    EXPECT_TRUE(bundle.ProgressQuiesce());
  }
  EXPECT_EQ(state.lastTimelineSignalValue, drainedSignals);
  EXPECT_EQ(state.presents, drainedPresents);
  EXPECT_EQ(state.acquisitions, drainedAcquisitions);
  EXPECT_EQ(state.outputDrawCalls, drainedOutputDraws);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
}

TEST_F(VulkanNativeRuntimeBuilderTest, QuiescingDrainDoesNotSubmitFreshInitialGuiMaterialization)
{
  {
    TEST::NativeGraphState state;
    state.autoComplete = false;
    auto result = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_TRUE(bundle.Activate());
    ASSERT_FALSE(bundle.GuiGraph()->Frame().HasDefinedContent());

    const auto signalBefore = state.lastTimelineSignalValue;
    bundle.ProgressNativeFrameWork();
    EXPECT_GT(state.lastTimelineSignalValue, signalBefore)
        << "ACTIVE NORMAL progression retains initial GUI materialization behavior";
    EXPECT_EQ(bundle.GuiGraph()->Frame().State(), VulkanGuiFrameExecutorState::FRAME_PENDING);
    ASSERT_TRUE(bundle.BeginQuiesce());
    for (unsigned int i = 0; i < 64 && !bundle.IsQuiescent(); ++i)
    {
      CompleteTimeline(state);
      static_cast<void>(bundle.ProgressQuiesce());
    }
    const auto ownership = bundle.ObserveOutstandingOwnership();
    EXPECT_TRUE(bundle.IsQuiescent())
        << "the pre-quiescence materialization remains drainable to exact completion; "
        << "ownership(gui/composition/output/presentation/video)=" << ownership.gui << '/'
        << ownership.composition << '/' << ownership.output << '/' << ownership.presentation
        << '/' << ownership.video << " frameState="
        << static_cast<int>(bundle.GuiGraph()->Frame().State()) << " content="
        << bundle.GuiGraph()->Frame().HasDefinedContent() << " completedLease="
        << bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease() << " coordinator="
        << static_cast<int>(bundle.FrameCoordinator()->State()) << " signals="
        << state.lastTimelineSignalValue << " completed=" << state.completedValue;
  }

  {
    TEST::NativeGraphState state;
    state.autoComplete = false;
    auto result = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_TRUE(bundle.Activate());
    ASSERT_FALSE(bundle.GuiGraph()->Frame().HasDefinedContent());
    ASSERT_TRUE(bundle.BeginQuiesce());

    const auto signalBefore = state.lastTimelineSignalValue;
    EXPECT_TRUE(bundle.ProgressQuiesce());
    EXPECT_EQ(state.lastTimelineSignalValue, signalBefore)
        << "DRAIN must not submit an initial GUI transaction that had no pre-quiesce owner";
    EXPECT_FALSE(bundle.GuiGraph()->Frame().HasDefinedContent());
    EXPECT_FALSE(bundle.ObserveOutstandingOwnership().gui);
    EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, RuntimeCommandOriginSeparatesActivePredecessorWork)
{
  TEST::NativeGraphState state;
  state.autoComplete = false;
  const auto recipe = TEST::GuiOnlyRecipe();
  auto predecessor = TEST::BuildGuiOnlyRuntime(state, 2, recipe);
  ASSERT_TRUE(predecessor.Succeeded());
  ASSERT_TRUE(predecessor.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(predecessor.bundle->Activate());

  auto& gui = predecessor.bundle->GuiGraph()->Frame();
  ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);

  auto candidate = TEST::BuildGuiOnlyRuntime(state, 3, recipe, {64, 36},
                                             predecessor.bundle.get());
  ASSERT_TRUE(candidate.Succeeded());
  ASSERT_EQ(candidate.bundle->FoundationDomain(), predecessor.bundle->FoundationDomain());

  const auto predecessorCommands = predecessor.bundle->ObserveRuntimeCommands();
  EXPECT_GT(predecessorCommands.runtimeOutstanding, 0U);
  EXPECT_EQ(predecessorCommands.unknownOutstanding, 0U);
  EXPECT_EQ(predecessorCommands.otherRuntimeOutstanding, 0U);

  const auto candidateCommands = candidate.bundle->ObserveRuntimeCommands();
  EXPECT_EQ(candidateCommands.runtimeOutstanding, 0U);
  EXPECT_EQ(candidateCommands.sameOwnerOtherGenerationOutstanding, 0U);
  EXPECT_EQ(candidateCommands.unknownOutstanding, 0U);
  EXPECT_GT(candidateCommands.otherRuntimeOutstanding, 0U);
  EXPECT_TRUE(candidateCommands.IsLocallyComplete());
  EXPECT_TRUE(candidate.bundle->ObserveOutstandingOwnership().Empty());
  EXPECT_TRUE(predecessor.bundle->IsActive());
  EXPECT_FALSE(predecessor.bundle->Foundation()->IsQuiescent());

  ASSERT_TRUE(candidate.bundle->BeginQuiesce());
  ASSERT_TRUE(candidate.bundle->IsLocallyQuiescent());
  ASSERT_TRUE(candidate.bundle->LocalQuiescenceCertificate());
  const auto& certificate = *candidate.bundle->LocalQuiescenceCertificate();
  ASSERT_TRUE(certificate.IsComplete());
  ASSERT_EQ(certificate.foundationCommands.obligations.size(), 1U);
  EXPECT_EQ(certificate.foundationCommands.obligations.front().origin.ownerIdentity,
            predecessor.bundle->OwnerInstanceIdentity().value);
  EXPECT_EQ(certificate.foundationCommands.obligations.front().origin.runtimeGeneration,
            predecessor.bundle->Generation());
  EXPECT_TRUE(certificate.foundationCommands.obligations.front()
                  .origin.runtimeLocalDependenciesQualified);
  EXPECT_FALSE(candidate.bundle->IsQuiescent())
      << "local retirement must not make the shared Foundation destroyable";
  ASSERT_TRUE(candidate.bundle->BeginRetire());
  ASSERT_TRUE(candidate.bundle->FinishRetire());
  candidate.bundle.reset();
  EXPECT_TRUE(predecessor.bundle->IsActive());
  EXPECT_FALSE(predecessor.bundle->Foundation()->IsQuiescent());

  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(gui.Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(predecessor.bundle->IsActive());
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(*predecessor.bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, CandidateCommandAndLeaseBlockLocalRetirementUntilCompletion)
{
  TEST::NativeGraphState state;
  state.autoComplete = false;
  auto predecessor = TEST::BuildGuiOnlyRuntime(state, 2, TEST::GuiOnlyRecipe());
  ASSERT_TRUE(predecessor.Succeeded());
  ASSERT_TRUE(predecessor.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(predecessor.bundle->Activate());
  auto candidate = TEST::BuildGuiOnlyRuntime(state, 3, TEST::GuiOnlyRecipe(), {64, 36},
                                             predecessor.bundle.get());
  ASSERT_TRUE(candidate.Succeeded());

  auto& candidateGui = candidate.bundle->GuiGraph()->Frame();
  ASSERT_EQ(candidateGui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(candidateGui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  const auto pending = candidate.bundle->ObserveRuntimeCommands();
  EXPECT_EQ(pending.runtimeOutstanding, 1U);
  EXPECT_EQ(pending.unknownOutstanding, 0U);
  EXPECT_TRUE(candidate.bundle->ObserveOutstandingOwnership().gui);

  ASSERT_TRUE(candidate.bundle->BeginQuiesce());
  EXPECT_FALSE(candidate.bundle->IsLocallyQuiescent());
  EXPECT_FALSE(candidate.bundle->LocalQuiescenceCertificate());
  EXPECT_FALSE(candidate.bundle->BeginRetire());
  EXPECT_FALSE(candidate.bundle->FinishRetire());
  EXPECT_TRUE(predecessor.bundle->IsActive());
  candidate.bundle->AuthorizeFinalShutdownGuiRetirement();
  ASSERT_TRUE(DrainBundle(*candidate.bundle, state));
  ASSERT_TRUE(candidate.bundle->BeginRetire());
  ASSERT_TRUE(candidate.bundle->FinishRetire());
  candidate.bundle.reset();
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(*predecessor.bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, DrainWithoutAcceptedWorkDoesNotCreateWork)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(bundle.IsQuiescent());
  for (unsigned int i = 0; i < 8; ++i)
    EXPECT_TRUE(bundle.ProgressQuiesce());

  EXPECT_EQ(state.acquisitions, 0u);
  EXPECT_EQ(state.presents, 0u);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GraphIdleDoesNotPermitRetirementUntilFoundationCommandCompletes)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  auto& foundation = *bundle.Foundation();
  auto& commands = foundation.Commands();
  const auto executionContext = foundation.Device().ExecutionContext();
  state.autoComplete = false;

  VulkanCommandRecording recording;
  ASSERT_EQ(commands.Begin(recording, executionContext), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(commands.End(recording, executionContext), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(commands.Submit(recording, executionContext, foundation.Completion(), token),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(commands.Poll(recording, executionContext), VulkanCommandPollStatus::PENDING);

  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_FALSE(bundle.IsLocallyQuiescent());
  EXPECT_FALSE(commands.IsQuiescent());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(bundle.IsQuiescent());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(bundle.BeginRetire());
  EXPECT_FALSE(bundle.FinishRetire());

  // The first drain progression may issue graph-owned command work after the test's own
  // submission. Complete every exact timeline value issued so far; completing only `token`
  // would leave the GUI frame's independently-owned slot pending in the shared Foundation.
  CompleteTimeline(state);
  EXPECT_EQ(commands.Poll(recording, executionContext), VulkanCommandPollStatus::COMPLETE);
  std::string outstandingCommandSlots;
  for (std::size_t slot = 0; slot < commands.Capacity(); ++slot)
  {
    if (commands.State(slot) != VulkanCommandSlotState::FREE)
    {
      if (!outstandingCommandSlots.empty())
        outstandingCommandSlots += ",";
      outstandingCommandSlots += std::to_string(slot) + ":" +
                                 std::to_string(static_cast<int>(commands.State(slot)));
    }
  }
  const auto shutdownObservation = commands.ObserveShutdown();
  for (const auto& obligation : shutdownObservation.obligations)
  {
    outstandingCommandSlots += " completion=" + std::to_string(obligation.completion.timelineValue) +
                               " action=" +
                               std::to_string(static_cast<int>(obligation.action));
  }
  const bool quiescedAfterExactCommand = bundle.ProgressQuiesce();
  if (quiescedAfterExactCommand)
  {
    EXPECT_TRUE(commands.IsQuiescent()) << outstandingCommandSlots;
    EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
    EXPECT_TRUE(bundle.IsQuiescent());
    EXPECT_EQ(state.lastTimelineSignalValue, state.completedValue)
        << "with no accepted graph work, exact completion of the external command is the final "
           "quiescence prerequisite";
    ASSERT_TRUE(bundle.BeginRetire());
    ASSERT_TRUE(bundle.FinishRetire());
    return;
  }
  EXPECT_FALSE(commands.IsQuiescent())
      << "outstanding command slots=" << outstandingCommandSlots
      << " guiFrame=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
      << " composition=" << static_cast<int>(bundle.CompositionGraph()->LegacyStateForDiagnostics())
      << " output=" << static_cast<int>(bundle.OutputGraph()->FusedExecutor().State())
      << " completed=" << state.completedValue << " ownToken=" << token.timelineValue;
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(bundle.IsQuiescent());
  EXPECT_GT(state.lastTimelineSignalValue, state.completedValue)
      << "drain issued a new Foundation command after the prior exact completion";

  // Drain is a finite sequence of already-accepted graph work (initial GUI materialization,
  // composition, then output). Each step may submit a new Foundation command. Supply completion
  // only for the exact highest signal actually observed, and let the owning graph consume that
  // evidence before the next drain step.
  bool quiesced = false;
  while (!bundle.IsQuiescent())
  {
    const uint64_t completedSignal = state.lastTimelineSignalValue;
    ASSERT_GT(completedSignal, state.completedValue);
    state.completedValue = completedSignal;
    quiesced = bundle.ProgressQuiesce();
    if (quiesced)
      break;
    ASSERT_GT(state.lastTimelineSignalValue, completedSignal)
        << "drain remained non-quiescent without issuing a new exact command or consuming the "
           "completion just supplied";
  }
  std::string remainingAfterProgress;
  for (std::size_t slot = 0; slot < commands.Capacity(); ++slot)
  {
    if (commands.State(slot) != VulkanCommandSlotState::FREE)
      remainingAfterProgress += std::to_string(slot) + ":" +
                                std::to_string(static_cast<int>(commands.State(slot))) + ",";
  }
  EXPECT_TRUE(quiesced)
      << "remaining command slots after graph drain=" << remainingAfterProgress
      << " guiFrame=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
      << " composition=" << static_cast<int>(bundle.CompositionGraph()->LegacyStateForDiagnostics())
      << " output=" << static_cast<int>(bundle.OutputGraph()->FusedExecutor().State())
      << " completed=" << state.completedValue << " lastSignal=" << state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(bundle.IsQuiescent());
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ActivePredecessorCommandDoesNotBlockCandidateLocalQuiescenceInSharedFoundation)
{
  TEST::NativeGraphState state;
  auto predecessorResult = TEST::BuildGuiOnlyRuntime(state, 1);
  ASSERT_TRUE(predecessorResult.Succeeded());
  auto& predecessor = *predecessorResult.bundle;
  ASSERT_TRUE(predecessor.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(predecessor.Activate());

  auto candidateResult =
      TEST::BuildGuiOnlyRuntime(state, 2, TEST::GuiOnlyRecipe(), {64, 36}, &predecessor);
  ASSERT_TRUE(candidateResult.Succeeded());
  auto& candidate = *candidateResult.bundle;
  ASSERT_EQ(candidate.FoundationDomain(), predecessor.FoundationDomain());
  ASSERT_TRUE(candidate.ObserveOutstandingOwnership().Empty());

  // Materialize a real GUI target while the predecessor remains ACTIVE. This is predecessor
  // graph work submitted through the shared Foundation, not an unowned test command.
  auto& foundation = *predecessor.Foundation();
  auto& commands = foundation.Commands();
  state.autoComplete = false;
  ASSERT_EQ(predecessor.GuiGraph()->Frame().MaterializeInitialContent(),
            VulkanGuiFrameStatus::SUCCESS);
  const auto pending = commands.ObserveShutdown();
  ASSERT_EQ(pending.obligations.size(), 1U);
  const auto predecessorRecording = pending.obligations.front();
  ASSERT_EQ(predecessorRecording.state, VulkanCommandSlotState::SUBMITTED_PENDING);
  ASSERT_EQ(predecessorRecording.action, VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION);
  EXPECT_TRUE(predecessor.ObserveOutstandingOwnership().gui);

  ASSERT_TRUE(candidate.BeginQuiesce());
  EXPECT_EQ(candidate.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(candidate.ObserveOutstandingOwnership().Empty())
      << "candidate graph/resource ownership is locally empty before drain work";
  EXPECT_TRUE(candidate.IsLocallyQuiescent());
  EXPECT_FALSE(candidate.IsSharedFoundationQuiescent());
  EXPECT_FALSE(candidate.IsQuiescent())
      << "candidate-local retirement must not claim shared Foundation teardown readiness";
  ASSERT_TRUE(candidate.BeginRetire());
  ASSERT_TRUE(candidate.FinishRetire());
  EXPECT_EQ(predecessor.State(), VulkanRuntimeState::ACTIVE);

  // Candidate-local retirement does not destroy or retire the shared Foundation. The
  // predecessor's exact command token remains responsible for whole-pool quiescence.
  EXPECT_EQ(commands.State(predecessorRecording.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  state.completedValue = predecessorRecording.completion.timelineValue;
  EXPECT_NE(predecessor.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::FAILED);
  EXPECT_EQ(commands.State(predecessorRecording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(predecessor.Foundation()->IsQuiescent());
  EXPECT_EQ(predecessor.State(), VulkanRuntimeState::ACTIVE);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CandidateGuiResourcesRemainOwnedUntilTheirExactCommandCompletes)
{
  TEST::NativeGraphState state;
  auto predecessorResult = TEST::BuildGuiOnlyRuntime(state, 1);
  ASSERT_TRUE(predecessorResult.Succeeded());
  auto& predecessor = *predecessorResult.bundle;
  ASSERT_TRUE(predecessor.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(predecessor.Activate());

  auto candidateResult =
      TEST::BuildGuiOnlyRuntime(state, 2, TEST::GuiOnlyRecipe(), {64, 36}, &predecessor);
  ASSERT_TRUE(candidateResult.Succeeded());
  auto& candidate = *candidateResult.bundle;
  ASSERT_EQ(candidate.FoundationDomain(), predecessor.FoundationDomain());
  ASSERT_TRUE(candidate.ObserveOutstandingOwnership().Empty());

  // Submit through the candidate's real GUI graph so its pending command and target are
  // candidate-owned by construction, even though the shared Foundation pool does not record
  // that owner identity on the command slot.
  auto& foundation = *candidate.Foundation();
  auto& commands = foundation.Commands();
  state.autoComplete = false;
  ASSERT_EQ(candidate.GuiGraph()->Frame().MaterializeInitialContent(),
            VulkanGuiFrameStatus::SUCCESS);
  const auto pending = commands.ObserveShutdown();
  ASSERT_EQ(pending.obligations.size(), 1U);
  const auto recording = pending.obligations.front();
  ASSERT_EQ(recording.state, VulkanCommandSlotState::SUBMITTED_PENDING);
  ASSERT_EQ(recording.action, VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION);
  const auto imageDestructionsBeforeCompletion = state.draw.imageDestroy;

  ASSERT_TRUE(candidate.BeginQuiesce());
  EXPECT_TRUE(candidate.ObserveOutstandingOwnership().gui);
  EXPECT_FALSE(candidate.IsLocallyQuiescent());
  EXPECT_FALSE(candidate.BeginRetire());
  EXPECT_EQ(commands.State(recording.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  EXPECT_EQ(state.draw.imageDestroy, imageDestructionsBeforeCompletion)
      << "candidate GUI image remains owned while its exact command is pending";

  state.completedValue = recording.completion.timelineValue;
  EXPECT_NE(candidate.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::FAILED);
  EXPECT_EQ(commands.State(recording.slot), VulkanCommandSlotState::FREE);
  state.autoComplete = true;
  while (!candidate.IsQuiescent())
  {
    const auto previousSignal = state.lastTimelineSignalValue;
    CompleteTimeline(state);
    const bool quiescent = candidate.ProgressQuiesce();
    if (quiescent)
      break;
    ASSERT_GT(state.lastTimelineSignalValue, previousSignal)
        << "candidate drain must expose its next exact command or consume a state transition";
  }
  ASSERT_TRUE(candidate.BeginRetire());
  ASSERT_TRUE(candidate.FinishRetire());
  candidateResult.bundle.reset();
  EXPECT_GT(state.draw.imageDestroy, imageDestructionsBeforeCompletion)
      << "candidate-private GUI resources may be destroyed after exact completion and retirement";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     RetiresOnlyCompletedExactCandidateGuiOnlyPqOutputForVideoComposition)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));

  const auto before = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(before.active);
  ASSERT_TRUE(before.preparing);
  const auto predecessor = *before.active;
  const auto candidateTarget = *before.preparing;

  // Before a completed publication exists, there is nothing safe to retire.
  EXPECT_FALSE(bundle.PqOutputGraph()->RetireCompletedGuiOnlyOutputForVideoComposition());
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));
  auto& graph = *bundle.PqOutputGraph();
  auto* publication = graph.Publication().Current()
                          ? &*graph.Publication().Current()
                          : nullptr;
  ASSERT_NE(publication, nullptr);
  ASSERT_TRUE(publication->IsValid());
  ASSERT_FALSE(publication->videoSourceIdentity);
  ASSERT_EQ(publication->candidate, graph.CandidateIdentity());
  ASSERT_EQ(publication->candidate, bundle.OwnerInstanceIdentity());
  ASSERT_EQ(publication->runtimeGeneration, graph.RuntimeGeneration());
  const auto exactHandle = publication->view.handle;
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::COMPLETE);

  // A valid but different owner identity cannot retire this graph's output publication.
  auto wrongOwnerOutput = graph.Publication().Take();
  ASSERT_TRUE(wrongOwnerOutput);
  const auto wrongCandidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(wrongCandidate);
  wrongOwnerOutput->candidate = *wrongCandidate;
  ASSERT_TRUE(graph.Publication().Publish(std::move(*wrongOwnerOutput)));
  EXPECT_FALSE(graph.RetireCompletedGuiOnlyOutputForVideoComposition());
  ASSERT_TRUE(graph.Publication().Current());
  ASSERT_EQ(graph.Publication().Current()->candidate, *wrongCandidate);
  auto restoredOutput = graph.Publication().Take();
  ASSERT_TRUE(restoredOutput);
  restoredOutput->candidate = graph.CandidateIdentity();
  ASSERT_TRUE(graph.Publication().Publish(std::move(*restoredOutput)));

  // The exact output has completed its producer write, but a consumer read is outstanding.
  // Its lease must remain published and its slot must not be reused until that exact read token
  // completes and is consumed.
  state.autoComplete = false;
  auto& commands = bundle.Foundation()->Commands();
  VulkanCommandRecording read;
  const auto context = bundle.Foundation()->Device().ExecutionContext();
  ASSERT_EQ(commands.Begin(read, context), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(commands.End(read, context), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken readToken;
  ASSERT_EQ(commands.Submit(read, context, bundle.Foundation()->Completion(), readToken),
            VulkanCommandSubmitStatus::SUCCESS);
  auto outputWithPendingRead = graph.Publication().Take();
  ASSERT_TRUE(outputWithPendingRead);
  ASSERT_EQ(outputWithPendingRead->lease.MarkCompletedReadSubmitted(readToken),
            VulkanOutputTargetPoolStatus::PENDING);
  ASSERT_TRUE(graph.Publication().Publish(std::move(*outputWithPendingRead)));
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::PENDING);
  EXPECT_FALSE(graph.RetireCompletedGuiOnlyOutputForVideoComposition());
  ASSERT_TRUE(graph.Publication().Current());
  EXPECT_EQ(graph.Publication().Current()->view.handle, exactHandle);
  EXPECT_FALSE(graph.Targets().HasFreeTarget());

  state.completedValue = readToken.timelineValue;
  ASSERT_EQ(commands.Poll(read, context), VulkanCommandPollStatus::COMPLETE);
  auto outputAfterRead = graph.Publication().Take();
  ASSERT_TRUE(outputAfterRead);
  ASSERT_EQ(outputAfterRead->lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(graph.Publication().Publish(std::move(*outputAfterRead)));
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::COMPLETE);
  ASSERT_TRUE(graph.RetireCompletedGuiOnlyOutputForVideoComposition());
  EXPECT_FALSE(graph.Publication().HasCurrent());
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::FREE);
  EXPECT_TRUE(graph.Targets().HasFreeTarget());

  VulkanOutputTargetLease reused;
  ASSERT_EQ(graph.Targets().Acquire(reused), VulkanOutputTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(reused.Handle().slot, exactHandle.slot);
  EXPECT_NE(reused.Handle().slotGeneration, exactHandle.slotGeneration);
  EXPECT_EQ(reused.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);

  const auto after = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(after.active);
  ASSERT_TRUE(after.preparing);
  EXPECT_EQ(after.active->generation, predecessor.generation);
  EXPECT_EQ(after.active->identity, predecessor.identity);
  EXPECT_EQ(after.preparing->generation, candidateTarget.generation);
  EXPECT_EQ(after.preparing->identity, candidateTarget.identity);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     SupersedesOnlyMailboxOwnedCompletedVideoPqOutputForNewerSameTimelineSource)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  auto& graph = *bundle.PqOutputGraph();

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));
  auto output = graph.Publication().Take();
  ASSERT_TRUE(output);
  output->videoSourceIdentity = VideoPictureIdentity{2, 6, 3};
  ASSERT_TRUE(output->IsValid());
  const auto exactHandle = output->view.handle;
  ASSERT_TRUE(graph.Publication().Publish(std::move(*output)));

  // A matching source sequence is insufficient if publication ownership or generation has
  // changed. Keep the exact mailbox publication in place on either mismatch.
  auto wrongOwner = graph.Publication().Take();
  ASSERT_TRUE(wrongOwner);
  const auto wrongCandidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(wrongCandidate);
  wrongOwner->candidate = *wrongCandidate;
  ASSERT_TRUE(graph.Publication().Publish(std::move(*wrongOwner)));
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 3}));
  ASSERT_TRUE(graph.Publication().Current());
  ASSERT_EQ(graph.Publication().Current()->candidate, *wrongCandidate);
  auto restoreOwner = graph.Publication().Take();
  ASSERT_TRUE(restoreOwner);
  restoreOwner->candidate = graph.CandidateIdentity();
  ASSERT_TRUE(graph.Publication().Publish(std::move(*restoreOwner)));

  auto wrongGeneration = graph.Publication().Take();
  ASSERT_TRUE(wrongGeneration);
  ++wrongGeneration->runtimeGeneration;
  ASSERT_TRUE(graph.Publication().Publish(std::move(*wrongGeneration)));
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 3}));
  ASSERT_TRUE(graph.Publication().Current());
  EXPECT_EQ(graph.Publication().Current()->view.handle, exactHandle);
  auto restoreGeneration = graph.Publication().Take();
  ASSERT_TRUE(restoreGeneration);
  restoreGeneration->runtimeGeneration = graph.RuntimeGeneration();
  ASSERT_TRUE(graph.Publication().Publish(std::move(*restoreGeneration)));

  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 6, 3}));
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 5, 3}));
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 4}));
  ASSERT_TRUE(graph.Publication().Current());
  EXPECT_EQ(graph.Publication().Current()->view.handle, exactHandle);

  // A presentation consumer that has taken the move-only publication owns it outside the
  // mailbox and cannot be superseded by this ACTIVE mailbox-retirement contract.
  auto consumerOwned = graph.Publication().Take();
  ASSERT_TRUE(consumerOwned);
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 3}));
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::COMPLETE);
  ASSERT_TRUE(graph.Publication().Publish(std::move(*consumerOwned)));

  state.autoComplete = false;
  auto& commands = bundle.Foundation()->Commands();
  VulkanCommandRecording read;
  const auto context = bundle.Foundation()->Device().ExecutionContext();
  ASSERT_EQ(commands.Begin(read, context), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(commands.End(read, context), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(commands.Submit(read, context, bundle.Foundation()->Completion(), token),
            VulkanCommandSubmitStatus::SUCCESS);
  auto pendingRead = graph.Publication().Take();
  ASSERT_TRUE(pendingRead);
  ASSERT_EQ(pendingRead->lease.MarkCompletedReadSubmitted(token),
            VulkanOutputTargetPoolStatus::PENDING);
  ASSERT_TRUE(graph.Publication().Publish(std::move(*pendingRead)));
  EXPECT_FALSE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 3}));
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::PENDING);
  EXPECT_FALSE(graph.Targets().HasFreeTarget());

  state.completedValue = token.timelineValue;
  ASSERT_EQ(commands.Poll(read, context), VulkanCommandPollStatus::COMPLETE);
  auto completedRead = graph.Publication().Take();
  ASSERT_TRUE(completedRead);
  ASSERT_EQ(completedRead->lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(graph.Publication().Publish(std::move(*completedRead)));
  ASSERT_TRUE(graph.RetireSupersededCompletedVideoOutputForCurrentFrame({2, 7, 3}));
  EXPECT_FALSE(graph.Publication().HasCurrent());
  EXPECT_EQ(graph.Targets().State(exactHandle.slot), VulkanOutputTargetState::FREE);
  EXPECT_TRUE(graph.Targets().HasFreeTarget());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ActivePqProgressRetiresCompletedMailboxOutputOnExactCurrentVideoAdvance)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  const auto activeBefore = system.GetPresentationTargetAuthority().Snapshot().active;
  ASSERT_TRUE(activeBefore);

  // First establish a genuine source-less GUI_ONLY publication held by the real single-consumer
  // mailbox. It is valid while exact video T is unavailable and must not be mislabeled as video.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));
  const auto* const guiOnlyOutput = bundle.PqOutputGraph()->Publication().Current()
                                        ? &*bundle.PqOutputGraph()->Publication().Current()
                                        : nullptr;
  ASSERT_NE(guiOnlyOutput, nullptr);
  ASSERT_FALSE(guiOnlyOutput->videoSourceIdentity);
  ASSERT_EQ(guiOnlyOutput->candidate, bundle.OwnerInstanceIdentity());
  const auto obsoleteHandle = guiOnlyOutput->view.handle;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attach = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attach.disposition, VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  const VideoPictureIdentity currentSource{2, 7, 3};
  const KODI::VIDEO::GuiCompositionColorDomain hdrWorkingDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), currentSource, 7, 0, hdrWorkingDomain,
      KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
      KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT));
  ASSERT_NE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(currentSource), nullptr);
  const auto exactCurrentFrame = MakeCanonicalVideoFrame(bundle, currentSource);
  ASSERT_TRUE(exactCurrentFrame.IsValid());
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, exactCurrentFrame));

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(obsoleteHandle.slot),
            VulkanOutputTargetState::FREE)
      << "the exact newer VIDEO_GUI input may retire the completed source-less fallback";
  EXPECT_TRUE(bundle.IsActive());
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().active->identity,
            activeBefore->identity);
  const auto* const after = bundle.PqOutputGraph()->Publication().Current()
                                ? &*bundle.PqOutputGraph()->Publication().Current()
                                : nullptr;
  EXPECT_FALSE(after)
      << "the source-less fallback must release publication capacity before VIDEO_GUI PQ output";
  // This direct helper publishes an exact source target, but has no RenderManager-issued work
  // ticket. It may prove the source-less mailbox retirement above; it is deliberately not enough
  // authority to start VIDEO_GUI composition/PQ chaining. The coordinator must leave its executor
  // rearmed and issue no GPU work until the real ticketed production path supplies the frame.
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_EQ(bundle.PqOutputGraph()->FusedExecutor()->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(bundle.PqOutputGraph()->FusedExecutor()->HasOutputLease());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().Current());

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     QuiescingRuntimeReleasesOnlyItsUnpresentedCompletedPqPublication)
{
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));

  auto* const graph = bundle.PqOutputGraph();
  ASSERT_NE(graph, nullptr);
  ASSERT_TRUE(graph->Publication().Current());
  const auto* const exact = &*graph->Publication().Current();
  ASSERT_TRUE(exact->IsValid());
  EXPECT_EQ(exact->candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(exact->runtimeGeneration, bundle.Generation());
  const auto outputHandle = exact->view.handle;
  EXPECT_EQ(graph->Targets().State(outputHandle.slot), VulkanOutputTargetState::COMPLETE);
  EXPECT_EQ(graph->FusedExecutor()->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(graph->FusedExecutor()->HasOutputLease());
  EXPECT_FALSE(graph->FusedExecutor()->HasCompletedResult());
  EXPECT_FALSE(bundle.PqPresentationGraph()->HasOutstandingOwnership());

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().output);
  while (!bundle.IsLocallyQuiescent())
  {
    const auto previousSignal = state.lastTimelineSignalValue;
    if (bundle.ProgressQuiesce())
      break;
    CompleteTimeline(state);
    ASSERT_GT(state.lastTimelineSignalValue, previousSignal)
        << "quiescence must issue the exact drain command or consume an observed transition";
  }
  EXPECT_FALSE(graph->Publication().HasCurrent());
  EXPECT_FALSE(bundle.ObserveOutstandingOwnership().output);
  EXPECT_EQ(graph->Targets().State(outputHandle.slot), VulkanOutputTargetState::FREE);
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
}

TEST_F(VulkanNativeRuntimeBuilderTest, AcceptedVideoFrameDrainsExactlyOnceAfterQuiesce)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition, VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);

  const VideoPictureIdentity source{3, 41, 2};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 41};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 41};
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = 7;
  ticket.runtimeOwnerIdentity = bundle.OwnerInstanceIdentity().value;
  ticket.runtimeGeneration = bundle.Generation();
  ticket.executionContextGeneration =
      bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  const KODI::VIDEO::GuiCompositionColorDomain sdrVideoDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 41, 0,
                                 sdrVideoDomain, 1.0F, 203.0F, ticket));
  const VulkanRuntimeFrameInput::VideoFrame videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(videoFrame.IsValid());
  ASSERT_EQ(videoFrame.workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true));
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  ASSERT_TRUE(fused.CompletionToken().IsValid());
  const auto completion = fused.CompletionToken();
  const auto submissionsBeforeDrain = fused.SubmissionCount();

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(fused.HasOutputLease());
  EXPECT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(completion), VulkanOwnerFrameProgress::REJECTED)
      << "ordinary completion is revoked after quiescence; only DRAIN may consume the exact work";
  ASSERT_TRUE(DrainBundle(bundle, state));
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeDrain);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(state.outputDrawCalls, 0U)
      << "the retired split composition/output executor path must not run during DRAIN";
  EXPECT_EQ(state.presents, 0U)
      << "DRAIN consumes accepted GPU work but cannot create a new native presentation";
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_TRUE(bundle.Foundation()->Commands().IsQuiescent());

  const auto signalValue = state.lastTimelineSignalValue;
  const auto outputDraws = state.outputDrawCalls;
  const auto presents = state.presents;
  TEST::VulkanRuntimeBundleTestAccess::ProgressDrain(bundle);
  EXPECT_EQ(state.lastTimelineSignalValue, signalValue);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);
  EXPECT_EQ(state.presents, presents);

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     VideoGuiIntentWithoutExactCurrentPublicationDoesNotPublishGuiOnly)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attach = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attach.disposition, VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_TRUE(bundle.VideoGraph());

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  ASSERT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  const auto compositionSubmissions = bundle.CompositionGraph()->LegacySubmissionCount();
  static_cast<void>(bundle.ProgressNativeFrameWork());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_TRUE(bundle.VideoGraph())
      << "temporary lack of a frame must not detach persistent VIDEO_GUI participation";
  EXPECT_TRUE(bundle.VideoGraph()->IsAcceptingNewWork());
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current() == std::nullopt);
  const VideoPictureIdentity nextSource{8, 92, 4};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), nextSource, 92, 0));
  const auto nextFrame = MakeCanonicalVideoFrame(bundle, nextSource);
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(true, nextFrame))
      << "the same video participant must remain able to publish its next frame";
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     MismatchedVideoPublicationIsRejectedWithoutGuiOnlyFallback)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_TRUE(bundle.VideoGraph());

  const VideoPictureIdentity publishedSource{8, 90, 4};
  const VideoPictureIdentity requestedSource{8, 91, 4};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), publishedSource, 90,
                                 0));
  const auto requestedFrame = MakeCanonicalVideoFrameFromPublishedResource(
      bundle, requestedSource, publishedSource);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, requestedFrame));
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());
  EXPECT_NE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current()->source.sequence,
            requestedSource.sequence);
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  const auto fusedSubmissions = bundle.OutputGraph()->FusedExecutor().SubmissionCount();
  const auto compositionSubmissions = bundle.CompositionGraph()->LegacySubmissionCount();
  VulkanRuntimeBundle::NativeVideoAdmissionObservation runtimeAdmission;
  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI, 11802,
      &runtimeAdmission));
  EXPECT_EQ(runtimeAdmission.runtimeOwner, bundle.OwnerInstanceIdentity().value);
  EXPECT_EQ(runtimeAdmission.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(runtimeAdmission.origin,
            VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI);
  EXPECT_EQ(runtimeAdmission.diagnosticOpportunityIdentity, 11802u);
  EXPECT_EQ(runtimeAdmission.admission.rejection,
            VulkanVideoAdmissionRejection::PUBLICATION_SOURCE_MISMATCH);
  EXPECT_EQ(runtimeAdmission.admission.source, std::optional{requestedSource});
  EXPECT_EQ(runtimeAdmission.admission.workTicket, requestedFrame.workTicket);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), fusedSubmissions)
      << "source-mismatched T cannot start a fused output transaction";
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions)
      << "source-mismatched T cannot start the retired physical composition stage";
  static_cast<void>(bundle.ProgressNativeFrameWork());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), fusedSubmissions);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());
  EXPECT_NE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current()->source.sequence,
            requestedSource.sequence)
      << "stale publication remains rejected as video input";
  EXPECT_TRUE(bundle.VideoGraph()->IsAcceptingNewWork());

  // The rejected source/ticket contract must not poison the sole coordinator transaction. A
  // later exact completed T for a new current source can start through the same production
  // coordinator without draining or resetting it.
  const VideoPictureIdentity nextSource{8, 92, 4};
  KODI::VIDEO::VideoPresentationWorkTicket nextTicket;
  nextTicket.identity = {1, 92};
  nextTicket.source = nextSource;
  nextTicket.handle = RenderFrameHandle{1, 92};
  nextTicket.timelineGeneration = nextSource.timelineGeneration;
  nextTicket.schedulerLifecycleGeneration = 1;
  nextTicket.rendererLifecycleGeneration = 1;
  nextTicket.rendererExecutionGeneration = 7;
  nextTicket.runtimeOwnerIdentity = bundle.OwnerInstanceIdentity().value;
  nextTicket.runtimeGeneration = bundle.Generation();
  nextTicket.executionContextGeneration =
      bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  nextTicket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  nextTicket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  nextTicket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  nextTicket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  nextTicket.rendererPolicyGeneration = 1;
  nextTicket.displayPolicyGeneration = 1;
  nextTicket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(nextTicket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), nextSource, 92, 1,
                                 {KODI::VIDEO::GuiColorModel::RGB,
                                  KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                                 1.0F, 203.0F, nextTicket));
  const auto nextFrame = MakeCanonicalVideoFrame(bundle, nextSource);
  ASSERT_EQ(nextFrame.workTicket, std::optional{nextTicket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, nextFrame));
  auto nextInput = GuiOnlyFrameInput(bundle);
  nextInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  nextInput.videoExpected = true;
  nextInput.videoFrame = nextFrame;
  auto admission = runtimeAdmission.admission;
  EXPECT_EQ(bundle.FrameCoordinator()->ProgressAccepted(nextInput, 11803, &admission),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NONE);
  EXPECT_FALSE(admission.source);
  EXPECT_FALSE(admission.workTicket);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), fusedSubmissions + 1)
      << "the exact matching VIDEO_GUI request uses the fused output execution path";
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions)
      << "the retired physical composition stage is not submitted";

  const auto fusedCompletion = bundle.OutputGraph()->FusedExecutor().CompletionToken();
  ASSERT_TRUE(fusedCompletion.IsValid());
  state.completedValue = std::max(state.completedValue, fusedCompletion.timelineValue);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 11804));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{nextSource});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->workTicket,
            std::optional{nextTicket});
  EXPECT_EQ(state.presents, 0U)
      << "late NORMAL execution completes and publishes output without native presentation";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.DetachVideoGraph());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, RendererPublicationWaitsForPresenterAndSubmitsExactlyOnce)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));
  auto& bundle = *result.bundle;
  ASSERT_FALSE(bundle.OutputGraph()->Publication().Current());

  bool sameOwnerContinuation{};
  for (unsigned int i = 0; i < 32 && !bundle.OutputGraph()->Publication().Current(); ++i)
  {
    sameOwnerContinuation =
        bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 901);
    if (bundle.OutputGraph()->Publication().Current())
    {
      EXPECT_FALSE(sameOwnerContinuation);
      EXPECT_EQ(state.acquisitions, 0u);
      EXPECT_EQ(state.presents, 0u);
    }
  }
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(sameOwnerContinuation);
  EXPECT_EQ(state.presents, 0u);
  const auto publication = bundle.OutputGraph()->Publication().Current()->view.handle;
  for (unsigned int i = 0; i < 3; ++i)
  {
    EXPECT_FALSE(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 902));
    ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, publication);
    EXPECT_EQ(state.acquisitions, 0u);
    EXPECT_EQ(state.presents, 0u);
  }
  EXPECT_EQ(bundle.PresentCompletedOutputForPresentationTarget(
                KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
                bundle.OutputPresentationTargetIdentity(), 903, {}, {}, 903).presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.presents, 1u);

  const auto acquisitions = state.acquisitions;
  const auto presentedHandle = bundle.OutputGraph()->Publication().Current()->view.handle;
  const auto duplicate = bundle.PresentCompletedNativeFrame();
  EXPECT_EQ(duplicate.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, presentedHandle);
  EXPECT_EQ(state.acquisitions, acquisitions);
  EXPECT_EQ(state.presents, 1u);
  EXPECT_TRUE(bundle.LastPresentedOutputForDiagnostics());
  EXPECT_EQ(*bundle.LastPresentedOutputForDiagnostics(),
            bundle.OutputGraph()->Publication().Current()->view.handle);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     NormalLateTProgressionRejectsTicketlessSourceBeforeFusedSubmission)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_TRUE(bundle.VideoGraph());

  const VideoPictureIdentity source{3, 120, 4};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 120, 0));
  auto outputTransform = TEST::OutputContract(bundle.CompositionGraph()->ExecutionContext());
  ASSERT_TRUE(outputTransform.videoProvenance);
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, outputTransform,
      outputTransform.videoProvenance->renderTargetAdapterGeneration,
      bundle.SwapchainGeneration());
  const auto frame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(frame.IsValid());
  EXPECT_FALSE(frame.workTicket)
      << "the successful NORMAL production route is legitimately ticketless";
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frame));

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_TRUE(bundle.GuiGraph()->Targets().HasDefinedContent());
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);

  state.autoComplete = false;
  const auto submittedCommandsBeforeTicketlessT = state.submissions.size();
  const auto* const exactT = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(source);
  ASSERT_NE(exactT, nullptr);
  const auto producerHandle = exactT->targetGeneration;
  const auto fusedSubmissions = bundle.OutputGraph()->FusedExecutor().SubmissionCount();
  const auto compositionSubmissions = bundle.CompositionGraph()->LegacySubmissionCount();
  const auto nativePresents = state.presents;
  const auto fusedFailureBefore =
      bundle.OutputGraph()->FusedExecutor().LastFailureForDiagnostics();
  EXPECT_STRNE(fusedFailureBefore, "VIDEO_WORK_TICKET_ABSENT");

  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI, 12001));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_STREQ(bundle.OutputGraph()->FusedExecutor().LastFailureForDiagnostics(),
            "VIDEO_WORK_TICKET_ABSENT");
  EXPECT_EQ(bundle.FrameCoordinator()->InputVideoSourceForDiagnostics(), std::nullopt);
  EXPECT_FALSE(bundle.FrameCoordinator()->InputVideoWorkTicketForDiagnostics());
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(bundle.OutputGraph()->FusedExecutor().HasOutputLease());
  EXPECT_FALSE(bundle.OutputGraph()->FusedExecutor().HasCompletedResult());
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), fusedSubmissions)
      << "ticketless source has no fused output execution authority";
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(),
            compositionSubmissions)
      << "the retired FP16 composition stage is not used as a ticketless fallback";
  EXPECT_EQ(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(source)->targetGeneration,
            producerHandle);
  EXPECT_EQ(state.presents, nativePresents)
      << "a rejected ticketless T cannot obtain a native presentation permit or issue WSI";

  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI, 12002));
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), fusedSubmissions)
      << "a repeated late-T opportunity cannot resubmit rejected ticketless work";
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions);
  EXPECT_EQ(state.presents, nativePresents);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  const auto& outputAfterRejection = bundle.OutputGraph()->Publication().Current();
  EXPECT_FALSE(outputAfterRejection &&
               outputAfterRejection->videoSourceIdentity == std::optional{source});
  EXPECT_EQ(state.submissions.size(), submittedCommandsBeforeTicketlessT)
      << "rejecting ticketless T submits no GPU work to complete";
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
  ASSERT_TRUE(bundle.DetachVideoGraph())
      << "the rejected exact source leaves no fused read lease blocking graph detachment";
  ASSERT_TRUE(bundle.BeginQuiesce());
  ASSERT_TRUE(DrainBundle(bundle, state));

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     VideoExpectedMissingExactFrameDoesNotPublishGuiOnlyFallback)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  auto input = GuiOnlyFrameInput(bundle);
  input.videoExpected = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  const auto compositionSubmissions = bundle.CompositionGraph()->LegacySubmissionCount();
  const auto outputDraws = state.outputDrawCalls;
  VulkanRuntimeBundle::NativeVideoAdmissionObservation runtimeAdmission;
  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI, 11801,
      &runtimeAdmission));
  EXPECT_EQ(runtimeAdmission.runtimeOwner, bundle.OwnerInstanceIdentity().value);
  EXPECT_EQ(runtimeAdmission.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(runtimeAdmission.origin,
            VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI);
  EXPECT_EQ(runtimeAdmission.diagnosticOpportunityIdentity, 11801u);
  EXPECT_EQ(runtimeAdmission.admission.rejection, VulkanVideoAdmissionRejection::NO_VIDEO_FRAME);
  EXPECT_FALSE(runtimeAdmission.admission.source);
  EXPECT_FALSE(runtimeAdmission.admission.workTicket);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions)
      << "missing exact T remains fail-closed on the NORMAL late owner path";
  VulkanVideoAdmissionObservation admission;
  EXPECT_EQ(bundle.FrameCoordinator()->ProgressAccepted(input, 11802, &admission),
            VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE);
  EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NO_VIDEO_FRAME);
  EXPECT_FALSE(admission.source);
  EXPECT_FALSE(admission.workTicket);
  // Existing callers need not request an observation.
  EXPECT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), compositionSubmissions);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  // This is a video-expected fallback case, not an explicit GUI_ONLY request. The independent
  // GUI_ONLY mode remains admissible when RenderManager says video is not expected.
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
  auto guiOnlyInput = GuiOnlyFrameInput(bundle);
  guiOnlyInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  guiOnlyInput.videoExpected = false;
  EXPECT_EQ(bundle.FrameCoordinator()->ProgressAccepted(guiOnlyInput, 11803, &admission),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NONE);
  EXPECT_FALSE(admission.source);
  EXPECT_FALSE(admission.workTicket);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     G5A1MissingPublicationPreservesExactRejectedInput)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_TRUE(bundle.VideoGraph());

  const VideoPictureIdentity source{8, 93, 4};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 93, 0));
  const auto frame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(frame.IsValid());
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frame));

  // Keep the selected canonical input while revoking its publication. This is
  // fixture setup only; the admission decision below uses the real coordinator.
  auto& publication = TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
      *bundle.VideoGraph()).Publication();
  publication.Invalidate();
  ASSERT_FALSE(publication.Current());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = frame;
  const auto submissions = bundle.CompositionGraph()->LegacySubmissionCount();
  VulkanVideoAdmissionObservation admission;
  EXPECT_EQ(bundle.FrameCoordinator()->ProgressAccepted(input, 11811, &admission),
            VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE);
  EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::PUBLICATION_CURRENT_ABSENT);
  EXPECT_EQ(admission.source, std::optional{source});
  EXPECT_EQ(admission.workTicket, frame.workTicket);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), submissions);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  ASSERT_FALSE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(input));
  EXPECT_EQ(bundle.FrameCoordinator()->ProgressCurrentGuiRefresh(input, 11812, &admission),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NONE);
  EXPECT_FALSE(admission.source);
  EXPECT_FALSE(admission.workTicket);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), submissions);

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       G5A5CompletedNativeGuiPublicationCanBeReused)
{
  TEST::NativeGraphState state;
  TEST::ScopedVulkanGuiTextureTestServices guiServices;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));

  struct DetachHost
  {
    CRenderSystemVulkan& host;
    ~DetachHost() { host.DetachRuntimeBundle(); }
  } detach{renderSystem};

  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(bundle.GuiGraph());

  auto& bridge = bundle.GuiGraph()->Frame();
  auto& pool = bundle.GuiGraph()->Targets();

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_TRUE(pool.CurrentContentIdentity());

  EXPECT_EQ(bridge.State(),
            VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
  ASSERT_TRUE(bridge.MaterializationComplete());

  // The fixture materialized content directly through the native graph.
  // Acknowledge its pool-side reconstruction request before testing the
  // independent host-side reconstruction request.
  static_cast<void>(bridge.ConsumeFullReconstructionRequest());

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));

  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication())
      << "The activation reconstruction request must prevent reuse";

  EXPECT_TRUE(renderSystem.ConsumeGuiReconstructionRequest())
      << "Observing reuse eligibility must not consume reconstruction";

  const auto original = pool.CurrentContentIdentity();
  ASSERT_TRUE(original);

  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiPublication());
  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiPublication());
  EXPECT_EQ(pool.CurrentContentIdentity(), original);

  auto reader = bridge.AcquireCurrentLease();
  ASSERT_TRUE(reader);
  ASSERT_TRUE(reader->IsValid());

  const auto borrowed = pool.CurrentContentIdentity();
  ASSERT_TRUE(borrowed);

  EXPECT_EQ(borrowed->contentGeneration, original->contentGeneration);
  EXPECT_EQ(borrowed->imageGeneration, original->imageGeneration);

  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiPublication())
      << "An independent consumer must not prevent immutable GUI reuse";

  EXPECT_EQ(pool.CurrentContentIdentity(), borrowed);
  EXPECT_TRUE(reader->IsValid());

  ASSERT_EQ(pool.ReleaseUnconsumed(*reader),
            VulkanGuiTargetPoolStatus::ACQUIRED);

  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiPublication());

  ASSERT_TRUE(renderSystem.ClearBuffers(
      static_cast<KODI::UTILS::COLOR::Color>(0)));

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication())
      << "A pending clear requires a legitimate GUI producer transaction";

  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());
}

TEST_F(VulkanNativeRuntimeBuilderTest, CompletedSubtitleObservationSurvivesRenderFrameClosure)
{
  TEST::NativeGraphState state;
  TEST::ScopedVulkanGuiTextureTestServices guiServices;
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.guiDrawApi.clearAttachments =
      +[](VkCommandBuffer, uint32_t, const VkClearAttachment*,
          uint32_t, const VkClearRect*) {};
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  struct DetachHost
  {
    CRenderSystemVulkan& host;
    ~DetachHost() { host.DetachRuntimeBundle(); }
  } detach{renderSystem};
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(bundle.GuiGraph());
  auto& bridge = bundle.GuiGraph()->Frame();
  auto& pool = bundle.GuiGraph()->Targets();
  constexpr uint64_t subtitleEpoch = 17;
  constexpr uint64_t subtitleRevision = 3;
  const VulkanGuiSubtitleContentStamp stamp{subtitleEpoch, subtitleRevision};
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  EXPECT_FALSE(renderSystem.RecordGuiSubtitleContent(subtitleEpoch, subtitleRevision));

  // Seed defined content, but not a subtitle witness.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_FALSE(pool.CurrentSubtitlePublication());
  static_cast<void>(bridge.ConsumeFullReconstructionRequest());
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  static_cast<void>(renderSystem.ConsumeGuiReconstructionRequest());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  // Match the application: acknowledge acquisition-driven reconstruction
  // before fully materializing the new GUI publication.
  static_cast<void>(renderSystem.ConsumeGuiReconstructionRequest());
  ASSERT_TRUE(renderSystem.ClearBuffers(0));
  ASSERT_TRUE(renderSystem.RecordGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  state.autoComplete = false;
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  ASSERT_FALSE(renderSystem.IsFrameOpen());
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  EXPECT_FALSE(renderSystem.RecordGuiSubtitleContent(subtitleEpoch, subtitleRevision));

  CompleteTimeline(state);
  ASSERT_EQ(bridge.Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto publication = pool.CurrentSubtitlePublication();
  ASSERT_TRUE(publication);
  ASSERT_EQ(publication->subtitle, stamp);
  const auto identity = pool.CurrentContentIdentity();
  ASSERT_TRUE(identity);
  const auto signal = state.lastTimelineSignalValue;

  // EndRender resets deferred admission. Re-arm it for this observer-only frame.
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_TRUE(renderSystem.CanReuseCurrentGuiPublication());
  ASSERT_TRUE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  ASSERT_TRUE(renderSystem.EndRender());
  ASSERT_FALSE(renderSystem.IsFrameOpen());
  ASSERT_TRUE(pool.HasCurrentSubtitleContent(stamp));
  ASSERT_EQ(pool.CurrentContentIdentity(), identity);
  ASSERT_EQ(state.lastTimelineSignalValue, signal);
  EXPECT_TRUE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision))
      << "Completed subtitle observation must survive frame closure";
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision + 1));
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch + 1, subtitleRevision));
  EXPECT_FALSE(renderSystem.RecordGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());
  EXPECT_EQ(pool.CurrentContentIdentity(), identity);
  EXPECT_EQ(state.lastTimelineSignalValue, signal);

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  ASSERT_TRUE(renderSystem.ClearBuffers(0));
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
  renderSystem.DetachRuntimeBundle();
  EXPECT_FALSE(renderSystem.HasCurrentGuiSubtitleContent(subtitleEpoch, subtitleRevision));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       G5B2bGuiOnlyRetentionRequiresCompletedQualifiedClear)
{
  TEST::NativeGraphState state;
  TEST::ScopedVulkanGuiTextureTestServices guiServices;

  auto recipe = TEST::GuiOnlyRecipe();

  recipe.guiDrawApi.clearAttachments =
      +[](VkCommandBuffer, uint32_t, const VkClearAttachment*,
          uint32_t, const VkClearRect*) {};

  auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));

  struct DetachHost
  {
    CRenderSystemVulkan& host;
    ~DetachHost() { host.DetachRuntimeBundle(); }
  } detach{renderSystem};

  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(bundle.GuiGraph());

  auto& bridge = bundle.GuiGraph()->Frame();
  auto& pool = bundle.GuiGraph()->Targets();

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_TRUE(pool.CurrentContentIdentity());
  EXPECT_FALSE(pool.HasQualifiedGuiOnlyContent());

  static_cast<void>(bridge.ConsumeFullReconstructionRequest());

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());
  EXPECT_TRUE(renderSystem.ConsumeGuiReconstructionRequest());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(
      static_cast<KODI::UTILS::COLOR::Color>(0xff000000)));

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  CompleteTimeline(state);
  ASSERT_EQ(bridge.Poll(), VulkanGuiConsumerStatus::RECORDED);

  static_cast<void>(bridge.ConsumeFullReconstructionRequest());
  static_cast<void>(renderSystem.ConsumeGuiReconstructionRequest());

  ASSERT_TRUE(pool.HasQualifiedGuiOnlyContent());

  const auto original = pool.CurrentContentIdentity();
  ASSERT_TRUE(original);

  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiOnlyPublication());
  EXPECT_EQ(pool.CurrentContentIdentity(), original);
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());

  auto reader = bridge.AcquireCurrentLease();
  ASSERT_TRUE(reader);
  ASSERT_TRUE(reader->IsValid());

  EXPECT_TRUE(renderSystem.CanReuseCurrentGuiOnlyPublication());
  ASSERT_EQ(pool.ReleaseUnconsumed(*reader),
            VulkanGuiTargetPoolStatus::ACQUIRED);

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(
      static_cast<KODI::UTILS::COLOR::Color>(0xff000000)));
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);

  // Change the participant mode before the submitted frame completes.
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));

  CompleteTimeline(state);
  ASSERT_EQ(bridge.Poll(), VulkanGuiConsumerStatus::RECORDED);

  static_cast<void>(bridge.ConsumeFullReconstructionRequest());
  static_cast<void>(renderSystem.ConsumeGuiReconstructionRequest());

  ASSERT_TRUE(pool.CurrentContentIdentity());
  EXPECT_FALSE(pool.HasQualifiedGuiOnlyContent());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());

  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiOnlyPublication());
  renderSystem.DetachRuntimeBundle();
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, G5A1ObservationDoesNotCrossRuntimeInstances)
{
  VulkanRuntimeBundle::NativeVideoAdmissionObservation admission;
  uint64_t previousOwner{};
  for (uint64_t generation : {1u, 2u})
  {
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state, generation);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;

    // A new, not-yet-active runtime must clear a caller's prior observation
    // even when progression returns before making any admission attempt.
    EXPECT_FALSE(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::RENDERER_BEGIN, 11820 + generation, &admission));
    EXPECT_EQ(admission.runtimeOwner, 0u);
    EXPECT_EQ(admission.runtimeGeneration, 0u);
    EXPECT_EQ(admission.diagnosticOpportunityIdentity, 0u);
    EXPECT_EQ(admission.admission.rejection, VulkanVideoAdmissionRejection::NONE);
    EXPECT_FALSE(admission.admission.source);
    EXPECT_FALSE(admission.admission.workTicket);

    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
    EXPECT_FALSE(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI,
        11830 + generation, &admission));
    EXPECT_EQ(admission.runtimeOwner, bundle.OwnerInstanceIdentity().value);
    EXPECT_NE(admission.runtimeOwner, previousOwner);
    EXPECT_EQ(admission.runtimeGeneration, bundle.Generation());
    EXPECT_EQ(admission.diagnosticOpportunityIdentity, 11830 + generation);
    EXPECT_EQ(admission.admission.rejection, VulkanVideoAdmissionRejection::NO_VIDEO_FRAME);
    previousOwner = admission.runtimeOwner;
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CompletedPendingSdrCoordinatorStartsNextExactGuiFrameOnSameOwnerOpportunity)
{
  TEST::NativeGraphState state;
  // The production SDR output pool uses three encoded targets. Keep A's publication alive while
  // admitting B without reducing the fixture to an artificial one-target backpressure case.
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 3);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 3U);
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  const auto firstGuiContent = bundle.GuiGraph()->Frame().ObserveCurrentContent();
  ASSERT_TRUE(firstGuiContent);
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  const auto firstFusedSignal = fused.PendingCompletionValue();
  ASSERT_NE(firstFusedSignal, 0U);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto firstSubmissionCount = fused.SubmissionCount();
  EXPECT_TRUE(fused.OwnsPendingGuiReadFor(*firstGuiContent));
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), 0U)
      << "GUI pixels are encoded by the fused output operation";

  // B's exact GUI content is prepared while A's fused output remains pending. The application
  // owner must reconcile A before it can take ownership of B's new content.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  CompleteTimeline(state);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);

  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1101));
  EXPECT_GT(fused.PendingCompletionValue(), firstFusedSignal)
      << "the same owner opportunity reconciles A and starts the already-ready exact B GUI output";
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(fused.HasOutputLease());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->guiContentIdentity,
            std::optional{*firstGuiContent});

  const auto nextGuiContent = bundle.GuiGraph()->Frame().ObserveCurrentContent();
  ASSERT_TRUE(nextGuiContent);
  EXPECT_NE(*nextGuiContent, *firstGuiContent);
  const auto secondFusedSignal = fused.PendingCompletionValue();
  EXPECT_GT(secondFusedSignal, firstFusedSignal)
      << "B receives a later, distinct fused completion token";
  EXPECT_TRUE(fused.OwnsPendingGuiReadFor(*nextGuiContent));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  EXPECT_EQ(state.fusedOutputDrawCalls, 2U)
      << "A and B each have one fused submission";
  EXPECT_EQ(fused.SubmissionCount(), firstSubmissionCount + 1);
  EXPECT_EQ(state.outputDrawCalls, 0U)
      << "the retired split output executor is not used";
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), 0U);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, PendingGuiTextureBecomesFreshSdrConsumerContent)
{
  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.guiGeometryApi = NativeGuiGeometryApi();
  recipe.guiTextureUploadApi = NativeGuiTextureUploadApi();
  recipe.guiDrawApi = NativeGuiDrawApi();
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  KODI::RENDERING::VULKAN::TEST::ScopedVulkanGuiTextureTestServices guiServices;
  NativeRuntimeGuiTexture texture{0x46};
  ASSERT_TRUE(SubmitFreshTexturedGuiFrame(bundle, state, texture));
  ASSERT_TRUE(bundle.GuiGraph()->Frame().MaterializationComplete());
  ASSERT_TRUE(bundle.GuiGraph()->Frame().HasCurrentContent());

  const auto input = GuiOnlyFrameInput(bundle);
  EXPECT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PendingGuiOnlyPqCoordinatorDoesNotStartAgainBeforeExactCompletion)
{
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto submittedWork = state.submissions.size();
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());
  const auto fusedCompletion = fused->CompletionToken();
  ASSERT_TRUE(fusedCompletion.IsValid());
  ASSERT_LT(state.completedValue, fusedCompletion.timelineValue);

  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1102));

  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.submissions.size(), submittedWork)
      << "a genuinely unresolved GPU dependency must not cause another Start or submission";
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused->CompletionToken(), fusedCompletion);
  EXPECT_TRUE(fused->HasOutputLease());
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, WorkProgressionNeverAttemptsFreshPresentation)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  result.bundle->ProgressNativeFrameWork();
  EXPECT_FALSE(result.bundle->OutputGraph()->Publication().Current());
  EXPECT_EQ(state.presents, 0u);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(*result.bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, PresentationOnlyProgressionDoesNotAdvanceAcceptedWork)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  const auto presentation = result.bundle->PresentCompletedNativeFrame();
  EXPECT_EQ(presentation.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.presents, 0u);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(*result.bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, NormalProgressClassifiesNoImageForCallbackRetry)
{
  TEST::NativeGraphState state;
  state.acquireResult = VK_NOT_READY;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  auto& bundle = *result.bundle;
  bool presentationAttempted{};
  for (unsigned int i = 0; i < 32 && !bundle.OutputGraph()->Publication().Current(); ++i)
  {
    const auto acquisitionsBefore = state.acquisitions;
    presentationAttempted =
        bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 903);
    if (bundle.OutputGraph()->Publication().Current())
    {
      EXPECT_FALSE(presentationAttempted);
      EXPECT_EQ(state.acquisitions, acquisitionsBefore)
          << "renderer progression must not acquire before target-qualified admission";
    }
  }
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(presentationAttempted);
  EXPECT_EQ(state.acquisitions, 0u);
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(state.presents, 0u);

  const auto noImage = bundle.PresentCompletedNativeFrame();
  EXPECT_EQ(noImage.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                WAITING_FOR_FRAME_CALLBACK);
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending())
      << "a no-image result must retain the publication without inventing a pending WSI image";
  EXPECT_EQ(state.presents, 0u);
}

TEST_F(VulkanNativeRuntimeBuilderTest, NormalProgressTreatsSuboptimalPresentationAsSubmitted)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.acquireResult = VK_SUBOPTIMAL_KHR;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  VulkanRuntimeBundle::VulkanNativeFrameProgressResult progress;
  for (unsigned int i = 0; i < 32 && state.presents == 0; ++i)
  {
    result.bundle->ProgressNativeFrameWork();
    progress = result.bundle->PresentCompletedNativeFrame();
  }
  EXPECT_EQ(progress.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.presents, 1u);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(*result.bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, NormalProgressReportsFailureForHardPresentationError)
{
  TEST::NativeGraphState state;
  state.acquireResult = VK_ERROR_OUT_OF_DATE_KHR;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  VulkanRuntimeBundle::VulkanNativeFrameProgressResult progress;
  for (unsigned int i = 0; i < 32 && state.acquisitions == 0; ++i)
  {
    result.bundle->ProgressNativeFrameWork();
    progress = result.bundle->PresentCompletedNativeFrame();
  }
  EXPECT_EQ(progress.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED);
  EXPECT_EQ(state.presents, 0u);
}

TEST_F(VulkanNativeRuntimeBuilderTest, PresentationInFlightRemainsOwnedUntilDrainReconcilesIt)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  state.autoComplete = false;
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(AdvanceToPendingPresentation(bundle, state, 0));
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  ASSERT_TRUE(bundle.ObserveOutstandingOwnership().output);
  ASSERT_TRUE(bundle.ObserveOutstandingOwnership().presentation);

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().output);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().presentation);
  EXPECT_EQ(state.presents, 1u);

  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.presents, 1u);
}

TEST_F(VulkanNativeRuntimeBuilderTest, OrdinaryPqAcquireCancellationRetainsExactPriorRelease)
{
  using Status = VulkanRuntimePqPresentationGraphStatus;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));
  auto* graph = bundle.PqPresentationGraph();
  ASSERT_NE(graph, nullptr);
  const auto* ready = graph->ReadyOutput();
  ASSERT_NE(ready, nullptr);
  ASSERT_TRUE(ready->IsValid());
  ASSERT_FALSE(ready->videoSourceIdentity);
  ASSERT_FALSE(ready->presentationOutputRetentionLease);
  ASSERT_EQ(graph->RetainedFirstCandidateVideoOutput(), nullptr);
  const auto outputHandle = ready->view.handle;

  // Establish the prior accepted WSI operation through the real lifecycle, as in the
  // executor-level control. This smaller fixture does not model PTA promotion.
  auto& target = bundle.WaylandTarget()->Target();
  auto& swapchain = *target.Swapchain();
  auto& lifecycle = *target.Lifecycle();
  auto& foundation = *bundle.Foundation();
  VulkanWaylandAcquiredImage prior;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, prior), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken priorCopy;
  ASSERT_EQ(foundation.Completion().IssueMarker(priorCopy), VulkanCompletionIssueStatus::SUCCESS);
  priorCopy.presentationGeneration = swapchain.Generation();
  ASSERT_EQ(lifecycle.MarkSubmitted(prior, priorCopy), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandPresentOperation priorPresent;
  ASSERT_EQ(lifecycle.Present(swapchain, foundation.Device().QueueAuthority(),
                              {foundation.Device().PresentFamily(), 0}, prior, priorPresent),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(priorPresent.identity.IsValid());
  ASSERT_TRUE(priorPresent.releaseFenceRequired);
  CompleteTimeline(state);
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, prior), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(swapchain.PollPresentRelease(priorPresent.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  ASSERT_EQ(state.presentFences.size(), 1U);
  const auto priorFence = state.presentFences.front().fence;

  // The fixture alternates its two image indices. Acquire and abandon the spare using
  // the real maintenance release path, leaving the original present fence pending.
  VulkanWaylandAcquiredImage spare;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 1, 0, spare), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_NE(spare.index, prior.index);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, spare), VulkanWaylandFrameStatus::SUCCESS);
  const auto releasesBefore = state.releasedSwapchainImages;
  ASSERT_EQ(graph->PresentCompletedOutput(), Status::WAITING_FOR_ACQUIRE);
  ASSERT_TRUE(graph->HasPendingAcquire());
  ASSERT_TRUE(graph->IsWaitingForPresentRelease());
  ASSERT_EQ(lifecycle.State(prior.index), VulkanWaylandImageState::ACQUIRED);
  ASSERT_FALSE(graph->CanRetireUnsubmittedFirstCandidateVideoOutput());
  const auto acquisitionsBefore = state.acquisitions;
  const auto submissionsBefore = state.submissions.size();
  ASSERT_EQ(state.presents, 1U);

  // A general acquire cancellation must not require a first-candidate seal.
  EXPECT_EQ(graph->CancelPendingAcquire(), Status::WAITING_FOR_ACQUIRE)
      << "ORDINARY_PQ_CANCEL_ADMISSION";
  EXPECT_TRUE(graph->HasOutstandingOwnership());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::COMPLETE);
  graph->ProgressAcceptedAcquireCancellation();
  EXPECT_EQ(state.releasedSwapchainImages, releasesBefore);
  EXPECT_EQ(lifecycle.State(prior.index), VulkanWaylandImageState::ACQUIRED);

  // Only the exact prior operation's release can return this acquired image and output.
  state.presentFenceStatusByFence.emplace_back(priorFence, VK_SUCCESS);
  lifecycle.ProgressAcceptedWsi(swapchain);
  graph->ProgressAcceptedAcquireCancellation();
  EXPECT_FALSE(graph->HasOutstandingOwnership()) << "ORDINARY_PQ_CANCEL_ADMISSION";
  EXPECT_FALSE(graph->HasPendingAcquire());
  EXPECT_FALSE(graph->IsPending());
  EXPECT_EQ(lifecycle.State(prior.index), VulkanWaylandImageState::FREE);
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::FREE);
  graph->ProgressAcceptedAcquireCancellation();
  EXPECT_EQ(state.releasedSwapchainImages, releasesBefore + 1U);
  EXPECT_EQ(state.acquisitions, acquisitionsBefore);
  EXPECT_EQ(state.submissions.size(), submissionsBefore);
  EXPECT_EQ(state.presents, 1U);
}

TEST_F(VulkanNativeRuntimeBuilderTest, QuiescingOrdinaryPqNoImageRetryNeverIssuesPresentation)
{
  using Status = VulkanRuntimePqPresentationGraphStatus;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.acquireResult = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(ProgressPqUntilPublished(bundle));
  auto* graph = bundle.PqPresentationGraph();
  ASSERT_NE(graph, nullptr);
  ASSERT_EQ(graph->PresentCompletedOutput(), Status::NO_IMAGE_AVAILABLE);
  ASSERT_TRUE(graph->HasOutstandingOwnership());
  ASSERT_FALSE(graph->HasPendingAcquire());
  ASSERT_EQ(graph->RetainedFirstCandidateVideoOutput(), nullptr);
  const auto acquisitionsBefore = state.acquisitions;
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(graph->HasOutstandingOwnership()) << "ORDINARY_PQ_NO_IMAGE_CANCEL";
  state.acquireResult = VK_SUCCESS;
  static_cast<void>(bundle.ProgressQuiesce());
  EXPECT_EQ(state.acquisitions, acquisitionsBefore) << "ORDINARY_PQ_NO_IMAGE_CANCEL";
  EXPECT_EQ(state.presents, 0U);
  EXPECT_FALSE(graph->HasOutstandingOwnership());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ShutdownSeparatesPresentationCopyCompletionFromExactWsiRelease)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.autoComplete = false;
  state.presentFenceStatus = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  for (unsigned int i = 0; i < 32 && state.presents == 0; ++i)
  {
    CompleteTimeline(state);
    bundle.ProgressNativeFrameWork();
    static_cast<void>(bundle.PresentCompletedNativeFrame());
  }
  ASSERT_EQ(state.presents, 1U);
  ASSERT_TRUE(bundle.PqPresentationGraph()->HasSubmittedPresentationWork());
  const auto* const copyToken = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
  ASSERT_NE(copyToken, nullptr);
  const auto exactToken = *copyToken;
  ASSERT_TRUE(exactToken.IsValid());
  ASSERT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_TRUE(bundle.PqPresentationGraph()->HasSubmittedPresentationWork());
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(state.presentFenceWaits, 0U)
      << "shutdown must not wait for WSI release while the exact copy command is incomplete";

  state.completedValue = std::max(state.completedValue, exactToken.timelineValue);
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_FALSE(bundle.PqPresentationGraph()->HasSubmittedPresentationWork())
      << "DRAIN reconciles the accepted copy before GUI materialization can return";
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership())
      << "GPU copy completion does not release the presentation engine's image consumer";
  EXPECT_EQ(state.presentFenceWaits, 0U)
      << "ordinary quiescence polls the exact fence without blocking";

  state.presentFenceStatus = VK_SUCCESS;
  EXPECT_EQ(bundle.WaitForFinalShutdownPresentationRelease(),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(state.presentFenceWaits, 1U);
  EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(bundle.WaylandTarget()->Target().Lifecycle()->State(0),
            VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_NE(bundle.WaylandTarget()->Target().Lifecycle()->State(0),
            VulkanWaylandImageState::FREE)
      << "terminal WSI release is not ordinary image reacquisition/reuse";
  EXPECT_EQ(bundle.WaitForFinalShutdownPresentationRelease(),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(state.presentFenceWaits, 1U)
      << "the exact present operation terminalizes once";

  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.IsQuiescent());
  EXPECT_EQ(state.presents, 1U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     DrainKeepsPresentedFusedOutputUntilItsExactWsiOwnerCompletes)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());
  auto* const coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  auto& publication = bundle.OutputGraph()->Publication();
  auto& fused = bundle.OutputGraph()->FusedExecutor();

  // Produce and publish A through the fused owner path. The one-slot output is then
  // retained by its real presentation reader while a newer GUI snapshot becomes current.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1801));
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto outputCompletion = fused.CompletionToken();
  ASSERT_TRUE(outputCompletion.IsValid());
  ASSERT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  ASSERT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  ASSERT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  state.completedValue = outputCompletion.timelineValue;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1802),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(publication.Current());
  const auto handleA = publication.Current()->view.handle;
  ASSERT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 1u);
  ASSERT_EQ(fused.SubmissionCount(), 1U);
  ASSERT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(state.outputDrawCalls, 0U)
      << "the retired physical composition/output stages are not part of this transaction";

  // A newer GUI snapshot can exist while the single output target is still owned by A, but
  // it cannot start a second fused output transaction until A's publication is retired.
  auto& guiFrame = bundle.GuiGraph()->Frame();
  const auto guiA = guiFrame.ObserveCurrentContent();
  ASSERT_TRUE(guiA);
  ASSERT_EQ(guiFrame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(guiFrame.RecordClear(0xff204060), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(guiFrame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  CompleteTimeline(state);
  ASSERT_EQ(guiFrame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto guiB = guiFrame.ObserveCurrentContent();
  ASSERT_TRUE(guiB);
  ASSERT_NE(*guiB, *guiA);
  const auto submissionsBeforeBlockedB = fused.SubmissionCount();
  const auto fusedDrawsBeforeBlockedB = state.fusedOutputDrawCalls;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1803));
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
      << "with one output image retained by A, B has not become an accepted fused transaction";
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeBlockedB);
  EXPECT_EQ(state.fusedOutputDrawCalls, fusedDrawsBeforeBlockedB);
  EXPECT_EQ(publication.Current()->view.handle, handleA);
  EXPECT_EQ(publication.ReaderCount(), 0U);

  // Retain A in the actual presentation path after B has been shown unable to acquire the
  // one-slot output. The deferred copy and native WSI ownership are distinct from composition.
  const auto presentation = PresentCurrentOutput(bundle);
  EXPECT_EQ(presentation.result, VulkanSdrWaylandPresentationResult::PRESENTED);
  ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(publication.ReaderCount(), 1U);
  ASSERT_EQ(publication.Current()->view.handle, handleA);

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeBlockedB);
  EXPECT_EQ(state.fusedOutputDrawCalls, fusedDrawsBeforeBlockedB);
  EXPECT_EQ(state.presents, 1U);

  const bool drained = DrainBundle(bundle, state);
  const auto remaining = bundle.ObserveOutstandingOwnership();
  EXPECT_FALSE(drained)
      << "coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State())
      << " gui=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
      << " outputPublished=" << bundle.OutputGraph()->Publication().Current().has_value()
      << " presentationPending=" << bundle.PresentationGraph()->Coordinator().IsPending()
      << " ownership(gui/composition/output/presentation/video)=" << remaining.gui << '/'
      << remaining.composition << '/' << remaining.output << '/' << remaining.presentation << '/'
      << remaining.video << " signals=" << state.lastTimelineSignalValue
      << " completed=" << state.completedValue;
  EXPECT_TRUE(remaining.gui)
      << "the current GUI snapshot remains a separate owner until final shutdown retirement";
  EXPECT_FALSE(remaining.composition);
  EXPECT_EQ(publication.ReaderCount(), 0U)
      << "DRAIN reconciles the completed copy and releases its publication reader";
  EXPECT_TRUE(remaining.presentation)
      << "the exact already-presented A image remains owned until its WSI release authority";
  EXPECT_FALSE(remaining.video);
  EXPECT_EQ(state.fusedOutputDrawCalls, fusedDrawsBeforeBlockedB);
  EXPECT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(state.presents, 1u)
      << "the pre-quiescence presentation remains accepted; DRAIN must not execute or present B";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     DependentPqReadWaitsForExactCompositionSubmissionAndRetainsTargetUntilCompletion)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.CompositionGraph(), nullptr);
  ASSERT_NE(bundle.Foundation(), nullptr);
  ASSERT_TRUE(CommitAndActivatePreparedPqRuntime(bundle));

  VideoGraphAttachState attachState;
  struct ScopedVideoAttachStateReset
  {
    VideoGraphAttachState* previous{g_videoGraphAttachState};
    ~ScopedVideoAttachStateReset() { g_videoGraphAttachState = previous; }
  } attachStateReset;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);

  const VideoPictureIdentity source{9, 41, 3};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, source.sequence};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, source.sequence};
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = 7;
  ticket.runtimeOwnerIdentity = bundle.OwnerInstanceIdentity().value;
  ticket.runtimeGeneration = bundle.Generation();
  ticket.executionContextGeneration =
      bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());

  const KODI::VIDEO::GuiCompositionColorDomain hdrWorkingDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, source.sequence, 0, hdrWorkingDomain,
      KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
      KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
  auto frame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(frame.IsValid());
  ASSERT_EQ(frame.workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frame));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  auto& videoPublication =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
          *bundle.VideoGraph()).Publication();
  const auto* exact = videoPublication.FindExact(source);
  ASSERT_NE(exact, nullptr);
  ASSERT_EQ(exact->workTicket, std::optional{ticket});
  const auto producerCompletion = exact->producerCompletion.timelineValue;
  ASSERT_GT(producerCompletion, 0U);

  // The fused PQ command samples the exact source image and encodes directly to its own output.
  // Its completion token therefore owns the source read; there is no intermediate composition
  // target or separately submitted PQ read command in this production route.
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true));
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());
  EXPECT_FALSE(fused->HasVideoLease())
      << "the exact source read has transferred to the producer's completion-owned record";
  ASSERT_TRUE(videoPublication.HasOutstandingReadOwnership());
  ASSERT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());
  const auto completion = fused->CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  EXPECT_GT(completion.timelineValue, producerCompletion);
  EXPECT_EQ(bundle.FrameCoordinator()->InputVideoSourceForDiagnostics(),
            std::optional{source});
  EXPECT_EQ(bundle.FrameCoordinator()->InputVideoWorkTicketForDiagnostics(),
            std::optional{ticket});

  // Completing only the producer marker cannot release a later fused read. Owner reconciliation
  // must retain the exact source and encoded-output ownership until the fused token completes.
  state.completedValue = producerCompletion;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 2041));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused->CompletionToken(), completion);
  EXPECT_TRUE(fused->HasOutputLease());
  EXPECT_TRUE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());

  state.completedValue = completion.timelineValue;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 2042));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_FALSE(bundle.VideoGraph()->HasOutstandingOwnership());
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused->HasOutputLease());
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.PqOutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{source});
  EXPECT_EQ(bundle.PqOutputGraph()->Publication().Current()->workTicket,
            std::optional{ticket});
  EXPECT_EQ(bundle.PqOutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(state.presents, 0U)
      << "GPU source-read completion does not create native presentation authority";

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
  ASSERT_TRUE(bundle.DetachVideoGraph())
      << "ordinary owner completion releases the source read before detach";
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
}

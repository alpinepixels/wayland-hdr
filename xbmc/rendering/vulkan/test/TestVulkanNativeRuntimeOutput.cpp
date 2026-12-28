#include "VulkanNativeRuntimeTestSupport.h"
#include "rendering/vulkan/VulkanPqPresentationRpuFeedbackJoin.h"
#include <utility>
#include <optional>
#include <cstdio>
#include <thread>
#include <latch>
#include <mutex>

extern "C"
{
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
}

namespace
{
std::vector<uint8_t> MakeHdr10PlusT35Payload(uint8_t applicationVersion)
{
  AVDynamicHDRPlus metadata{};
  metadata.application_version = applicationVersion;
  metadata.num_windows = 1;
  metadata.targeted_system_display_maximum_luminance = {1000, 1};
  for (AVRational& maxScl : metadata.params[0].maxscl)
    maxScl = {1, 10};
  metadata.params[0].average_maxrgb = {1, 20};
  metadata.params[0].fraction_bright_pixels = {0, 1};

  uint8_t* serialized{};
  size_t size{};
  if (av_dynamic_hdr_plus_to_t35(&metadata, &serialized, &size) != 0 || !serialized || size == 0)
  {
    av_free(serialized);
    return {};
  }

  std::vector<uint8_t> payload(serialized, serialized + size);
  av_free(serialized);
  return payload;
}
} // namespace

// Value-only output contract: a render-input witness is not presentation proof.
TEST(VulkanPqOutputEvidenceTest, UnknownEvidenceIsAllowedWithoutAFrame)
{
  VulkanPqOutputRequest request;
  EXPECT_TRUE(request.HasConsistentVideoEvidence());
  VulkanCompletedPqOutput output;
  EXPECT_TRUE(output.HasConsistentVideoEvidence());
}

TEST(VulkanPqOutputEvidenceTest, BothKnownEvidenceValuesRequireVideoAuthority)
{
  VulkanPqOutputRequest request;
  VulkanCompletedPqOutput output;
  for (bool value : {false, true})
  {
    request.qualifiedRpuRenderInputAttached = value;
    output.qualifiedRpuRenderInputAttached = value;
    EXPECT_FALSE(request.HasConsistentVideoEvidence());
    EXPECT_FALSE(output.HasConsistentVideoEvidence());
  }
  request.qualifiedRpuRenderInputAttached.reset();
  output.qualifiedRpuRenderInputAttached.reset();
  EXPECT_TRUE(request.HasConsistentVideoEvidence());
  EXPECT_TRUE(output.HasConsistentVideoEvidence());
}

TEST(VulkanPqOutputEvidenceTest, InvalidPublicationIdentityCannotBeJoined)
{
  VulkanPqOutputRequest request;
  request.videoPublicationKey.emplace();
  EXPECT_FALSE(request.HasConsistentVideoEvidence());
  VulkanCompletedPqOutput output;
  output.videoPublicationKey.emplace();
  EXPECT_FALSE(output.HasConsistentVideoEvidence());
}

// E2: fail closed until the existing compositor feedback and permit join succeeds.
TEST(VulkanPqPresentationRpuEvidenceTest, UnknownOrRejectedPresentationCannotQualifyEvidence)
{
  VulkanPqPresentationRpuEvidence evidence;
  EXPECT_FALSE(evidence.IsValid());
  EXPECT_FALSE(evidence.ResolvePresented(1, {}, 1, true, true).has_value());
  VulkanCompletedPqOutput output;
  EXPECT_FALSE(MakeVulkanPqPresentationRpuEvidence(output, 7).has_value());
}

TEST(VulkanPqPresentationRpuEvidenceTest, FeedbackIsNotAFrameIdentity)
{
  VulkanPqPresentationRpuEvidence evidence;
  evidence.feedbackId = 7;
  evidence.outputPublicationGeneration = 13;
  // A feedback ID and publication generation cannot substitute for exact output authority.
  EXPECT_FALSE(evidence.ResolvePresented(7, {}, 13, true, true).has_value());
  EXPECT_FALSE(evidence.ResolvePresented(8, {}, 13, true, true).has_value());
  EXPECT_FALSE(evidence.ResolvePresented(7, {}, 13, false, true).has_value());
  EXPECT_FALSE(evidence.ResolvePresented(7, {}, 13, true, false).has_value());
}

// E2b is fail-closed at the callback boundary. These tests check rejection
// without manufacturing a valid PQ output or bypassing permit authority.
TEST(VulkanPqPresentationRpuFeedbackJoinTest, RejectsUnqualifiedSubmission)
{
  VulkanPqPresentationRpuFeedbackJoin join;
  VulkanPqPresentationRpuEvidence witness;
  EXPECT_FALSE(join.RecordSubmitted(witness, 1));
  EXPECT_FALSE(join.RecordSubmitted(witness, 0));
  EXPECT_EQ(join.PendingCount(), 0u);
  EXPECT_FALSE(join.Consume(1, 1, true, true));
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, UnrelatedFeedbackCannotCreateObservation)
{
  VulkanPqPresentationRpuFeedbackJoin join;
  EXPECT_FALSE(join.Consume(777, 1, true, true));
  EXPECT_FALSE(join.Consume(777, 0, false, false));
  join.Reset();
  EXPECT_EQ(join.PendingCount(), 0u);
}

// E4: Exercise the successful correlation path with a complete authority-bearing
// value record, as well as duplicate, stale and terminal feedback. No GPU involved.
namespace
{
VulkanPqPresentationRpuEvidence E4ValidRpuEvidence(std::optional<bool> witness = true)
{
  using namespace KODI::VIDEO;
  VulkanPqPresentationRpuEvidence evidence;
  evidence.feedbackId = 711;
  evidence.executionContext = {
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{13}, 7};
  evidence.outputHandle = {1, 0, 1, 1, 1, evidence.executionContext};
  evidence.outputPublicationGeneration = 9;
  evidence.candidate = OutputOwnerInstanceIdentity{31};
  evidence.runtimeGeneration = 1;
  evidence.source = {7, 44, 2};
  evidence.workTicket.identity = {1, 1};
  evidence.workTicket.source = evidence.source;
  evidence.workTicket.handle = {1, 1};
  evidence.workTicket.timelineGeneration = evidence.source.timelineGeneration;
  evidence.workTicket.schedulerLifecycleGeneration = 1;
  evidence.workTicket.rendererLifecycleGeneration = 1;
  evidence.workTicket.rendererExecutionGeneration = 1;
  evidence.workTicket.runtimeOwnerIdentity = 1;
  evidence.workTicket.runtimeGeneration = 1;
  evidence.workTicket.executionContextGeneration = evidence.executionContext.contextGeneration;
  evidence.workTicket.presentationTargetGeneration = 1;
  evidence.workTicket.presentationTargetIdentity = {
      {1}, {1},
      {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
       OutputColorTransfer::PQ, OutputColorRange::FULL, OutputEncoding::PQ_BT2020},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  evidence.workTicket.outputPolicyAuthorityIdentity = 1;
  evidence.workTicket.outputPolicyGeneration = 1;
  evidence.workTicket.rendererPolicyGeneration = 1;
  evidence.workTicket.displayPolicyGeneration = 1;
  evidence.workTicket.settingsPolicyGeneration = 1;
  evidence.qualifiedRpuRenderInputAttached = witness;
  return evidence;
}
} // namespace

TEST(VulkanPqPresentationRpuFeedbackJoinTest, E4AcceptedFeedbackPreservesTriStateEvidence)
{
  for (const auto witness : {std::optional<bool>{true}, std::optional<bool>{false},
                             std::optional<bool>{}})
  {
    VulkanPqPresentationRpuFeedbackJoin join;
    const auto evidence = E4ValidRpuEvidence(witness);
    ASSERT_TRUE(evidence.IsValid());
    ASSERT_TRUE(join.RecordSubmitted(evidence, 81));
    const auto presented = join.Consume(evidence.feedbackId, 81, true, true);
    ASSERT_TRUE(presented);
    EXPECT_EQ(presented->evidence.qualifiedRpuRenderInputAttached, witness);
    EXPECT_EQ(presented->evidence.workTicket, evidence.workTicket);
    EXPECT_EQ(presented->evidence.outputHandle, evidence.outputHandle);
    EXPECT_EQ(join.PendingCount(), 0u);
    EXPECT_FALSE(join.Consume(evidence.feedbackId, 81, true, true));
  }
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, E4WrongSurfaceConsumesTerminalFeedbackWithoutPromotion)
{
  VulkanPqPresentationRpuFeedbackJoin join;
  const auto evidence = E4ValidRpuEvidence();
  ASSERT_TRUE(evidence.IsValid());
  ASSERT_TRUE(join.RecordSubmitted(evidence, 81));
  EXPECT_FALSE(join.Consume(evidence.feedbackId, 82, true, true));
  EXPECT_EQ(join.PendingCount(), 0u);
  EXPECT_FALSE(join.Consume(evidence.feedbackId, 81, true, true));
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, E4RejectedPermitAndDiscardCannotPromote)
{
  for (bool permit : {false, true})
  {
    VulkanPqPresentationRpuFeedbackJoin join;
    const auto evidence = E4ValidRpuEvidence();
    ASSERT_TRUE(join.RecordSubmitted(evidence, 81));
    EXPECT_FALSE(join.Consume(evidence.feedbackId, 81, permit, false));
    EXPECT_EQ(join.PendingCount(), 0u);
  }
  VulkanPqPresentationRpuFeedbackJoin join;
  const auto evidence = E4ValidRpuEvidence();
  ASSERT_TRUE(join.RecordSubmitted(evidence, 81));
  EXPECT_FALSE(join.Consume(evidence.feedbackId, 81, false, true));
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, E4DuplicateSubmissionAndResetInvalidatePending)
{
  VulkanPqPresentationRpuFeedbackJoin join;
  const auto evidence = E4ValidRpuEvidence();
  ASSERT_TRUE(join.RecordSubmitted(evidence, 81));
  EXPECT_FALSE(join.RecordSubmitted(evidence, 81));
  EXPECT_EQ(join.PendingCount(), 1u);
  join.Reset();
  EXPECT_EQ(join.PendingCount(), 0u);
  EXPECT_FALSE(join.Consume(evidence.feedbackId, 81, true, true));
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, E4MismatchedOutputCannotResolve)
{
  const auto evidence = E4ValidRpuEvidence();
  ASSERT_TRUE(evidence.IsValid());
  auto wrongOutput = evidence.outputHandle;
  ++wrongOutput.imageGeneration;
  EXPECT_FALSE(evidence.ResolvePresented(evidence.feedbackId, wrongOutput,
                                        evidence.outputPublicationGeneration, true, true));
  EXPECT_FALSE(evidence.ResolvePresented(evidence.feedbackId, evidence.outputHandle,
                                        evidence.outputPublicationGeneration + 1, true, true));
  EXPECT_FALSE(evidence.ResolvePresented(evidence.feedbackId + 1, evidence.outputHandle,
                                        evidence.outputPublicationGeneration, true, true));
}

namespace
{
std::optional<VulkanPqPresentationRpuEvidence> F15DirectRpuEvidence(std::optional<bool> witness)
{
  using namespace KODI::VIDEO;
  const auto base = E4ValidRpuEvidence(witness);
  const auto& ticket = base.workTicket;
  VideoPresentationOutputIdentity output{};
  output.workTicketIdentity = ticket.identity;
  output.source = ticket.source;
  output.targetGeneration = ticket.presentationTargetGeneration;
  output.imageGeneration = 8;
  output.executionContextGeneration = ticket.executionContextGeneration;
  output.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
  output.runtimeGeneration = ticket.runtimeGeneration;
  output.completionTimelineValue = 3;
  output.outputTransformGeneration = 4;
  output.directOutput = VideoPresentationDirectOutputIdentity{
      ticket.presentationTargetIdentity.surface.generation, 2, 0, 8, 9};
  return MakeVulkanPqDirectPresentationRpuEvidence(ticket, output, base.executionContext,
                                                   base.feedbackId, witness);
}
} // namespace

TEST(VulkanPqPresentationRpuFeedbackJoinTest, F15DirectAcceptedFeedbackPreservesTriState)
{
  for (const auto witness : {std::optional<bool>{true}, std::optional<bool>{false},
                             std::optional<bool>{}})
  {
    VulkanPqPresentationRpuFeedbackJoin join;
    const auto evidence = F15DirectRpuEvidence(witness);
    ASSERT_TRUE(evidence && evidence->directOutput);
    const auto surface = evidence->directOutput->directOutput->surfaceGeneration;
    EXPECT_FALSE(evidence->outputHandle.IsValid());
    EXPECT_EQ(evidence->outputPublicationGeneration, 0U);
    ASSERT_TRUE(join.RecordSubmitted(*evidence, surface));
    EXPECT_FALSE(join.RecordSubmitted(*evidence, surface));
    const auto presented = join.Consume(evidence->feedbackId, surface, true, true);
    ASSERT_TRUE(presented);
    EXPECT_EQ(presented->evidence.directOutput, evidence->directOutput);
    EXPECT_EQ(presented->evidence.qualifiedRpuRenderInputAttached, witness);
    EXPECT_FALSE(join.Consume(evidence->feedbackId, surface, true, true));
  }
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, F15DirectRejectsForeignAcquireAndPoolIdentity)
{
  const auto evidence = F15DirectRpuEvidence(true);
  ASSERT_TRUE(evidence && evidence->directOutput);
  auto foreign = *evidence->directOutput;
  ++foreign.directOutput->acquireSerial;
  EXPECT_FALSE(evidence->ResolveDirectPresented(evidence->feedbackId, foreign, true, true));
  EXPECT_FALSE(evidence->ResolvePresented(evidence->feedbackId, {}, 0, true, true));
  auto mixed = *evidence;
  mixed.outputHandle = E4ValidRpuEvidence().outputHandle;
  EXPECT_FALSE(mixed.IsValid());
  auto wrongTicket = evidence->workTicket;
  ++wrongTicket.runtimeOwnerIdentity;
  EXPECT_FALSE(MakeVulkanPqDirectPresentationRpuEvidence(wrongTicket, *evidence->directOutput,
      evidence->executionContext, evidence->feedbackId, true));
}

TEST(VulkanPqPresentationRpuFeedbackJoinTest, F15DirectRequiresSurfacePermitAndPresentedOutcome)
{
  const auto evidence = F15DirectRpuEvidence(true);
  ASSERT_TRUE(evidence && evidence->directOutput);
  const auto surface = evidence->directOutput->directOutput->surfaceGeneration;
  VulkanPqPresentationRpuFeedbackJoin join;
  EXPECT_FALSE(join.RecordSubmitted(*evidence, surface + 1));
  ASSERT_TRUE(join.RecordSubmitted(*evidence, surface));
  EXPECT_FALSE(join.Consume(evidence->feedbackId, surface + 1, true, true));
  EXPECT_FALSE(join.Consume(evidence->feedbackId, surface, true, true));
  ASSERT_TRUE(join.RecordSubmitted(*evidence, surface));
  EXPECT_FALSE(join.Consume(evidence->feedbackId, surface, false, true));
  ASSERT_TRUE(join.RecordSubmitted(*evidence, surface));
  EXPECT_FALSE(join.Consume(evidence->feedbackId, surface, true, false));
  EXPECT_EQ(join.PendingCount(), 0U);
}

TEST_F(VulkanNativeRuntimeBuilderTest, RecipeCorrelationIsPublishedOnTheExactCandidate)
{
  constexpr KODI::VIDEO::OutputTransitionCorrelation correlation{{73}, 19};
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputTransitionCorrelation = correlation;
  TEST::NativeGraphState state;

  const auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);

  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->OutputTransitionProvenance());
  EXPECT_EQ(*result.bundle->OutputTransitionProvenance(), correlation);
  EXPECT_EQ(result.bundle->State(), VulkanRuntimeState::PREPARING);
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  EXPECT_EQ(result.bundle->State(), VulkanRuntimeState::READY);
}

TEST_F(VulkanNativeRuntimeBuilderTest, CompositionAndGuiGraphsAcceptProductionExtents)
{
  constexpr VkExtent2D extents[]{{2259, 1271}, {3840, 2160}, {3840, 2161}};
  for (uint64_t i = 0; i < std::size(extents); ++i)
  {
    SCOPED_TRACE(testing::Message() << extents[i].width << "x" << extents[i].height);
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state, i + 1, std::nullopt, extents[i]);
    ASSERT_TRUE(result.Succeeded()) << "builder status=" << static_cast<int>(result.status);
    ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
    const auto preparation = result.bundle->CompositionGraph()->ObserveLogicalPreparation();
    ASSERT_TRUE(preparation);
    EXPECT_EQ(preparation->extent.width, extents[i].width);
    EXPECT_EQ(preparation->extent.height, extents[i].height);
    EXPECT_TRUE(preparation->executionContext.IsValid());
    EXPECT_TRUE(preparation->workingDomain.IsValid());
    EXPECT_TRUE(preparation->IsValid());
    ASSERT_TRUE(result.bundle->BeginQuiesce());
    ASSERT_TRUE(result.bundle->IsQuiescent());
    ASSERT_TRUE(result.bundle->BeginRetire());
    ASSERT_TRUE(result.bundle->FinishRetire());
    result.bundle.reset();
    EXPECT_EQ(state.draw.imageCreate, state.draw.imageDestroy);
    EXPECT_EQ(state.draw.viewCreate, state.draw.viewDestroy);
    EXPECT_EQ(state.draw.memoryAllocate, state.draw.memoryFree);
    EXPECT_EQ(state.draw.pipelineCreate, state.draw.pipelineDestroy);
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CompositionTargetPreparationIsCpuOnlyAndFreshTargetRetiresWithoutSubmission)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS);
  ASSERT_NE(result.bundle, nullptr);
  ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
  const auto preparation = result.bundle->CompositionGraph()->ObserveLogicalPreparation();
  ASSERT_TRUE(preparation);
  EXPECT_TRUE(preparation->IsValid());
  EXPECT_EQ(state.lastTimelineSignalValue, 0U);
  EXPECT_EQ(state.waitCalls, 0U);
  auto* foundation = result.bundle->Foundation();
  ASSERT_NE(foundation, nullptr);
  EXPECT_EQ(foundation->Commands().FreeSlots(), foundation->Commands().Capacity());

  result.bundle.reset();
  EXPECT_EQ(state.draw.imageDestroy, state.draw.imageCreate);
  EXPECT_EQ(state.draw.viewDestroy, state.draw.viewCreate);
  EXPECT_EQ(state.draw.memoryFree, state.draw.memoryAllocate);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     SameDomainReplacementUsesExactSwapchainLineageAcrossGenerations2To4)
{
  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();

  auto generation2 = TEST::BuildGuiOnlyRuntime(state, 2, recipe);
  ASSERT_TRUE(generation2.Succeeded());
  ASSERT_EQ(generation2.bundle->RealizationKey()->drawable.value, 2U);
  ASSERT_TRUE(generation2.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(generation2.bundle->Activate());
  const auto execution = generation2.bundle->Foundation()->Device().ExecutionContext();
  const auto foundationDomain = generation2.bundle->FoundationDomain();
  const auto surfaceDomain = generation2.bundle->WaylandTarget()->SurfaceDomain();
  const auto swapchain2 =
      generation2.bundle->WaylandTarget()->Target().Swapchain()->Swapchain();
  ASSERT_NE(swapchain2, VK_NULL_HANDLE);
  ASSERT_TRUE(generation2.bundle->BeginQuiesce());
  ASSERT_TRUE(generation2.bundle->IsQuiescent());

  auto generation3 = TEST::BuildGuiOnlyRuntime(state, 3, recipe, {64, 36},
                                               generation2.bundle.get());
  ASSERT_TRUE(generation3.Succeeded());
  ASSERT_EQ(generation3.bundle->RealizationKey()->drawable.value, 3U);
  ASSERT_EQ(generation3.bundle->FoundationDomain(), foundationDomain);
  ASSERT_EQ(generation3.bundle->WaylandTarget()->SurfaceDomain(), surfaceDomain);
  ASSERT_EQ(generation3.bundle->Foundation()->Device().ExecutionContext(), execution);
  ASSERT_TRUE(generation3.bundle->CommitPresentation(generation2.bundle.get()).Succeeded());
  const auto swapchain3 =
      generation3.bundle->WaylandTarget()->Target().Swapchain()->Swapchain();
  ASSERT_NE(swapchain3, VK_NULL_HANDLE);
  ASSERT_NE(swapchain3, swapchain2);
  ASSERT_TRUE(generation2.bundle->BeginRetire());
  ASSERT_TRUE(generation2.bundle->FinishRetire());
  ASSERT_TRUE(generation3.bundle->Activate());
  ASSERT_TRUE(generation3.bundle->BeginQuiesce());
  ASSERT_TRUE(generation3.bundle->IsQuiescent());

  auto generation4 = TEST::BuildGuiOnlyRuntime(state, 4, recipe, {64, 36},
                                               generation3.bundle.get());
  ASSERT_TRUE(generation4.Succeeded());
  ASSERT_EQ(generation4.bundle->RealizationKey()->drawable.value, 4U);
  ASSERT_EQ(generation4.bundle->FoundationDomain(), foundationDomain);
  ASSERT_EQ(generation4.bundle->WaylandTarget()->SurfaceDomain(), surfaceDomain);
  ASSERT_EQ(generation4.bundle->Foundation()->Device().ExecutionContext(), execution);
  ASSERT_TRUE(generation4.bundle->CommitPresentation(generation3.bundle.get()).Succeeded());
  const auto swapchain4 =
      generation4.bundle->WaylandTarget()->Target().Swapchain()->Swapchain();
  ASSERT_NE(swapchain4, VK_NULL_HANDLE);
  ASSERT_NE(swapchain4, swapchain2);
  ASSERT_NE(swapchain4, swapchain3);
  ASSERT_TRUE(generation3.bundle->BeginRetire());
  ASSERT_TRUE(generation3.bundle->FinishRetire());

  EXPECT_EQ(state.instanceCreates, 1U);
  EXPECT_EQ(state.deviceCreates, 1U);
  EXPECT_EQ(state.surfaceCreates, 1U);
  ASSERT_EQ(state.createdSwapchains.size(), 3U);
  ASSERT_EQ(state.oldSwapchains.size(), 3U);
  EXPECT_EQ(state.createdSwapchains[0], swapchain2);
  EXPECT_EQ(state.createdSwapchains[1], swapchain3);
  EXPECT_EQ(state.createdSwapchains[2], swapchain4);
  EXPECT_EQ(state.oldSwapchains[0], VK_NULL_HANDLE);
  EXPECT_EQ(state.oldSwapchains[1], swapchain2);
  EXPECT_EQ(state.oldSwapchains[2], swapchain3);
  EXPECT_EQ(generation4.bundle->Foundation()->Device().ExecutionContext(), execution);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     RetiredRuntimeQuiescenceStaysLatchedAcrossSuccessorFoundationWork)
{
  TEST::NativeGraphState state;
  const auto recipe = TEST::GuiOnlyRecipe();
  auto runtimeA = TEST::BuildGuiOnlyRuntime(state, 2, recipe);
  ASSERT_TRUE(runtimeA.Succeeded());
  ASSERT_TRUE(runtimeA.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtimeA.bundle->Activate());
  auto foundationDomain = runtimeA.bundle->FoundationDomain();
  ASSERT_TRUE(foundationDomain);

  ASSERT_TRUE(runtimeA.bundle->BeginQuiesce());
  ASSERT_TRUE(runtimeA.bundle->IsLocallyQuiescent());
  ASSERT_TRUE(runtimeA.bundle->IsQuiescent());

  auto runtimeB = TEST::BuildGuiOnlyRuntime(state, 3, recipe, {64, 36}, runtimeA.bundle.get());
  ASSERT_TRUE(runtimeB.Succeeded());
  ASSERT_EQ(runtimeB.bundle->FoundationDomain(), foundationDomain);
  ASSERT_TRUE(runtimeB.bundle->CommitPresentation(runtimeA.bundle.get()).Succeeded());
  ASSERT_TRUE(runtimeB.bundle->Activate());

  state.autoComplete = false;
  VulkanCommandRecording successorWork;
  const auto execution = foundationDomain->Device().ExecutionContext();
  ASSERT_EQ(foundationDomain->Commands().Begin(successorWork, execution),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(foundationDomain->Commands().End(successorWork, execution),
            VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(foundationDomain->Commands().Submit(successorWork, execution,
                                                foundationDomain->Completion(), token),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(foundationDomain->Commands().Poll(successorWork, execution),
            VulkanCommandPollStatus::PENDING);

  EXPECT_TRUE(runtimeA.bundle->IsLocallyQuiescent());
  EXPECT_FALSE(runtimeA.bundle->IsQuiescent());
  EXPECT_FALSE(foundationDomain->IsQuiescent());
  EXPECT_FALSE(foundationDomain->Commands().IsQuiescent());

  ASSERT_TRUE(runtimeA.bundle->BeginRetire());
  ASSERT_TRUE(runtimeA.bundle->FinishRetire());
  runtimeA.bundle.reset();

  EXPECT_TRUE(runtimeB.bundle->IsActive());
  EXPECT_EQ(runtimeB.bundle->FoundationDomain(), foundationDomain);
  EXPECT_FALSE(foundationDomain->IsQuiescent())
      << "retiring runtime A must not make the shared Foundation destroyable";
  EXPECT_FALSE(foundationDomain->Commands().IsQuiescent());

  state.completedValue = token.timelineValue;
  EXPECT_EQ(foundationDomain->Commands().Poll(successorWork, execution),
            VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(foundationDomain->IsQuiescent());
  EXPECT_TRUE(runtimeB.bundle->IsActive());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlyPqPolicyReachesPackedTenBitWaylandTargetCommit)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::VIDEO::OutputColorTransfer;
  using KODI::VIDEO::OutputSurfaceEncoding;
  using KODI::VIDEO::PresentationTargetLifecycle;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::SDR,
                                                       OutputColorPrimaries::BT709));

  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  EXPECT_FALSE(recipe.videoRequest.has_value());
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));

  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  ASSERT_TRUE(EstablishActiveSdrPresentationTarget(system, snapshot));
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::PQ,
                                                       OutputColorPrimaries::BT2020));
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  const auto nominated = NominatePqPresentationTarget(system, recipe, snapshot);
  ASSERT_TRUE(nominated);
  EXPECT_EQ(nominated->lifecycle, PresentationTargetLifecycle::PREPARING);
  const auto nominatedState = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(nominatedState.active);
  EXPECT_EQ(nominatedState.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(nominatedState.preparing->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);

  auto nativeApis = TEST::NativeApis();
  nativeApis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormats;
  std::optional<VulkanRuntimeBundle::OutputRealizationInput> resolvedOutput;
  auto resolver = [&system, &resolvedOutput, &nativeApis](
                      VulkanRuntimeBundle& candidate,
                      const VulkanNativeRuntimeSnapshot& fresh)
                      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    const WaylandNativeSurfaceSnapshot native{fresh.display, fresh.surface,
                                              fresh.surfaceIdentity, fresh.geometry,
                                              std::nullopt, 0};
    resolvedOutput = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
        system, candidate, native);
    if (!resolvedOutput)
      return std::nullopt;
    resolvedOutput->outputPipelineApi = TEST::PipelineApi();
    resolvedOutput->outputImageApi = TEST::ImageApi();
    resolvedOutput->outputOffscreenApi = TEST::OffscreenApi();
    resolvedOutput->pqOutputApi = TEST::PqOutputApi();
    resolvedOutput->descriptorApi = TEST::DescriptorApi();
    resolvedOutput->presentationApi = nativeApis.presentation;
    return resolvedOutput;
  };

  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  const auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot, resolver, nativeApis);

  ASSERT_TRUE(resolvedOutput);
  EXPECT_EQ(resolvedOutput->intent.transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(resolvedOutput->intent.outputPrimaries, OutputColorPrimaries::BT2020);
  EXPECT_FALSE(resolvedOutput->intent.referenceWhiteNits);
  EXPECT_EQ(resolvedOutput->intent.policy.authorityIdentity,
            recipe.outputPolicy.authorityIdentity);
  EXPECT_EQ(resolvedOutput->intent.policy.generation, recipe.outputPolicy.generation);
  EXPECT_FALSE(resolvedOutput->contract);
  EXPECT_EQ(resolvedOutput->presentationGeneration, nominated->generation.value);
  EXPECT_EQ(resolvedOutput->presentationTargetIdentity, nominated->identity);

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS);
  ASSERT_NE(result.bundle, nullptr);
  ASSERT_TRUE(result.bundle->PqOutputContract().has_value());
  ASSERT_TRUE(result.bundle->OutputTransform().IsValid());
  EXPECT_FALSE(result.bundle->OutputTransform().videoProvenance);
  EXPECT_EQ(result.bundle->OutputTransform().inputMode,
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(result.bundle->OutputTransform().surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(result.bundle->OutputTransform().encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  EXPECT_FALSE(result.bundle->OutputTransform().inputTarget.IsValid());
  EXPECT_EQ(result.bundle->OutputTransform().inputExecutionContext,
            result.bundle->PqOutputContract()->input.executionContext);
  EXPECT_EQ(result.bundle->OutputTransform().inputExtent.width,
            result.bundle->PqOutputContract()->input.extent.width);
  EXPECT_EQ(result.bundle->OutputTransform().inputExtent.height,
            result.bundle->PqOutputContract()->input.extent.height);
  EXPECT_EQ(result.bundle->OutputTransform().inputFormat,
            VulkanGuiWorkingTargetContract::FORMAT);
  EXPECT_EQ(result.bundle->OutputTransform().inputLayout,
            VK_IMAGE_LAYOUT_UNDEFINED);
  ASSERT_TRUE(result.bundle->OutputTransform().logicalComposition);
  EXPECT_EQ(result.bundle->OutputTransform().logicalComposition->extent.width,
            result.bundle->PqOutputContract()->input.extent.width);
  EXPECT_EQ(result.bundle->OutputTransform().logicalComposition->extent.height,
            result.bundle->PqOutputContract()->input.extent.height);
  EXPECT_EQ(result.bundle->OutputTransform().range, KODI::VIDEO::OutputColorRange::FULL);
  EXPECT_EQ(result.bundle->OutputTransform().channelDepth, 10U);
  ASSERT_TRUE(result.bundle->OutputEnvironment());
  EXPECT_EQ(result.bundle->OutputTransform().sdrReferenceWhiteNits,
            *result.bundle->OutputEnvironment()->guiReferenceWhiteNits);
  ASSERT_TRUE(result.bundle->RealizationKey());
  EXPECT_EQ(resolvedOutput->presentationGeneration,
            nominated->generation.value);
  EXPECT_EQ(result.bundle->OutputPresentationTargetGeneration(), nominated->generation.value);
  EXPECT_EQ(result.bundle->OutputPresentationTargetIdentity(), nominated->identity);
  EXPECT_TRUE(result.bundle->IsInternallyPrepared());
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  EXPECT_EQ(result.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(result.bundle->PqOutputContract()->intent.transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(result.bundle->PqOutputContract()->intent.outputPrimaries,
            OutputColorPrimaries::BT2020);
  EXPECT_EQ(result.bundle->PqOutputContract()->outputFormat,
            VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(result.bundle->PqOutputContract()->channelDepth, 10);
  EXPECT_EQ(result.bundle->PqOutputContract()->range,
            KODI::VIDEO::OutputColorRange::FULL);
  EXPECT_EQ(result.bundle->PqOutputContract()->workingUnitNits, 203.0F);
  EXPECT_EQ(result.bundle->OutputTransformGeneration(),
            result.bundle->PqOutputContract()->outputPoolGeneration);
  EXPECT_NE(result.bundle->PqOutputGraph(), nullptr);
  EXPECT_EQ(result.bundle->OutputGraph(), nullptr);
  EXPECT_EQ(result.bundle->PresentationGraph(), nullptr);
  ASSERT_TRUE(result.bundle->WaylandTarget()->PreparedPqPresentationRepresentation());
  EXPECT_FALSE(result.bundle->WaylandTarget()->Target().IsReady());
  EXPECT_EQ(state.swapchainCreates, 0U);
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  EXPECT_EQ(result.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);

  const auto commit = result.bundle->CommitPresentation(nullptr);
  ASSERT_TRUE(commit.Succeeded());
  EXPECT_TRUE(commit.irreversiblePresentationAttemptStarted);
  EXPECT_TRUE(result.bundle->WaylandTarget()->Target().IsReady());
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  EXPECT_FALSE(result.bundle->IsPreparedWithoutPresentation());
  EXPECT_EQ(result.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(state.swapchainCreates, 1U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PtaRetentionUsesStoredTargetGenerationNotRealizationGeneration)
{
  using KODI::VIDEO::PresentationTargetInstance;
  using KODI::VIDEO::PresentationTargetLifecycle;
  using KODI::VIDEO::PresentationTargetUseAdmission;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;
  using KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(
      KODI::VIDEO::OutputSurfaceEncoding::SDR, KODI::VIDEO::OutputColorPrimaries::BT709));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS);
  ASSERT_NE(result.bundle, nullptr);

  auto key = *result.bundle->RealizationKey();
  key.presentation = {7};
  const auto identity = result.bundle->OutputPresentationTargetIdentity();
  ASSERT_TRUE(VulkanRuntimeGenerationControllerTestAccess::SetPresentationOwnerFactsForTesting(
      *result.bundle, 8, identity, key));

  PresentationTargetInstance target{identity, {7}, PresentationTargetLifecycle::ACTIVE,
                                    PresentationTargetUseAdmission::OPEN};
  ASSERT_TRUE(target.IsStructurallyValid());
  ASSERT_TRUE(result.bundle->RealizationKey());
  EXPECT_EQ(result.bundle->RealizationKey()->presentation.value, 7U);
  EXPECT_EQ(target.generation.value, 7U);
  EXPECT_EQ(result.bundle->OutputPresentationTargetGeneration(), 8U);
  EXPECT_EQ(result.bundle->OutputPresentationTargetIdentity(), target.identity);

  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RuntimeMatchesPresentationTarget(
      system, *result.bundle, target));

  ASSERT_TRUE(VulkanRuntimeGenerationControllerTestAccess::SetPresentationOwnerFactsForTesting(
      *result.bundle, 7, identity, key));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::RuntimeMatchesPresentationTarget(
      system, *result.bundle, target));

  auto mismatchedIdentity = target;
  ++mismatchedIdentity.identity.drawable.value;
  ASSERT_TRUE(mismatchedIdentity.IsStructurallyValid());
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RuntimeMatchesPresentationTarget(
      system, *result.bundle, mismatchedIdentity));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ActivatedPqRuntimePublishesTwoFramesAndRetainsEachSourceThroughCopyCompletion)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  // WSI release is an independent retirement obligation. Qualify it through exact maintenance1
  // present-fence witnesses instead of a fixture with no release mechanism.
  state.enableSwapchainMaintenance1 = true;
  CWinSystemWaylandVulkan system;
  // This regression specifically qualifies one-target backpressure while the first encoded PQ
  // output remains owned through its exact fused-output completion and presentation lifecycle.
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.State(), VulkanRuntimeState::PREPARING);
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_NE(bundle.PqPresentationGraph(), nullptr);
  auto* const fusedPqExecutor = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fusedPqExecutor, nullptr);
  EXPECT_EQ(bundle.OutputGraph(), nullptr);
  EXPECT_EQ(bundle.PresentationGraph(), nullptr);
  ASSERT_EQ(bundle.PqOutputGraph()->CandidateIdentity(), bundle.OwnerInstanceIdentity());
  ASSERT_EQ(bundle.PqOutputGraph()->RuntimeGeneration(), bundle.Generation());
  ASSERT_EQ(bundle.PqOutputGraph()->Targets().TargetCount(), 1U);
  EXPECT_EQ(bundle.PqOutputGraph()->Format(), VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_FALSE(bundle.PqPresentationGraph()->UsesSdrRoute());
  std::vector<int> lastPqTargetStates(bundle.PqOutputGraph()->Targets().TargetCount(), -1);
  const auto tracePqTargetTransitions = [&](const char* phase)
  {
    for (std::size_t slot = 0; slot < lastPqTargetStates.size(); ++slot)
    {
      const auto observation = bundle.PqOutputGraph()->Targets().ObserveSlot(slot);
      if (!observation)
      {
        GTEST_LOG_(INFO) << "PQ_SLOT_TRANSITION phase=" << phase << " slot=" << slot
                         << " observation=UNAVAILABLE";
        continue;
      }
      const int currentState = static_cast<int>(observation->state);
      if (lastPqTargetStates[slot] == currentState)
        continue;
      lastPqTargetStates[slot] = currentState;
      GTEST_LOG_(INFO) << "PQ_SLOT_TRANSITION phase=" << phase
                       << " owner=" << bundle.OwnerInstanceIdentity().value
                       << " runtime=" << bundle.Generation()
                       << " handle=" << observation->handle.poolGeneration << ':' << slot << ':'
                       << observation->handle.slotGeneration << ':'
                       << observation->handle.targetGeneration << ':'
                       << observation->handle.imageGeneration
                       << " state=" << currentState
                       << " token=" << observation->completion.timelineValue
                       << " semaphore=" << observation->completion.semaphore
                       << " context=" << observation->completion.executionContext.contextGeneration
                       << " targetValid=" << observation->targetValid
                       << " completed=" << state.completedValue
                       << " lastSignal=" << state.lastTimelineSignalValue;
    }
  };
  tracePqTargetTransitions("INITIAL");

  // A fully prepared but staged candidate may not progress or consume a presentation target.
  bundle.ProgressNativeFrameWork();
  tracePqTargetTransitions("STAGED_OWNER_OPPORTUNITY");
  EXPECT_EQ(bundle.PresentCompletedNativeFrame().presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.fusedOutputDrawCalls, 0U);
  EXPECT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.copyImageCalls, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(state.swapchainCreates, 0U);

  // This is a fake Vulkan target created by the fixture APIs; it does not commit or mutate a
  // live Wayland surface. The test adapter only models publication of this prepared candidate.
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(bundle.IsActive());

  const auto renderPqFrame = [&]() {
    if (!SubmitEmptyGuiFrame(bundle))
      return false;
    return ProgressPqUntilPublished(bundle);
  };

  ASSERT_TRUE(renderPqFrame());
  tracePqTargetTransitions("FIRST_OUTPUT_PUBLISHED");
  ASSERT_EQ(state.fusedOutputDrawCalls, 1U);
  ASSERT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(fusedPqExecutor->State(), VulkanFusedOutputExecutorStatus::IDLE)
      << "the exact completed output has transferred to the publication owner";
  EXPECT_FALSE(fusedPqExecutor->HasOutputLease());
  EXPECT_FALSE(fusedPqExecutor->HasCompletedResult());
  const auto* published1 = bundle.PqOutputGraph()->Publication().Current()
                               ? &*bundle.PqOutputGraph()->Publication().Current()
                               : nullptr;
  ASSERT_NE(published1, nullptr);
  ASSERT_TRUE(published1->IsValid());
  EXPECT_EQ(published1->candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(published1->runtimeGeneration, bundle.Generation());
  EXPECT_EQ(published1->view.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(published1->view.extent.width, 64U);
  EXPECT_EQ(published1->view.extent.height, 36U);
  EXPECT_EQ(published1->view.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(published1->transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(published1->primaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(published1->range, KODI::VIDEO::OutputColorRange::FULL);
  EXPECT_EQ(published1->alpha, VulkanPqOutputAlphaContract::OPAQUE);
  EXPECT_EQ(published1->completion.semaphore, bundle.Foundation()->Completion().Semaphore());
  EXPECT_LE(published1->completion.timelineValue, state.completedValue);
  const auto firstOutputHandle = published1->view.handle;

  // Hold the first completed source while the exact presentation-copy token is pending.
  state.autoComplete = false;
  state.acquireResult = VK_NOT_READY;
  const auto waitingForAcquire = bundle.PresentCompletedNativeFrame();
  tracePqTargetTransitions("ACQUIRE_NOT_READY");
  EXPECT_EQ(waitingForAcquire.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  const auto* retainedForFirstPresent = bundle.PqPresentationGraph()->ReadyOutput();
  ASSERT_NE(retainedForFirstPresent, nullptr);
  EXPECT_EQ(retainedForFirstPresent->view.handle, firstOutputHandle);
  EXPECT_TRUE(bundle.PqPresentationGraph()->CanPresent());
  EXPECT_EQ(state.acquisitions, 1U);
  EXPECT_EQ(state.copyImageCalls, 0U);
  EXPECT_EQ(state.presents, 0U);

  // The acquire retry must keep the exact completed source eligible even though publication
  // ownership has already moved into the presentation executor.
  state.acquireResult = VK_SUCCESS;
  const auto firstPresentation = bundle.PresentCompletedNativeFrame();
  tracePqTargetTransitions("FIRST_NATIVE_PRESENT");
  EXPECT_EQ(firstPresentation.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.copyImageCalls, 1U);
  EXPECT_EQ(state.acquisitions, 2U);
  EXPECT_EQ(state.presents, 1U);
  ASSERT_TRUE(bundle.PqPresentationGraph()->IsPending());
  const auto* pendingCopy = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
  ASSERT_NE(pendingCopy, nullptr);
  ASSERT_TRUE(pendingCopy->IsValid());
  const auto firstCopyToken = *pendingCopy;
  EXPECT_LT(state.completedValue, firstCopyToken.timelineValue);
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot),
            VulkanOutputTargetState::PENDING);
  EXPECT_FALSE(bundle.PqOutputGraph()->Targets().HasFreeTarget());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().presentation);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().output);
  EXPECT_FALSE(bundle.PqOutputGraph()->RetireCompletedGuiOnlyOutputForVideoComposition())
      << "once the exact GUI_ONLY publication has transferred into the pending presentation-copy "
         "consumer, the mailbox retirement path cannot release that consumer-owned output";
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_TRUE(bundle.PqPresentationGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot),
            VulkanOutputTargetState::PENDING);
  EXPECT_FALSE(bundle.PqOutputGraph()->Targets().HasFreeTarget());

  // A second GUI frame is admitted, but the sole packed-10 target remains owned by the exact
  // first presentation-copy read until its completion token is consumed.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  const auto secondGuiSignal = state.lastTimelineSignalValue;
  ASSERT_GT(secondGuiSignal, firstCopyToken.timelineValue);
  bundle.ProgressNativeFrameWork();
  tracePqTargetTransitions("SECOND_GUI_SUBMITTED");
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot),
            VulkanOutputTargetState::PENDING);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(state.copyImageCalls, 1U);
  EXPECT_EQ(state.acquisitions, 2U);
  EXPECT_EQ(state.presents, 1U);

  // The timeline value is cumulative: observing the later GUI submission also proves the exact
  // preceding copy token complete. The same owner pass may retire P1 and immediately reuse its
  // slot for an already-accepted P2; if so, the new generation—not a transient FREE observation—
  // is the proof that reuse followed exact completion.
  state.completedValue = secondGuiSignal;
  bundle.ProgressNativeFrameWork();
  tracePqTargetTransitions("FIRST_COPY_COMPLETE_AND_RECONCILED");
  EXPECT_FALSE(bundle.PqPresentationGraph()->IsPending());
  const auto slotAfterFirstCopy =
      bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot);
  if (fusedPqExecutor->HasOutputLease())
  {
    const auto secondInFlight = fusedPqExecutor->OutputHandle();
    EXPECT_EQ(secondInFlight.slot, firstOutputHandle.slot);
    EXPECT_EQ(secondInFlight.poolGeneration, firstOutputHandle.poolGeneration);
    EXPECT_NE(secondInFlight.slotGeneration, firstOutputHandle.slotGeneration)
        << "slot reuse is legal only after P1 completion and must advance its generation";
    EXPECT_EQ(slotAfterFirstCopy, VulkanOutputTargetState::PENDING);
    EXPECT_EQ(state.fusedOutputDrawCalls, 2U);
  }
  else
  {
    EXPECT_EQ(slotAfterFirstCopy, VulkanOutputTargetState::FREE);
    EXPECT_TRUE(bundle.PqOutputGraph()->CanAcceptComposition());
  }

  state.autoComplete = true;
  state.completedValue = state.lastTimelineSignalValue;
  for (unsigned int i = 0; i < 16 && !bundle.PqOutputGraph()->Publication().HasCurrent(); ++i)
  {
    bundle.ProgressNativeFrameWork();
    tracePqTargetTransitions("SECOND_OUTPUT_PROGRESS");
  }
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_EQ(state.fusedOutputDrawCalls, 2U);
  const auto* published2 = &*bundle.PqOutputGraph()->Publication().Current();
  ASSERT_TRUE(published2->IsValid());
  EXPECT_EQ(published2->candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(published2->runtimeGeneration, bundle.Generation());
  EXPECT_EQ(published2->view.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(published2->view.handle.poolGeneration, firstOutputHandle.poolGeneration);
  EXPECT_EQ(published2->view.handle.slot, firstOutputHandle.slot);
  EXPECT_NE(published2->view.handle.slotGeneration, firstOutputHandle.slotGeneration);
  const auto secondOutputHandle = published2->view.handle;
  EXPECT_EQ(state.outputDrawCalls, 0U);

  // Retirement is held at QUIESCING while the second copy remains in flight, then progresses
  // using the exact pending token. No source image is made free by publication or queue present.
  state.autoComplete = false;
  EXPECT_EQ(bundle.PresentCompletedNativeFrame().presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  tracePqTargetTransitions("SECOND_NATIVE_PRESENT");
  EXPECT_EQ(state.copyImageCalls, 2U);
  EXPECT_EQ(state.acquisitions, 3U);
  EXPECT_EQ(state.presents, 2U);
  EXPECT_EQ(state.presentFenceCreates, 2U);
  const auto* secondPendingCopy = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
  ASSERT_NE(secondPendingCopy, nullptr);
  const auto secondCopyToken = *secondPendingCopy;
  const auto traceOutputSlot = [&](const char* phase, const VulkanOutputTargetHandle& handle)
  {
    const auto observation = bundle.PqOutputGraph()->Targets().ObserveSlot(handle.slot);
    ASSERT_TRUE(observation);
    GTEST_LOG_(INFO) << "PQ_RETIRE_TRACE phase=" << phase
                     << " owner=" << bundle.OwnerInstanceIdentity().value
                     << " runtime=" << bundle.Generation()
                     << " handle=" << handle.poolGeneration << ':' << handle.slot << ':'
                     << handle.slotGeneration << ':' << handle.targetGeneration << ':'
                     << handle.imageGeneration
                     << " state=" << static_cast<int>(observation->state)
                     << " token=" << observation->completion.timelineValue
                     << " tokenSemaphore=" << observation->completion.semaphore
                     << " tokenContext=" << observation->completion.executionContext.contextGeneration
                     << " targetPresent=" << observation->targetPresent
                     << " targetValid=" << observation->targetValid
                     << " publication=" << bundle.PqOutputGraph()->Publication().HasCurrent()
                     << " outputOwnership=" << bundle.PqOutputGraph()->HasOutstandingOwnership()
                     << " presentationOwnership="
                     << bundle.PqPresentationGraph()->HasOutstandingOwnership()
                     << " completed=" << state.completedValue
                     << " lastSignal=" << state.lastTimelineSignalValue
                     << " firstCopyToken=" << firstCopyToken.timelineValue
                     << " secondCopyToken=" << secondCopyToken.timelineValue;
  };
  traceOutputSlot("BEFORE_QUIESCE_FIRST", firstOutputHandle);
  traceOutputSlot("BEFORE_QUIESCE_SECOND", secondOutputHandle);
  // The production generation controller grants this narrowly-scoped permission when handling
  // final shutdown. It releases only unconsumed GUI content after every submitted consumer and
  // command obligation is terminal; it does not discharge the pending copy early.
  bundle.AuthorizeFinalShutdownGuiRetirement();
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  tracePqTargetTransitions("QUIESCE_BEFORE_SECOND_COPY_COMPLETE");
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_FALSE(bundle.PqOutputGraph()->Targets().HasFreeTarget());
  EXPECT_FALSE(bundle.BeginRetire());
  EXPECT_LT(state.completedValue, secondCopyToken.timelineValue);

  state.completedValue = secondCopyToken.timelineValue;
  traceOutputSlot("AFTER_EXACT_COPY_SIGNAL_FIRST", firstOutputHandle);
  traceOutputSlot("AFTER_EXACT_COPY_SIGNAL_SECOND", secondOutputHandle);
  for (unsigned int i = 0; i < 64 && !bundle.IsQuiescent(); ++i)
  {
    CompleteTimeline(state);
    static_cast<void>(bundle.ProgressQuiesce());
    tracePqTargetTransitions("QUIESCE_OWNER_PASS");
    traceOutputSlot("QUIESCE_OWNER_PASS_FIRST", firstOutputHandle);
    traceOutputSlot("QUIESCE_OWNER_PASS_SECOND", secondOutputHandle);
  }
  EXPECT_TRUE(bundle.IsQuiescent())
      << "runtime=" << static_cast<int>(bundle.State())
      << " coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State())
      << " fusedExecutor=" << static_cast<int>(fusedPqExecutor->State())
      << " fusedLease=" << fusedPqExecutor->HasOutputLease()
      << " fusedResult=" << fusedPqExecutor->HasCompletedResult()
      << " pqPresentationPending=" << bundle.PqPresentationGraph()->IsPending()
      << " pqPresentationOwnership=" << bundle.PqPresentationGraph()->HasOutstandingOwnership()
      << " targetCount=" << bundle.PqOutputGraph()->Targets().TargetCount()
      << " target0=" << static_cast<int>(bundle.PqOutputGraph()->Targets().State(0))
      << " guiOwnership=" << bundle.ObserveOutstandingOwnership().gui
      << " compositionOwnership=" << bundle.ObserveOutstandingOwnership().composition
      << " outputOwnership=" << bundle.ObserveOutstandingOwnership().output
      << " presentationOwnership=" << bundle.ObserveOutstandingOwnership().presentation
      << " videoOwnership=" << bundle.ObserveOutstandingOwnership().video
      << " completed=" << state.completedValue
      << " lastSignal=" << state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_FALSE(bundle.PqPresentationGraph()->HasOutstandingOwnership());
  EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(secondOutputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_FALSE(bundle.PqOutputGraph()->HasOutstandingOwnership());
  EXPECT_TRUE(bundle.Foundation()->Commands().IsQuiescent());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.fusedOutputDrawCalls, 2U);
  EXPECT_EQ(state.copyImageCalls, 2U);
  EXPECT_EQ(state.acquisitions, 3U);
  EXPECT_EQ(state.presents, 2U);

  ASSERT_TRUE(bundle.BeginRetire());
  EXPECT_FALSE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.ReleaseRetiredOutputTarget());
  const auto imagesDestroyed = state.draw.imageDestroy;
  EXPECT_TRUE(bundle.ReleaseRetiredOutputTarget());
  EXPECT_EQ(state.draw.imageDestroy, imagesDestroyed);
  ASSERT_TRUE(bundle.FinishRetire());
  EXPECT_FALSE(bundle.FinishRetire());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     Hdr10VideoGuiEnvelopeReachesPreparedPqPresentationBoundary)
{
  // The in-tree background-video diagnostic queries the active window during owner progression.
  // Supply only the window-manager service that call requires; this test does not initialize or
  // exercise GUI rendering through it.
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner;
  using KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory;
  using KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity;

  TEST::NativeGraphState state;
  VideoGraphAttachState videoAttachState;
  struct ScopedVideoAttachStateReset
  {
    VideoGraphAttachState* previous{g_videoGraphAttachState};
    ~ScopedVideoAttachStateReset() { g_videoGraphAttachState = previous; }
  } videoAttachStateReset;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, &videoAttachState, 0,
                                      NativeGuiTextureUploadApi(), NativeGuiDrawApi());
  ASSERT_TRUE(result.Succeeded());
  auto bundleOwner = std::shared_ptr<VulkanRuntimeBundle>{std::move(result.bundle)};
  ASSERT_NE(bundleOwner, nullptr);
  auto& bundle = *bundleOwner;
  auto executionAuthority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  bundle.SetExecutionAuthority(executionAuthority);
  executionAuthority->PublishCandidate(executionAuthority->CreateRecord(bundleOwner));
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_NE(bundle.PqPresentationGraph(), nullptr);
  auto* const fusedPqExecutor = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fusedPqExecutor, nullptr);
  ASSERT_EQ(videoAttachState.imports, 1U);
  ASSERT_EQ(bundle.OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);
  ASSERT_TRUE(bundle.IsPreparedForActivation());
  ASSERT_EQ(bundle.PresentationEligibility(), VulkanRuntimePresentationEligibility::ELIGIBLE);

  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(bundle.IsActive());
  ASSERT_TRUE(bundle.WaylandTarget()->Target().IsReady());

  const VideoPictureIdentity source{7, 44, 2};
  const KODI::VIDEO::VideoSourceColorEncoding hdr10Encoding{
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sourceState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P10LE, hdr10Encoding);
  sourceState.classification = KODI::VIDEO::VideoSourceClassification::HDR10;

  VulkanVideoRenderer renderer(*bundle.VideoGraph(), bundle.VideoGraph()->RuntimeValidityToken(),
                               executionAuthority);
  auto rendererCapabilities = renderer.GetColorCapabilities();
  ASSERT_TRUE(rendererCapabilities.hdr10SignalContainment);
  EXPECT_EQ(rendererCapabilities.dolbyVision,
            KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionCapability());
  EXPECT_EQ(rendererCapabilities.hdr10Plus,
            KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability());
  EXPECT_EQ(rendererCapabilities.renderTargetMode,
            KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT);
  EXPECT_TRUE(rendererCapabilities.pqToneMapping);
  // Derived from the executor's declared operations: HDR10 tone mapped to SDR runs every curve,
  // and peak detection exactly when this graph's GPU runs it.
  EXPECT_EQ(rendererCapabilities.toneMapMethods,
            std::optional{KODI::VIDEO::VideoToneMapMethodCapability::REINHARD |
                          KODI::VIDEO::VideoToneMapMethodCapability::HABLE |
                          KODI::VIDEO::VideoToneMapMethodCapability::SPLINE |
                          KODI::VIDEO::VideoToneMapMethodCapability::BT2390});
  EXPECT_EQ(rendererCapabilities.peakDetection, bundle.VideoGraph()->SupportsPeakDetection());

  ASSERT_TRUE(bundle.OutputEnvironment());
  KODI::VIDEO::DisplayColorCapabilities displayCapabilities;
  displayCapabilities.generation = bundle.OutputEnvironment()->displayGeneration;
  displayCapabilities.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  displayCapabilities.hdrOutputRouteEnabled = true;
  displayCapabilities.pqBt2020 = true;
  displayCapabilities.peakLuminanceNits = 1000.0F;
  displayCapabilities.luminanceSource = KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  KODI::VIDEO::VideoColorPolicySettings colorSettings;
  colorSettings.rendererPreference = KODI::VIDEO::RendererPreference::COLOR_PROCESSOR;
  colorSettings.peakDetectionPreference = KODI::VIDEO::VideoPeakDetectionPreference::OFF;

  VideoPicture picture;
  picture.identity = source;
  picture.sourcePacketSequence = source.sequence;
  picture.sourceContributorIdentity = {source.sequence, source.timelineGeneration};
  picture.sourceColorState = sourceState;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState = KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
      picture.sourceScanState);
  picture.iWidth = 64;
  picture.iHeight = 36;
  picture.iDisplayWidth = 64;
  picture.iDisplayHeight = 36;
  ASSERT_TRUE(renderer.Configure(picture, 59.94F, 0));

  CDVDClock clock;
  clock.SetTimelineGeneration(source.timelineGeneration);
  CTestVulkanNativeRenderMsg renderMsg;
  CRenderManager renderManager(clock, &renderMsg);
  CTestVulkanNativeRenderManagerCleanup renderManagerCleanup(renderManager);
  ASSERT_TRUE(CTestVulkanNativeTransportAccess::BindRenderer(renderManager, &renderer));
  const auto renderInfo = renderer.GetRenderInfo();
  ASSERT_GT(renderInfo.max_buffer_size, 1);
  // Keep a few test-only reservation slots so source-route admission can use distinct exact
  // picture identities while only the HDR10 fixture frame is actually submitted to the backend.
  CTestVulkanNativeTransportAccess::ConfigurePresentationPool(
      renderManager, renderInfo.max_buffer_size + 2);

  KODI::VIDEO::VideoColorPolicySnapshots policyCandidate;
  policyCandidate.renderer = rendererCapabilities;
  policyCandidate.display = displayCapabilities;
  policyCandidate.settings = colorSettings;
  policyCandidate.hasOutputEnvironment = true;
  policyCandidate.outputEnvironment = *bundle.OutputEnvironment();
  const auto publishedPolicySnapshots =
      CTestVulkanNativeTransportAccess::PublishPolicySnapshots(renderManager,
                                                                std::move(policyCandidate));
  ASSERT_TRUE(publishedPolicySnapshots.HasValidGenerations());
  auto colorPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
      {sourceState, KODI::VIDEO::SourceScanMode::PROGRESSIVE},
      publishedPolicySnapshots.renderer, publishedPolicySnapshots.display,
      publishedPolicySnapshots.settings);
  colorPolicy.outputEnvironment = publishedPolicySnapshots.outputEnvironment;
  ASSERT_EQ(colorPolicy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
  ASSERT_EQ(colorPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(colorPolicy.processing.path, KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR);
  ASSERT_TRUE(colorPolicy.outputEnvironment);
  ASSERT_TRUE(colorPolicy.outputEnvironment->range);
  const auto outputImageDescription =
      KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
          colorPolicy.desiredOutput, *colorPolicy.outputEnvironment->range);
  ASSERT_TRUE(outputImageDescription);
  ASSERT_TRUE(bundle.OutputPolicy());
  const auto& presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(presentationTargetIdentity.IsValid());
  auto descriptionExecutor = std::make_shared<CCandidateDescriptionExecutor>();
  CCandidateDescriptionBackend descriptionBackend(*descriptionExecutor);
  CWaylandImageDescriptionPreparationFactory descriptionFactory{descriptionBackend,
                                                                 descriptionExecutor};
  const WaylandCandidateImageDescriptionIdentity descriptionIdentity{
      bundle.OwnerInstanceIdentity(),
      bundle.Generation(),
      {bundle.OutputPolicy()->authorityIdentity, bundle.OutputPolicy()->generation},
      1,
      1,
      1,
      1,
      presentationTargetIdentity.surface,
      presentationTargetIdentity.drawable};
  auto candidateDescription = CWaylandCandidateImageDescriptionOwner::Prepare(
      descriptionIdentity, *outputImageDescription, descriptionFactory);
  ASSERT_TRUE(candidateDescription);
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle,
                                                                    candidateDescription);

  // Exercise exact qualified frame admission for both HDR10+ application versions. The T.35
  // payload is serialized through FFmpeg's AVFrame side-data representation, then remains owned
  // by this exact source request through central policy and Vulkan admission.
  bool checkedUnsupportedHdr10PlusOutputContract{false};
  for (const uint8_t applicationVersion : {uint8_t{0}, uint8_t{1}})
  {
    auto hdr10PlusSource = sourceState;
    hdr10PlusSource.classification = KODI::VIDEO::VideoSourceClassification::HDR10_PLUS;
    hdr10PlusSource.staticMetadata.contentLight = KODI::VIDEO::VideoContentLightMetadata{1000, 400};
    hdr10PlusSource.dynamicMetadata.hdr10Plus = {
        KODI::VIDEO::DynamicMetadataStatus::VALID, KODI::VIDEO::DynamicMetadataRole::PRIMARY,
        true, MakeHdr10PlusT35Payload(applicationVersion)};
    ASSERT_FALSE(hdr10PlusSource.dynamicMetadata.hdr10Plus.payload.empty())
        << "application_version=" << static_cast<int>(applicationVersion);
    ASSERT_TRUE(hdr10PlusSource.IsStructurallyValid());

    const auto hdr10PlusPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
        {hdr10PlusSource, KODI::VIDEO::SourceScanMode::PROGRESSIVE},
        publishedPolicySnapshots.renderer, publishedPolicySnapshots.display,
        publishedPolicySnapshots.settings);
    ASSERT_EQ(hdr10PlusPolicy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
    ASSERT_EQ(hdr10PlusPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
    ASSERT_EQ(hdr10PlusPolicy.processing.path, KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR);
    ASSERT_EQ(hdr10PlusPolicy.processing.dynamicMetadata,
              KODI::VIDEO::DynamicMetadataMode::PROCESS);
    ASSERT_EQ(hdr10PlusPolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
    ASSERT_EQ(hdr10PlusPolicy.desiredOutput.mode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
    ASSERT_EQ(hdr10PlusPolicy.desiredOutput.outputSignal.decision,
              KODI::VIDEO::OutputStaticMetadataDecision::OMIT);
    ASSERT_EQ(hdr10PlusPolicy.desiredOutput.outputSignal.equivalence,
              KODI::VIDEO::OutputMetadataEquivalence::NOT_PROVEN);
    EXPECT_FALSE(hdr10PlusPolicy.desiredOutput.outputSignal.staticMetadata.masteringDisplay);
    EXPECT_FALSE(hdr10PlusPolicy.desiredOutput.outputSignal.staticMetadata.contentLight);
    const auto hdr10PlusImageDescription =
        KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
            hdr10PlusPolicy.desiredOutput, *publishedPolicySnapshots.outputEnvironment.range);
    ASSERT_TRUE(hdr10PlusImageDescription);
    ASSERT_TRUE(KODI::VIDEO::HasSameOutputImageDescriptionContract(
        *outputImageDescription, *hdr10PlusImageDescription));

    if (!checkedUnsupportedHdr10PlusOutputContract)
    {
      auto unsupportedOutput = hdr10PlusPolicy.desiredOutput;
      unsupportedOutput.outputSignal.decision =
          KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
      unsupportedOutput.outputSignal.equivalence =
          KODI::VIDEO::OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE;
      unsupportedOutput.outputSignal.staticMetadata = hdr10PlusSource.staticMetadata;
      EXPECT_EQ(renderer.SubmitColorOutputSignal(unsupportedOutput,
                                                 &*hdr10PlusImageDescription),
                KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
      checkedUnsupportedHdr10PlusOutputContract = true;
    }

    ASSERT_EQ(renderer.SubmitColorOutputSignal(hdr10PlusPolicy.desiredOutput,
                                               &*hdr10PlusImageDescription),
              KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

    const VideoPictureIdentity hdr10PlusIdentity{source.epoch,
                                                 source.sequence + 60 + applicationVersion,
                                                 source.timelineGeneration};
    const auto hdr10PlusReservation = renderManager.ReservePresentation(hdr10PlusIdentity);
    ASSERT_TRUE(hdr10PlusReservation);
    KODI::VIDEO::VideoColorRenderRequest hdr10PlusRequest;
    hdr10PlusRequest.identity = hdr10PlusIdentity;
    hdr10PlusRequest.handle = hdr10PlusReservation->handle;
    hdr10PlusRequest.source = hdr10PlusSource;
    hdr10PlusRequest.processing = hdr10PlusPolicy.processing;
    hdr10PlusRequest.desiredOutput = hdr10PlusPolicy.desiredOutput;
    hdr10PlusRequest.disposition = hdr10PlusPolicy.disposition;
    hdr10PlusRequest.execution = hdr10PlusPolicy.execution;
    hdr10PlusRequest.safeFallbackExecution = hdr10PlusPolicy.safeFallbackExecution;
    hdr10PlusRequest.reason = hdr10PlusPolicy.reason;
    hdr10PlusRequest.rendererGeneration = hdr10PlusPolicy.rendererGeneration;
    hdr10PlusRequest.rendererExecutionGeneration =
        CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
    hdr10PlusRequest.displayGeneration = hdr10PlusPolicy.displayGeneration;
    hdr10PlusRequest.settingsGeneration = hdr10PlusPolicy.settingsGeneration;
    hdr10PlusRequest.scanMode = KODI::VIDEO::SourceScanMode::PROGRESSIVE;
    hdr10PlusRequest.visibleCrop = {hdr10PlusSource.layout.cropLeft,
                                    hdr10PlusSource.layout.cropTop,
                                    hdr10PlusSource.layout.cropRight,
                                    hdr10PlusSource.layout.cropBottom};
    hdr10PlusRequest.displayPeakLuminanceNits =
        publishedPolicySnapshots.display.peakLuminanceNits;
    hdr10PlusRequest.outputEnvironment = publishedPolicySnapshots.outputEnvironment;
    ASSERT_TRUE(hdr10PlusRequest.IsGenerationQualified());

    const auto hdr10PlusAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Process(hdr10PlusRequest));
    ASSERT_TRUE(hdr10PlusAdmission.IsAccepted())
        << "application_version=" << static_cast<int>(applicationVersion)
        << " rejection=" << static_cast<int>(hdr10PlusAdmission.rejection);
    ASSERT_EQ(hdr10PlusAdmission.disposition,
              KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION);
    ASSERT_TRUE(hdr10PlusAdmission.outputBinding);
    EXPECT_EQ(hdr10PlusAdmission.identity, hdr10PlusIdentity);
    EXPECT_EQ(hdr10PlusAdmission.handle, hdr10PlusReservation->handle);
    EXPECT_EQ(hdr10PlusAdmission.outputBinding->owner, bundle.OwnerInstanceIdentity());
    EXPECT_EQ(hdr10PlusAdmission.outputBinding->runtimeGeneration, bundle.Generation());
    EXPECT_EQ(hdr10PlusAdmission.outputBinding->presentationIdentity,
              bundle.OutputPresentationTargetIdentity());

    auto unsupportedDirectRoute = hdr10PlusRequest;
    unsupportedDirectRoute.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
    const auto directRouteAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Process(unsupportedDirectRoute));
    // A COLOR_PROCESSOR request claiming DIRECT is malformed before route admission. The
    // generation-qualified transport rejects it rather than letting it reach Vulkan execution.
    EXPECT_EQ(directRouteAdmission.rejection,
              KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);

    auto missingMetadataProcessing = hdr10PlusRequest;
    missingMetadataProcessing.processing.dynamicMetadata =
        KODI::VIDEO::DynamicMetadataMode::NONE;
    const auto missingMetadataAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Process(missingMetadataProcessing));
    EXPECT_EQ(missingMetadataAdmission.rejection,
              KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
    EXPECT_TRUE(renderManager.CancelPresentation(*hdr10PlusReservation));
  }

  // Exercise the RPU route at the Vulkan renderer's actual output-acknowledgement boundary.
  // The exact source identity and render handle are retained by the request, while the policy
  // and target are produced by the normal resolver and current runtime.
  auto p81Source = sourceState;
  p81Source.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  p81Source.dolbyVision = {8, 9, 1, true, false,
                           KODI::VIDEO::DolbyVisionResidualRequirement::NONE,
                           KODI::VIDEO::DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  p81Source.dynamicMetadata.dolbyVisionRpu = {
      KODI::VIDEO::DynamicMetadataStatus::VALID, KODI::VIDEO::DynamicMetadataRole::PRIMARY,
      true, {0x19, 0x81, 0x03}};
  auto& p81Reshape = p81Source.dolbyVisionReshape;
  p81Reshape.status = KODI::VIDEO::DolbyVisionReshapeStatus::COMPLETE;
  p81Reshape.baseLayerBitDepth = 10;
  p81Reshape.enhancementLayerBitDepth = 10;
  p81Reshape.outputBitDepth = 12;
  p81Reshape.residualDisabled = true;
  for (auto& component : p81Reshape.components)
  {
    component.pivots = {0.0, 1.0};
    KODI::VIDEO::DolbyVisionReshapePiece piece;
    piece.polynomial.order = 1;
    piece.polynomial.coefficients = {0.0, 1.0, 0.0};
    component.pieces.emplace_back(piece);
  }
  p81Source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.25F};
  ASSERT_TRUE(p81Source.IsStructurallyValid());
  const auto p81Policy = KODI::VIDEO::ResolveVideoColorPolicy(
      {p81Source, KODI::VIDEO::SourceScanMode::PROGRESSIVE}, publishedPolicySnapshots.renderer,
      publishedPolicySnapshots.display, publishedPolicySnapshots.settings);
  ASSERT_EQ(p81Policy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
  ASSERT_EQ(p81Policy.execution, KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(p81Policy.processing.path, KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR);
  ASSERT_EQ(p81Policy.processing.dolbyVisionReshape,
            KODI::VIDEO::DolbyVisionReshapeMode::OPTIONAL_APPLY);
  ASSERT_EQ(p81Policy.processing.dynamicMetadata, KODI::VIDEO::DynamicMetadataMode::PROCESS);
  EXPECT_EQ(p81Policy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  EXPECT_EQ(p81Policy.desiredOutput.mode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
  const auto p81ImageDescription =
      KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
          p81Policy.desiredOutput, *publishedPolicySnapshots.outputEnvironment.range);
  ASSERT_TRUE(p81ImageDescription);
  auto p81CandidateDescription = CWaylandCandidateImageDescriptionOwner::Prepare(
      descriptionIdentity, *p81ImageDescription, descriptionFactory);
  ASSERT_TRUE(p81CandidateDescription);
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle,
                                                                    p81CandidateDescription);
  auto p81Signal = renderer.SubmitColorOutputSignal(p81Policy.desiredOutput,
                                                     &*p81ImageDescription);
  ASSERT_EQ(p81Signal, KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  const VideoPictureIdentity p81Identity{source.epoch, source.sequence + 50,
                                         source.timelineGeneration};
  const auto p81Reservation = renderManager.ReservePresentation(p81Identity);
  ASSERT_TRUE(p81Reservation);
  KODI::VIDEO::VideoColorRenderRequest p81Request{
      p81Identity,
      p81Reservation->handle,
      p81Source,
      p81Policy.processing,
      p81Policy.desiredOutput,
      p81Policy.disposition,
      p81Policy.execution,
      p81Policy.safeFallbackExecution,
      p81Policy.reason,
      p81Policy.rendererGeneration,
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager),
      p81Policy.displayGeneration,
      p81Policy.settingsGeneration,
      KODI::VIDEO::SourceScanMode::PROGRESSIVE,
      {p81Source.layout.cropLeft, p81Source.layout.cropTop, p81Source.layout.cropRight,
       p81Source.layout.cropBottom},
      {},
      publishedPolicySnapshots.display.peakLuminanceNits,
      publishedPolicySnapshots.outputEnvironment,
      std::nullopt,
      {}};
  ASSERT_TRUE(p81Request.IsGenerationQualified());
  // An accepted admission owns the graph operation claim in backendContext until the normal
  // submission path consumes it. This fixture only probes admission, so end each accepted
  // probe's lifetime before asking the same graph to admit an independent route.
  {
    const auto p81Admission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Process(p81Request));
    ASSERT_TRUE(p81Admission.IsAccepted());
    ASSERT_TRUE(p81Admission.outputBinding);
    EXPECT_EQ(p81Admission.identity, p81Identity);
    EXPECT_EQ(p81Admission.handle, p81Reservation->handle);
    EXPECT_EQ(p81Admission.outputBinding->owner, bundle.OwnerInstanceIdentity());
    EXPECT_EQ(p81Admission.outputBinding->runtimeGeneration, bundle.Generation());
    EXPECT_EQ(p81Admission.outputBinding->presentationGeneration.value,
              bundle.OutputPresentationTargetGeneration());
    EXPECT_EQ(p81Admission.outputBinding->presentationIdentity,
              bundle.OutputPresentationTargetIdentity());
  }

  // Profile 7 MEL selects the same single-layer RPU operation through central
  // VideoColorPolicy. Vulkan must qualify that operation by its contract and
  // the graph's reshape capability, not by a redundant Profile 8.1 label.
  auto p7MelSource = p81Source;
  p7MelSource.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  p7MelSource.dolbyVision->profile = 7;
  p7MelSource.dolbyVision->compatibilityId = 0;
  p7MelSource.dolbyVision->enhancementLayerPresent = true;
  ASSERT_TRUE(p7MelSource.IsStructurallyValid());
  const auto p7MelPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
      {p7MelSource, KODI::VIDEO::SourceScanMode::PROGRESSIVE}, publishedPolicySnapshots.renderer,
      publishedPolicySnapshots.display, publishedPolicySnapshots.settings);
  ASSERT_EQ(p7MelPolicy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
  ASSERT_EQ(p7MelPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(p7MelPolicy.processing.path, KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR);
  ASSERT_EQ(p7MelPolicy.processing.dolbyVisionReshape,
            KODI::VIDEO::DolbyVisionReshapeMode::REQUIRED);
  ASSERT_EQ(p7MelPolicy.processing.dynamicMetadata, KODI::VIDEO::DynamicMetadataMode::PROCESS);
  ASSERT_EQ(p7MelPolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  ASSERT_NE(bundle.VideoGraph()->DolbyVisionCapability(),
            KODI::VIDEO::DolbyVisionProcessingCapability::NONE);
  const auto p7MelImageDescription = KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
      p7MelPolicy.desiredOutput, *publishedPolicySnapshots.outputEnvironment.range);
  ASSERT_TRUE(p7MelImageDescription);
  auto p7MelCandidateDescription = CWaylandCandidateImageDescriptionOwner::Prepare(
      descriptionIdentity, *p7MelImageDescription, descriptionFactory);
  ASSERT_TRUE(p7MelCandidateDescription);
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle,
                                                                    p7MelCandidateDescription);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(p7MelPolicy.desiredOutput, &*p7MelImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  const VideoPictureIdentity p7MelIdentity{source.epoch, source.sequence + 51,
                                           source.timelineGeneration};
  const auto p7MelReservation = renderManager.ReservePresentation(p7MelIdentity);
  ASSERT_TRUE(p7MelReservation);
  auto p7MelRequest = p81Request;
  p7MelRequest.identity = p7MelIdentity;
  p7MelRequest.handle = p7MelReservation->handle;
  p7MelRequest.source = p7MelSource;
  p7MelRequest.processing = p7MelPolicy.processing;
  p7MelRequest.desiredOutput = p7MelPolicy.desiredOutput;
  p7MelRequest.disposition = p7MelPolicy.disposition;
  p7MelRequest.execution = p7MelPolicy.execution;
  p7MelRequest.safeFallbackExecution = p7MelPolicy.safeFallbackExecution;
  p7MelRequest.reason = p7MelPolicy.reason;
  ASSERT_TRUE(KODI::VIDEO::LIBPLACEBO::IsS083DolbyVisionProcessingAdmitted(p7MelRequest));
  {
    const auto p7MelAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Process(p7MelRequest));
    ASSERT_TRUE(p7MelAdmission.IsAccepted());
    ASSERT_TRUE(p7MelAdmission.outputBinding);
    EXPECT_EQ(p7MelAdmission.identity, p7MelIdentity);
    EXPECT_EQ(p7MelAdmission.handle, p7MelReservation->handle);
  }

  auto unsupportedReshape = p7MelRequest;
  unsupportedReshape.processing.dolbyVisionReshape = KODI::VIDEO::DolbyVisionReshapeMode::NONE;
  EXPECT_FALSE(renderer
                   .AdmitQualifiedExecution(
                       KODI::VIDEO::QualifiedVideoExecution::Process(unsupportedReshape))
                   .IsAccepted());
  auto missingRpuForP7 = p7MelRequest;
  missingRpuForP7.source.dynamicMetadata.dolbyVisionRpu = {};
  EXPECT_FALSE(
      renderer
          .AdmitQualifiedExecution(KODI::VIDEO::QualifiedVideoExecution::Process(missingRpuForP7))
          .IsAccepted());
  auto inconsistentDolbyVisionSource = p7MelRequest;
  inconsistentDolbyVisionSource.source.classification =
      KODI::VIDEO::VideoSourceClassification::HDR10_PLUS;
  EXPECT_FALSE(renderer
                   .AdmitQualifiedExecution(
                       KODI::VIDEO::QualifiedVideoExecution::Process(inconsistentDolbyVisionSource))
                   .IsAccepted());
  auto unauthorizedFallback = p7MelRequest;
  unauthorizedFallback.disposition = KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
  unauthorizedFallback.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  unauthorizedFallback.safeFallbackExecution =
      KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING;
  EXPECT_FALSE(renderer
                   .AdmitQualifiedExecution(
                       KODI::VIDEO::QualifiedVideoExecution::Process(unauthorizedFallback))
                   .IsAccepted());

  auto mandatoryFel = p7MelRequest;
  mandatoryFel.source.dolbyVision->residualRequirement =
      KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED;
  auto& felReshape = mandatoryFel.source.dolbyVisionReshape;
  felReshape.hasNlq = true;
  felReshape.residualDisabled = false;
  felReshape.coefficientLog2Denominator = 23;
  felReshape.horizontalPartitions = 1;
  felReshape.verticalPartitions = 1;
  felReshape.nlqPivots = {64, 940};
  felReshape.nlq[0] = {1, 1023, 2, 3};
  felReshape.nlq[1] = {4, 1023, 5, 6};
  felReshape.nlq[2] = {7, 1023, 8, 9};
  ASSERT_TRUE(mandatoryFel.source.IsStructurallyValid());
  EXPECT_FALSE(KODI::VIDEO::LIBPLACEBO::IsS083DolbyVisionProcessingAdmitted(mandatoryFel));
  KODI::VIDEO::QualifiedVideoExecutionContributors felContributors;
  felContributors.primary = {p7MelIdentity.sequence, p7MelIdentity.timelineGeneration};
  felContributors.enhancement = {felContributors.primary, 3, 0.0, 0.0, std::nullopt};
  const auto mandatoryFelExecution = KODI::VIDEO::QualifiedVideoExecution::Process(
      mandatoryFel, felContributors);
  ASSERT_EQ(mandatoryFelExecution.resources.auxiliary.requirement,
            KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED);
  EXPECT_TRUE(mandatoryFelExecution.IsGenerationQualified());
  {
    const auto mandatoryFelAdmission = renderer.AdmitQualifiedExecution(mandatoryFelExecution);
    EXPECT_TRUE(mandatoryFelAdmission.IsAccepted());
  }
  auto missingFelContributor = felContributors;
  missingFelContributor.enhancement.reset();
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(
                   KODI::VIDEO::QualifiedVideoExecution::Process(mandatoryFel,
                                                                  missingFelContributor))
                   .IsAccepted());
  auto foreignFelContributor = felContributors;
  foreignFelContributor.enhancement->identity.packetSequence++;
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(
                   KODI::VIDEO::QualifiedVideoExecution::Process(mandatoryFel,
                                                                  foreignFelContributor))
                   .IsAccepted());
  EXPECT_TRUE(renderManager.CancelPresentation(*p7MelReservation));

  // Restore the P8.1 acknowledgement and output description before its
  // distinct direct-base fallback controls below.
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle,
                                                                    p81CandidateDescription);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(p81Policy.desiredOutput, &*p81ImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

  // The same P8.1 source also has a distinct, explicit Route A policy when this
  // renderer cannot reshape Dolby Vision. Keep it direct and bind it to the
  // same exact candidate/output acknowledgement without attaching RPU processing.
  auto fallbackRenderer = publishedPolicySnapshots.renderer;
  fallbackRenderer.dolbyVision = KODI::VIDEO::DolbyVisionProcessingCapability::NONE;
  const auto fallbackPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
      {p81Source, KODI::VIDEO::SourceScanMode::PROGRESSIVE}, fallbackRenderer,
      publishedPolicySnapshots.display, publishedPolicySnapshots.settings);
  ASSERT_EQ(fallbackPolicy.disposition, KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK);
  ASSERT_EQ(fallbackPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK);
  ASSERT_EQ(fallbackPolicy.safeFallbackExecution,
            KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION);
  ASSERT_EQ(fallbackPolicy.processing.path, KODI::VIDEO::ProcessingPath::DIRECT);
  ASSERT_EQ(fallbackPolicy.processing.dolbyVisionReshape,
            KODI::VIDEO::DolbyVisionReshapeMode::OPTIONAL_SKIP);
  ASSERT_EQ(fallbackPolicy.processing.dynamicMetadata,
            KODI::VIDEO::DynamicMetadataMode::NONE);
  ASSERT_EQ(fallbackPolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  KODI::VIDEO::DirectVideoExecutionAuthorization fallbackAuthorization;
  fallbackAuthorization.identity = p81Identity;
  fallbackAuthorization.handle = p81Reservation->handle;
  fallbackAuthorization.source = p81Source;
  fallbackAuthorization.processing = fallbackPolicy.processing;
  fallbackAuthorization.desiredOutput = fallbackPolicy.desiredOutput;
  fallbackAuthorization.disposition = fallbackPolicy.disposition;
  fallbackAuthorization.execution = fallbackPolicy.execution;
  fallbackAuthorization.safeFallbackExecution = fallbackPolicy.safeFallbackExecution;
  fallbackAuthorization.reason = fallbackPolicy.reason;
  fallbackAuthorization.rendererGeneration = fallbackPolicy.rendererGeneration;
  fallbackAuthorization.rendererExecutionGeneration =
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
  fallbackAuthorization.displayGeneration = fallbackPolicy.displayGeneration;
  fallbackAuthorization.settingsGeneration = fallbackPolicy.settingsGeneration;
  fallbackAuthorization.scanMode = KODI::VIDEO::SourceScanMode::PROGRESSIVE;
  fallbackAuthorization.visibleCrop = {p81Source.layout.cropLeft, p81Source.layout.cropTop,
                                         p81Source.layout.cropRight,
                                         p81Source.layout.cropBottom};
  fallbackAuthorization.displayPeakLuminanceNits =
      publishedPolicySnapshots.display.peakLuminanceNits;
  fallbackAuthorization.outputEnvironment = publishedPolicySnapshots.outputEnvironment;
  ASSERT_TRUE(fallbackAuthorization.IsGenerationQualified());
  {
    const auto fallbackAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Direct(fallbackAuthorization));
    ASSERT_TRUE(fallbackAdmission.IsAccepted());
    ASSERT_TRUE(fallbackAdmission.outputBinding);
    EXPECT_EQ(fallbackAdmission.identity, p81Identity);
    EXPECT_EQ(fallbackAdmission.handle, p81Reservation->handle);
    EXPECT_EQ(fallbackAdmission.outputBinding->owner, bundle.OwnerInstanceIdentity());
    EXPECT_EQ(fallbackAdmission.outputBinding->runtimeGeneration, bundle.Generation());
  }

  auto unprovenBase = fallbackAuthorization;
  unprovenBase.source.dolbyVision->baseLayerCompatibility =
      KODI::VIDEO::DolbyVisionBaseLayerCompatibility::UNPROVEN;
  const auto unprovenAdmission = renderer.AdmitQualifiedExecution(
      KODI::VIDEO::QualifiedVideoExecution::Direct(unprovenBase));
  EXPECT_FALSE(unprovenAdmission.IsAccepted());

  auto missingRpu = p81Request;
  missingRpu.source.dynamicMetadata.dolbyVisionRpu = {};
  const auto missingRpuAdmission = renderer.AdmitQualifiedExecution(
      KODI::VIDEO::QualifiedVideoExecution::Process(missingRpu));
  EXPECT_FALSE(missingRpuAdmission.IsAccepted());
  EXPECT_EQ(missingRpuAdmission.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  ASSERT_TRUE(renderManager.CancelPresentation(*p81Reservation));

  // Restore the original source/output contract before the established HDR10 control continues.
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle,
                                                                    candidateDescription);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  {
    auto candidateLease = executionAuthority->AcquireForOutput(colorPolicy.desiredOutput);
    ASSERT_TRUE(candidateLease);
    EXPECT_EQ(candidateLease.SelectedRoute(),
              VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);
    EXPECT_EQ(candidateLease.Runtime(), &bundle);
    EXPECT_TRUE(executionAuthority->IsCurrent(candidateLease, colorPolicy.desiredOutput));
  }

  const auto reservation = renderManager.ReservePresentation(source);
  ASSERT_TRUE(reservation);
  KODI::VIDEO::VideoColorRenderRequest colorRequest;
  colorRequest.identity = source;
  colorRequest.handle = reservation->handle;
  colorRequest.source = sourceState;
  colorRequest.processing = colorPolicy.processing;
  colorRequest.desiredOutput = colorPolicy.desiredOutput;
  colorRequest.disposition = colorPolicy.disposition;
  colorRequest.execution = colorPolicy.execution;
  colorRequest.safeFallbackExecution = colorPolicy.safeFallbackExecution;
  colorRequest.reason = colorPolicy.reason;
  colorRequest.rendererGeneration = colorPolicy.rendererGeneration;
  colorRequest.rendererExecutionGeneration =
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
  colorRequest.displayGeneration = colorPolicy.displayGeneration;
  colorRequest.settingsGeneration = colorPolicy.settingsGeneration;
  colorRequest.scanMode = KODI::VIDEO::SourceScanMode::PROGRESSIVE;
  colorRequest.displayPeakLuminanceNits = displayCapabilities.peakLuminanceNits;
  colorRequest.outputEnvironment = publishedPolicySnapshots.outputEnvironment;
  ASSERT_TRUE(colorRequest.IsGenerationQualified());

  // The standalone planner check supplies the canonical imported layout. The
  // real RenderManager transport intentionally carries no backend-imported
  // layout; the runtime graph's importer establishes that during submission.
  auto containmentRequest = colorRequest;
  containmentRequest.importedLayout = {
      3, 3, {{{1, 0, 0}, {1, 1, 1}, {1, 1, 1}}}, sourceState.layout.packing};
  const KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field{
      KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL,
      KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FRAME};
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());
  EXPECT_EQ(videoAttachState.renderCalls, 0U);
  EXPECT_EQ(videoAttachState.rgbContainmentCalls, 0U);
  EXPECT_EQ(videoAttachState.outputContainmentCalls, 0U);
  KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderParamsBuilder containmentPlanner;
  EXPECT_TRUE(containmentPlanner.CanUseHdr10Containment(containmentRequest, field));

  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(
      *bundle.VideoGraph(), std::make_unique<Hdr10TestSourceImporter>());

  // RenderManager owns the real qualified ordering: policy transport,
  // renderer output-signal acknowledgement, exact admission, and submission.
  ASSERT_FALSE(bundle.PqPresentationGraph()->CanPresent());
  auto mismatchedDescription = *outputImageDescription;
  mismatchedDescription.range = KODI::VIDEO::OutputColorRange::LIMITED;
  EXPECT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &mismatchedDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  const auto preflightSignal = renderer.SubmitColorOutputSignal(
      colorPolicy.desiredOutput, &*outputImageDescription);
  ASSERT_EQ(preflightSignal, KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED)
      << "outputValid=" << KODI::VIDEO::IsVideoColorOutputStateValid(colorPolicy.desiredOutput)
      << " runtimeGeneration=" << bundle.VideoGraph()->RuntimeGeneration()
      << " attachmentState=" << static_cast<int>(bundle.VideoGraph()->AttachmentState())
      << " accepting=" << bundle.VideoGraph()->IsAcceptingNewWork()
      << " policyPresent=" << bundle.VideoGraph()->OutputPolicy().has_value()
      << " policyEncoding="
      << (bundle.VideoGraph()->OutputPolicy()
              ? static_cast<int>(bundle.VideoGraph()->OutputPolicy()->encoding)
              : -1)
      << " policyPrimaries="
      << (bundle.VideoGraph()->OutputPolicy()
              ? static_cast<int>(bundle.VideoGraph()->OutputPolicy()->outputPrimaries)
              : -1)
      << " targetMode=" << static_cast<int>(colorPolicy.desiredOutput.renderTarget.mode)
      << " graphTargetMode=" << static_cast<int>(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).ColorMode())
      << " signalDecision=" << static_cast<int>(colorPolicy.desiredOutput.outputSignal.decision)
      << " signalEquivalence="
      << static_cast<int>(colorPolicy.desiredOutput.outputSignal.equivalence)
      << " mastering="
      << colorPolicy.desiredOutput.outputSignal.staticMetadata.masteringDisplay.has_value()
      << " contentLight="
      << colorPolicy.desiredOutput.outputSignal.staticMetadata.contentLight.has_value();
  volatile std::atomic_bool stop{false};
  const auto submission = renderManager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, colorPolicy);
  ASSERT_EQ(submission.result, CRenderManager::PictureSubmissionResult::ACCEPTED)
      << "renderCalls=" << videoAttachState.renderCalls
      << " rgbContainment=" << videoAttachState.rgbContainmentCalls
      << " outputContainment=" << videoAttachState.outputContainmentCalls
      << " activeProducerTransaction="
      << KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction();
  EXPECT_EQ(videoAttachState.renderCalls, 1U);
  EXPECT_EQ(videoAttachState.rgbContainmentCalls, 1U);
  EXPECT_EQ(videoAttachState.outputContainmentCalls, 1U);
  EXPECT_FALSE(bundle.PqPresentationGraph()->CanPresent());
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction());
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());

  const auto currentExecutionGeneration =
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
  ASSERT_NE(currentExecutionGeneration, 0U);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

  // SDR→PQ is a distinct video route. It keeps source semantics truthful and
  // consumes the exact VIDEO_GUI application intent and source publication. Use
  // a new frame identity: this is a source reconfiguration while the output
  // contract remains the same PQ VIDEO_GUI target.
  auto sdrToPqRequest = colorRequest;
  const VideoPictureIdentity sdrPictureIdentity{source.epoch, source.sequence + 1,
                                                 source.timelineGeneration};
  const auto sdrReservation = renderManager.ReservePresentation(sdrPictureIdentity);
  ASSERT_TRUE(sdrReservation);
  sdrToPqRequest.identity = sdrPictureIdentity;
  sdrToPqRequest.handle = sdrReservation->handle;
  const KODI::VIDEO::VideoSourceColorEncoding sdrEncoding{
      AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sdrSource = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P, sdrEncoding);
  sdrSource.classification = KODI::VIDEO::VideoSourceClassification::SDR;
  ASSERT_TRUE(sdrSource.IsStructurallyValid());
  sdrToPqRequest.source = sdrSource;
  sdrToPqRequest.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  sdrToPqRequest.processing.colorMap.mode =
      KODI::VIDEO::VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  sdrToPqRequest.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::OFF;
  sdrToPqRequest.processing.colorMap.toneMapParameter = 1.0;
  sdrToPqRequest.desiredOutput.outputSignal.decision =
      KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
  sdrToPqRequest.desiredOutput.outputSignal.equivalence =
      KODI::VIDEO::OutputMetadataEquivalence::NOT_PROVEN;
  sdrToPqRequest.desiredOutput.outputSignal.staticMetadata = {};
  KODI::VIDEO::VideoOutputProcessingIntent sdrToPqIntent;
  sdrToPqIntent.applicationRequest = {
      19, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  sdrToPqIntent.sourceRequirement = {
      KODI::WINDOWING::RuntimeContentRequirement::SDR,
      31,
      sdrPictureIdentity.epoch,
      sdrPictureIdentity.sequence,
      sdrPictureIdentity.timelineGeneration,
      1,
      sdrToPqRequest.rendererExecutionGeneration,
      sdrToPqRequest.rendererGeneration,
      sdrToPqRequest.displayGeneration,
      sdrToPqRequest.settingsGeneration};
  ASSERT_TRUE(sdrToPqRequest.outputEnvironment);
  sdrToPqIntent.outputEnvironment = sdrToPqRequest.outputEnvironment->Identity();
  sdrToPqIntent.outputRange = *sdrToPqRequest.outputEnvironment->range;
  sdrToPqIntent.guiReferenceWhiteNits =
      *sdrToPqRequest.outputEnvironment->guiReferenceWhiteNits;
  sdrToPqIntent.guiReferenceWhiteProvenance =
      sdrToPqRequest.outputEnvironment->guiReferenceWhiteProvenance;
  sdrToPqIntent.preparationIntentGeneration = 37;
  sdrToPqRequest.outputProcessingIntent = sdrToPqIntent;
  ASSERT_TRUE(KODI::VIDEO::IsSdrToPqReferenceWhiteProcessingQualified(sdrToPqRequest));
  const auto sdrOutputImageDescription =
      KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
          sdrToPqRequest.desiredOutput, sdrToPqIntent.outputRange);
  ASSERT_TRUE(sdrOutputImageDescription);
  auto sdrCandidateDescription = CWaylandCandidateImageDescriptionOwner::Prepare(
      descriptionIdentity, *sdrOutputImageDescription, descriptionFactory);
  ASSERT_TRUE(sdrCandidateDescription);
  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(
      bundle, sdrCandidateDescription);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(sdrToPqRequest.desiredOutput,
                                             &*sdrOutputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  EXPECT_TRUE(renderer.AdmitQualifiedExecution(sdrToPqRequest).IsAccepted());
  EXPECT_EQ(sdrToPqRequest.desiredOutput.encoding, colorRequest.desiredOutput.encoding);
  EXPECT_EQ(sdrToPqRequest.desiredOutput.mode, colorRequest.desiredOutput.mode);
  EXPECT_EQ(bundle.VideoGraph()->OutputPolicy()->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);

  auto directSdrToPqRequest = sdrToPqRequest;
  directSdrToPqRequest.outputProcessingIntent.reset();
  directSdrToPqRequest.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  directSdrToPqRequest.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
  directSdrToPqRequest.processing.colorMap.mode =
      KODI::VIDEO::VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(directSdrToPqRequest).IsAccepted());
  ASSERT_TRUE(renderManager.CancelPresentation(*sdrReservation));

  // Reconfigure back to an HDR10 source with a new exact picture identity. The
  // same PQ VIDEO_GUI output acknowledgement remains valid, but the source and
  // processing contract return to the unchanged HDR10-specific route.
  auto hdr10AfterSdrRequest = colorRequest;
  const VideoPictureIdentity hdr10AfterSdrIdentity{source.epoch, source.sequence + 2,
                                                    source.timelineGeneration};
  const auto hdr10AfterSdrReservation = renderManager.ReservePresentation(hdr10AfterSdrIdentity);
  ASSERT_TRUE(hdr10AfterSdrReservation);
  hdr10AfterSdrRequest.identity = hdr10AfterSdrIdentity;
  hdr10AfterSdrRequest.handle = hdr10AfterSdrReservation->handle;
  EXPECT_EQ(hdr10AfterSdrRequest.source.classification,
            KODI::VIDEO::VideoSourceClassification::HDR10);
  EXPECT_EQ(hdr10AfterSdrRequest.source.encoding.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(hdr10AfterSdrRequest.processing.colorMap.mode,
            KODI::VIDEO::VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(hdr10AfterSdrRequest.desiredOutput.encoding,
            KODI::VIDEO::OutputEncoding::PQ_BT2020);
  ASSERT_TRUE(renderManager.CancelPresentation(*hdr10AfterSdrReservation));

  TEST::VulkanRuntimeBundleTestAccess::SetCandidateImageDescription(bundle, candidateDescription);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

  auto staleRendererRequest = hdr10AfterSdrRequest;
  ++staleRendererRequest.rendererExecutionGeneration;
  EXPECT_EQ(renderer.AdmitQualifiedExecution(staleRendererRequest).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_TRUE(renderer.AdmitQualifiedExecution(hdr10AfterSdrRequest).IsAccepted());

  auto unsupportedOutput = colorPolicy.desiredOutput;
  unsupportedOutput.encoding = KODI::VIDEO::OutputEncoding::HLG_BT2020;
  unsupportedOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_HLG;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(unsupportedOutput));
  EXPECT_EQ(renderer.SubmitColorOutputSignal(unsupportedOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(hdr10AfterSdrRequest).IsAccepted());
  EXPECT_EQ(renderer.SubmitColorOutputSignal({}),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(hdr10AfterSdrRequest).IsAccepted());
  EXPECT_EQ(videoAttachState.renderCalls, 1U);

  ASSERT_TRUE(bundle.VideoGraph()->HasPendingSubmission());
  for (unsigned int attempt = 0;
       attempt < 8 && bundle.VideoGraph()->HasPendingSubmission(); ++attempt)
  {
    CompleteTimeline(state);
    // Reconcile the producer submission in isolation. Advancing the whole
    // runtime here while no video frame is published legitimately schedules
    // GUI_ONLY PQ work, which owns the composition target and is unrelated to
    // the VIDEO_GUI composition being qualified below.
    static_cast<void>(bundle.VideoGraph()->ReconcilePendingSubmission());
  }
  EXPECT_FALSE(bundle.VideoGraph()->HasPendingSubmission());
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction());
  EXPECT_EQ(videoAttachState.renderCalls, 1U);
  EXPECT_EQ(videoAttachState.rgbContainmentCalls, 1U);
  EXPECT_EQ(videoAttachState.outputContainmentCalls, 1U);
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current());

  const auto& producerPublication = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current();
  ASSERT_TRUE(producerPublication);
  ASSERT_TRUE(producerPublication->IsStructurallyValid());
  ASSERT_TRUE(producerPublication->signalEnvelope.IsKnown());
  EXPECT_EQ(producerPublication->color.primaries, KODI::VIDEO::GuiColorPrimaries::BT2020);
  EXPECT_TRUE(producerPublication->referenceWhiteIsSdr);
  EXPECT_FLOAT_EQ(producerPublication->signalEnvelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(
      producerPublication->signalEnvelope.maximumLinearComponent,
      KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)));

  const VulkanRuntimeFrameInput::VideoFrame videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));

  KODI::RENDERING::VULKAN::TEST::ScopedVulkanGuiTextureTestServices guiServices;
  NativeRuntimeGuiTexture guiTexture{0x71};
  ASSERT_TRUE(SubmitFreshTexturedGuiFrame(bundle, state, guiTexture));
  auto originalGuiLease = bundle.GuiGraph()->Frame().AcquireCurrentLease();
  ASSERT_TRUE(originalGuiLease);
  const auto originalGuiTarget = originalGuiLease->Identity();
  const auto originalGuiView = originalGuiLease->View();
  ASSERT_TRUE(originalGuiView.IsValid());
  const auto originalGuiContentGeneration = originalGuiView.ContentGeneration();
  const auto originalGuiImageGeneration = originalGuiView.ImageGeneration();
  ASSERT_NE(originalGuiContentGeneration, 0U);
  ASSERT_EQ(bundle.GuiGraph()->Targets().ReleaseUnconsumed(*originalGuiLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), 0U)
      << "the HDR10 VIDEO_GUI frame has not submitted through a split composition executor";
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.fusedOutputDrawCalls, 0U);
  EXPECT_EQ(fusedPqExecutor->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fusedPqExecutor->HasOutputLease());
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_TRUE(bundle.OutputEnvironment());
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_TRUE(input.videoExpected);
  ASSERT_TRUE(input.videoFrame);
  EXPECT_TRUE(input.videoFrame->source.IsPresentationAdmissible());
  EXPECT_TRUE(input.videoFrame->placement.IsStructurallyValid());
  EXPECT_NE(input.videoFrame->rendererExecutionGeneration, 0U);
  EXPECT_NE(input.videoFrame->runtimeGeneration, 0U);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  const auto* exactVideoTarget = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(source);
  ASSERT_TRUE(exactVideoTarget);
  EXPECT_EQ(input.videoFrame->workTicket, exactVideoTarget->workTicket);
  EXPECT_TRUE(exactVideoTarget->IsCurrentFor(bundle.CompositionGraph()->ExecutionContext(), source,
                                             exactVideoTarget->targetGeneration,
                                             exactVideoTarget->imageGeneration));
  const auto videoComposition = bundle.FrameCoordinator()->Advance(input);
  ASSERT_TRUE(videoComposition == VulkanRuntimeFrameCoordinatorStatus::PENDING ||
              videoComposition == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
      << "status=" << static_cast<int>(videoComposition)
      << " guiContent=" << bundle.GuiGraph()->Frame().HasCurrentContent()
      << " coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State());
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::VIDEO_GUI);

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(fusedPqExecutor->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fusedPqExecutor->HasOutputLease());
  EXPECT_FALSE(fusedPqExecutor->HasCompletedResult());
  EXPECT_EQ(bundle.FrameCoordinator()->LastFusedOutputStatusForDiagnostics(),
            std::optional{VulkanFusedOutputExecutorStatus::PENDING});
  EXPECT_STREQ(bundle.FrameCoordinator()->LastFusedOutputFailureForDiagnostics(), "NONE");
  EXPECT_STREQ(bundle.FrameCoordinator()->LastFusedOutputJoinFailureForDiagnostics(), "NONE")
      << "the valid dependent-read route must complete through the fused PQ owner without being "
         "misclassified as a missing source lease";
  const auto* const pqOutput = bundle.PqOutputGraph()->Publication().Current()
                                   ? &*bundle.PqOutputGraph()->Publication().Current()
                                   : nullptr;
  ASSERT_NE(pqOutput, nullptr);
  ASSERT_TRUE(pqOutput->IsValid());
  EXPECT_EQ(pqOutput->videoSourceIdentity, source);
  ASSERT_TRUE(pqOutput->workTicket);
  EXPECT_EQ(pqOutput->workTicket, videoFrame.workTicket);
  EXPECT_EQ(pqOutput->transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(pqOutput->primaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(pqOutput->view.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_TRUE(bundle.PqPresentationGraph()->CanPresent());
  ASSERT_NE(bundle.PqPresentationGraph()->ReadyOutput(), nullptr);

  // Owner progress can revisit the same accepted source/ticket while the GUI content and
  // execution contract are unchanged. It must not record a second composition or PQ command
  // merely because the coordinator has rearmed after completing the first transaction.
  const auto fusedSubmissionsBeforeRepeat = fusedPqExecutor->SubmissionCount();
  const auto pqSubmissionsBeforeRepeat = state.fusedOutputDrawCalls;
  const auto firstReadyOutput = bundle.PqPresentationGraph()->ReadyOutput();
  ASSERT_TRUE(firstReadyOutput);
  const auto firstReadyTarget = firstReadyOutput->view.handle;
  bundle.ProgressNativeFrameWork();
  EXPECT_EQ(fusedPqExecutor->SubmissionCount(), fusedSubmissionsBeforeRepeat);
  EXPECT_EQ(state.fusedOutputDrawCalls, pqSubmissionsBeforeRepeat);
  ASSERT_NE(bundle.PqPresentationGraph()->ReadyOutput(), nullptr);
  EXPECT_EQ(bundle.PqPresentationGraph()->ReadyOutput()->view.handle, firstReadyTarget)
      << "repeated owner progression retains the exact already-produced output instead of "
         "manufacturing another transaction";

  // The coordinator's duplicate gate is exercised directly with the same exact accepted
  // RenderManager ticket and the same completed GUI publication. Acquiring another
  // read lease does not change target identity or content generation, and must not turn the
  // same content into a repaint.
  auto sameContentLease = bundle.GuiGraph()->Frame().AcquireCurrentLease();
  ASSERT_TRUE(sameContentLease);
  const auto sameContentView = sameContentLease->View();
  ASSERT_TRUE(sameContentView.IsValid());
  EXPECT_EQ(sameContentView.ContentGeneration(), originalGuiContentGeneration);
  EXPECT_EQ(sameContentView.ImageGeneration(), originalGuiImageGeneration);
  EXPECT_EQ(sameContentLease->Identity().poolGeneration, originalGuiTarget.poolGeneration);
  EXPECT_EQ(sameContentLease->Identity().slot, originalGuiTarget.slot);
  EXPECT_EQ(sameContentLease->Identity().slotGeneration, originalGuiTarget.slotGeneration);
  ASSERT_EQ(bundle.GuiGraph()->Targets().ReleaseUnconsumed(*sameContentLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto repeatedCoordinatorAdvance = bundle.FrameCoordinator()->Advance(input);
  EXPECT_EQ(repeatedCoordinatorAdvance, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fusedPqExecutor->SubmissionCount(), fusedSubmissionsBeforeRepeat);
  EXPECT_EQ(state.fusedOutputDrawCalls, pqSubmissionsBeforeRepeat);

  EXPECT_EQ(renderer.RetireFrame(reservation->handle, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  auto releaseStatus = renderer.TryReleaseBuffer(reservation->handle);
  for (unsigned int attempt = 0; attempt < 8 && releaseStatus == RendererReleaseStatus::PENDING;
       ++attempt)
  {
    bundle.ProgressNativeFrameWork();
    releaseStatus = renderer.TryReleaseBuffer(reservation->handle);
  }
  EXPECT_EQ(releaseStatus, RendererReleaseStatus::RELEASED);

  // The first direct-PQ frame used the staged-candidate binding above. After the runtime is
  // selected as ACTIVE, a later compatible-base frame must still receive a binding so
  // RenderManager can mint its exact work ticket for the PQ composition chain.
  auto activePqRecord = executionAuthority->CreateRecord(bundleOwner);
  executionAuthority->PublishActiveAndClearCandidate(activePqRecord,
                                                       "TEST_EXACT_PQ_ACTIVATION");
  {
    auto activePqLease =
        executionAuthority->AcquireExecutableForOutput(fallbackPolicy.desiredOutput);
    ASSERT_TRUE(activePqLease);
    EXPECT_EQ(activePqLease.SelectedRoute(), VulkanRuntimeExecutionAuthority::Route::ACTIVE);
    EXPECT_EQ(activePqLease.Runtime(), &bundle);
  }
  ASSERT_EQ(renderer.SubmitColorOutputSignal(fallbackPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

  const VideoPictureIdentity directBaseIdentity{source.epoch, source.sequence + 51,
                                                 source.timelineGeneration};
  const auto directBaseReservation = renderManager.ReservePresentation(directBaseIdentity);
  ASSERT_TRUE(directBaseReservation);
  auto activeFallbackAuthorization = fallbackAuthorization;
  activeFallbackAuthorization.identity = directBaseIdentity;
  activeFallbackAuthorization.handle = directBaseReservation->handle;
  activeFallbackAuthorization.rendererExecutionGeneration =
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
  ASSERT_TRUE(activeFallbackAuthorization.IsGenerationQualified());
  {
    const auto activeFallbackAdmission = renderer.AdmitQualifiedExecution(
        KODI::VIDEO::QualifiedVideoExecution::Direct(activeFallbackAuthorization));
    ASSERT_TRUE(activeFallbackAdmission.IsAccepted());
    ASSERT_TRUE(activeFallbackAdmission.outputBinding)
        << "an ACTIVE exact PQ direct-execution route must carry the output identity needed by "
           "RenderManager's work-ticket issuer";
    EXPECT_EQ(activeFallbackAdmission.identity, directBaseIdentity);
    EXPECT_EQ(activeFallbackAdmission.handle, directBaseReservation->handle);
    EXPECT_EQ(activeFallbackAdmission.outputBinding->owner, bundle.OwnerInstanceIdentity());
    EXPECT_EQ(activeFallbackAdmission.outputBinding->runtimeGeneration, bundle.Generation());
    EXPECT_EQ(activeFallbackAdmission.outputBinding->executionContextGeneration,
              bundle.VideoGraph()->ExecutionContext().contextGeneration);
    EXPECT_EQ(activeFallbackAdmission.outputBinding->presentationGeneration.value,
              bundle.OutputPresentationTargetGeneration());
    EXPECT_EQ(activeFallbackAdmission.outputBinding->presentationIdentity,
              bundle.OutputPresentationTargetIdentity());

  // RenderManager mints its ticket from this exact binding. Exercise the same
  // field transfer here; the physical P8.1 direct-base fixture is a Vulkan
  // hardware-plane source, while this software importer fixture deliberately is not.
    KODI::VIDEO::VideoPresentationWorkTicket activeTicket;
    activeTicket.identity = {1, 2};
    activeTicket.source = directBaseIdentity;
    activeTicket.handle = directBaseReservation->handle;
    activeTicket.timelineGeneration = directBaseIdentity.timelineGeneration;
    activeTicket.schedulerLifecycleGeneration = 1;
    activeTicket.rendererLifecycleGeneration = 1;
    activeTicket.rendererExecutionGeneration = activeFallbackAdmission.rendererExecutionGeneration;
    activeTicket.runtimeOwnerIdentity = activeFallbackAdmission.outputBinding->owner.value;
    activeTicket.runtimeGeneration = activeFallbackAdmission.outputBinding->runtimeGeneration;
    activeTicket.executionContextGeneration =
        activeFallbackAdmission.outputBinding->executionContextGeneration;
    activeTicket.presentationTargetGeneration =
        activeFallbackAdmission.outputBinding->presentationGeneration.value;
    activeTicket.presentationTargetIdentity =
        activeFallbackAdmission.outputBinding->presentationIdentity;
    activeTicket.outputPolicyAuthorityIdentity =
        activeFallbackAdmission.outputBinding->outputPolicy.authorityIdentity;
    activeTicket.outputPolicyGeneration =
        activeFallbackAdmission.outputBinding->outputPolicy.generation;
    activeTicket.rendererPolicyGeneration = fallbackPolicy.rendererGeneration;
    activeTicket.displayPolicyGeneration = fallbackPolicy.displayGeneration;
    activeTicket.settingsPolicyGeneration = fallbackPolicy.settingsGeneration;
    EXPECT_TRUE(activeTicket.IsValid());
    EXPECT_EQ(activeTicket.source, directBaseIdentity);
    EXPECT_EQ(activeTicket.runtimeOwnerIdentity, bundle.OwnerInstanceIdentity().value);
    EXPECT_EQ(activeTicket.runtimeGeneration, bundle.Generation());
    EXPECT_TRUE(renderManager.CancelPresentation(*directBaseReservation));
  }

  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_EQ(renderer.AdmitQualifiedExecution(colorRequest).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  EXPECT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_TRUE(DrainBundle(bundle, state));
  ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
  renderManagerCleanup.Dismiss();
  renderer.UnInit();
  executionAuthority->ClearActive(activePqRecord, "TEST_CLEANUP");
  activePqRecord.reset();
  executionAuthority->ClearCandidate({});
  // The test retains four alternative descriptions across policy transitions.
  // Their owner-thread destruction must finish after the renderer stops using them.
  for (const auto& description : {candidateDescription, p81CandidateDescription,
                                  p7MelCandidateDescription, sdrCandidateDescription})
    static_cast<void>(description->MarkStale());
  descriptionExecutor->Drain();
  for (const auto& description : {candidateDescription, p81CandidateDescription,
                                  p7MelCandidateDescription, sdrCandidateDescription})
  {
    const auto completion = description->GetPhysicalCompletionRecord();
    ASSERT_TRUE(completion);
    EXPECT_TRUE(completion->GetSnapshot().complete);
  }
  bundleOwner.reset();
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       NativeSdrSuccessorUsesIndependentPolicyAndEnvironmentGenerations)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  struct ResetAttachState
  {
    ~ResetAttachState() { g_videoGraphAttachState = nullptr; }
  } resetAttachState;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  auto recipe = TEST::GuiOnlyRecipe();
  VideoColorPolicySnapshots facts;
  facts.hasOutputEnvironment = true;
  facts.outputEnvironment = recipe.outputEnvironment;
  facts.display.hdrOutputRouteEnabled = false;

  const auto initial = system.GetVideoColorPolicyAuthority().Publish(facts);
  ASSERT_TRUE(initial.HasValidGenerations());
  recipe.outputEnvironment = initial.outputEnvironment;

  auto built = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(built.Succeeded());
  ASSERT_TRUE(built.bundle);

  auto& active = *built.bundle;

  ASSERT_TRUE(active.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active.Activate());

  const auto attach = active.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attach.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(active.VideoGraph(), nullptr);
  ASSERT_TRUE(active.OutputEnvironment());
  ASSERT_TRUE(active.OutputPolicy());

  auto& authority = system.GetPresentationTargetAuthority();
  const auto target = active.OutputPresentationTargetIdentity();
  const auto activeGeneration = authority.BeginPreparing(target);
  ASSERT_TRUE(activeGeneration);

  const PresentationTargetActivationEvidence evidence{
      *activeGeneration, target,
      PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};

  const auto activation = authority.PrepareActivation(evidence, std::nullopt);
  ASSERT_TRUE(activation);
  ASSERT_EQ(authority.CommitActivation(*activation),
            PresentationTargetCoordinatorResult::ACCEPTED);

  // A new video policy changes processing without changing the physical
  // SDR output environment's settings facts.
  facts.settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  facts.settings.toneMapParameter = 0.5F;

  const auto policyChanged =
      system.GetVideoColorPolicyAuthority().Publish(facts);

  ASSERT_NE(policyChanged.settings.generation, initial.settings.generation);
  ASSERT_EQ(policyChanged.outputEnvironment.Identity(),
            initial.outputEnvironment.Identity());

  // Concurrent display observation advances the display generation.
  // Range/reference-white facts and the environment settings identity
  // remain unchanged.
  facts.display.peakLuminanceNits = 999.0F;

  const auto current =
      system.GetVideoColorPolicyAuthority().Publish(facts);

  ASSERT_NE(current.display.generation, initial.display.generation);
  ASSERT_NE(current.settings.generation,
            current.outputEnvironment.settingsGeneration);
  ASSERT_FALSE(current.display.hdrOutputRouteEnabled);

  auto desired = recipe;
  desired.outputPolicy = *active.OutputPolicy();
  desired.outputEnvironment = current.outputEnvironment;
  desired.videoRequest = VideoGraphAttachRequest();
  desired.outputTransitionCorrelation.reset();

  desired.runtimeOutputRequest = RuntimeOutputRequest{
      21, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::VIDEO_GUI};

  const auto successorGeneration = authority.BeginPreparing(target);
  ASSERT_TRUE(successorGeneration);

  auto& intent = desired.videoOutputPreparationIntent.emplace();
  intent.sourceIdentity = {9, 41, 3};
  intent.intentGeneration = 7;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = current.renderer.generation;
  intent.displayPolicyGeneration = current.display.generation;
  intent.settingsPolicyGeneration = current.settings.generation;
  intent.outputPolicyAuthorityIdentity = desired.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = desired.outputPolicy.generation;
  intent.presentationTargetGeneration = *successorGeneration;
  intent.presentationTargetIdentity = target;
  intent.desiredEncoding = OutputEncoding::SDR_BT709;
  intent.desiredMode = VideoOutputMode::SDR;
  intent.desiredOutputState.encoding = intent.desiredEncoding;
  intent.desiredOutputState.mode = intent.desiredMode;
  intent.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
      OutputColorTransfer::SDR, target.output.range, {}};

  ASSERT_TRUE(intent.IsValid());

  const auto readiness = [&](const VulkanNativeRuntimeRecipe& candidate)
  {
    return WaylandVulkanOutputRealizationTestAccess::EvaluateCandidateBuildReadiness(
        system, active, candidate,
        TEST::GuiOnlySnapshot(candidate, target.drawable.value));
  };

  GTEST_LOG_(INFO)
      << "SDR_GENERATION_DOMAINS"
      << " policy=" << current.settings.generation
      << " environment=" << current.outputEnvironment.settingsGeneration;

  EXPECT_EQ(readiness(desired), CandidateBuildReadiness::READY)
      << "SDR_INDEPENDENT_GENERATIONS_MUST_BUILD";

  auto stalePolicy = desired;
  stalePolicy.videoOutputPreparationIntent->settingsPolicyGeneration += 100;
  EXPECT_EQ(readiness(stalePolicy), CandidateBuildReadiness::WAITING);

  auto staleEnvironment = desired;
  staleEnvironment.outputEnvironment.settingsGeneration += 100;
  EXPECT_EQ(readiness(staleEnvironment), CandidateBuildReadiness::WAITING);

  auto wrongTarget = desired;
  ++wrongTarget.videoOutputPreparationIntent->presentationTargetGeneration.value;
  EXPECT_EQ(readiness(wrongTarget), CandidateBuildReadiness::WAITING);

  const auto targets = authority.Snapshot();
  ASSERT_TRUE(targets.active);
  ASSERT_TRUE(targets.preparing);
  EXPECT_EQ(targets.active->generation, *activeGeneration);
  EXPECT_EQ(targets.preparing->generation, *successorGeneration);

  ASSERT_TRUE(active.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(active, state));
  ASSERT_TRUE(active.DetachVideoGraph());
  ASSERT_TRUE(active.BeginRetire());
  ASSERT_TRUE(active.FinishRetire());

  GTEST_LOG_(INFO) << "SDR_GENERATION_DOMAIN_GATE_EXERCISED";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     WaylandHostStagesEnvironmentOnlySdrVideoSuccessorBesideActiveRuntime)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  auto& transitionService = system.GetVideoOutputTransitionService();
  KODI::VIDEO::OutputPresentationAuthorization authorization{
      OutputAuthorizationOwner::SYSTEM_NEUTRAL,
      {},
      RenderFrameHandle::ReservedPresentation(),
      1,
      1,
      1,
      std::nullopt};
  VideoOutputContracts promotedContracts;
  promotedContracts.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
  promotedContracts.metadata = {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                                OutputColorTransfer::SDR, OutputColorRange::FULL, {}};
  promotedContracts.target.encoding = OutputEncoding::SDR_BT709;
  promotedContracts.target.primaries = OutputColorPrimaries::BT709;
  promotedContracts.target.transfer = OutputColorTransfer::SDR;
  promotedContracts.target.width = 64;
  promotedContracts.target.height = 36;
  promotedContracts.target.executionContextGeneration = 1;
  promotedContracts.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F,
                           OutputColorRange::FULL};
  promotedContracts.participants = OutputParticipantComposition::VIDEO_GUI;
  promotedContracts.outputWidth = 64;
  promotedContracts.outputHeight = 36;
  promotedContracts.executionContextGeneration = 1;
  KODI::VIDEO::OutputCoordinatorResult promotedRequest;
  {
    std::scoped_lock serviceLock(transitionService.Mutex());
    auto& coordinator = CTestVulkanNativeTransportAccess::Coordinator(
        transitionService.Authority());
    promotedRequest = coordinator.Request(authorization, promotedContracts, 100);
    ASSERT_EQ(promotedRequest.code, OutputCoordinatorResultCode::REQUESTED);
    ASSERT_TRUE(promotedRequest.correlation);
    KODI::VIDEO::OutputResourceTokens prerequisites;
    prerequisites.metadata = KODI::VIDEO::OutputResourceRequirement::Ready(
        KODI::VIDEO::OutputResourceToken{11});
    prerequisites.target = KODI::VIDEO::OutputResourceRequirement::Ready(
        KODI::VIDEO::OutputResourceToken{12});
    prerequisites.gui = KODI::VIDEO::OutputResourceRequirement::Ready(
        KODI::VIDEO::OutputResourceToken{13});
    ASSERT_EQ(coordinator.MarkReady(promotedRequest.transitionGeneration, prerequisites).code,
              OutputCoordinatorResultCode::READY);
    const auto attempt = coordinator.BeginDestructiveActivation(
        promotedRequest.transitionGeneration);
    ASSERT_EQ(attempt.code, OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED);
    ASSERT_TRUE(attempt.activationAttemptGeneration);
    ASSERT_EQ(coordinator
                  .RecordPreviousSurfaceDisposition(
                      promotedRequest.transitionGeneration,
                      *attempt.activationAttemptGeneration,
                      PreviousSurfaceDisposition::NOT_PRESENT)
                  .code,
              OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED);
    ASSERT_EQ(coordinator
                  .Activate(promotedRequest.transitionGeneration,
                            KODI::VIDEO::OutputResourceToken{14},
                            *attempt.activationAttemptGeneration)
                  .code,
              OutputCoordinatorResultCode::ACTIVATED);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->transitionProvenance, promotedRequest.correlation);
    EXPECT_FALSE(coordinator.GetPending());
  }

  auto historicalRecipe = TEST::GuiOnlyRecipe();
  historicalRecipe.outputTransitionCorrelation = promotedRequest.correlation;
  auto build = TEST::BuildGuiOnlyRuntime(state, 1, historicalRecipe);
  ASSERT_TRUE(build.Succeeded());

  auto activeOwner =
      std::shared_ptr<VulkanRuntimeBundle>{std::move(build.bundle)};
  ASSERT_NE(activeOwner, nullptr);

  auto& active = *activeOwner;

  ASSERT_TRUE(active.OutputTransitionProvenance());
  EXPECT_EQ(active.OutputTransitionProvenance(), historicalRecipe.outputTransitionCorrelation);

  ASSERT_TRUE(active.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active.Activate());
  ASSERT_TRUE(active.IsActive());
  ASSERT_TRUE(active.CanAcceptNewWork());

  const auto attach = active.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attach.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(active.VideoGraph(), nullptr);
  ASSERT_TRUE(active.VideoGraph()->IsAcceptingNewWork());

  ASSERT_TRUE(active.OutputPolicy());
  ASSERT_TRUE(active.OutputEnvironment());
  ASSERT_EQ(active.OutputPolicy()->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::SDR);
  ASSERT_EQ(active.OutputPolicy()->outputPrimaries,
            KODI::VIDEO::OutputColorPrimaries::BT709);

  auto& presentationAuthority = system.GetPresentationTargetAuthority();
  const auto activeTargetGeneration =
      presentationAuthority.BeginPreparing(active.OutputPresentationTargetIdentity());
  ASSERT_TRUE(activeTargetGeneration);
  const PresentationTargetActivationEvidence activeEvidence{
      *activeTargetGeneration, active.OutputPresentationTargetIdentity(),
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto activeTicket = presentationAuthority.PrepareActivation(activeEvidence, std::nullopt);
  ASSERT_TRUE(activeTicket);
  ASSERT_EQ(presentationAuthority.CommitActivation(*activeTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);

  auto desired = TEST::GuiOnlyRecipe();

  // Preserve the exact physical SDR policy and native realization. Only the
  // immutable output-environment identity changes.
  desired.outputPolicy = *active.OutputPolicy();
  desired.outputEnvironment = *active.OutputEnvironment();
  ++desired.outputEnvironment.settingsGeneration;
  desired.videoRequest = VideoGraphAttachRequest();
  desired.outputTransitionCorrelation.reset();

  ASSERT_NE(active.OutputEnvironment()->Identity(),
            desired.outputEnvironment.Identity());

  auto snapshot = TEST::GuiOnlySnapshot(desired, 1);

  EXPECT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::
          CanPrepareSuccessorWhileActive(system, active, desired, snapshot));

  // The output coordinator attaches real activation provenance once the
  // prepared S/I/T/G tuple is accepted. That provenance must not reclassify
  // this same-policy SDR environment successor into destructive replacement.
  auto correlated = desired;
  correlated.outputTransitionCorrelation.emplace();
  correlated.outputTransitionCorrelation->coordinatorLifetimeIdentity.value = 1;
  correlated.outputTransitionCorrelation->transitionGeneration = 1;
  ASSERT_TRUE(correlated.outputTransitionCorrelation->IsValid());

  auto correlatedSnapshot = TEST::GuiOnlySnapshot(correlated, 1);

  EXPECT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::
          CanPrepareSuccessorWhileActive(
              system, active, correlated, correlatedSnapshot));

  // A qualified incoming HDR picture may stage an execution-only PQ video successor beside this
  // physically ACTIVE SDR runtime. The intent is exact candidate provenance; it does not grant a
  // presentation correlation or change the active target.
  ASSERT_TRUE(PublishOutputEnvironment(system, desired));
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020));
  auto pqPreparation = desired;
  pqPreparation.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  pqPreparation.outputTransitionCorrelation.reset();
  pqPreparation.videoRequest = VideoGraphAttachRequest();
  pqPreparation.videoOutputPreparationIntent.emplace();
  auto& intent = *pqPreparation.videoOutputPreparationIntent;
  intent.sourceIdentity = {9, 41, 3};
  intent.intentGeneration = 7;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = 13;
  intent.displayPolicyGeneration = pqPreparation.outputEnvironment.displayGeneration;
  intent.settingsPolicyGeneration = pqPreparation.outputEnvironment.settingsGeneration;
  intent.outputPolicyAuthorityIdentity = pqPreparation.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = pqPreparation.outputPolicy.generation;
  intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  intent.desiredOutputState = MakePqOutputState();
  auto pqPreparationSnapshot = TEST::GuiOnlySnapshot(pqPreparation, 1);
  const auto pqTarget =
      NominatePqPresentationTarget(system, pqPreparation, pqPreparationSnapshot);
  ASSERT_TRUE(pqTarget);
  intent.presentationTargetGeneration = pqTarget->generation;
  intent.presentationTargetIdentity = pqTarget->identity;
  intent.outputImageDescription = MakePqDescriptionContract(pqTarget->identity.output.range);
  ASSERT_TRUE(intent.IsValid());
  const auto targetState = presentationAuthority.Snapshot();
  ASSERT_TRUE(targetState.active);
  ASSERT_TRUE(targetState.preparing);
  EXPECT_EQ(targetState.active->identity.output.surfaceEncoding,
            KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_EQ(targetState.preparing->identity.output.surfaceEncoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, pqPreparation, pqPreparationSnapshot));

  auto stalePqPreparation = pqPreparation;
  ++stalePqPreparation.videoOutputPreparationIntent->outputPolicyGeneration;
  auto stalePqPreparationSnapshot = TEST::GuiOnlySnapshot(stalePqPreparation, 1);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, stalePqPreparation, stalePqPreparationSnapshot));

  // This qualification is intentionally narrow. With no environment change,
  // there is no environment-only successor to stage.
  auto unchanged = desired;
  unchanged.outputEnvironment = *active.OutputEnvironment();
  auto unchangedSnapshot = TEST::GuiOnlySnapshot(unchanged, 1);

  EXPECT_FALSE(
      WaylandVulkanOutputRealizationTestAccess::
          CanPrepareSuccessorWhileActive(
              system, active, unchanged, unchangedSnapshot));

  // After renderer detach, the runtime may retain its now-idle graph object
  // until normal retirement. With video intent removed and no RenderManager
  // owner, a system-neutral environment update is nevertheless a non-video
  // successor and must not wait for video collector readiness.
  auto noVideoRequest = desired;
  noVideoRequest.videoRequest.reset();
  noVideoRequest.videoOutputPreparationIntent.reset();
  auto noVideoSnapshot = TEST::GuiOnlySnapshot(noVideoRequest, 1);

  EXPECT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::
          CanPrepareSuccessorWhileActive(
              system, active, noVideoRequest, noVideoSnapshot));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "QUALIFIED_COEXISTENCE");

  // The exact presentation-owned REQUESTED transition may stage its own video successor. The
  // correlation, source tuple, policy generations, target use and physical contract all come
  // from this fixture's nominated PREPARING target and immutable preparation intent.
  const auto& pqIntent = *pqPreparation.videoOutputPreparationIntent;
  const PresentationTargetUseCorrelation pqUse{pqIntent.presentationTargetGeneration,
                                               pqIntent.presentationTargetIdentity};
  OutputPresentationAuthorization pendingAuthorization{
      OutputAuthorizationOwner::PRESENTATION,
      pqIntent.sourceIdentity,
      RenderFrameHandle{1, 1},
      pqIntent.rendererPolicyGeneration,
      pqIntent.displayPolicyGeneration,
      pqIntent.settingsPolicyGeneration,
      pqUse};
  VideoOutputContracts pendingContracts;
  pendingContracts.surface = {OutputSurfaceEncoding::PQ, 10, pqUse.targetIdentity.output.range};
  pendingContracts.metadata = *pqIntent.outputImageDescription;
  pendingContracts.target = {
      pqIntent.desiredEncoding,
      OutputColorPrimaries::BT2020,
      OutputColorTransfer::PQ,
      pqUse.targetIdentity.output.range,
      pqIntent.desiredOutputState.renderTarget.minimumLuminanceNits,
      pqIntent.desiredOutputState.renderTarget.peakLuminanceNits,
      pqIntent.desiredOutputState.renderTarget.luminanceSource,
      static_cast<uint32_t>(pqPreparationSnapshot.guiExtent.width),
      static_cast<uint32_t>(pqPreparationSnapshot.guiExtent.height),
      VideoRenderTargetFormat::RGBA16_FLOAT,
      1};
  pendingContracts.gui = {
      GuiCompositeEncoding::SDR_IN_PQ,
      pqPreparation.outputEnvironment.guiReferenceWhiteNits.value_or(203.0F),
      pqUse.targetIdentity.output.range};
  pendingContracts.participants = OutputParticipantComposition::VIDEO_GUI;
  pendingContracts.videoRenderTargetRequired = true;
  pendingContracts.outputWidth = pendingContracts.target.width;
  pendingContracts.outputHeight = pendingContracts.target.height;
  pendingContracts.executionContextGeneration =
      pendingContracts.target.executionContextGeneration;
  KODI::VIDEO::OutputCoordinatorResult pendingResult;
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    pendingResult = CTestVulkanNativeTransportAccess::Coordinator(transitionService.Authority()).Request(
        pendingAuthorization, pendingContracts, 100);
  }
  ASSERT_EQ(pendingResult.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(pendingResult.correlation);
  auto exactPqSuccessor = pqPreparation;
  exactPqSuccessor.outputTransitionCorrelation = pendingResult.correlation;
  const auto exactPqSnapshot = TEST::GuiOnlySnapshot(exactPqSuccessor, 1);
  // This fixture intentionally has no live RenderManager source execution. Even a syntactically
  // exact coordinator request cannot borrow the real path's current source/ticket authority.
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, exactPqSuccessor, exactPqSnapshot));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "OUTPUT_TRANSITION_PENDING_SOURCE_EXECUTION_NOT_CURRENT");

  auto foreignCorrelation = exactPqSuccessor;
  ++foreignCorrelation.outputTransitionCorrelation->transitionGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, foreignCorrelation, TEST::GuiOnlySnapshot(foreignCorrelation, 1)));
  auto wrongSource = exactPqSuccessor;
  ++wrongSource.videoOutputPreparationIntent->sourceIdentity.sequence;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, wrongSource, TEST::GuiOnlySnapshot(wrongSource, 1)));
  auto wrongTarget = exactPqSuccessor;
  ++wrongTarget.videoOutputPreparationIntent->presentationTargetGeneration.value;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, wrongTarget, TEST::GuiOnlySnapshot(wrongTarget, 1)));

  // A newer desired frame which remains blocked by the same exact pending transition must not
  // emit another diagnostic entry. The pending correlation, contract, physical owners and blocker
  // are unchanged; only frame-local desired-source identity advances.
  const auto blockedTransitionDiagnostic =
      WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateDiagnosticKey(system);
  ASSERT_FALSE(blockedTransitionDiagnostic.empty());
  ++wrongSource.videoOutputPreparationIntent->sourceIdentity.sequence;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, wrongSource, TEST::GuiOnlySnapshot(wrongSource, 1)));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "OUTPUT_TRANSITION_PENDING_SOURCE_EXECUTION_NOT_CURRENT");
  const auto repeatedBlockedDiagnostic =
      WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateDiagnosticKey(system);
  EXPECT_EQ(repeatedBlockedDiagnostic, blockedTransitionDiagnostic);

  // A live REQUESTED transition belonging to another desired recipe still blocks that recipe.
  // In particular, physical-policy compatibility alone cannot turn a GUI_ONLY request into the
  // correlated VIDEO_GUI transition.
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, noVideoRequest, noVideoSnapshot));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "OUTPUT_TRANSITION_PENDING_PREPARATION_INTENT_INVALID");
  std::optional<PendingOutputRecord> coordinatorPending;
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    coordinatorPending =
        transitionService.Authority().Coordinator().GetPending();
  }
  ASSERT_TRUE(coordinatorPending);
  EXPECT_EQ(coordinatorPending->state, PendingOutputState::REQUESTED);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, noVideoRequest, noVideoSnapshot));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "OUTPUT_TRANSITION_PENDING_PREPARATION_INTENT_INVALID");

  // Cancellation is an explicit coordinator resolution, not elapsed-time recovery. Once the
  // owner settles that exact pending request, the same otherwise-qualified non-video route is
  // admitted and produces one distinct resolution diagnostic.
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    EXPECT_TRUE(CTestVulkanNativeTransportAccess::Coordinator(transitionService.Authority())
                    .RequalifyActive());
  }
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    EXPECT_FALSE(transitionService.Authority().Coordinator().GetPending());
  }
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, noVideoRequest, noVideoSnapshot));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "QUALIFIED_COEXISTENCE");
  EXPECT_NE(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateDiagnosticKey(system),
            repeatedBlockedDiagnostic);

  // An SDR picture executed on the active SDR runtime commits its own GUI_ONLY -> VIDEO_GUI
  // contract change. The SDR environment successor carrying that exact correlation owns it and
  // may stage; a foreign correlation, or the same request after activation reservation, may not.
  OutputPresentationAuthorization sdrVideoAuthorization{
      OutputAuthorizationOwner::PRESENTATION, {9, 50, 3}, RenderFrameHandle{1, 2}, 1, 1, 1,
      std::nullopt};
  auto sdrVideoContracts = promotedContracts;
  sdrVideoContracts.videoRenderTargetRequired = true;
  ASSERT_TRUE(active.OutputEnvironment()->range);
  sdrVideoContracts.surface.range = *active.OutputEnvironment()->range;
  KODI::VIDEO::OutputCoordinatorResult sdrPending;
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    sdrPending = CTestVulkanNativeTransportAccess::Coordinator(transitionService.Authority()).Request(
        sdrVideoAuthorization, sdrVideoContracts, 100, true);
  }
  ASSERT_EQ(sdrPending.code, OutputCoordinatorResultCode::REQUESTED);
  ASSERT_TRUE(sdrPending.correlation);
  auto sdrVideoSuccessor = desired;
  sdrVideoSuccessor.outputTransitionCorrelation = sdrPending.correlation;
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, sdrVideoSuccessor, TEST::GuiOnlySnapshot(sdrVideoSuccessor, 1)));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system),
            "QUALIFIED_COEXISTENCE");

  auto foreignSdrVideoSuccessor = sdrVideoSuccessor;
  ++foreignSdrVideoSuccessor.outputTransitionCorrelation->transitionGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, foreignSdrVideoSuccessor,
      TEST::GuiOnlySnapshot(foreignSdrVideoSuccessor, 1)));

  // Without the environment change there is no SDR successor route to own the transition.
  auto unchangedSdrVideoSuccessor = sdrVideoSuccessor;
  unchangedSdrVideoSuccessor.outputEnvironment = *active.OutputEnvironment();
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::CanPrepareSuccessorWhileActive(
      system, active, unchangedSdrVideoSuccessor,
      TEST::GuiOnlySnapshot(unchangedSdrVideoSuccessor, 1)));
  {
    auto& transitionService = system.GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    EXPECT_TRUE(CTestVulkanNativeTransportAccess::Coordinator(transitionService.Authority())
                    .RequalifyActive());
  }

  ASSERT_TRUE(active.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(active, state));
  ASSERT_TRUE(active.DetachVideoGraph());
  ASSERT_TRUE(active.BeginRetire());
  ASSERT_TRUE(active.FinishRetire());

  activeOwner.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     NativeSdrCandidatePublishesSemanticMetadataWithoutPqResource)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      21, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  auto built = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(built.Succeeded());
  ASSERT_TRUE(built.bundle);
  auto& runtime = *built.bundle;
  ASSERT_TRUE(runtime.WaylandTarget());
  ASSERT_TRUE(runtime.CompositionGraph());
  ASSERT_FALSE(runtime.CandidateImageDescription());
  ASSERT_FALSE(runtime.PqOutputContract());
  ASSERT_TRUE(runtime.OutputPolicy());
  ASSERT_TRUE(runtime.OutputEnvironment());
  ASSERT_EQ(runtime.OutputPolicy()->encoding, OutputSurfaceEncoding::SDR);

  VulkanVideoOutputPreparationIntent intent;
  intent.sourceIdentity = {9, 41, 3};
  intent.intentGeneration = 7;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = 13;
  intent.displayPolicyGeneration = runtime.OutputEnvironment()->displayGeneration;
  intent.settingsPolicyGeneration = runtime.OutputEnvironment()->settingsGeneration;
  intent.outputPolicyAuthorityIdentity = runtime.OutputPolicy()->authorityIdentity;
  intent.outputPolicyGeneration = runtime.OutputPolicy()->generation;
  intent.presentationTargetGeneration =
      PresentationTargetGeneration{runtime.OutputPresentationTargetGeneration()};
  intent.presentationTargetIdentity = runtime.OutputPresentationTargetIdentity();
  intent.desiredEncoding = OutputEncoding::SDR_BT709;
  intent.desiredMode = VideoOutputMode::SDR;
  intent.desiredOutputState.encoding = intent.desiredEncoding;
  intent.desiredOutputState.mode = intent.desiredMode;
  intent.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      intent.presentationTargetIdentity.output.range, {}};
  ASSERT_TRUE(intent.IsValid());

  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::PublishVideoCandidatePreparationFactsForTesting(
      system, runtime, intent));
  const VideoOutputPreparationCandidateScope expectedScope{
      intent.sourceIdentity,
      intent.intentGeneration,
      intent.rendererPolicyGeneration,
      intent.displayPolicyGeneration,
      intent.settingsPolicyGeneration,
      intent.presentationTargetGeneration,
      intent.presentationTargetIdentity,
      runtime.OwnerInstanceIdentity(),
      runtime.Generation(),
      {runtime.OutputPolicy()->authorityIdentity, runtime.OutputPolicy()->generation},
      runtime.OutputEnvironment()->Identity(),
      runtime.CompositionGraph()->ExecutionContext().contextGeneration,
      0,
      intent.desiredOutputState};
  ASSERT_TRUE(expectedScope.IsValid());
  const auto mask = system.GetVideoOutputPreparationAuthority().CandidateStoredComponentMask(
      expectedScope);
  ASSERT_TRUE(mask);
  EXPECT_EQ(*mask,
            static_cast<OutputPreparationComponentMask>(
                static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
                static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
                static_cast<uint8_t>(OutputPreparationComponentMask::GUI)));
  EXPECT_EQ(system.GetVideoOutputPreparationAuthority().CandidateScope(), expectedScope);
  EXPECT_FALSE(system.GetVideoOutputPreparationAuthority()
                   .PreparedCandidateFrameAuthorization());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ActiveNativeSdrVideoGuiIntentRequalifiesForLiveDrawableSuccessor)
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;
  using KODI::WINDOWING::RuntimeOutputDomain;
  using KODI::WINDOWING::RuntimeOutputParticipants;
  using KODI::WINDOWING::RuntimeOutputRequest;
  using KODI::WINDOWING::PresentationDrawableGeneration;
  using KODI::WINDOWING::PresentationSurfaceIdentity;
  using KODI::WINDOWING::PresentationGeneration;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::SDR,
                                                      OutputColorPrimaries::BT709));

  auto recipe = KODI::RENDERING::VULKAN::TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  recipe.runtimeOutputRequest = RuntimeOutputRequest{
      21, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::VIDEO_GUI};
  recipe.videoRequest = VideoGraphAttachRequest();
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));
  const auto initialPolicy = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(initialPolicy);
  auto changedPolicy = *initialPolicy;
  changedPolicy.settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  changedPolicy.settings.toneMapParameter = 0.5F;
  const auto publishedPolicy = system.GetVideoColorPolicyAuthority().Publish(changedPolicy);
  ASSERT_TRUE(publishedPolicy.HasValidGenerations());
  ASSERT_NE(publishedPolicy.settings.generation, initialPolicy->settings.generation);
  ASSERT_EQ(publishedPolicy.outputEnvironment.Identity(),
            initialPolicy->outputEnvironment.Identity());
  ASSERT_NE(publishedPolicy.settings.generation,
            publishedPolicy.outputEnvironment.settingsGeneration);
  recipe.outputEnvironment = publishedPolicy.outputEnvironment;

  const auto surface = PresentationSurfaceIdentity{1};
  ASSERT_EQ(system.PublishGuiPresentationTarget(surface, PresentationDrawableGeneration{1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto& authority = system.GetPresentationTargetAuthority();
  auto targets = authority.Snapshot();
  ASSERT_TRUE(targets.preparing);
  ASSERT_FALSE(targets.active);
  const PresentationTargetActivationEvidence initialEvidence{
      targets.preparing->generation, targets.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto initialTicket = authority.PrepareActivation(initialEvidence, std::nullopt);
  ASSERT_TRUE(initialTicket);
  ASSERT_EQ(authority.CommitActivation(*initialTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  targets = authority.Snapshot();
  ASSERT_TRUE(targets.active);
  ASSERT_FALSE(targets.preparing);
  ASSERT_EQ(targets.active->lifecycle, PresentationTargetLifecycle::ACTIVE);

  TEST::NativeGraphState activeState;
  VideoGraphAttachState videoAttachState;
  struct ScopedVideoAttachBinding
  {
    VideoGraphAttachState* previous{g_videoGraphAttachState};
    explicit ScopedVideoAttachBinding(VideoGraphAttachState& state)
    {
      g_videoGraphAttachState = &state;
    }
    ~ScopedVideoAttachBinding() { g_videoGraphAttachState = previous; }
  } videoAttachBinding{videoAttachState};
  auto activeBuild = TEST::BuildGuiOnlyRuntime(activeState, 1, recipe, {3840, 2160});
  ASSERT_TRUE(activeBuild.Succeeded());
  ASSERT_TRUE(activeBuild.bundle->VideoGraph());
  ASSERT_EQ(activeBuild.bundle->OutputPresentationTargetGeneration(),
            targets.active->generation.value);
  ASSERT_EQ(activeBuild.bundle->OutputPresentationTargetIdentity(), targets.active->identity);
  ASSERT_TRUE(activeBuild.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(activeBuild.bundle->Activate());
  ASSERT_TRUE(activeBuild.bundle->IsActive());

  VulkanVideoOutputPreparationIntent intent;
  intent.sourceIdentity = {9, 41, 3};
  intent.intentGeneration = 7;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = publishedPolicy.renderer.generation;
  intent.displayPolicyGeneration = publishedPolicy.display.generation;
  intent.settingsPolicyGeneration = publishedPolicy.settings.generation;
  intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = recipe.outputPolicy.generation;
  intent.presentationTargetGeneration = targets.active->generation;
  intent.presentationTargetIdentity = targets.active->identity;
  intent.desiredEncoding = OutputEncoding::SDR_BT709;
  intent.desiredMode = VideoOutputMode::SDR;
  intent.desiredOutputState.encoding = intent.desiredEncoding;
  intent.desiredOutputState.mode = intent.desiredMode;
  intent.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      targets.active->identity.output.range, {}};
  ASSERT_TRUE(intent.IsValid());
  recipe.videoOutputPreparationIntent = intent;

  // This models the production sequence: keep the exact ACTIVE VIDEO_GUI predecessor, then
  // publish the replacement 4096x2160 drawable while all output-policy facts remain equal.
  const auto preparingResult = system.PublishGuiPresentationTarget(
      surface, PresentationDrawableGeneration{2});
  ASSERT_EQ(preparingResult, PresentationTargetCoordinatorResult::ACCEPTED);
  const auto successorTargets = authority.Snapshot();
  ASSERT_TRUE(successorTargets.active);
  ASSERT_TRUE(successorTargets.preparing);
  ASSERT_FALSE(successorTargets.retiring);
  EXPECT_EQ(successorTargets.active->identity, intent.presentationTargetIdentity);
  EXPECT_EQ(successorTargets.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(successorTargets.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_NE(successorTargets.preparing->identity.drawable,
            successorTargets.active->identity.drawable);
  EXPECT_EQ(successorTargets.preparing->identity.output,
            successorTargets.active->identity.output);

  auto rebound = WaylandVulkanOutputRealizationTestAccess::
      RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
          system, intent, *successorTargets.active, *successorTargets.preparing);
  ASSERT_TRUE(rebound);
  EXPECT_EQ(rebound->sourceIdentity, intent.sourceIdentity);
  EXPECT_EQ(rebound->intentGeneration, intent.intentGeneration);
  EXPECT_EQ(rebound->rendererLifecycleGeneration, intent.rendererLifecycleGeneration);
  EXPECT_EQ(rebound->rendererExecutionGeneration, intent.rendererExecutionGeneration);
  EXPECT_EQ(rebound->rendererPolicyGeneration, intent.rendererPolicyGeneration);
  EXPECT_EQ(rebound->outputPolicyAuthorityIdentity, intent.outputPolicyAuthorityIdentity);
  EXPECT_EQ(rebound->outputPolicyGeneration, intent.outputPolicyGeneration);
  EXPECT_EQ(rebound->presentationTargetGeneration, successorTargets.preparing->generation);
  EXPECT_EQ(rebound->presentationTargetIdentity, successorTargets.preparing->identity);

  TEST::NativeGraphState nativeState;
  TEST::ScopedNativeGraphStateBinding nativeStateBinding{nativeState};

  const auto buildSuccessor = [&](const VulkanVideoOutputPreparationIntent& candidateIntent) {
    auto candidateRecipe = recipe;
    candidateRecipe.videoOutputPreparationIntent = candidateIntent;
    auto snapshot = TEST::GuiOnlySnapshot(candidateRecipe, 2);
    snapshot.geometry = {{4096, 2160}, {4096, 2160}, {4096, 2160}, 1.0,
                         PresentationGeneration{2}, PresentationDrawableGeneration{2}};
    snapshot.guiExtent = {4096, 2160};
    nativeState.surfaceExtent = {4096, 2160};
    nativeState.draw.maxImageExtent = {4096, 2160, 1};
    const auto nativeApis = TEST::NativeApis();
    const auto resolver = [&system, &candidateIntent, &candidateRecipe, &nativeApis](
                              VulkanRuntimeBundle& candidate,
                              const VulkanNativeRuntimeSnapshot& fresh)
        -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
      const WaylandNativeSurfaceSnapshot native{
          fresh.display, fresh.surface, fresh.surfaceIdentity, fresh.geometry, std::nullopt, 0};
      auto output = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
          system, candidate, native, candidateIntent, candidateRecipe.runtimeOutputRequest);
      if (!output)
        return std::nullopt;
      output->outputPipelineApi = TEST::PipelineApi();
      output->outputImageApi = TEST::ImageApi();
      output->outputOffscreenApi = TEST::OffscreenApi();
      output->presentationApi = nativeApis.presentation;
      return output;
    };
    return VulkanNativeRuntimeBuilder::CreateFromRecipe(candidateRecipe, snapshot, resolver,
                                                        nativeApis, activeBuild.bundle.get());
  };

  const auto staleCandidate = buildSuccessor(intent);
  EXPECT_FALSE(staleCandidate.Succeeded());
  EXPECT_STREQ(WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system),
               "native_sdr_video_candidate_target_generation_mismatch");

  auto stalePolicyIntent = *rebound;
  stalePolicyIntent.settingsPolicyGeneration = initialPolicy->settings.generation;
  EXPECT_FALSE(buildSuccessor(stalePolicyIntent).Succeeded());
  EXPECT_STREQ(WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system),
               "native_sdr_video_candidate_policy_or_environment_stale");

  auto foreignRendererIntent = *rebound;
  foreignRendererIntent.rendererPolicyGeneration += 100;
  EXPECT_FALSE(buildSuccessor(foreignRendererIntent).Succeeded());
  EXPECT_STREQ(WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system),
               "native_sdr_video_candidate_policy_or_environment_stale");

  const auto successorCandidate = buildSuccessor(*rebound);
  ASSERT_TRUE(successorCandidate.Succeeded())
      << "builderStatus=" << static_cast<int>(successorCandidate.status)
      << " outputResolve="
      << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
              ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
              : "NONE");
  ASSERT_TRUE(successorCandidate.bundle);
  EXPECT_EQ(successorCandidate.bundle->OutputPresentationTargetGeneration(),
            successorTargets.preparing->generation.value);
  EXPECT_EQ(successorCandidate.bundle->OutputPresentationTargetIdentity(),
            successorTargets.preparing->identity);
  EXPECT_NE(successorCandidate.bundle->OutputPresentationTargetIdentity(),
            successorTargets.active->identity)
      << "the successor must have its own exact target identity, never the predecessor target";

  auto staleIntent = intent;
  staleIntent.presentationTargetGeneration =
      PresentationTargetGeneration{intent.presentationTargetGeneration.value + 1};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::
                   RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
                       system, staleIntent, *successorTargets.active,
                       *successorTargets.preparing));

  auto wrongProjection = *successorTargets.preparing;
  wrongProjection.identity.output.targetEncoding = OutputEncoding::PQ_BT2020;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::
                   RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
                       system, intent, *successorTargets.active, wrongProjection));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ActivePqVideoGuiIntentRequalifiesOnlyExactSupersededDrawableTarget)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::RENDERING::VULKAN;
  using namespace KODI::WINDOWING::WAYLAND;
  using namespace KODI::WINDOWING::WAYLAND::TEST;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::PQ,
                                                       OutputColorPrimaries::BT2020));
  auto recipe = KODI::RENDERING::VULKAN::TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));

  auto policySnapshots = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(policySnapshots);
  policySnapshots->display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  policySnapshots->display.hdrOutputRouteEnabled = true;
  policySnapshots->display.pqBt2020 = true;
  policySnapshots->outputEnvironment.displayQuery.status =
      DisplayCapabilityQueryStatus::AVAILABLE;
  ASSERT_TRUE(system.GetVideoColorPolicyAuthority().Publish(*policySnapshots)
                  .HasValidGenerations());
  policySnapshots = system.GetVideoColorPolicyAuthority().GetPublished();
  ASSERT_TRUE(policySnapshots);
  const auto outputEnvironment = policySnapshots->outputEnvironment;
  const auto outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  ASSERT_TRUE(outputEnvironment.HasAuthoritativeGuiFacts());
  ASSERT_EQ(outputPolicy.encoding, OutputSurfaceEncoding::PQ);
  ASSERT_EQ(outputPolicy.outputPrimaries, OutputColorPrimaries::BT2020);

  constexpr PresentationSurfaceIdentity surface{1};
  const PresentationDrawableGeneration oldDrawable{3};
  for (unsigned int generation = 1; generation < 4; ++generation)
  {
    ASSERT_EQ(system.PublishGuiPresentationTarget(surface, oldDrawable),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto transient = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(transient.preparing);
    EXPECT_EQ(transient.preparing->generation.value, generation);
    EXPECT_EQ(system.GetPresentationTargetAuthority().CancelPreparing(
                  transient.preparing->generation, transient.preparing->identity),
              PresentationTargetCoordinatorResult::ACCEPTED);
  }

  ASSERT_EQ(system.PublishGuiPresentationTarget(surface, oldDrawable),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto targets = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(targets.preparing);
  ASSERT_EQ(targets.preparing->generation.value, 4U);
  const PresentationTargetActivationEvidence evidence{
      targets.preparing->generation, targets.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto activation = system.GetPresentationTargetAuthority().PrepareActivation(evidence,
                                                                                     std::nullopt);
  ASSERT_TRUE(activation);
  ASSERT_EQ(system.GetPresentationTargetAuthority().CommitActivation(*activation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  targets = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(targets.active);
  ASSERT_FALSE(targets.preparing);
  ASSERT_EQ(targets.active->generation.value, 4U);

  // Physical A13 lineage: ACTIVE target 4, retained intent target 5 on drawable 3, then
  // drawable-only publication creates successor target 6 on drawable 4.
  const auto supersededGeneration =
      system.GetPresentationTargetAuthority().BeginPreparing(targets.active->identity);
  ASSERT_TRUE(supersededGeneration);
  ASSERT_EQ(supersededGeneration->value, 5U);
  const auto beforeGeometry = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(beforeGeometry.preparing);
  EXPECT_EQ(beforeGeometry.active->identity, beforeGeometry.preparing->identity);

  ASSERT_EQ(system.PublishGuiPresentationTarget(surface, PresentationDrawableGeneration{4}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto afterGeometry = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(afterGeometry.active);
  ASSERT_TRUE(afterGeometry.preparing);
  ASSERT_FALSE(afterGeometry.retiring);
  EXPECT_EQ(afterGeometry.active->generation.value, 4U);
  EXPECT_EQ(afterGeometry.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(afterGeometry.preparing->generation.value, 6U);
  EXPECT_EQ(afterGeometry.preparing->identity.drawable.value, 4U);

  VulkanVideoOutputPreparationIntent intent;
  intent.sourceIdentity = {2, 263, 3};
  intent.intentGeneration = 19;
  intent.rendererLifecycleGeneration = 7;
  intent.rendererExecutionGeneration = 8;
  intent.rendererPolicyGeneration = policySnapshots->renderer.generation;
  intent.displayPolicyGeneration = policySnapshots->display.generation;
  intent.settingsPolicyGeneration = policySnapshots->settings.generation;
  intent.outputPolicyAuthorityIdentity = outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = outputPolicy.generation;
  intent.presentationTargetGeneration = *supersededGeneration;
  intent.presentationTargetIdentity = beforeGeometry.preparing->identity;
  intent.desiredEncoding = OutputEncoding::PQ_BT2020;
  intent.desiredMode = VideoOutputMode::HDR_PQ;
  intent.desiredOutputState = MakePqOutputState();
  intent.outputImageDescription = MakePqDescriptionContract(
      beforeGeometry.preparing->identity.output.range);
  ASSERT_TRUE(intent.IsValid());
  const RuntimeOutputRequest applicationRequest{31, RuntimeOutputDomain::HDR,
                                               RuntimeOutputParticipants::VIDEO_GUI};

  const auto requalify = [&](const VulkanVideoOutputPreparationIntent& candidate,
                             const PresentationTargetInstance& oldTarget,
                             const PresentationTargetInstance& currentActive,
                             const PresentationTargetInstance& nextTarget,
                             const VideoColorPolicySnapshots& policies,
                             const VulkanNativeOutputPolicySnapshot& policy,
                             const OutputEnvironmentSnapshot& environment,
                             bool sourceCurrent = true,
                             bool contentCurrent = true) {
    return WaylandVulkanOutputRealizationTestAccess::
        RequalifyPqVideoPreparationForDrawableSuccessor(
            system, candidate, oldTarget, currentActive, nextTarget, policies, policy,
            environment, applicationRequest, sourceCurrent, contentCurrent);
  };
  const auto rebound = requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                                 *afterGeometry.preparing, *policySnapshots, outputPolicy,
                                 outputEnvironment);
  ASSERT_TRUE(rebound);
  EXPECT_EQ(rebound->sourceIdentity, intent.sourceIdentity);
  EXPECT_EQ(rebound->intentGeneration, intent.intentGeneration);
  EXPECT_EQ(rebound->rendererLifecycleGeneration, intent.rendererLifecycleGeneration);
  EXPECT_EQ(rebound->rendererExecutionGeneration, intent.rendererExecutionGeneration);
  EXPECT_EQ(rebound->rendererPolicyGeneration, intent.rendererPolicyGeneration);
  EXPECT_EQ(rebound->displayPolicyGeneration, intent.displayPolicyGeneration);
  EXPECT_EQ(rebound->settingsPolicyGeneration, intent.settingsPolicyGeneration);
  EXPECT_EQ(rebound->outputPolicyAuthorityIdentity, intent.outputPolicyAuthorityIdentity);
  EXPECT_EQ(rebound->outputPolicyGeneration, intent.outputPolicyGeneration);
  EXPECT_EQ(rebound->desiredOutputState.encoding, intent.desiredOutputState.encoding);
  EXPECT_EQ(rebound->desiredOutputState.mode, intent.desiredOutputState.mode);
  EXPECT_EQ(rebound->desiredOutputState.renderTarget.mode,
            intent.desiredOutputState.renderTarget.mode);
  EXPECT_EQ(rebound->desiredOutputState.renderTarget.peakLuminanceNits,
            intent.desiredOutputState.renderTarget.peakLuminanceNits);
  EXPECT_EQ(rebound->desiredOutputState.renderTarget.luminanceSource,
            intent.desiredOutputState.renderTarget.luminanceSource);
  EXPECT_EQ(rebound->desiredOutputState.outputSignal.decision,
            intent.desiredOutputState.outputSignal.decision);
  EXPECT_TRUE(HasSameStaticHdrMetadata(
      rebound->desiredOutputState.outputSignal.staticMetadata,
      intent.desiredOutputState.outputSignal.staticMetadata));
  ASSERT_TRUE(rebound->outputImageDescription);
  EXPECT_TRUE(HasSameOutputImageDescriptionContract(*rebound->outputImageDescription,
                                                    *intent.outputImageDescription));
  EXPECT_EQ(rebound->presentationTargetGeneration, afterGeometry.preparing->generation);
  EXPECT_EQ(rebound->presentationTargetIdentity, afterGeometry.preparing->identity);
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().active->generation.value, 4U)
      << "requalification leaves physical predecessor authority unchanged";

  auto staleIntent = intent;
  staleIntent.presentationTargetGeneration = targets.active->generation;
  EXPECT_FALSE(requalify(staleIntent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, outputPolicy,
                         outputEnvironment));
  auto staleTargetIdentityIntent = intent;
  staleTargetIdentityIntent.presentationTargetIdentity = afterGeometry.preparing->identity;
  EXPECT_FALSE(requalify(staleTargetIdentityIntent, *beforeGeometry.preparing,
                         *afterGeometry.active, *afterGeometry.preparing, *policySnapshots,
                         outputPolicy, outputEnvironment));
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, outputPolicy,
                         outputEnvironment, false));

  auto stalePolicies = *policySnapshots;
  stalePolicies.display.hdrOutputRouteEnabled = false;
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, stalePolicies, outputPolicy,
                         outputEnvironment));
  auto stalePolicyGeneration = intent;
  ++stalePolicyGeneration.displayPolicyGeneration;
  EXPECT_FALSE(requalify(stalePolicyGeneration, *beforeGeometry.preparing,
                         *afterGeometry.active, *afterGeometry.preparing, *policySnapshots,
                         outputPolicy, outputEnvironment));
  auto staleOutputPolicy = outputPolicy;
  ++staleOutputPolicy.generation;
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, staleOutputPolicy,
                         outputEnvironment));
  auto changedEnvironment = outputEnvironment;
  ++changedEnvironment.settingsGeneration;
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, outputPolicy,
                         changedEnvironment));
  auto changedMetadata = intent;
  changedMetadata.outputImageDescription->staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  EXPECT_FALSE(requalify(changedMetadata, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, outputPolicy,
                         outputEnvironment));
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         *afterGeometry.preparing, *policySnapshots, outputPolicy,
                         outputEnvironment, true, false));

  auto changedTarget = *afterGeometry.preparing;
  ++changedTarget.identity.surface.generation;
  EXPECT_FALSE(requalify(intent, *beforeGeometry.preparing, *afterGeometry.active,
                         changedTarget, *policySnapshots, outputPolicy, outputEnvironment));
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().active->generation.value, 4U)
      << "intent requalification cannot promote the active physical target";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ActiveSdrCapacityIsNotBlockedByStagedRuntimeWithoutVideoGraph)
{
  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  auto sdrBuild = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(sdrBuild.Succeeded());
  auto sdr = std::shared_ptr<VulkanRuntimeBundle>{std::move(sdrBuild.bundle)};
  ASSERT_NE(sdr, nullptr);
  ASSERT_EQ(sdr->VideoGraph(), nullptr);
  ASSERT_TRUE(sdr->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(sdr->Activate());
  const auto attachResult = sdr->AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(sdr->VideoGraph(), nullptr);

  auto candidateBuild = TEST::BuildGuiOnlyRuntime(state, 2);
  ASSERT_TRUE(candidateBuild.Succeeded());
  auto candidate = std::shared_ptr<VulkanRuntimeBundle>{std::move(candidateBuild.bundle)};
  ASSERT_NE(candidate, nullptr);
  ASSERT_EQ(candidate->VideoGraph(), nullptr);

  auto executionAuthority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  sdr->SetExecutionAuthority(executionAuthority);
  candidate->SetExecutionAuthority(executionAuthority);
  auto sdrRecord = executionAuthority->CreateRecord(sdr);
  auto candidateRecord = executionAuthority->CreateRecord(candidate);
  ASSERT_NE(sdrRecord, nullptr);
  ASSERT_NE(candidateRecord, nullptr);
  executionAuthority->PublishActive(sdrRecord);
  executionAuthority->PublishCandidate(candidateRecord);

  // A staged runtime may not yet contain its video graph. Capacity is a hint for
  // the renderer's currently executable path, so that incomplete candidate must not
  // represent the active SDR predecessor.
  VulkanVideoRenderer renderer(*sdr->VideoGraph(), sdr->VideoGraph()->RuntimeValidityToken(),
                               executionAuthority);
  EXPECT_TRUE(sdr->VideoGraph()->IsAcceptingNewWork());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);

  // Both records describe SDR output, but the staged candidate deliberately
  // has no video graph yet. Output-specific execution must therefore resolve
  // to the executable active predecessor, matching the generic capacity view.
  ASSERT_TRUE(sdr->OutputPolicy());
  ASSERT_TRUE(candidate->OutputPolicy());
  ASSERT_EQ(sdr->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
  ASSERT_EQ(candidate->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);

  KODI::VIDEO::VideoOutputColorState sdrOutput;
  sdrOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  sdrOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  sdrOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(sdrOutput));

  auto executable = executionAuthority->AcquireExecutable();
  ASSERT_TRUE(executable);
  EXPECT_EQ(executable.SelectedRoute(), VulkanRuntimeExecutionAuthority::Route::ACTIVE);
  EXPECT_EQ(executable.Runtime(), sdr.get());

  // Policy matching is deliberately broader than execution readiness. The
  // candidate remains the matching lifetime/identity owner even though it has
  // no executable video graph yet.
  auto matchingLease = executionAuthority->AcquireForOutput(sdrOutput);
  ASSERT_TRUE(matchingLease);
  EXPECT_EQ(matchingLease.SelectedRoute(),
            VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);
  EXPECT_EQ(matchingLease.Runtime(), candidate.get());
  EXPECT_TRUE(executionAuthority->IsCurrent(matchingLease, sdrOutput));

  // Actual frame execution must skip that non-executable candidate and remain
  // on the still-usable active predecessor.
  auto outputLease = executionAuthority->AcquireExecutableForOutput(sdrOutput);
  ASSERT_TRUE(outputLease);
  EXPECT_EQ(outputLease.SelectedRoute(), VulkanRuntimeExecutionAuthority::Route::ACTIVE);
  EXPECT_EQ(outputLease.Runtime(), sdr.get());
  EXPECT_TRUE(executionAuthority->IsCurrent(outputLease, sdrOutput));

  renderer.UnInit();
  executionAuthority->ClearAll();
  ASSERT_TRUE(candidate->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*candidate, state));
  ASSERT_TRUE(candidate->BeginRetire());
  ASSERT_TRUE(candidate->FinishRetire());
  candidate.reset();
  ASSERT_TRUE(sdr->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*sdr, state));
  ASSERT_TRUE(sdr->DetachVideoGraph());
  ASSERT_TRUE(sdr->BeginRetire());
  ASSERT_TRUE(sdr->FinishRetire());
  sdr.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       SourceLifetimeAuthorityUpdatesSelectedActiveAndCandidateGraphsAtomically)
{
  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  struct ResetAttachState
  {
    ~ResetAttachState() { g_videoGraphAttachState = nullptr; }
  } resetAttachState;
  g_videoGraphAttachState = &attachState;

  auto activeBuild = TEST::BuildGuiOnlyRuntime(state, 1);
  ASSERT_TRUE(activeBuild.Succeeded());
  auto active = std::shared_ptr<VulkanRuntimeBundle>{std::move(activeBuild.bundle)};
  ASSERT_TRUE(active->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active->Activate());
  ASSERT_EQ(active->AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);

  auto candidateBuild = TEST::BuildGuiOnlyRuntime(state, 2, std::nullopt, {64, 36}, active.get());
  ASSERT_TRUE(candidateBuild.Succeeded());
  auto candidate = std::shared_ptr<VulkanRuntimeBundle>{std::move(candidateBuild.bundle)};
  ASSERT_TRUE(candidate->CommitPresentation(nullptr).Succeeded());
  ASSERT_EQ(candidate->AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);

  auto replacementBuild = TEST::BuildGuiOnlyRuntime(state, 3, std::nullopt, {64, 36},
                                                     candidate.get());
  ASSERT_TRUE(replacementBuild.Succeeded());
  auto replacement = std::shared_ptr<VulkanRuntimeBundle>{std::move(replacementBuild.bundle)};

  auto* const activeGraph = active->VideoGraphForExecution();
  auto* const candidateGraph = candidate->VideoGraphForExecution();
  ASSERT_NE(activeGraph, nullptr);
  ASSERT_NE(candidateGraph, nullptr);
  ASSERT_NE(activeGraph, candidateGraph);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  active->SetExecutionAuthority(authority);
  candidate->SetExecutionAuthority(authority);
  replacement->SetExecutionAuthority(authority);
  const auto activeRecord = authority->CreateRecord(active);
  const auto candidateRecord = authority->CreateRecord(candidate);
  const auto replacementRecord = authority->CreateRecord(replacement);
  ASSERT_NE(activeRecord, nullptr);
  ASSERT_NE(candidateRecord, nullptr);
  ASSERT_NE(replacementRecord, nullptr);
  authority->PublishActive(activeRecord);
  authority->PublishCandidate(candidateRecord);

  const VideoSourceLifetimeIdentity before{41, 3};
  const VideoSourceLifetimeIdentity transition{42, 4};
  activeGraph->SetPublicationSourceAuthority(VideoPictureIdentity{41, 87, 3});
  candidateGraph->SetPublicationSourceAuthority(VideoPictureIdentity{41, 88, 3});
  authority->SetCanonicalSourceLifetimeAuthority(before);
  ASSERT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *activeGraph),
            std::optional{before});
  ASSERT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{before});
  const uint64_t activeGenerationBefore =
      TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthorityGeneration(
          *activeGraph);
  const uint64_t candidateGenerationBefore =
      TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthorityGeneration(
          *candidateGraph);

  // Hold one graph's existing source-lifetime mutex to pause the pair operation at its lock
  // boundary. The authority selection must remain fixed while the pair waits, and the other
  // graph must not observe a half-applied lifetime.
  auto activeSourceLock =
      TEST::VulkanRuntimeVideoGraphTestAccess::LockCanonicalSourceLifetimeAuthority(*activeGraph);
  std::latch updateStarted{1};
  std::thread update([&]
  {
    updateStarted.count_down();
    authority->SetCanonicalSourceLifetimeAuthority(transition);
  });
  updateStarted.wait();

  bool authorityHeld{};
  for (unsigned int attempt = 0; attempt < 100000 && !authorityHeld; ++attempt)
  {
    authorityHeld =
        !TEST::VulkanRuntimeExecutionAuthorityTestAccess::TryLockSelectionMutex(*authority);
    if (!authorityHeld)
      std::this_thread::yield();
  }
  if (!authorityHeld)
  {
    activeSourceLock.unlock();
    update.join();
    FAIL() << "paired source update did not enter its authority selection boundary";
    return;
  }

  std::latch replacementStarted{1};
  std::thread replaceCandidate([&]
  {
    replacementStarted.count_down();
    authority->PublishCandidate(replacementRecord, "TEST_REPLACE_DURING_SOURCE_UPDATE");
  });
  replacementStarted.wait();
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{before})
      << "candidate state remains unchanged until both selected graph locks are available";
  activeSourceLock.unlock();
  update.join();
  replaceCandidate.join();

  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *activeGraph),
            std::optional{transition});
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{transition})
      << "the selected record, not the replacement published afterward, received the update";
  EXPECT_EQ(
      TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthorityGeneration(
          *activeGraph),
      activeGenerationBefore + 1);
  EXPECT_EQ(
      TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthorityGeneration(
          *candidateGraph),
      candidateGenerationBefore + 1);
  EXPECT_EQ(authority->AcquireCandidate().Identity(), replacementRecord);
  const VideoPictureIdentity activePublicationSource{41, 87, 3};
  const VideoPictureIdentity candidatePublicationSource{41, 88, 3};
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::PublicationSourceAuthority(*activeGraph),
            std::optional{activePublicationSource});
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::PublicationSourceAuthority(*candidateGraph),
            std::optional{candidatePublicationSource})
      << "canonical lifetime authority does not rewrite contextual publication authority";
  EXPECT_FALSE(activeGraph->HasPendingSubmission());
  EXPECT_FALSE(candidateGraph->HasPendingSubmission());

  // The operation preserves the existing selection rules for one route and for a shared graph.
  authority->PublishCandidate(candidateRecord);
  authority->ClearActive(activeRecord);
  const VideoSourceLifetimeIdentity candidateOnly{43, 5};
  authority->SetCanonicalSourceLifetimeAuthority(candidateOnly);
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{candidateOnly});
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *activeGraph),
            std::optional{transition});

  authority->PublishActive(activeRecord);
  authority->ClearCandidate(candidateRecord);
  const VideoSourceLifetimeIdentity activeOnly{44, 6};
  authority->SetCanonicalSourceLifetimeAuthority(activeOnly);
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *activeGraph),
            std::optional{activeOnly});
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{candidateOnly});

  authority->PublishCandidate(activeRecord);
  const VideoSourceLifetimeIdentity sharedGraph{45, 7};
  authority->SetCanonicalSourceLifetimeAuthority(sharedGraph);
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *activeGraph),
            std::optional{sharedGraph})
      << "identical graph identities are locked and updated only once";
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::CanonicalSourceLifetimeAuthority(
                *candidateGraph),
            std::optional{candidateOnly});

  authority->ClearAll("TEST_NO_SELECTED_RUNTIME");
  EXPECT_NO_THROW(authority->SetCanonicalSourceLifetimeAuthority({46, 8}));

  // Drain exact test resources in reverse candidate order. These operations do not publish video
  // targets, tickets or native presentation authority.
  ASSERT_TRUE(replacement->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*replacement, state));
  ASSERT_TRUE(replacement->BeginRetire());
  ASSERT_TRUE(replacement->FinishRetire());
  replacement.reset();

  ASSERT_TRUE(candidate->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*candidate, state));
  ASSERT_TRUE(candidate->DetachVideoGraph());
  ASSERT_TRUE(candidate->BeginRetire());
  ASSERT_TRUE(candidate->FinishRetire());
  candidate.reset();

  ASSERT_TRUE(active->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*active, state));
  ASSERT_TRUE(active->DetachVideoGraph());
  ASSERT_TRUE(active->BeginRetire());
  ASSERT_TRUE(active->FinishRetire());
  active.reset();
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     MatchingVideoGuiRuntimePendingRetriesExactPqPictureWithoutGrantingExecution)
{
  using KODI::WINDOWING::RuntimeOutputDomain;
  using KODI::WINDOWING::RuntimeOutputParticipants;
  using KODI::WINDOWING::RuntimeOutputRequest;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  auto activeBuild = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(activeBuild.Succeeded());
  auto active = std::shared_ptr<VulkanRuntimeBundle>{std::move(activeBuild.bundle)};
  ASSERT_NE(active, nullptr);
  ASSERT_TRUE(active->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active->Activate());
  const auto attach = active->AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attach.disposition, VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(active->VideoGraph(), nullptr);

  CWinSystemWaylandVulkan system;
  const RuntimeOutputRequest request{901, RuntimeOutputDomain::HDR,
                                     RuntimeOutputParticipants::VIDEO_GUI};
  auto candidateBuild = BuildGuiOnlyPqRuntime(state, system, nullptr, 0,
                                               NativeGuiTextureUploadApi(), NativeGuiDrawApi(),
                                               request);
  ASSERT_TRUE(candidateBuild.Succeeded());
  auto candidate = std::shared_ptr<VulkanRuntimeBundle>{std::move(candidateBuild.bundle)};
  ASSERT_NE(candidate, nullptr);
  ASSERT_EQ(candidate->VideoGraph(), nullptr);
  ASSERT_TRUE(candidate->RuntimeOutputRequestProvenance());
  EXPECT_EQ(candidate->RuntimeOutputRequestProvenance(), request);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  active->SetExecutionAuthority(authority);
  candidate->SetExecutionAuthority(authority);
  const auto activeRecord = authority->CreateRecord(active);
  const auto candidateRecord = authority->CreateRecord(candidate);
  ASSERT_NE(activeRecord, nullptr);
  ASSERT_NE(candidateRecord, nullptr);
  authority->PublishActive(activeRecord);

  KODI::VIDEO::VideoOutputColorState pqOutput;
  pqOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  pqOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  pqOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  pqOutput.renderTarget.peakLuminanceNits = 1000.0F;
  pqOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(pqOutput));

  VulkanVideoRenderer renderer(*active->VideoGraph(),
                               active->VideoGraph()->RuntimeValidityToken(), authority);
  auto routes = authority->ObserveExecutionForOutput(pqOutput);
  EXPECT_FALSE(routes.active.matchesRequestedOutput);
  EXPECT_FALSE(routes.candidate.published);
  EXPECT_FALSE(authority->AcquireExecutableForOutput(pqOutput));

  // Picture 1 can precede candidate publication. The renderer alone cannot authorize a wait;
  // RenderManager separately needs the exact owner-accepted preparation request.
  EXPECT_EQ(renderer.SubmitColorOutputSignalForRuntimeRequest(pqOutput, nullptr, &request),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);

  authority->PublishCandidate(candidateRecord);
  routes = authority->ObserveExecutionForOutput(pqOutput);
  EXPECT_TRUE(routes.candidate.published);
  EXPECT_TRUE(routes.candidate.matchesRequestedOutput);
  EXPECT_EQ(routes.candidate.blockReason,
            VulkanRuntimeExecutionAuthority::ExecutionBlockReason::VIDEO_GRAPH_UNAVAILABLE);
  EXPECT_FALSE(authority->AcquireExecutableForOutput(pqOutput));

  // Exact current VIDEO_GUI intent permits RenderManager to retain this decoded picture while
  // its matching runtime is still being prepared. No execution lease or output acknowledgement
  // is published by this result.
  EXPECT_EQ(renderer.SubmitColorOutputSignalForRuntimeRequest(pqOutput, nullptr, &request),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::MATCHING_RUNTIME_PENDING);

  auto staleRequest = request;
  ++staleRequest.generation;
  EXPECT_EQ(renderer.SubmitColorOutputSignalForRuntimeRequest(pqOutput, nullptr, &staleRequest),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_EQ(renderer.SubmitColorOutputSignal(pqOutput, nullptr),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  authority->ClearCandidate(candidateRecord);
  EXPECT_EQ(renderer.SubmitColorOutputSignalForRuntimeRequest(pqOutput, nullptr, &request),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);

  renderer.UnInit();
  authority->ClearAll();
  ASSERT_TRUE(candidate->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*candidate, state));
  ASSERT_TRUE(candidate->BeginRetire());
  ASSERT_TRUE(candidate->FinishRetire());
  candidate.reset();
  ASSERT_TRUE(active->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*active, state));
  ASSERT_TRUE(active->DetachVideoGraph());
  ASSERT_TRUE(active->BeginRetire());
  ASSERT_TRUE(active->FinishRetire());
  active.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       C4T0ConcurrentAndReentrantGraphReconciliationRunsInsideProducerSubmission)
{
  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  auto build = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(build.Succeeded());
  auto bundleOwner = std::shared_ptr<VulkanRuntimeBundle>{std::move(build.bundle)};
  ASSERT_NE(bundleOwner, nullptr);
  auto& bundle = *bundleOwner;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  const auto attached = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attached.disposition, VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  auto* const graph = bundle.VideoGraph();
  ASSERT_NE(graph, nullptr);
  auto executionAuthority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  bundle.SetExecutionAuthority(executionAuthority);
  const auto activeRecord = executionAuthority->CreateRecord(bundleOwner);
  ASSERT_NE(activeRecord, nullptr);
  executionAuthority->PublishActive(activeRecord);
  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(
      *graph, std::make_unique<Hdr10TestSourceImporter>());

  const VideoPictureIdentity source{88, 1, 3};
  const KODI::VIDEO::VideoSourceColorEncoding encoding{
      AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sourceState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P10LE, encoding);
  sourceState.classification = KODI::VIDEO::VideoSourceClassification::SDR;
  VideoPicture picture;
  picture.identity = source;
  picture.sourceColorState = sourceState;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.iWidth = 64;
  picture.iHeight = 36;
  picture.iDisplayWidth = 64;
  picture.iDisplayHeight = 36;

  VulkanVideoRenderer renderer(*graph, graph->RuntimeValidityToken(), executionAuthority);
  ASSERT_TRUE(renderer.Configure(picture, 24.0F, 0));
  ASSERT_TRUE(bundle.OutputEnvironment());
  KODI::VIDEO::VideoColorRenderRequest request;
  request.identity = source;
  request.handle = {1, 1};
  request.source = sourceState;
  request.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
  request.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  request.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  request.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::NONE;
  request.reason = KODI::VIDEO::PolicyReason::NONE;
  request.rendererGeneration = 1;
  request.rendererExecutionGeneration = 1;
  request.displayGeneration = bundle.OutputEnvironment()->displayGeneration;
  request.settingsGeneration = bundle.OutputEnvironment()->settingsGeneration;
  request.scanMode = KODI::VIDEO::SourceScanMode::PROGRESSIVE;
  const auto temporal = KODI::VIDEO::MakeVideoSourceTemporalState(24, 1, false, false, 0);
  request.fieldRequirement = KODI::VIDEO::MakeVideoFieldProcessingRequirement(
      picture.sourceScanState, picture.executionScanState, temporal,
      KODI::VIDEO::VideoScanDeinterlaceIntent::NONE);
  request.outputEnvironment = bundle.OutputEnvironment();
  ASSERT_TRUE(request.IsGenerationQualified());
  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = source;
  direct.handle = request.handle;
  direct.source = sourceState;
  direct.processing = request.processing;
  direct.desiredOutput = request.desiredOutput;
  direct.disposition = request.disposition;
  direct.execution = request.execution;
  direct.safeFallbackExecution = request.safeFallbackExecution;
  direct.reason = request.reason;
  direct.rendererGeneration = request.rendererGeneration;
  direct.rendererExecutionGeneration = request.rendererExecutionGeneration;
  direct.displayGeneration = request.displayGeneration;
  direct.settingsGeneration = request.settingsGeneration;
  direct.scanMode = request.scanMode;
  direct.fieldRequirement = request.fieldRequirement;
  direct.outputEnvironment = request.outputEnvironment;
  auto execution = KODI::VIDEO::QualifiedVideoExecution::Direct(std::move(direct));
  ASSERT_TRUE(execution.IsGenerationQualified());

  ASSERT_TRUE(bundle.OutputPolicy());
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = source;
  ticket.handle = request.handle;
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = request.rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = bundle.OwnerInstanceIdentity().value;
  ticket.runtimeGeneration = bundle.Generation();
  ticket.executionContextGeneration = graph->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = request.rendererGeneration;
  ticket.displayPolicyGeneration = request.displayGeneration;
  ticket.settingsPolicyGeneration = request.settingsGeneration;
  ASSERT_TRUE(ticket.IsValid());
  execution.contributors.presentationWorkTicket = ticket;

  graph->SetCanonicalSourceLifetimeAuthority({source.epoch, source.timelineGeneration});
  std::optional<KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult> concurrentReconcile;
  std::optional<KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult> reentrantReconcile;
  bool reentrantObservationBusy{};
  std::optional<RendererRetirementNotificationStatus> reentrantRetirement;
  std::optional<RendererReleaseStatus> reentrantRelease;
  bool graphOwnershipConservative{};
  attachState.onRender = [&]
  {
    // AttachRender is invoked synchronously inside ExecuteProduction, before Graph::Submit
    // publishes m_pendingSubmission. Model the independently progressing runtime owner while
    // producer execution is paused in this callback. Joining here makes the overlap deterministic
    // and keeps the fake callback state alive for the complete interleaving.
    reentrantObservationBusy = graph->ObserveProducerState().status ==
                               VulkanRuntimeVideoGraph::OperationClaimStatus::BUSY;
    EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN)
        << "CPU operation-claim contention is not an independently wakeable capacity block";
    EXPECT_FALSE(graph->ObservePendingProducerCompletion())
        << "a reentrant observer cannot inspect a producer under another claim";
    reentrantRetirement = graph->RetireFrame(request.handle, RendererRetirementReason::SHUTDOWN);
    reentrantRelease = graph->TryReleaseBuffer(request.handle);
    graphOwnershipConservative = bundle.ObserveOutstandingOwnership().video;
    reentrantReconcile = graph->ReconcilePendingSubmission();
    std::thread runtimeOwner([&]
    {
      concurrentReconcile = graph->ReconcilePendingSubmission();
    });
    runtimeOwner.join();
  };
  // Keep the accepted render marker genuinely pending until explicitly signalled below.
  state.autoComplete = false;
  const auto submitted = graph->Submit(
      picture, execution,
      {KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL,
       KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FRAME},
      request, 64, 36);
  attachState.onRender = {};

  ASSERT_EQ(submitted.status, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).PendingWorkTicket(), ticket);
  ASSERT_TRUE(reentrantReconcile);
  EXPECT_TRUE(reentrantObservationBusy)
      << "producer transaction facts are unavailable while submission owns the graph";
  EXPECT_EQ(reentrantRetirement, RendererRetirementNotificationStatus::OPERATION_BUSY)
      << "retirement cannot enter the producer while another graph operation owns it";
  EXPECT_EQ(reentrantRelease, RendererReleaseStatus::PENDING_OPERATION)
      << "physical buffer release remains pending until the graph operation exits";
  EXPECT_TRUE(graphOwnershipConservative)
      << "runtime ownership accounting treats graph contention as still-owned state";
  EXPECT_EQ(reentrantReconcile->status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY);
  ASSERT_TRUE(concurrentReconcile);
  EXPECT_EQ(concurrentReconcile->status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY);
  EXPECT_TRUE(graph->HasPendingSubmission());
  const auto producer = graph->ObserveProducerState();
  ASSERT_EQ(producer.status, VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);
  ASSERT_TRUE(producer.facts);
  EXPECT_TRUE(producer.facts->pendingSubmissionAccepted);
  EXPECT_TRUE(producer.facts->HasAcceptedSelectionTimingSubmission());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED)
      << "the exact active producer is accepted and independently completion-observable";
  EXPECT_TRUE(producer.facts->HasAcceptedQueuedSelectionInput(ticket.handle));
  const auto producerDependency = graph->ObservePendingProducerCompletion();
  ASSERT_TRUE(producerDependency);
  EXPECT_TRUE(producerDependency->IsValid());
  EXPECT_EQ(producerDependency->Token().executionContext, graph->ExecutionContext());
  EXPECT_LT(state.completedValue, producerDependency->Token().timelineValue);
  using Admission = VulkanRuntimeVideoGraph::ProducerAdmissionDependencyStatus;
  EXPECT_EQ(graph->ObserveProducerAdmissionDependency(), Admission::GPU_PENDING);
  EXPECT_TRUE(TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph)
                  .CanDeferPendingRenderReconciliation());
  // The ordinary owner may revisit the same unsignalled render. A deferred
  // reconcile must leave the exact producer transaction and marker intact.
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    const auto deferred = graph->ReconcilePendingSubmission();
    EXPECT_EQ(deferred.status,
              KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING);
    EXPECT_EQ(deferred.pending, 1U);
    EXPECT_EQ(deferred.completed, 0U);
    EXPECT_EQ(deferred.contained, 0U);
    EXPECT_TRUE(graph->HasPendingSubmission());
    EXPECT_EQ(graph->ObservePendingProducerCompletion(), producerDependency);
  }
  {
    // Capacity must not depend on acquiring the prepared-read observation lock.
    // Use a distinct thread so the mutex contention is real and well-defined.
    auto preparedReadLock = TEST::VulkanRuntimeVideoGraphTestAccess::LockPreparedReadForTesting(*graph);
    std::thread observer([&]
    {
      EXPECT_EQ(graph->ObserveProducerState().status,
                VulkanRuntimeVideoGraph::OperationClaimStatus::BUSY);
      EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);
    });
    observer.join();
  }
  state.counterResult = VK_ERROR_UNKNOWN;
  EXPECT_EQ(graph->ObserveProducerAdmissionDependency(), Admission::GPU_QUERY_UNQUALIFIED);
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  state.counterResult = VK_SUCCESS;
  EXPECT_FALSE(producer.facts->HasOnlySelectionInputs(false));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().video)
      << "timing certificate cannot retire active producer ownership";
  auto facts = *producer.facts;
  for (const auto member : {&VulkanRuntimeVideoGraph::ProducerStateFacts::pendingBobOperation,
                            &VulkanRuntimeVideoGraph::ProducerStateFacts::preparedRead,
                            &VulkanRuntimeVideoGraph::ProducerStateFacts::outstandingReadOwnership,
                            &VulkanRuntimeVideoGraph::ProducerStateFacts::outstandingPreparationResource})
  {
    facts.*member = true;
    EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));
    facts.*member = false;
  }
  facts.pendingSubmissionAccepted = false;
  EXPECT_FALSE(facts.HasAcceptedSelectionTimingSubmission());
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));
  facts = *producer.facts;
  facts.pendingSource.reset();
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));
  facts = *producer.facts;
  facts.pendingHandle.reset();
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));
  facts = *producer.facts;
  auto wrongHead = ticket.handle;
  ++wrongHead.generation;
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(wrongHead));
  auto tail = ticket;
  ++tail.source.sequence;
  ++tail.identity.value;
  ++tail.handle.index;
  ++tail.handle.generation;
  ASSERT_TRUE(tail.IsValid());
  facts.pendingWorkTicket = tail;
  facts.pendingSource = tail.source;
  facts.pendingHandle = tail.handle;
  facts.preparedCandidateTicket = ticket;
  EXPECT_TRUE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(tail.handle));
  facts.preparedCandidateTicket->source.sequence = tail.source.sequence + 1;
  EXPECT_FALSE(facts.HasAcceptedQueuedSelectionInput(ticket.handle));

  // Signalling the exact marker is not the same as reconciling its ownership.
  // Permit the existing submission reconciliation path rather than blocking on
  // an already signalled dependency.
  state.completedValue = state.lastTimelineSignalValue;
  state.autoComplete = true;
  EXPECT_TRUE(graph->HasPendingSubmission());
  EXPECT_EQ(graph->ObserveProducerAdmissionDependency(), Admission::GPU_COMPLETE);
  EXPECT_FALSE(TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph)
                   .CanDeferPendingRenderReconciliation());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  const auto completed = graph->ReconcilePendingSubmission();
  EXPECT_EQ(completed.status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_FALSE(graph->HasPendingSubmission());
  EXPECT_FALSE(graph->ObservePendingProducerCompletion());
  EXPECT_EQ(graph->ObserveProducerAdmissionDependency(), Admission::NO_EXACT_ACCEPTED_WORK);
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  renderer.UnInit();
  executionAuthority->ClearAll();
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  ASSERT_TRUE(bundle.DetachVideoGraph());
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
  bundleOwner.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GraphOperationClaimSurvivesConcurrentSuccessorHandoffAndDetachRetry)
{
  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  auto activeBuild = TEST::BuildGuiOnlyRuntime(state, 1);
  ASSERT_TRUE(activeBuild.Succeeded());
  auto active = std::shared_ptr<VulkanRuntimeBundle>{std::move(activeBuild.bundle)};
  ASSERT_TRUE(active->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active->Activate());
  ASSERT_TRUE(active->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());

  auto candidateBuild = TEST::BuildGuiOnlyRuntime(state, 2, std::nullopt, {64, 36}, active.get());
  ASSERT_TRUE(candidateBuild.Succeeded());
  auto candidate = std::shared_ptr<VulkanRuntimeBundle>{std::move(candidateBuild.bundle)};
  ASSERT_TRUE(candidate->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(candidate->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  auto* const graph = candidate->VideoGraph();
  ASSERT_NE(graph, nullptr);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  active->SetExecutionAuthority(authority);
  candidate->SetExecutionAuthority(authority);
  auto activeRecord = authority->CreateRecord(active);
  auto candidateRecord = authority->CreateRecord(candidate);
  ASSERT_NE(activeRecord, nullptr);
  ASSERT_NE(candidateRecord, nullptr);
  authority->PublishActive(activeRecord);
  authority->PublishCandidate(candidateRecord);

  auto candidateLease = authority->AcquireCandidate();
  ASSERT_TRUE(candidateLease);
  ASSERT_EQ(candidateLease.Runtime(), candidate.get());
  auto graphPin = TEST::VulkanRuntimeExecutionAuthorityTestAccess::PinGraph(*authority,
                                                                            candidateLease,
                                                                            graph);
  ASSERT_TRUE(graphPin);
  VulkanRuntimeVideoGraph::OperationClaim operationClaim;
  ASSERT_EQ(graph->TryAcquireOperationClaim(operationClaim),
            VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);

  // The owner may select the exact successor record while a renderer operation is in flight.
  // This changes execution selection only; it does not grant physical presentation authority.
  std::atomic<bool> handoffSucceeded{false};
  std::thread successorOwner([&]
  {
    handoffSucceeded = authority->HandoffActiveToCandidate(
        activeRecord, candidateRecord, "C4_P2D_TEST_GRAPH_OPERATION_IN_FLIGHT");
  });
  successorOwner.join();
  ASSERT_TRUE(handoffSucceeded.load());
  EXPECT_EQ(authority->AcquireActive().Runtime(), candidate.get());
  EXPECT_EQ(candidateLease.Runtime(), candidate.get())
      << "the exact execution lease keeps the selected runtime alive across owner handoff";
  EXPECT_EQ(graphPin.Graph(), graph)
      << "the exact graph pin remains attached to the handed-off runtime record";
  EXPECT_TRUE(operationClaim.IsFor(*graph));

  // Remove the graph pin while the operation claim still owns producer state. Detach must then
  // defer on conservative BUSY ownership, and the established owner retry must succeed later.
  graphPin = VulkanRuntimeExecutionAuthority::GraphLifetimePin{};
  EXPECT_TRUE(candidate->ObserveOutstandingOwnership().video);
  EXPECT_FALSE(candidate->DetachVideoGraph());
  EXPECT_EQ(candidate->VideoGraph(), graph)
      << "a claimed graph cannot be destroyed by runtime successor owner progression";

  operationClaim = VulkanRuntimeVideoGraph::OperationClaim{};
  authority->ClearAll("C4_P2D_TEST_COMPLETE");
  candidateLease = VulkanRuntimeExecutionAuthority::Lease{};
  ASSERT_TRUE(candidate->DetachVideoGraph());
  EXPECT_EQ(candidate->VideoGraph(), nullptr);
  ASSERT_TRUE(candidate->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*candidate, state));
  ASSERT_TRUE(candidate->BeginRetire());
  ASSERT_TRUE(candidate->FinishRetire());
  candidate.reset();

  ASSERT_TRUE(active->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*active, state));
  ASSERT_TRUE(active->DetachVideoGraph());
  ASSERT_TRUE(active->BeginRetire());
  ASSERT_TRUE(active->FinishRetire());
  active.reset();
  g_videoGraphAttachState = nullptr;
}

static void RunActiveSdrExecution(bool joined)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan progressWinSystem;
  struct RestoreProgressWinSystem
  {
    CWinSystemBase* previous{CServiceBroker::GetWinSystem()};
    ~RestoreProgressWinSystem() { CServiceBroker::RegisterWinSystem(previous); }
  } restoreProgressWinSystem;
  CServiceBroker::RegisterWinSystem(&progressWinSystem);
  TEST::NativeGraphState state;
  // Qualify exact WSI present-fence release during local quiescence.
  state.enableSwapchainMaintenance1 = true;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  auto build = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(build.Succeeded());
  auto bundleOwner = std::shared_ptr<VulkanRuntimeBundle>{std::move(build.bundle)};
  ASSERT_NE(bundleOwner, nullptr);
  auto& bundle = *bundleOwner;
  ASSERT_EQ(bundle.VideoGraph(), nullptr);
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);

  auto candidateRecipe = TEST::GuiOnlyRecipe();
  VulkanNativeOutputPolicyAuthority candidatePolicyAuthority;
  const auto candidatePqPolicy = candidatePolicyAuthority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(candidatePqPolicy.Succeeded());
  candidateRecipe.outputPolicy = candidatePqPolicy.snapshot;

  VulkanNativeRuntimeAdmissionFacts candidateFacts;
  candidateFacts.outputPolicy = candidateRecipe.outputPolicy;
  candidateFacts.outputEnvironment = candidateRecipe.outputEnvironment;
  candidateFacts.foundation = candidateRecipe.foundation;
  candidateFacts.surface = candidateRecipe.surface;
  candidateFacts.surfaceIdentity = candidateRecipe.surfaceIdentity;
  candidateFacts.drawableGeneration = {2};
  candidateFacts.geometry = TEST::GuiOnlySnapshot(candidateRecipe, 2).geometry;
  candidateFacts.guiExtent = {64, 36};
  candidateFacts.guiTargetGeneration = candidateRecipe.guiTargetGeneration;
  candidateFacts.guiPoolGeneration = candidateRecipe.guiPoolGeneration;
  candidateFacts.guiDescriptorCapacity = candidateRecipe.guiDescriptorCapacity;
  candidateFacts.samplerApi = candidateRecipe.samplerApi;
  candidateFacts.descriptorApi = candidateRecipe.descriptorApi;
  candidateFacts.guiPipelineApi = candidateRecipe.guiPipelineApi;
  candidateFacts.guiImageApi = candidateRecipe.guiImageApi;
  candidateFacts.guiOffscreenApi = candidateRecipe.guiOffscreenApi;
  candidateFacts.guiDrawApi = candidateRecipe.guiDrawApi;
  candidateFacts.compositionPoolGeneration = candidateRecipe.compositionPoolGeneration;
  candidateFacts.compositionPipelineApi = candidateRecipe.compositionPipelineApi;
  candidateFacts.compositionImageApi = candidateRecipe.compositionImageApi;
  candidateFacts.compositionOffscreenApi = candidateRecipe.compositionOffscreenApi;
  candidateFacts.compositionApi = candidateRecipe.compositionApi;
  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  auto candidateBuild =
      VulkanNativeRuntimeBuilder::CreateCore(candidateFacts, TEST::NativeApis());
  ASSERT_TRUE(candidateBuild.Succeeded());
  auto stagedCandidate =
      std::shared_ptr<VulkanRuntimeBundle>{std::move(candidateBuild.bundle)};
  ASSERT_NE(stagedCandidate, nullptr);
  ASSERT_TRUE(stagedCandidate->OutputPolicy());
  ASSERT_EQ(stagedCandidate->OutputPolicy()->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  ASSERT_EQ(stagedCandidate->VideoGraph(), nullptr);

  auto executionAuthority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  bundle.SetExecutionAuthority(executionAuthority);
  stagedCandidate->SetExecutionAuthority(executionAuthority);
  auto activeRecord = executionAuthority->CreateRecord(bundleOwner);
  auto candidateRecord = executionAuthority->CreateRecord(stagedCandidate);
  ASSERT_NE(activeRecord, nullptr);
  ASSERT_NE(candidateRecord, nullptr);
  executionAuthority->PublishActive(activeRecord);
  executionAuthority->PublishCandidate(candidateRecord);

  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(
      *bundle.VideoGraph(), std::make_unique<Hdr10TestSourceImporter>());

  const KODI::VIDEO::VideoSourceColorEncoding sdrEncoding{
      AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sourceState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P10LE, sdrEncoding);
  sourceState.classification = KODI::VIDEO::VideoSourceClassification::SDR;

  const auto populatePicture = [&sourceState](VideoPicture& picture,
                                               const VideoPictureIdentity& identity) {
    picture.identity = identity;
    picture.sourcePacketSequence = identity.sequence;
    picture.sourceContributorIdentity = {identity.sequence, identity.timelineGeneration};
    picture.sourceColorState = sourceState;
    picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
    picture.executionScanState =
        KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
    picture.iWidth = 64;
    picture.iHeight = 36;
    picture.iDisplayWidth = 64;
    picture.iDisplayHeight = 36;
  };

  const VideoPictureIdentity firstSource{4, 233, 1};
  VideoPicture firstPicture;
  populatePicture(firstPicture, firstSource);
  VulkanVideoRenderer renderer(
      *bundle.VideoGraph(),
      bundle.VideoGraph()->RuntimeValidityToken(),
      executionAuthority,
      VulkanProductionRoutePreferences{joined, joined, joined, joined});
  ASSERT_TRUE(renderer.Configure(firstPicture, 59.94F, 0));
  const auto rendererCapabilities = renderer.GetColorCapabilities();
  ASSERT_EQ(rendererCapabilities.renderTargetMode,
            KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT);

  ASSERT_TRUE(bundle.OutputEnvironment());
  KODI::VIDEO::DisplayColorCapabilities displayCapabilities;
  displayCapabilities.generation = bundle.OutputEnvironment()->displayGeneration;
  displayCapabilities.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  displayCapabilities.peakLuminanceNits = 250.0F;
  displayCapabilities.luminanceSource = KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  KODI::VIDEO::VideoColorPolicySettings colorSettings;
  colorSettings.rendererPreference = KODI::VIDEO::RendererPreference::COLOR_PROCESSOR;
  colorSettings.peakDetectionPreference = KODI::VIDEO::VideoPeakDetectionPreference::OFF;

  CDVDClock clock;
  clock.SetTimelineGeneration(firstSource.timelineGeneration);
  CTestVulkanNativeRenderMsg renderMsg;
  CRenderManager renderManager(clock, &renderMsg);
  CTestVulkanNativeRenderManagerCleanup renderManagerCleanup(renderManager);
  ASSERT_TRUE(CTestVulkanNativeTransportAccess::BindRenderer(renderManager, &renderer));
  const auto renderInfo = renderer.GetRenderInfo();
  ASSERT_GT(renderInfo.max_buffer_size, 2);
  CTestVulkanNativeTransportAccess::ConfigurePresentationPool(renderManager,
                                                               renderInfo.max_buffer_size + 1);

  KODI::VIDEO::VideoColorPolicySnapshots policyCandidate;
  policyCandidate.renderer = rendererCapabilities;
  policyCandidate.display = displayCapabilities;
  policyCandidate.settings = colorSettings;
  policyCandidate.hasOutputEnvironment = true;
  policyCandidate.outputEnvironment = *bundle.OutputEnvironment();
  const auto snapshots = CTestVulkanNativeTransportAccess::PublishPolicySnapshots(
      renderManager, std::move(policyCandidate));
  ASSERT_TRUE(snapshots.HasValidGenerations());
  auto colorPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
      {sourceState, KODI::VIDEO::SourceScanMode::PROGRESSIVE}, snapshots.renderer,
      snapshots.display, snapshots.settings);
  ASSERT_EQ(colorPolicy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
  ASSERT_EQ(colorPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::DIRECT);
  ASSERT_EQ(colorPolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::SDR_BT709);
  ASSERT_EQ(colorPolicy.desiredOutput.mode, KODI::VIDEO::VideoOutputMode::SDR);
  colorPolicy.outputEnvironment = snapshots.outputEnvironment;

  // The RenderManager admission boundary must defer the exact caller-owned picture before it
  // issues a work ticket when another graph operation is active. This uses the real runtime
  // acknowledgement, graph pin and graph claim path, then reuses the same picture below.
  const auto busyReservation = renderManager.ReservePresentation(firstSource);
  ASSERT_TRUE(busyReservation);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  CRenderManager::PictureSubmissionResult admissionBusy{};
  {
    VulkanRuntimeVideoGraph::OperationClaim graphOperation;
    ASSERT_EQ(bundle.VideoGraph()->TryAcquireOperationClaim(graphOperation),
              VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);
    volatile std::atomic_bool stop{false};
    const auto deferred = renderManager.AddVideoPicture(
        firstPicture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *busyReservation, colorPolicy);
    admissionBusy = deferred.result;
    EXPECT_EQ(attachState.renderCalls, 0U)
        << "graph contention is rejected before producer submission";
  }
  EXPECT_EQ(admissionBusy, CRenderManager::PictureSubmissionResult::GRAPH_OPERATION_BUSY);
  EXPECT_EQ(firstPicture.identity, firstSource)
      << "RenderManager returns the original decoded picture to its caller for retry";
  EXPECT_FALSE(renderManager.GetVideoPresentationInfo().valid)
      << "BUSY admission must not publish CURRENT or a work ticket";

  if (joined)
  {
    const auto reservation = renderManager.ReservePresentation(firstSource);
    ASSERT_TRUE(reservation);
    ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput),
              KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);

    volatile std::atomic_bool stop{false};
    const auto submission = renderManager.AddVideoPicture(
        firstPicture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *reservation, colorPolicy);

    ASSERT_EQ(submission.result, CRenderManager::PictureSubmissionResult::ACCEPTED);

    const auto queued = CTestVulkanNativeTransportAccess::InspectQueuedPresentation(
        renderManager, reservation->handle);
    ASSERT_TRUE(queued);
    ASSERT_TRUE(queued->workTicket);
    EXPECT_FALSE(queued->presentationPermit);
    EXPECT_EQ(queued->workTicket->source, firstSource);
    EXPECT_EQ(queued->workTicket->handle, reservation->handle);
    EXPECT_TRUE(renderManager.ValidateVideoPresentationWorkTicket(*queued->workTicket));

    const auto producerState = bundle.VideoGraph()->ObserveProducerState();
    ASSERT_TRUE(producerState.facts);
    EXPECT_EQ(producerState.facts->deferredJoinedTicket, queued->workTicket);
    EXPECT_EQ(attachState.renderCalls, 0U);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_TRUE(bundle.VideoGraph()->JoinedSubmissionBlocksCapacity());

    EXPECT_EQ(renderer.RetireFrame(reservation->handle,
                                  RendererRetirementReason::SHUTDOWN),
              RendererRetirementNotificationStatus::ACCEPTED);
    EXPECT_EQ(renderer.TryReleaseBuffer(reservation->handle),
              RendererReleaseStatus::RELEASED);
    EXPECT_FALSE(bundle.VideoGraph()->JoinedSubmissionBlocksCapacity());
    EXPECT_EQ(attachState.renderCalls, 0U);

    state.autoComplete = true;
    ASSERT_TRUE(bundle.BeginQuiesce());
    EXPECT_TRUE(DrainBundle(bundle, state));

    renderer.UnInit();
    executionAuthority->ClearAll();
    ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
    renderManagerCleanup.Dismiss();

    ASSERT_TRUE(stagedCandidate->BeginQuiesce());
    EXPECT_TRUE(DrainBundle(*stagedCandidate, state));
    ASSERT_TRUE(stagedCandidate->BeginRetire());
    ASSERT_TRUE(stagedCandidate->FinishRetire());
    stagedCandidate.reset();

    ASSERT_TRUE(bundle.DetachVideoGraph());
    ASSERT_TRUE(bundle.BeginRetire());
    ASSERT_TRUE(bundle.FinishRetire());
    bundleOwner.reset();
    g_videoGraphAttachState = nullptr;
    return;
  }

  auto submitAndPresent = [&](const VideoPictureIdentity& source, const VideoPicture& picture,
                              uint32_t expectedPresentCount, RenderFrameHandle& presentedHandle)
  {
    ASSERT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
    const auto reservation = renderManager.ReservePresentation(source);
    ASSERT_TRUE(reservation);
    presentedHandle = reservation->handle;

    ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput),
              KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
    volatile std::atomic_bool stop{false};
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> issuedTicket;
    attachState.onRender = [&] {
      // The mock render callback runs under the backend render lock. Observe
      // the scheduling state on an independent test thread while submission
      // is paused, not by acquiring the scheduler lock on the render thread.
      std::thread observer([&] {
        const auto submitting = CTestVulkanNativeTransportAccess::InspectSubmittingPresentation(
            renderManager, reservation->handle);
        ASSERT_TRUE(submitting);
        ASSERT_TRUE(submitting->workTicket);
        issuedTicket = submitting->workTicket;
        EXPECT_EQ(renderManager.GetVideoPresentationWorkTicketState(*issuedTicket),
                  KODI::VIDEO::VideoPresentationWorkTicketState::ISSUED);
        EXPECT_FALSE(submitting->presentationPermit);
      });
      observer.join();
    };
    const auto submission = renderManager.AddVideoPicture(
        picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *reservation, colorPolicy);
    attachState.onRender = {};
    ASSERT_EQ(submission.result, CRenderManager::PictureSubmissionResult::ACCEPTED);
    ASSERT_TRUE(issuedTicket);
    const auto queued = CTestVulkanNativeTransportAccess::InspectQueuedPresentation(
        renderManager, reservation->handle);
    ASSERT_TRUE(queued);
    ASSERT_EQ(queued->workTicket, issuedTicket);
    EXPECT_EQ(issuedTicket->source, source);
    EXPECT_EQ(issuedTicket->handle, reservation->handle);
    EXPECT_EQ(issuedTicket->runtimeOwnerIdentity, bundle.OwnerInstanceIdentity().value);
    EXPECT_EQ(issuedTicket->runtimeGeneration, bundle.Generation());
    EXPECT_EQ(issuedTicket->presentationTargetIdentity, bundle.OutputPresentationTargetIdentity());
    EXPECT_EQ(issuedTicket->presentationTargetGeneration, bundle.OutputPresentationTargetGeneration());
    EXPECT_TRUE(renderManager.ValidateVideoPresentationWorkTicket(*issuedTicket));
    EXPECT_FALSE(queued->presentationPermit);
    EXPECT_EQ(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
                  *bundle.VideoGraph()).PendingWorkTicket(), issuedTicket);
    EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction());
    EXPECT_EQ(attachState.renderCalls, expectedPresentCount + 1);

    // The producer publishes the exact post-libplacebo resource before the
    // composition frame is admitted. Build canonical geometry from that
    // completed publication rather than inventing a placement-only frame.
    const uint64_t producerCompletionValue = state.lastTimelineSignalValue;
    ASSERT_NE(producerCompletionValue, 0U);
    state.completedValue = std::max(state.completedValue, producerCompletionValue);
    const auto producerCompletion = bundle.VideoGraph()->ReconcilePendingSubmission();
    ASSERT_EQ(producerCompletion.status,
              KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS);
    ASSERT_EQ(producerCompletion.completed, 1U);
    ASSERT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction());
    ASSERT_NE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(source), nullptr);
    const VulkanRuntimeFrameInput::VideoFrame videoFrame = MakeCanonicalVideoFrame(bundle, source);
    ASSERT_TRUE(videoFrame.geometry);
    ASSERT_EQ(videoFrame.workTicket, issuedTicket);
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));
    ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));

    if (expectedPresentCount == 0)
    {
      CompleteTimeline(state);
      ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED)
          << "the direct coordinator admission must start with a completed current GUI target";
      auto input = GuiOnlyFrameInput(bundle);
      input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
      input.videoExpected = true;
      input.videoFrame = videoFrame;
      const auto exactBefore = bundle.VideoGraph()->ObserveExactPublication(
          source, std::nullopt, videoFrame.rendererExecutionGeneration);
      ASSERT_TRUE(exactBefore);
      const auto signalsBeforeBusyRead = state.timelineSignals.size();
      // The real progressive SDR producer now carries its admitted work identity.
      ASSERT_EQ(videoFrame.workTicket, issuedTicket);
      EXPECT_EQ(exactBefore->key.workTicket, issuedTicket);
      auto invalid = input;
      invalid.videoFrame->source = {};
      VulkanVideoAdmissionObservation rejected;
      EXPECT_EQ(bundle.FrameCoordinator()->ProgressAccepted(invalid, 0, &rejected),
                VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE);
      EXPECT_EQ(rejected.rejection, VulkanVideoAdmissionRejection::INVALID_SOURCE_IDENTITY);
      EXPECT_EQ(rejected.source, std::optional{invalid.videoFrame->source});
      EXPECT_EQ(rejected.workTicket, videoFrame.workTicket);
      EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      EXPECT_EQ(state.timelineSignals.size(), signalsBeforeBusyRead);
      TEST::VulkanRuntimeVideoGraphTestAccess::SetNextExactReadStatusForTesting(
          *bundle.VideoGraph(), VulkanCompletedVideoTargetReadStatus::CPU_BUSY);

      VulkanVideoAdmissionObservation admission;
      admission.rejection = VulkanVideoAdmissionRejection::NO_VIDEO_FRAME;
      admission.source = source;
      admission.workTicket = videoFrame.workTicket;
      const auto busy = bundle.FrameCoordinator()->ProgressAccepted(input, 0, &admission);
      EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NONE);
      EXPECT_FALSE(admission.source);
      EXPECT_FALSE(admission.workTicket);
      EXPECT_EQ(busy, VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY);
      EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
          << "CPU contention must leave the coordinator at its retryable state";
      EXPECT_EQ(state.timelineSignals.size(), signalsBeforeBusyRead)
          << "BUSY must not submit composition work or consume a GPU completion identity";
      EXPECT_TRUE(bundle.GuiGraph()->Frame().HasCurrentContent())
          << "BUSY must return the exact GUI lease without quarantining its current target";
      const auto exactAfterBusy = bundle.VideoGraph()->ObserveExactPublication(
          source, std::nullopt, videoFrame.rendererExecutionGeneration);
      ASSERT_TRUE(exactAfterBusy);
      EXPECT_EQ(exactAfterBusy->key, exactBefore->key)
          << "the same exact publication and work ticket must remain available";

      // The injected result above proves the coordinator's caller contract. Exercise the actual
      // graph transaction claim separately: hold it while the composition coordinator attempts
      // its exact read, then release it and verify the same input retries successfully.
      VulkanRuntimeFrameCoordinatorStatus contended{};
      {
        VulkanRuntimeVideoGraph::OperationClaim graphOperation;
        ASSERT_EQ(bundle.VideoGraph()->TryAcquireOperationClaim(graphOperation),
                  VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);
        admission.rejection = VulkanVideoAdmissionRejection::PUBLICATION_CURRENT_ABSENT;
        admission.source = source;
        admission.workTicket = videoFrame.workTicket;
        contended = bundle.FrameCoordinator()->ProgressAccepted(input, 0, &admission);
        EXPECT_EQ(admission.rejection, VulkanVideoAdmissionRejection::NONE);
        EXPECT_FALSE(admission.source);
        EXPECT_FALSE(admission.workTicket);
        EXPECT_EQ(contended, VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY);
        EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
            << "real graph-operation contention must leave composition retryable";
        EXPECT_EQ(state.timelineSignals.size(), signalsBeforeBusyRead)
            << "contended exact read must not start a Vulkan composition submission";
        EXPECT_TRUE(bundle.GuiGraph()->Frame().HasCurrentContent())
            << "real CPU_BUSY must return the GUI lease without losing its current content";
      }
      const auto exactAfterGraphBusy = bundle.VideoGraph()->ObserveExactPublication(
          source, std::nullopt, videoFrame.rendererExecutionGeneration);
      ASSERT_TRUE(exactAfterGraphBusy);
      EXPECT_EQ(exactAfterGraphBusy->key, exactBefore->key)
          << "real graph contention must preserve the exact completed target and ticket";

      static_cast<void>(bundle.ProgressNativeFrameWork());
      EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
                VulkanCompositionMode::VIDEO_GUI);
      EXPECT_EQ(bundle.FrameCoordinator()->InputVideoSourceForDiagnostics(),
                std::optional{source})
          << "the existing runtime owner must retry the exact retained source";
    }

    VulkanRuntimeBundle::VulkanNativeFrameProgressResult presentation;
    bool observedExactOwnerOutput = false;
    for (unsigned int attempt = 0; attempt < 32 && state.presents == expectedPresentCount;
         ++attempt)
    {
      CompleteTimeline(state);
      bundle.ProgressNativeFrameWork();
      if (bundle.HasCompletedVideoSdrOutputForPresentation())
      {
        const auto exact = bundle.ObserveOwnerSdrVideoOutput(*issuedTicket);
        ASSERT_TRUE(exact);
        EXPECT_EQ(exact->source, source);
        auto stale = *issuedTicket;
        ++stale.identity.value;
        EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(stale));
        observedExactOwnerOutput = true;
      }
      presentation = bundle.PresentCompletedNativeFrame();
    }
    if (state.presents != expectedPresentCount + 1)
    {
      ADD_FAILURE() << "native presentation did not submit: coordinator="
                    << static_cast<int>(bundle.FrameCoordinator()->State())
                    << " videoPending=" << bundle.VideoGraph()->HasPendingSubmission()
                    << " producerActive="
                    << KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction()
                    << " producerPublication="
                    << KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current().has_value()
                    << " composition="
                    << static_cast<int>(bundle.CompositionGraph()->LegacyStateForDiagnostics())
                    << " output=" << static_cast<int>(bundle.OutputGraph()->FusedExecutor().State())
                    << " outputPublication="
                    << bundle.OutputGraph()->Publication().Current().has_value()
                    << " presentationPending="
                    << bundle.PresentationGraph()->Coordinator().IsPending()
                    << " gui=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
                    << " acquisitions=" << state.acquisitions
                    << " copies=" << state.copyImageCalls
                    << " outputDrawCalls=" << state.outputDrawCalls
                    << " finalDisposition=" << static_cast<int>(presentation.presentation);
      return;
    }
    EXPECT_EQ(presentation.presentation,
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
    EXPECT_TRUE(observedExactOwnerOutput);
    EXPECT_EQ(presentation.submittedVideoWorkTicket, issuedTicket);
    EXPECT_FALSE(bundle.VideoGraph()->HasPendingSubmission());
    ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(source));
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
    EXPECT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());

    for (unsigned int attempt = 0;
         attempt < 16 && bundle.PresentationGraph()->Coordinator().IsPending(); ++attempt)
    {
      CompleteTimeline(state);
      bundle.ProgressNativeFrameWork();
    }
    EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
    EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

    EXPECT_EQ(renderer.RetireFrame(reservation->handle,
                                  RendererRetirementReason::PRESENTATION_SUPERSEDED),
              RendererRetirementNotificationStatus::ACCEPTED);
    EXPECT_EQ(renderer.TryReleaseBuffer(reservation->handle), RendererReleaseStatus::RELEASED);
    EXPECT_EQ(activeRecord->OutstandingLeases(), 0U);
    EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  };

  RenderFrameHandle firstHandle;
  submitAndPresent(firstSource, firstPicture, 0, firstHandle);
  EXPECT_TRUE(firstHandle.HasGeneration());

  const VideoPictureIdentity secondSource{4, 234, 1};
  VideoPicture secondPicture;
  populatePicture(secondPicture, secondSource);
  RenderFrameHandle secondHandle;
  submitAndPresent(secondSource, secondPicture, 1, secondHandle);
  EXPECT_TRUE(secondHandle.HasGeneration());
  EXPECT_NE(secondHandle, firstHandle);
  EXPECT_EQ(state.presents, 2U);
  EXPECT_GT(state.presentFenceCreates, 0U)
      << "exact WSI presentation-release capability must be exercised";
  EXPECT_EQ(attachState.renderCalls, 2U);

  // Exercise the physical failure boundary through the real RenderManager -> Vulkan renderer ->
  // graph path. Progressive SDR has one exact work ticket; central Bob qualification also
  // binds both exact producer operations before FIELD0 is submitted.
  const VideoPictureIdentity bobSource{4, 235, 1};
  VideoPicture bobPicture;
  populatePicture(bobPicture, bobSource);
  bobPicture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  bobPicture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(bobPicture.sourceScanState);
  bobPicture.sourceTemporalState =
      KODI::VIDEO::MakeVideoSourceTemporalState(25, 1, false, false, 0);
  bobPicture.pts = 2'000'000;
  bobPicture.iDuration = 40'000;
  ASSERT_TRUE(renderer.Configure(bobPicture, 25.0F, 0));
  VIDEOPLAYER::CProcessInfoWayland bobProcessInfo;
  bobProcessInfo.ResetVideoCodecInfo();
  bobProcessInfo.SetSwDeinterlacingMethods();
  const CVideoSettings defaultVideoSettings;
  const auto selectedBobMethod =
      bobProcessInfo.ResolveVideoDeinterlacingMethod(defaultVideoSettings.m_InterlaceMethod);
  ASSERT_EQ(defaultVideoSettings.m_InterlaceMethod, VS_INTERLACEMETHOD_AUTO);
  ASSERT_EQ(selectedBobMethod, VS_INTERLACEMETHOD_DEINTERLACE);
  const auto bobPolicy = KODI::VIDEO::ResolveVideoColorPolicy(
      {sourceState, KODI::VIDEO::SourceScanMode::INTERLACED}, snapshots.renderer,
      snapshots.display, snapshots.settings);
  ASSERT_EQ(bobPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::DIRECT);
  auto exactBobPolicy = bobPolicy;
  exactBobPolicy.outputEnvironment = snapshots.outputEnvironment;

  const auto rejectedBobReservation = renderManager.ReservePresentation(bobSource);
  ASSERT_TRUE(rejectedBobReservation);
  auto mismatchedBobPolicy = exactBobPolicy;
  ASSERT_TRUE(mismatchedBobPolicy.outputEnvironment);
  ++mismatchedBobPolicy.outputEnvironment->settingsGeneration;
  ASSERT_EQ(renderer.SubmitColorOutputSignal(exactBobPolicy.desiredOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  volatile std::atomic_bool bobStop{false};
  const auto mismatchedBobSubmission = renderManager.AddVideoPicture(
      bobPicture, bobStop, selectedBobMethod,
      CRenderManager::PresentationRequestType::NORMAL, *rejectedBobReservation,
      mismatchedBobPolicy);
  EXPECT_EQ(mismatchedBobSubmission.result,
            CRenderManager::PictureSubmissionResult::QUALIFIED_EXECUTION_REJECTED)
      << "active SDR Bob must reject a different output-environment identity before graph work";
  EXPECT_EQ(attachState.renderCalls, 2U)
      << "mismatched authority cannot reach producer execution";
  EXPECT_FALSE(CTestVulkanNativeTransportAccess::InspectSubmittingPresentation(
      renderManager, rejectedBobReservation->handle));
  EXPECT_FALSE(CTestVulkanNativeTransportAccess::InspectQueuedPresentation(
      renderManager, rejectedBobReservation->handle));

  // A failed exact binding cancels only that SUBMITTING reservation. Retrying the same decoded
  // picture with the current environment obtains a new handle and a new ticket below.
  const auto bobReservation = renderManager.ReservePresentation(bobSource);
  ASSERT_TRUE(bobReservation);
  EXPECT_NE(bobReservation->handle, rejectedBobReservation->handle);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(exactBobPolicy.desiredOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> bobTicketAtGraphAdmission;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicketState> bobTicketStateAtGraphAdmission;
  bool bobPresentationPermitAtGraphAdmission{};
  attachState.onRender = [&] {
    // As above, keep the exact in-flight observation separate from the
    // backend lock domain; join before submission can advance to QUEUED.
    std::thread observer([&] {
      const auto submittingBob = CTestVulkanNativeTransportAccess::InspectSubmittingPresentation(
          renderManager, bobReservation->handle);
      if (!submittingBob || !submittingBob->workTicket)
        return;
      bobTicketAtGraphAdmission = *submittingBob->workTicket;
      bobTicketStateAtGraphAdmission =
          renderManager.GetVideoPresentationWorkTicketState(*bobTicketAtGraphAdmission);
      bobPresentationPermitAtGraphAdmission = submittingBob->presentationPermit.has_value();
    });
    observer.join();
  };
  const auto bobSubmission = renderManager.AddVideoPicture(
      bobPicture, bobStop, selectedBobMethod,
      CRenderManager::PresentationRequestType::NORMAL, *bobReservation, exactBobPolicy);
  attachState.onRender = {};
  ASSERT_EQ(bobSubmission.result, CRenderManager::PictureSubmissionResult::ACCEPTED)
      << "active SDR Bob admission must bind the exact runtime output before graph submission";
  ASSERT_TRUE(bobTicketAtGraphAdmission);
  EXPECT_EQ(bobTicketAtGraphAdmission->source, bobSource);
  EXPECT_EQ(bobTicketAtGraphAdmission->handle, bobReservation->handle);
  ASSERT_TRUE(bobTicketStateAtGraphAdmission);
  EXPECT_EQ(*bobTicketStateAtGraphAdmission,
            KODI::VIDEO::VideoPresentationWorkTicketState::ISSUED)
      << "the graph receives exact work identity while the slot remains SUBMITTING";
  EXPECT_FALSE(bobPresentationPermitAtGraphAdmission)
      << "an ISSUED work ticket does not grant presentation authority";

  const auto queuedBob = CTestVulkanNativeTransportAccess::InspectQueuedPresentation(
      renderManager, bobReservation->handle);
  ASSERT_TRUE(queuedBob);
  ASSERT_TRUE(queuedBob->workTicket);
  const auto bobTicket = *queuedBob->workTicket;
  ASSERT_TRUE(bobTicket.IsValid());
  EXPECT_EQ(bobTicket.source, bobSource);
  EXPECT_EQ(bobTicket.handle, bobReservation->handle);
  EXPECT_EQ(bobTicket.runtimeOwnerIdentity, bundle.OwnerInstanceIdentity().value);
  EXPECT_EQ(bobTicket.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(bobTicket.rendererExecutionGeneration,
            CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager));
  EXPECT_EQ(bobTicket.executionContextGeneration,
            bundle.VideoGraph()->ExecutionContext().contextGeneration);
  EXPECT_EQ(bobTicket.presentationTargetGeneration,
            bundle.OutputPresentationTargetGeneration());
  EXPECT_EQ(bobTicket.presentationTargetIdentity,
            bundle.OutputPresentationTargetIdentity());
  EXPECT_EQ(renderManager.GetVideoPresentationWorkTicketState(bobTicket),
            KODI::VIDEO::VideoPresentationWorkTicketState::VALID);
  EXPECT_EQ(*bobTicketAtGraphAdmission, bobTicket)
      << "queueing preserves the exact ticket observed during graph admission";
  EXPECT_FALSE(queuedBob->presentationPermit)
      << "an issued work ticket does not grant native presentation authority";
  EXPECT_FALSE(renderManager.GetVideoPresentationInfo().valid)
      << "a queued Bob ticket does not make the source PRESENT_CURRENT or output-adoptable";
  ASSERT_EQ(queuedBob->fieldRequirement.deinterlace,
            KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB);
  const auto bobFieldSequence =
      KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
          queuedBob->fieldRequirement, bobSource, bobTicket.rendererExecutionGeneration,
          bobTicket.runtimeGeneration);
  ASSERT_TRUE(bobFieldSequence);
  ASSERT_TRUE(bobFieldSequence->successor);
  ASSERT_TRUE(bundle.VideoGraph()->HasPendingSubmission());
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).PendingWorkTicket());
  EXPECT_EQ(*KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).PendingWorkTicket(), bobTicket)
      << "the producer received the exact ticket minted while the slot was SUBMITTING";
  EXPECT_EQ(attachState.renderCalls, 3U)
      << "the real admission path submitted FIELD0 once";

  std::optional<KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult>
      reentrantField1Reconcile;
  bool field1ObservationBusy{};
  attachState.onRender = [&]
  {
    // FIELD0 completion synchronously progresses FIELD1 under the same graph claim. Re-enter the
    // runtime owner from FIELD1's synchronous render callback and prove that partial producer
    // state is not exposed and a competing operation receives retryable BUSY.
    auto* const graph = bundle.VideoGraph();
    field1ObservationBusy = graph->ObserveProducerState().status ==
                            VulkanRuntimeVideoGraph::OperationClaimStatus::BUSY;
    reentrantField1Reconcile = graph->ReconcilePendingSubmission();
  };
  const auto field0Completion = bundle.VideoGraph()->ReconcilePendingSubmission();
  attachState.onRender = {};
  ASSERT_TRUE(reentrantField1Reconcile);
  EXPECT_TRUE(field1ObservationBusy)
      << "FIELD1 producer state must not be observed while its transaction is in flight";
  EXPECT_EQ(reentrantField1Reconcile->status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY)
      << "FIELD1 reentry must be surfaced as retryable graph-operation contention";
  EXPECT_EQ(attachState.renderCalls, 4U)
      << "reentrant owner progression cannot issue FIELD1 a second time";
  EXPECT_EQ(field0Completion.status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING)
      << "FIELD0 completion progresses FIELD1 under the same graph owner";
  const auto* const completedField0 = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(
      bobSource, *bobFieldSequence->first.outputOperation);
  ASSERT_NE(completedField0, nullptr);
  EXPECT_EQ(completedField0->workTicket, std::optional{bobTicket});
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(
      bobSource, *bobFieldSequence->successor->outputOperation));
  EXPECT_EQ(attachState.renderCalls, 4U)
      << "FIELD1 is submitted by completion-owner progression, without another decoded admission";
  EXPECT_EQ(*KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).PendingWorkTicket(), bobTicket);

  const auto field1Completion = bundle.VideoGraph()->ReconcilePendingSubmission();
  EXPECT_EQ(field1Completion.status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS);
  const auto* const completedField1 = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(
      bobSource, *bobFieldSequence->successor->outputOperation);
  ASSERT_NE(completedField1, nullptr);
  const auto* const completedField0Final = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().FindExact(
      bobSource, *bobFieldSequence->first.outputOperation);
  ASSERT_NE(completedField0Final, nullptr);
  EXPECT_EQ(completedField1->workTicket, std::optional{bobTicket});
  EXPECT_EQ(completedField1->fieldOutputOperation,
            bobFieldSequence->successor->outputOperation);
  EXPECT_EQ(completedField0Final->workTicket, std::optional{bobTicket});
  EXPECT_EQ(completedField0Final->fieldOutputOperation,
            bobFieldSequence->first.outputOperation);
  EXPECT_EQ(renderManager.GetVideoPresentationWorkTicketState(bobTicket),
            KODI::VIDEO::VideoPresentationWorkTicketState::VALID);

  EXPECT_EQ(renderer.RetireFrame(bobReservation->handle,
                                RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  auto bobRelease = renderer.TryReleaseBuffer(bobReservation->handle);
  for (unsigned int attempt = 0;
       attempt < 8 && bobRelease == RendererReleaseStatus::PENDING; ++attempt)
  {
    bundle.ProgressNativeFrameWork();
    bobRelease = renderer.TryReleaseBuffer(bobReservation->handle);
  }
  EXPECT_EQ(bobRelease, RendererReleaseStatus::RELEASED)
      << "source/runtime leases survive both field operations and retire afterward";
  state.autoComplete = true;

  ASSERT_TRUE(bundle.BeginQuiesce());
  const bool drained = DrainBundle(bundle, state);
  const auto certificate = bundle.ObserveLocalQuiescenceCertificate();
  const auto commandShutdown = bundle.Foundation()->ObserveShutdown();
  EXPECT_TRUE(drained)
      << " locallyQuiescent=" << bundle.IsLocallyQuiescent()
      << " sharedFoundationQuiescent=" << bundle.IsSharedFoundationQuiescent()
      << " certificateAvailable=" << certificate.has_value()
      << " certificateComplete=" << (certificate && certificate->IsComplete())
      << " certificateRuntimeValid=" << (certificate && certificate->runtime.IsValid())
      << " certificateGraphEmpty=" << (certificate && certificate->graphOwnership.Empty())
      << " certificateNativeTracking="
      << (certificate && certificate->nativeTrackingRequired)
      << " shutdownStatus=" << static_cast<int>(commandShutdown.status)
      << " commandPoolAvailable=" << commandShutdown.commandPoolAvailable
      << " outstandingCommands=" << commandShutdown.obligations.size()
      << " coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State())
      << " fusedOutputLease=" << bundle.OutputGraph()->FusedExecutor().HasOutputLease()
      << " publication=" << bundle.OutputGraph()->Publication().Current().has_value()
      << " readers=" << bundle.OutputGraph()->Publication().ReaderCount()
      << " presentationPending=" << bundle.PresentationGraph()->Coordinator().IsPending()
      << " guiOwned=" << bundle.GuiGraph()->HasOutstandingOwnership()
      << " compositionOwned=" << bundle.CompositionGraph()->HasOutstandingOwnership()
      << " outputOwned=" << bundle.OutputGraph()->HasOutstandingOwnership()
      << " videoOwned=" << (bundle.VideoGraph() && bundle.VideoGraph()->HasOutstandingOwnership())
      << " presentationOwned=" << bundle.PresentationGraph()->Coordinator().IsPending()
      << " commandsQuiescent=" << bundle.Foundation()->Commands().IsQuiescent()
      << " outputExecutor=" << static_cast<int>(bundle.OutputGraph()->FusedExecutor().State())
      << " outputCompleted=" << bundle.OutputGraph()->FusedExecutor().HasCompletedResult()
      << " outputLease=" << bundle.OutputGraph()->FusedExecutor().HasOutputLease()
      << " compositionExecutor=" << static_cast<int>(bundle.CompositionGraph()->LegacyStateForDiagnostics())
      << " guiFrame=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
      << " producerActive=" << (bundle.VideoGraph() && KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).HasActiveTransaction())
      << " producerPublished=" << (bundle.VideoGraph() && KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*bundle.VideoGraph()).Publication().Current().has_value())
      << " completedTimeline=" << state.completedValue
      << " latestSignal=" << state.lastTimelineSignalValue;
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN)
      << "an unavailable staged execution route is a runtime-transition state, not a "
         "producer-capacity block";

  renderer.UnInit();
  executionAuthority->ClearAll();
  ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
  renderManagerCleanup.Dismiss();
  ASSERT_TRUE(stagedCandidate->BeginQuiesce());
  EXPECT_TRUE(DrainBundle(*stagedCandidate, state));
  ASSERT_TRUE(stagedCandidate->BeginRetire());
  ASSERT_TRUE(stagedCandidate->FinishRetire());
  stagedCandidate.reset();
  ASSERT_TRUE(bundle.DetachVideoGraph());
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
  bundleOwner.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ActiveSdrExecutionPresentsAndReleasesTwoConsecutiveFrames)
{
  RunActiveSdrExecution(false);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ActiveJoinedSdrRetainsExactQueuedSourceAndReleasesBeforeRender)
{
  RunActiveSdrExecution(true);
}

TEST_F(VulkanNativeRuntimeBuilderTest, PqCompositionCompleteAtQuiesceDrainsWithoutRestart)
{
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  TEST::NativeGraphState state;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  auto* const fusedPqExecutor = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fusedPqExecutor, nullptr);
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_TRUE(bundle.OutputEnvironment());
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);

  const auto handle = fusedPqExecutor->OutputHandle();
  const auto completion = fusedPqExecutor->CompletionToken();
  ASSERT_TRUE(handle.IsValid());
  ASSERT_TRUE(completion.IsValid());
  const auto acceptedSubmissions = state.submissions.size();
  CompleteTimeline(state);
  ASSERT_EQ(bundle.FrameCoordinator()->ReconcileRevokedCandidate(0),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.PqOutputGraph()->Publication().Current()->view.handle, handle);
  EXPECT_EQ(bundle.PqOutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(state.submissions.size(), acceptedSubmissions);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(fusedPqExecutor->State(), VulkanFusedOutputExecutorStatus::IDLE);

  ASSERT_TRUE(bundle.BeginQuiesce());
  ASSERT_TRUE(DrainBundle(bundle, state));
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(state.copyImageCalls, 0U)
      << "DRAIN retires the already-published unpresented output without creating WSI work";
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_TRUE(bundle.Foundation()->Commands().IsQuiescent());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     StagedPqDescriptionIsCandidateOwnedWithoutMutatingActiveSurface)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner;
  using KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory;
  using KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity;
  using KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState;
  using KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult;
  using KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  auto active = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(active.Succeeded());
  ASSERT_TRUE(active.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(active.bundle->Activate());
  ASSERT_TRUE(active.bundle->IsActive());
  EXPECT_TRUE(active.bundle->BeginFrame());

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::SDR,
                                                       OutputColorPrimaries::BT709));
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));
  const auto candidateSnapshot = TEST::GuiOnlySnapshot(recipe, 1);
  ASSERT_TRUE(EstablishActiveSdrPresentationTarget(system, candidateSnapshot));
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::PQ,
                                                       OutputColorPrimaries::BT2020));
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  const auto pqTarget = NominatePqPresentationTarget(system, recipe, candidateSnapshot);
  ASSERT_TRUE(pqTarget);
  const OutputImageDescriptionContract expectedParameters{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, {{}, VideoContentLightMetadata{1000, 400}}};
  VulkanVideoOutputPreparationIntent preparationIntent;
  preparationIntent.sourceIdentity = {7, 44, 2};
  preparationIntent.intentGeneration = 1;
  preparationIntent.rendererLifecycleGeneration = 1;
  preparationIntent.rendererExecutionGeneration = 1;
  preparationIntent.rendererPolicyGeneration = 1;
  preparationIntent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
  preparationIntent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
  preparationIntent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
  preparationIntent.outputPolicyGeneration = recipe.outputPolicy.generation;
  preparationIntent.presentationTargetGeneration = pqTarget->generation;
  preparationIntent.presentationTargetIdentity = pqTarget->identity;
  preparationIntent.desiredEncoding = OutputEncoding::PQ_BT2020;
  preparationIntent.desiredMode = VideoOutputMode::HDR_PQ;
  preparationIntent.desiredOutputState = MakePqOutputState();
  preparationIntent.desiredOutputState.outputSignal.decision =
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  preparationIntent.desiredOutputState.outputSignal.equivalence =
      OutputMetadataEquivalence::PROVEN_SOURCE;
  preparationIntent.desiredOutputState.outputSignal.staticMetadata =
      expectedParameters.staticMetadata;
  preparationIntent.outputImageDescription = expectedParameters;
  ASSERT_TRUE(preparationIntent.IsValid());
  recipe.videoOutputPreparationIntent = preparationIntent;

  auto executor = std::make_shared<CCandidateDescriptionExecutor>();
  CCandidateDescriptionBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory{backend, executor};
  std::shared_ptr<CWaylandCandidateImageDescriptionOwner> resolvedDescription;
  const auto resolver = [&factory, &resolvedDescription, &expectedParameters, &recipe](
                            VulkanRuntimeBundle& candidate,
                            const VulkanNativeRuntimeSnapshot& fresh)
                            -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    const auto& policy = candidate.OutputPolicy();
    const auto realizationIntent = policy ? policy->MakeRealizationIntent() : std::nullopt;
    if (!realizationIntent || !fresh.geometry.drawableGeneration ||
        !recipe.videoOutputPreparationIntent)
      return std::nullopt;

    const WaylandCandidateImageDescriptionIdentity identity{
        candidate.OwnerInstanceIdentity(),
        candidate.Generation(),
        {policy->authorityIdentity, policy->generation},
        81,
        82,
        83,
        84,
        fresh.surfaceIdentity,
        *fresh.geometry.drawableGeneration};
    resolvedDescription = CWaylandCandidateImageDescriptionOwner::Prepare(
        identity, expectedParameters, factory);
    if (!resolvedDescription)
      return std::nullopt;
    VulkanRuntimeBundle::OutputRealizationInput output;
    output.intent = *realizationIntent;
    output.presentationGeneration =
        recipe.videoOutputPreparationIntent->presentationTargetGeneration.value;
    output.presentationTargetIdentity =
        recipe.videoOutputPreparationIntent->presentationTargetIdentity;
    output.outputPipelineApi = TEST::PipelineApi();
    output.outputImageApi = TEST::ImageApi();
    output.outputOffscreenApi = TEST::OffscreenApi();
    output.pqOutputApi = TEST::PqOutputApi();
    output.presentationApi = TEST::NativeApis().presentation;
    output.candidateImageDescription = resolvedDescription;
    return output;
  };

  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  auto nativeApis = TEST::NativeApis();
  nativeApis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormats;
  auto staged = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot, resolver, nativeApis, active.bundle.get());

  ASSERT_TRUE(staged.Succeeded())
      << "builderStatus=" << static_cast<int>(staged.status)
      << " realizationStatus=" << static_cast<int>(staged.outputRealization.status);
  ASSERT_TRUE(staged.bundle);
  ASSERT_TRUE(resolvedDescription);
  ASSERT_EQ(resolvedDescription->GetSnapshot().state,
            WaylandCandidateImageDescriptionState::PENDING);
  ASSERT_TRUE(resolvedDescription->GetSnapshot().parameters);
  EXPECT_TRUE(HasSameOutputImageDescriptionContract(
      *resolvedDescription->GetSnapshot().parameters, expectedParameters));
  EXPECT_EQ(staged.bundle->CandidateImageDescription().get(), resolvedDescription.get());
  EXPECT_EQ(staged.bundle->CandidateImageDescription()->GetSnapshot().identity.runtimeCandidate,
            staged.bundle->OwnerInstanceIdentity());
  EXPECT_EQ(staged.bundle->CandidateImageDescription()->GetSnapshot().identity.runtimeGeneration,
            staged.bundle->Generation());
  EXPECT_EQ(staged.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_TRUE(active.bundle->IsActive());
  EXPECT_TRUE(active.bundle->BeginFrame());

  executor->Drain();
  ASSERT_EQ(backend.callbacks.size(), 1U);
  ASSERT_EQ(backend.callbacks.front().Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(resolvedDescription->GetSnapshot().state,
            WaylandCandidateImageDescriptionState::READY);
  EXPECT_EQ(staged.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(backend.facts.front()->setImageDescriptionCalls, 0U);
  EXPECT_EQ(backend.facts.front()->surfaceCommitCalls, 0U);
  EXPECT_EQ(backend.facts.front()->restoreCalls, 0U);
  EXPECT_TRUE(active.bundle->IsActive());
  EXPECT_TRUE(active.bundle->BeginFrame());

  const auto physicalCompletion = resolvedDescription->GetPhysicalCompletionRecord();
  ASSERT_TRUE(physicalCompletion);
  ASSERT_EQ(resolvedDescription->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(resolvedDescription->GetSnapshot().state,
            WaylandCandidateImageDescriptionState::STALE);
  executor->Drain();
  EXPECT_TRUE(physicalCompletion->GetSnapshot().complete);
  EXPECT_EQ(physicalCompletion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(backend.facts.front()->destroyCalls, 1U);
  EXPECT_TRUE(active.bundle->IsActive());
  EXPECT_TRUE(active.bundle->BeginFrame());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     WaylandOutputResolverUsesAuthoritySequenceWithDeferredPresentationSuccessor)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      1, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  constexpr VkExtent2D extent2{2259, 1271};
  constexpr VkExtent2D extent3{3840, 2161};
  auto runtime2 = TEST::BuildGuiOnlyRuntime(state, 2, recipe, extent2);
  ASSERT_TRUE(runtime2.Succeeded());

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  const auto identity1 = TEST::PresentationIdentity({1}, {1});
  const auto identity2 = TEST::PresentationIdentity({1}, {2});
  const auto identity3 = TEST::PresentationIdentity({1}, {3});
  auto& presentationAuthority = system.GetPresentationTargetAuthority();
  VideoColorPolicySnapshots colorPolicy;
  colorPolicy.hasOutputEnvironment = true;
  colorPolicy.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  colorPolicy.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  colorPolicy.outputEnvironment.range = OutputColorRange::FULL;
  colorPolicy.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  colorPolicy.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  colorPolicy.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  const auto publishedColor = system.GetVideoColorPolicyAuthority().Publish(colorPolicy);
  ASSERT_TRUE(publishedColor.HasValidGenerations());

  ASSERT_EQ(system.PublishGuiPresentationTarget(identity1.surface, identity1.drawable),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto firstObserved = presentationAuthority.Snapshot();
  ASSERT_TRUE(firstObserved.preparing);
  EXPECT_FALSE(firstObserved.active);
  EXPECT_FALSE(firstObserved.retiring);
  EXPECT_EQ(firstObserved.preparing->identity, identity1);
  ASSERT_EQ(system.PublishGuiPresentationTarget(identity2.surface, identity2.drawable),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto beforeThird = presentationAuthority.Snapshot();
  ASSERT_TRUE(beforeThird.preparing);
  EXPECT_FALSE(beforeThird.active);
  EXPECT_FALSE(beforeThird.retiring);
  ASSERT_TRUE(beforeThird.terminal);
  EXPECT_EQ(beforeThird.terminal->identity, identity1);
  ASSERT_EQ(beforeThird.preparing->identity, identity2);
  auto& outputAuthority = system.GetVideoOutputPreparationAuthority();

  // Native Vulkan owns the physical SDR surface/GUI preparation facts.
  // Exercise the same lifecycle boundary used in production rather than
  // invoking the private producer helper directly.
  ASSERT_NE(runtime2.bundle->WaylandTarget(), nullptr);
  ASSERT_FALSE(runtime2.bundle->WaylandTarget()->Target().IsReady());

  const auto hostActivation = system.PrepareHostActivation(*runtime2.bundle);
  ASSERT_TRUE(hostActivation);
  ASSERT_TRUE(hostActivation->presentation);
  EXPECT_TRUE(presentationAuthority.IsActivationTicketCurrent(*hostActivation->presentation));
  EXPECT_FALSE(presentationAuthority.Snapshot().active);

  const auto presentationCommit = runtime2.bundle->CommitPresentation(nullptr);
  ASSERT_TRUE(presentationCommit.Succeeded());

  ASSERT_TRUE(runtime2.bundle->WaylandTarget()->Target().IsReady());
  ASSERT_TRUE(
      runtime2.bundle->WaylandTarget()->Target().Identity().IsValid());

  system.CommitHostActivation(*hostActivation);
  ASSERT_TRUE(runtime2.bundle->IsActive());

  const auto& physicalRealization =
      runtime2.bundle->WaylandTarget()->Realization();

  ASSERT_EQ(physicalRealization.surfaceEncoding,
            OutputSurfaceEncoding::SDR);
  ASSERT_EQ(physicalRealization.primaries,
            OutputColorPrimaries::BT709);
  ASSERT_EQ(physicalRealization.transfer,
            OutputColorTransfer::SDR);
  ASSERT_NE(physicalRealization.channelDepth, 0);

  const auto& outputEnvironment =
      runtime2.bundle->OutputEnvironment();
  ASSERT_TRUE(outputEnvironment);
  ASSERT_TRUE(outputEnvironment->HasAuthoritativeGuiFacts());
  ASSERT_TRUE(outputEnvironment->range);
  ASSERT_TRUE(outputEnvironment->guiReferenceWhiteNits);

  ASSERT_EQ(physicalRealization.range,
            *outputEnvironment->range);

  // The controller owns the realized runtime before the host reports the physical activation.
  // Exercise the actual production post-commit callback: it may adopt this runtime only after
  // exact physical presentation has independently made the same PTA target ACTIVE.
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallCommittedRuntime(
      system, std::move(runtime2.bundle)));
  auto* runtime2Bundle = system.RuntimeBundle();
  ASSERT_NE(runtime2Bundle, nullptr);
  // A generic runtime activation callback is not compositor proof. Before seeding this fixture's
  // already-visible baseline, exercise the callback with the exact target still PREPARING.
  system.OutputActivationCommitted(nullptr, *runtime2Bundle, {}, *hostActivation);
  const auto beforePresented = presentationAuthority.Snapshot();
  EXPECT_FALSE(beforePresented.active);
  ASSERT_TRUE(beforePresented.preparing);
  EXPECT_EQ(beforePresented.preparing->identity, identity2);

  // This fixture begins from a target whose first presentation is known to have occurred. Seed
  // that pre-existing physical truth explicitly; the callback below may only adopt its resources.
  ASSERT_EQ(presentationAuthority.CommitActivation(*hostActivation->presentation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  system.OutputActivationCommitted(nullptr, *runtime2Bundle, {}, *hostActivation);
  const auto committedPresentation = presentationAuthority.Snapshot();
  ASSERT_TRUE(committedPresentation.active);
  EXPECT_FALSE(committedPresentation.preparing);
  EXPECT_EQ(committedPresentation.active->identity, identity2);
  EXPECT_EQ(system.RuntimeBundle(), runtime2Bundle);
  EXPECT_EQ(system.RuntimeBundle()->OutputPresentationTargetIdentity(), identity2);

  ASSERT_EQ(system.PublishGuiPresentationTarget(identity3.surface, identity3.drawable),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto deferred = presentationAuthority.Snapshot();
  ASSERT_TRUE(deferred.active && deferred.preparing);
  EXPECT_EQ(deferred.active->identity, identity2);
  EXPECT_EQ(deferred.preparing->identity, identity3);
  EXPECT_FALSE(deferred.retiring);

  WaylandVulkanOutputRealizationTestAccess::CommitOutputActivation(
      system, *runtime2Bundle);

  // Initial physical SDR authority is adopted into the application-lifetime transition service
  // before any video renderer/RenderManager exists. The successor remains PREPARING only in PTA.
  ASSERT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasRenderManager(system));
  auto& transitionService = system.GetVideoOutputTransitionService();
  const auto& startupCoordinator = transitionService.Authority().Coordinator();
  ASSERT_TRUE(startupCoordinator.GetActive());
  EXPECT_FALSE(startupCoordinator.GetPending());
  ASSERT_TRUE(startupCoordinator.GetActive()->targetUse);
  EXPECT_EQ(startupCoordinator.GetActive()->targetUse->targetGeneration,
            committedPresentation.active->generation);
  EXPECT_EQ(startupCoordinator.GetActive()->targetUse->targetIdentity,
            committedPresentation.active->identity);
  EXPECT_EQ(startupCoordinator.GetActive()->contracts.participants,
            OutputParticipantComposition::GUI_ONLY);
  EXPECT_FALSE(startupCoordinator.GetActive()->contracts.videoRenderTargetRequired);
  EXPECT_EQ(startupCoordinator.GetActive()->transitionGeneration, 0U);
  EXPECT_FALSE(startupCoordinator.GetActive()->transitionProvenance);
  const auto startupOwner = startupCoordinator.GetActive()->ownerIdentity;
  const auto startupBindings = transitionService.Authority().OwnerBindingsFor(startupOwner);
  ASSERT_EQ(std::count_if(startupBindings.begin(), startupBindings.end(), [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE; }),
            2U);
  EXPECT_TRUE(std::any_of(startupBindings.begin(), startupBindings.end(), [&](const auto& binding)
  {
    return binding.kind == OutputResourceKind::SURFACE &&
           binding.ownerInstanceIdentity == runtime2Bundle->OwnerInstanceIdentity() &&
           binding.ownerResourceGeneration ==
               runtime2Bundle->WaylandTarget()->Target().Identity().swapchainGeneration;
  }));
  EXPECT_TRUE(std::any_of(startupBindings.begin(), startupBindings.end(), [&](const auto& binding)
  {
    return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
           binding.ownerInstanceIdentity == runtime2Bundle->OwnerInstanceIdentity() &&
           binding.ownerResourceGeneration == runtime2Bundle->Generation();
  }));

  const auto surfaceProducer =
      system.GetOutputPreparationSurfaceSnapshot();
  const auto guiProducer =
      system.GetOutputPreparationGuiSnapshot();

  ASSERT_TRUE(surfaceProducer.IsValid());
  ASSERT_TRUE(guiProducer.IsValid());

  ASSERT_EQ(surfaceProducer.facts.availability,
            OutputPreparationAvailability::AVAILABLE);
  ASSERT_EQ(surfaceProducer.facts.encoding,
            OutputSurfaceEncoding::SDR);
  ASSERT_TRUE(surfaceProducer.facts.range);
  EXPECT_EQ(surfaceProducer.facts.channelDepth,
            physicalRealization.channelDepth);
  EXPECT_EQ(*surfaceProducer.facts.range,
            physicalRealization.range);

  ASSERT_EQ(guiProducer.facts.availability,
            OutputPreparationAvailability::AVAILABLE);
  ASSERT_EQ(guiProducer.facts.encoding,
            GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_TRUE(guiProducer.facts.range);
  EXPECT_FLOAT_EQ(guiProducer.facts.sdrReferenceWhiteNits,
                  *outputEnvironment->guiReferenceWhiteNits);
  EXPECT_EQ(*guiProducer.facts.range,
            *outputEnvironment->range);

  // Repeating the exact same committed physical lifetime must not manufacture
  // another producer generation.
  const auto surfaceProducerGeneration =
      surfaceProducer.publicationGeneration;
  const auto guiProducerGeneration =
      guiProducer.publicationGeneration;

  WaylandVulkanOutputRealizationTestAccess::CommitOutputActivation(
      system, *runtime2Bundle);

  EXPECT_EQ(transitionService.Authority().Coordinator().GetActive()->ownerIdentity, startupOwner);
  EXPECT_FALSE(transitionService.Authority().Coordinator().GetPending());

  EXPECT_EQ(
      system.GetOutputPreparationSurfaceSnapshot().publicationGeneration,
      surfaceProducerGeneration);
  EXPECT_EQ(
      system.GetOutputPreparationGuiSnapshot().publicationGeneration,
      guiProducerGeneration);

  const auto runtime2Owner =
      WaylandVulkanOutputRealizationTestAccess::TakeCommittedRuntime(system);
  ASSERT_NE(runtime2Owner, nullptr);
  runtime2Bundle = runtime2Owner.get();

  ASSERT_EQ(outputAuthority
                .PublishSurface(
                    {surfaceProducer.publicationGeneration,
                     surfaceProducer.facts.availability,
                     surfaceProducer.facts.encoding,
                     surfaceProducer.facts.channelDepth,
                     *surfaceProducer.facts.range,
                     surfaceProducer.facts.nativeHlg})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(outputAuthority
                .PublishImageDescription(
                    {1, OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR,
                     OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
                     OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED,
                     OutputPreparationSupport::UNSUPPORTED, 0,
                     OutputMetadataPreparationKind::NATIVE_SDR})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(outputAuthority
                .PublishGui(
                    {guiProducer.publicationGeneration,
                     guiProducer.facts.availability,
                     guiProducer.facts.encoding,
                     guiProducer.facts.sdrReferenceWhiteNits,
                     *guiProducer.facts.range,
                     guiProducer.facts.nativeHlg,
                     guiProducer.facts.preparedResourceGeneration})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto snapshot2 = TEST::GuiOnlySnapshot(recipe, 2);
  snapshot2.guiExtent = extent2;
  const WaylandNativeSurfaceSnapshot native2{snapshot2.display, snapshot2.surface,
                                             snapshot2.surfaceIdentity, snapshot2.geometry,
                                             std::nullopt, 0};
  const auto output2 = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
      system, *runtime2Bundle, native2);
  ASSERT_TRUE(output2) << "initial runtime output resolver failed";
  EXPECT_EQ(output2->intent.transfer, OutputColorTransfer::SDR);
  EXPECT_EQ(output2->intent.outputPrimaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(output2->intent.referenceWhiteNits, std::optional<float>{203.0F});
  ASSERT_TRUE(runtime2Bundle->OutputPolicy());
  EXPECT_EQ(output2->intent.policy.authorityIdentity,
            runtime2Bundle->OutputPolicy()->authorityIdentity);
  EXPECT_EQ(output2->intent.policy.generation, runtime2Bundle->OutputPolicy()->generation);
  ASSERT_TRUE(output2->contract);
  EXPECT_EQ(output2->contract->encoding, OutputEncoding::SDR_BT709);

  // Reproduce the exact former production input: same logical publication generation, changed
  // extent and execution context. The collector must continue to reject it as STALE.
  const auto preparation2 = runtime2Bundle->CompositionGraph()->ObserveLogicalPreparation();
  ASSERT_TRUE(preparation2);
  VideoRenderTargetPreparationPublication staleGen3{
      1,
      OutputPreparationAvailability::AVAILABLE,
      {},
      ::RenderFrameHandle::ReservedPresentation(),
      publishedColor.renderer.generation,
      preparation2->executionContext.contextGeneration + 1,
      OutputEncoding::SDR_BT709,
      OutputColorRange::FULL,
      extent3.width,
      extent3.height,
      VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
      OutputPreparationSupport::UNSUPPORTED,
      true};
  EXPECT_EQ(outputAuthority.PublishRenderTarget(staleGen3).status,
            OutputPreparationPublicationStatus::STALE);

  ASSERT_TRUE(runtime2Bundle->BeginQuiesce());
  ASSERT_TRUE(runtime2Bundle->IsQuiescent());
  ASSERT_TRUE(runtime2Bundle->BeginRetire());
  ASSERT_TRUE(runtime2Bundle->FinishRetire());

  state.completedValue = 0;
  state.lastTimelineSignalValue = 0;
  state.surfaceExtent = extent3;
  state.draw.maxImageExtent = {extent3.width, extent3.height, 1};
  auto snapshot3 = TEST::GuiOnlySnapshot(recipe, 3);
  snapshot3.geometry = {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                        KODI::WINDOWING::PresentationGeneration{3},
                        KODI::WINDOWING::PresentationDrawableGeneration{3}};
  snapshot3.guiExtent = extent3;
  std::optional<VulkanRuntimeBundle::OutputRealizationInput> resolvedOutput;
  const auto resolver = [&system, &resolvedOutput](VulkanRuntimeBundle& candidate,
                                                   const VulkanNativeRuntimeSnapshot& fresh) {
    const WaylandNativeSurfaceSnapshot native{fresh.display, fresh.surface, fresh.surfaceIdentity,
                                              fresh.geometry, std::nullopt, 0};
    resolvedOutput = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
        system, candidate, native);
    return resolvedOutput;
  };
  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  const auto runtime3 = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot3, resolver, TEST::NativeApis());
  ASSERT_TRUE(runtime3.Succeeded())
      << "generation-3 builder status=" << static_cast<int>(runtime3.status);
  ASSERT_TRUE(resolvedOutput);
  EXPECT_EQ(resolvedOutput->intent.transfer, OutputColorTransfer::SDR);
  EXPECT_EQ(resolvedOutput->intent.outputPrimaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(resolvedOutput->intent.referenceWhiteNits, std::optional<float>{203.0F});
  EXPECT_EQ(resolvedOutput->intent.policy.authorityIdentity,
            recipe.outputPolicy.authorityIdentity);
  EXPECT_EQ(resolvedOutput->intent.policy.generation, recipe.outputPolicy.generation);
  EXPECT_EQ(runtime3.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_EQ(resolvedOutput->presentationGeneration, deferred.preparing->generation.value);
  ASSERT_TRUE(resolvedOutput->contract);
  EXPECT_EQ(resolvedOutput->contract->inputExtent.width, extent3.width);
  EXPECT_EQ(resolvedOutput->contract->inputExtent.height, extent3.height);

  const auto targetStateAfterResolve = presentationAuthority.Snapshot();
  ASSERT_TRUE(targetStateAfterResolve.preparing);
  ASSERT_TRUE(targetStateAfterResolve.active);
  EXPECT_FALSE(targetStateAfterResolve.retiring);
  EXPECT_EQ(targetStateAfterResolve.preparing->generation, deferred.preparing->generation);
  EXPECT_EQ(targetStateAfterResolve.active->generation, deferred.active->generation);

  EXPECT_TRUE(runtime3.bundle->IsPreparedWithoutPresentation());
  EXPECT_EQ(runtime3.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_EQ(presentationAuthority.Snapshot().active->identity, identity2);
  EXPECT_TRUE(presentationAuthority.Snapshot().preparing);
  EXPECT_EQ(presentationAuthority.Snapshot().preparing->identity, identity3);

  ASSERT_TRUE(runtime3.bundle->BeginQuiesce());
  ASSERT_TRUE(runtime3.bundle->IsQuiescent());
  ASSERT_TRUE(runtime3.bundle->BeginRetire());
  ASSERT_TRUE(runtime3.bundle->FinishRetire());

  // Continue from the automatically adopted no-video SDR baseline through generic GUI-only PQ
  // admission. This exercises the existing application-lifetime coordinator without a player,
  // RenderManager, video frame, or synthetic transition for the baseline.
  const PresentationTargetOutputProjection pqProjection{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  const auto pqAlpha = BuildPresentationTargetFormatAlphaRequirements(pqProjection);
  ASSERT_TRUE(pqAlpha);
  const auto pqIdentity = BuildPresentationTargetIdentity(
      identity3.surface, identity3.drawable, pqProjection, *pqAlpha);
  ASSERT_TRUE(pqIdentity);
  ASSERT_EQ(presentationAuthority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, *pqIdentity}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto pqPresentation = presentationAuthority.Snapshot();
  ASSERT_TRUE(pqPresentation.active);
  ASSERT_TRUE(pqPresentation.preparing);
  EXPECT_EQ(pqPresentation.active->identity, identity2);
  EXPECT_EQ(pqPresentation.preparing->identity, *pqIdentity);

  RuntimeOutputCandidateScope pqScope;
  pqScope.request = {500, KODI::WINDOWING::RuntimeOutputDomain::HDR,
                     KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  pqScope.presentationGeneration = pqPresentation.preparing->generation;
  pqScope.presentationIdentity = *pqIdentity;
  pqScope.runtimeCandidateOwner = {900};
  pqScope.runtimeGeneration = 9;
  pqScope.outputPolicy = {90, 50};
  pqScope.outputEnvironment = {100, 60};
  pqScope.surfaceResourceGeneration = 110;
  pqScope.imageDescriptionResourceGeneration = 120;
  pqScope.guiResourceGeneration = 130;
  pqScope.outputWidth = extent3.width;
  pqScope.outputHeight = extent3.height;
  pqScope.executionContextGeneration = 4;

  VideoOutputContracts pqContracts;
  pqContracts.surface = {OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL};
  pqContracts.metadata = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                          OutputColorTransfer::PQ, OutputColorRange::FULL, {}};
  pqContracts.gui = {GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL};
  pqContracts.participants = OutputParticipantComposition::GUI_ONLY;
  pqContracts.videoRenderTargetRequired = false;
  pqContracts.outputWidth = extent3.width;
  pqContracts.outputHeight = extent3.height;
  pqContracts.executionContextGeneration = pqScope.executionContextGeneration;

  CurrentOutputAuthorizationCommand pqCommand;
  pqCommand.authorization.owner = OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST;
  pqCommand.authorization.targetUse =
      PresentationTargetUseCorrelation{pqScope.presentationGeneration, *pqIdentity};
  pqCommand.authorization.runtimeOutputRequest = pqScope.request;
  pqCommand.runtimeOutputCandidateScope = pqScope;
  pqCommand.runtimeOutputContracts = pqContracts;
  const auto pqAdmission = transitionService.AdmitRuntimeOutputCandidate(std::move(pqCommand));
  ASSERT_EQ(pqAdmission.classification, VideoOutputAuthorityClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(pqAdmission.correlation);
  const auto& pqPending = transitionService.Authority().Coordinator().GetPending();
  ASSERT_TRUE(pqPending);
  EXPECT_EQ(pqPending->state, PendingOutputState::READY);
  ASSERT_TRUE(pqPending->authorization.targetUse);
  EXPECT_EQ(pqPending->authorization.targetUse->targetGeneration,
            pqScope.presentationGeneration);
  EXPECT_EQ(pqPending->authorization.targetUse->targetIdentity, *pqIdentity);
  EXPECT_EQ(pqPending->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(transitionService.Authority().Coordinator().GetActive()->ownerIdentity, startupOwner);
  EXPECT_EQ(transitionService.Authority().Coordinator().GetActive()->targetUse->targetIdentity,
            identity2);
  const auto finalPresentation = presentationAuthority.Snapshot();
  ASSERT_TRUE(finalPresentation.active);
  ASSERT_TRUE(finalPresentation.preparing);
  EXPECT_EQ(finalPresentation.active->identity, identity2);
  EXPECT_EQ(finalPresentation.preparing->identity, *pqIdentity);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     SdrVideoGuiRequestWithoutExactSourceAuthorityFailsClosedAtActivation)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::WINDOWING;
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  VTEST::NativeGraphState state;
  auto recipe = VTEST::GuiOnlyRecipe();
  auto built = VTEST::BuildGuiOnlyRuntime(state, 2, recipe, {2259, 1271});
  ASSERT_TRUE(built.Succeeded());
  ASSERT_NE(built.bundle, nullptr);
  ASSERT_FALSE(built.bundle->RuntimeOutputRequestProvenance());

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));
  const auto candidateIdentity = built.bundle->OutputPresentationTargetIdentity();
  ASSERT_TRUE(candidateIdentity.IsValid());
  ASSERT_EQ(system.PublishGuiPresentationTarget(candidateIdentity.surface,
                                                 PresentationDrawableGeneration{1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(system.PublishGuiPresentationTarget(candidateIdentity.surface,
                                                 candidateIdentity.drawable),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto hostTicket = system.PrepareHostActivation(*built.bundle);
  ASSERT_TRUE(hostTicket);
  ASSERT_TRUE(hostTicket->presentation);
  // Inject a VIDEO_GUI candidate claim after the generic host ticket is formed. This represents
  // malformed/stale candidate classification reaching the final activation boundary without
  // its source scope or transition reservation.
  ASSERT_TRUE(built.bundle->SetRuntimeOutputRequestProvenance(
      RuntimeOutputRequest{17, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::VIDEO_GUI}));
  ASSERT_TRUE(built.bundle->CommitPresentation(nullptr).Succeeded());
  system.CommitHostActivation(*hostTicket);
  ASSERT_TRUE(built.bundle->IsActive());
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallCommittedRuntime(
      system, std::move(built.bundle)));
  auto* const candidate = system.RuntimeBundle();
  ASSERT_NE(candidate, nullptr);

  // Model the exact target becoming physically ACTIVE. The VIDEO_GUI request has no matching
  // source preparation scope or transition reservation, so activation must fail closed instead
  // of being treated as ordinary SDR GUI adoption.
  ASSERT_EQ(system.GetPresentationTargetAuthority().CommitActivation(*hostTicket->presentation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  system.OutputActivationCommitted(nullptr, *candidate, {}, *hostTicket);
  EXPECT_EQ(system.RuntimeBundle(), nullptr);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     HostActivationDoesNotManufactureMissingPresentationTarget)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  auto runtime = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(runtime.Succeeded());
  ASSERT_TRUE(runtime.bundle->OutputPresentationTargetIdentity().IsValid());
  ASSERT_NE(runtime.bundle->OutputPresentationTargetGeneration(), 0U);

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  const auto before = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(before.active);
  EXPECT_FALSE(before.preparing);

  EXPECT_FALSE(system.PrepareHostActivation(*runtime.bundle));

  const auto after = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(after.active);
  EXPECT_FALSE(after.preparing)
      << "runtime readiness must not create physical presentation authority";
  EXPECT_FALSE(after.retiring);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     EarlyGuiHdrPreferenceBuildsInitialPqRequestAfterCapabilityPublication)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  VTEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  CApplicationPresentationPolicy policy;
  EXPECT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::UNKNOWN);
  const auto earlyPreference =
      policy.SetGuiOutputMode(GuiOutputMode::HDR, system.GetHDRGuiOutputCapability());
  ASSERT_TRUE(earlyPreference.request.IsValid());
  EXPECT_EQ(earlyPreference.normalizedGuiMode, GuiOutputMode::HDR);
  EXPECT_EQ(earlyPreference.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(earlyPreference.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  system.OnRuntimeOutputRequestChanged(earlyPreference.request);
  const auto beforeCapabilityPublication = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(beforeCapabilityPublication.active);
  EXPECT_FALSE(beforeCapabilityPublication.preparing)
      << "publishing application preference must not nominate a physical target";

  auto recipe = VTEST::GuiOnlyRecipe();
  DisplayCapabilityQuery displayQuery{DisplayCapabilityQueryStatus::AVAILABLE};
  displayQuery.capabilities.SetHDR10();
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system,
                                                                                displayQuery);
  WaylandVulkanOutputRealizationTestAccess::SetImageDescriptionPlatformAvailableForTesting(
      system, true);

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.display.hdrOutputRouteEnabled = true;
  snapshots.display.pqBt2020 = true;
  snapshots.outputEnvironment.displayQuery = displayQuery;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  const auto publication =
      system.GetVideoColorPolicyAuthority().Publish(std::move(snapshots));
  ASSERT_TRUE(publication.HasValidGenerations());
  recipe.outputEnvironment = publication.outputEnvironment;
  const auto capabilityNowAvailable = system.GetHDRGuiOutputCapability();
  ASSERT_EQ(capabilityNowAvailable, HDRGuiOutputCapability::SUPPORTED);
  EXPECT_EQ(policy.SetGuiOutputMode(GuiOutputMode::HDR, capabilityNowAvailable).request,
            earlyPreference.request);

  auto nativeSnapshot = VTEST::GuiOnlySnapshot(recipe, 1);
  const WaylandNativeSurfaceSnapshot initialSurface{
      nativeSnapshot.display, nativeSnapshot.surface, nativeSnapshot.surfaceIdentity,
      nativeSnapshot.geometry, std::nullopt, 0};
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::PrepareInitialRuntimeOutputRequest(
      system, initialSurface, recipe));

  ASSERT_EQ(recipe.runtimeOutputRequest, earlyPreference.request);
  EXPECT_EQ(recipe.runtimeOutputRequest->domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(recipe.runtimeOutputRequest->participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(recipe.outputPolicy.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(recipe.outputPolicy.outputPrimaries, OutputColorPrimaries::BT2020);
  const auto presentation = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(presentation.active);
  ASSERT_TRUE(presentation.preparing);
  EXPECT_EQ(presentation.preparing->identity.output.surfaceEncoding,
            OutputSurfaceEncoding::PQ);
  EXPECT_EQ(presentation.preparing->identity.output.primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(presentation.preparing->identity.output.targetEncoding, OutputEncoding::PQ_BT2020);
}

TEST_F(VulkanNativeRuntimeBuilderTest, InitialForcedHdrRequestFailsWhenCapabilityIsUnsupported)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  CApplicationPresentationPolicy policy;
  const auto request = policy.SetGuiOutputMode(GuiOutputMode::HDR,
                                                HDRGuiOutputCapability::UNKNOWN).request;
  system.OnRuntimeOutputRequestChanged(request);

  auto recipe = VTEST::GuiOnlyRecipe();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::UNSUPPORTED;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  const auto publication = system.GetVideoColorPolicyAuthority().Publish(std::move(snapshots));
  ASSERT_TRUE(publication.HasValidGenerations());
  recipe.outputEnvironment = publication.outputEnvironment;
  EXPECT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::UNSUPPORTED);

  auto nativeSnapshot = VTEST::GuiOnlySnapshot(recipe, 1);
  const WaylandNativeSurfaceSnapshot initialSurface{
      nativeSnapshot.display, nativeSnapshot.surface, nativeSnapshot.surfaceIdentity,
      nativeSnapshot.geometry, std::nullopt, 0};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PrepareInitialRuntimeOutputRequest(
      system, initialSurface, recipe));
  EXPECT_EQ(recipe.runtimeOutputRequest, std::nullopt);
  EXPECT_FALSE(system.GetPresentationTargetAuthority().Snapshot().active);
}

TEST_F(VulkanNativeRuntimeBuilderTest, InitialForcedHdrRequestFailsWhenCapabilityRemainsUnknown)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  CApplicationPresentationPolicy policy;
  const auto request = policy.SetGuiOutputMode(
      GuiOutputMode::HDR, HDRGuiOutputCapability::UNKNOWN).request;
  system.OnRuntimeOutputRequestChanged(request);

  auto recipe = VTEST::GuiOnlyRecipe();
  EXPECT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::UNKNOWN);
  const auto nativeSnapshot = VTEST::GuiOnlySnapshot(recipe, 1);
  const WaylandNativeSurfaceSnapshot initialSurface{
      nativeSnapshot.display, nativeSnapshot.surface, nativeSnapshot.surfaceIdentity,
      nativeSnapshot.geometry, std::nullopt, 0};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PrepareInitialRuntimeOutputRequest(
      system, initialSurface, recipe));
  EXPECT_EQ(recipe.runtimeOutputRequest, std::nullopt);
  EXPECT_FALSE(system.GetPresentationTargetAuthority().Snapshot().active);
}


// Stage 2E-B1c: These tests invoke the actual VulkanRuntimeWaylandTarget
// native-commit transaction with an injected Vulkan WSI, not just its pure
// policy classifier. They never require a real GPU, compositor or present.
namespace
{
struct GamescopeB1cCapture
{
  std::vector<std::pair<VkFormat, VkColorSpaceKHR>> createdFormats;
  unsigned int metadataCalls{};
  VkHdrMetadataEXT lastMetadata{};
  VkSwapchainKHR metadataSwapchain{VK_NULL_HANDLE};
};

GamescopeB1cCapture* g_gamescopeB1cCapture{};

struct GamescopeB1cCaptureScope
{
  explicit GamescopeB1cCaptureScope(GamescopeB1cCapture& capture)
  {
    g_gamescopeB1cCapture = &capture;
  }
  ~GamescopeB1cCaptureScope() { g_gamescopeB1cCapture = nullptr; }
  GamescopeB1cCaptureScope(const GamescopeB1cCaptureScope&) = delete;
  GamescopeB1cCaptureScope& operator=(const GamescopeB1cCaptureScope&) = delete;
};

VKAPI_ATTR VkResult VKAPI_CALL GamescopeB1cInstanceExtensions(
    const char*, uint32_t* count, VkExtensionProperties* properties)
{
  constexpr const char* names[]{VK_KHR_SURFACE_EXTENSION_NAME,
                                VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
                                VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME};
  if (!properties)
  {
    *count = 3;
    return VK_SUCCESS;
  }
  if (*count < 3)
    return VK_INCOMPLETE;
  for (uint32_t i = 0; i < 3; ++i)
    std::snprintf(properties[i].extensionName, VK_MAX_EXTENSION_NAME_SIZE, "%s", names[i]);
  *count = 3;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GamescopeB1cDeviceExtensions(
    VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* properties)
{
  constexpr const char* names[]{VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
                                VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                                VK_EXT_HDR_METADATA_EXTENSION_NAME};
  if (!properties)
  {
    *count = 3;
    return VK_SUCCESS;
  }
  if (*count < 3)
    return VK_INCOMPLETE;
  for (uint32_t i = 0; i < 3; ++i)
    std::snprintf(properties[i].extensionName, VK_MAX_EXTENSION_NAME_SIZE, "%s", names[i]);
  *count = 3;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GamescopeB1cSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  constexpr VkSurfaceFormatKHR values[]{
      {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT},
      {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT}};
  if (!formats)
  {
    *count = 2;
    return VK_SUCCESS;
  }
  if (*count < 2)
    return VK_INCOMPLETE;
  formats[0] = values[0];
  formats[1] = values[1];
  *count = 2;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GamescopeB1cCreateSwapchain(
    VkDevice device, const VkSwapchainCreateInfoKHR* info,
    const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
  if (g_gamescopeB1cCapture && info)
    g_gamescopeB1cCapture->createdFormats.emplace_back(info->imageFormat, info->imageColorSpace);
  return KODI::RENDERING::VULKAN::TEST::CreateSwapchain(device, info, allocator, swapchain);
}

VKAPI_ATTR void VKAPI_CALL GamescopeB1cSetHdrMetadata(
    VkDevice, uint32_t count, const VkSwapchainKHR* swapchains,
    const VkHdrMetadataEXT* metadata)
{
  if (!g_gamescopeB1cCapture)
    return;
  g_gamescopeB1cCapture->metadataCalls += count;
  if (count == 1 && swapchains && metadata)
  {
    g_gamescopeB1cCapture->metadataSwapchain = swapchains[0];
    g_gamescopeB1cCapture->lastMetadata = metadata[0];
  }
}

KODI::RENDERING::VULKAN::VulkanGamescopeHdrControlSnapshot GamescopeB1cControl()
{
  KODI::RENDERING::VULKAN::VulkanGamescopeHdrControlSnapshot control;
  control.connectionGeneration = 17;
  control.globalName = 18;
  control.bindingGeneration = 19;
  control.displayInfoGeneration = 20;
  control.outputGeneration = 21;
  control.bound = true;
  control.displayInfoReceived = true;
  control.hdrSupported = true;
  control.waylandColorAuthorityKnown = true;
  control.waylandColorAuthorityAvailable = false;
  return control;
}

struct GamescopeB1cPreparedTarget
{
  KODI::RENDERING::VULKAN::VulkanRuntimeWaylandTargetStatus createStatus{
      KODI::RENDERING::VULKAN::VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  KODI::RENDERING::VULKAN::VulkanRuntimeWaylandTargetStatus prepareStatus{
      KODI::RENDERING::VULKAN::VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeWaylandTarget> target;
  std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate> authority;
};

GamescopeB1cPreparedTarget GamescopeB1cPrepare(
    KODI::RENDERING::VULKAN::VulkanRuntimeBundle& baseline)
{
  namespace V = KODI::RENDERING::VULKAN;
  namespace T = KODI::RENDERING::VULKAN::TEST;
  GamescopeB1cPreparedTarget result;
  const auto recipe = T::GuiOnlyRecipe();
  const auto snapshot = T::GuiOnlySnapshot(recipe, 1);
  auto apis = T::NativeApis();
  apis.surfaceFacts.getFormats = GamescopeB1cSurfaceFormats;
  apis.swapchain.createSwapchain = GamescopeB1cCreateSwapchain;
  apis.swapchain.setHdrMetadata = GamescopeB1cSetHdrMetadata;
  V::VulkanRuntimeWaylandTargetInput input{
      *baseline.Foundation(), snapshot.display, snapshot.surface,
      snapshot.surfaceIdentity, snapshot.drawableGeneration, snapshot.geometry,
      T::OutputContract(baseline.Foundation()->Device().ExecutionContext()),
      1, apis.surface, apis.surfaceFacts, apis.swapchain};
  auto [status, target] = V::VulkanRuntimeWaylandTarget::CreateCore(input);
  result.createStatus = status;
  if (!target || status != V::VulkanRuntimeWaylandTargetStatus::SUCCESS)
    return result;
  V::VulkanGamescopePqTargetIdentity identity;
  identity.connectionGeneration = 17;
  identity.outputGeneration = 21;
  identity.surfaceIdentity = snapshot.surfaceIdentity.generation;
  identity.drawableGeneration = snapshot.drawableGeneration.value;
  identity.runtimeCandidate = 25;
  identity.runtimeGeneration = 26;
  identity.executionContext = baseline.Foundation()->Device().ExecutionContext();
  const auto decision = target->ProbeGamescopePqAuthority(identity, GamescopeB1cControl());
  if (decision.Qualified())
  {
    result.authority = *decision.candidate;
    result.prepareStatus = target->PrepareGamescopePqPresentation(
        KODI::VIDEO::OutputColorRange::FULL, 10, 1, *decision.candidate);
  }
  result.target = std::move(target);
  return result;
}

KODI::VIDEO::VideoOutputSignalMetadata GamescopeB1cPreservedSignal()
{
  KODI::VIDEO::VideoOutputSignalMetadata signal;
  signal.decision = KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  signal.equivalence = KODI::VIDEO::OutputMetadataEquivalence::PROVEN_SOURCE;
  auto& source = signal.staticMetadata;
  source.masteringDisplay.emplace();
  source.masteringDisplay->primaries.emplace();
  auto& p = *source.masteringDisplay->primaries;
  p.red.x = {68, 100}; p.red.y = {32, 100};
  p.green.x = {265, 1000}; p.green.y = {690, 1000};
  p.blue.x = {150, 1000}; p.blue.y = {60, 1000};
  p.whitePoint.x = {3127, 10000}; p.whitePoint.y = {3290, 10000};
  source.masteringDisplay->luminance.emplace();
  source.masteringDisplay->luminance->minimum = {5, 1000};
  source.masteringDisplay->luminance->maximum = {1000, 1};
  source.contentLight.emplace();
  source.contentLight->maxCll = 1000;
  source.contentLight->maxFall = 400;
  return signal;
}
} // namespace

TEST_F(VulkanNativeRuntimeBuilderTest,
       GamescopeB1cNativeTransactionOmitCreatesHdr10WithoutMetadataDispatch)
{
  namespace V = KODI::RENDERING::VULKAN;
  namespace T = KODI::RENDERING::VULKAN::TEST;
  T::NativeGraphState state;
  GamescopeB1cCapture capture;
  GamescopeB1cCaptureScope capturing{capture};
  auto recipe = T::GuiOnlyRecipe();
  recipe.foundation.instanceApi.enumerateInstanceExtensionProperties =
      GamescopeB1cInstanceExtensions;
  // This device does not advertise VK_EXT_hdr_metadata.
  auto baseline = T::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(baseline.Succeeded());
  ASSERT_FALSE(baseline.bundle->Foundation()->Device().Capabilities().HdrMetadataEnabled());
  auto prepared = GamescopeB1cPrepare(*baseline.bundle);
  ASSERT_EQ(prepared.createStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(prepared.target);
  ASSERT_TRUE(prepared.authority);
  ASSERT_EQ(prepared.prepareStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  const V::VulkanGamescopePqSignalCertificate certificate{
      *prepared.authority, 201, 202, KODI::VIDEO::VideoOutputSignalMetadata{}};
  ASSERT_TRUE(certificate.IsValid());
  const V::VulkanRuntimeWaylandTarget::GamescopePqAuthorityRefresh refresh =
      [&]() { return prepared.authority; };
  EXPECT_EQ(prepared.target->CommitGamescopePqPresentation(1, refresh, certificate),
            V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_EQ(capture.createdFormats.size(), 1U);
  EXPECT_EQ(capture.createdFormats[0].first, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(capture.createdFormats[0].second, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_EQ(capture.metadataCalls, 0U);
  EXPECT_TRUE(prepared.target->Target().IsReady());
  EXPECT_EQ(state.presents, 0U); // Creation/READY does not claim PRESENTED.
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GamescopeB1cNativeTransactionPreserveSubmitsExactMetadataOnce)
{
  namespace V = KODI::RENDERING::VULKAN;
  namespace T = KODI::RENDERING::VULKAN::TEST;
  T::NativeGraphState state;
  GamescopeB1cCapture capture;
  GamescopeB1cCaptureScope capturing{capture};
  auto recipe = T::GuiOnlyRecipe();
  recipe.foundation.instanceApi.enumerateInstanceExtensionProperties =
      GamescopeB1cInstanceExtensions;
  recipe.foundation.deviceApi.enumerateExtensions = GamescopeB1cDeviceExtensions;
  auto baseline = T::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(baseline.Succeeded());
  ASSERT_TRUE(baseline.bundle->Foundation()->Device().Capabilities().HdrMetadataEnabled());
  auto prepared = GamescopeB1cPrepare(*baseline.bundle);
  ASSERT_EQ(prepared.createStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(prepared.target);
  ASSERT_TRUE(prepared.authority);
  ASSERT_EQ(prepared.prepareStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  const V::VulkanGamescopePqSignalCertificate certificate{
      *prepared.authority, 201, 202, GamescopeB1cPreservedSignal()};
  ASSERT_TRUE(certificate.IsValid());
  const V::VulkanRuntimeWaylandTarget::GamescopePqAuthorityRefresh refresh =
      [&]() { return prepared.authority; };
  EXPECT_EQ(prepared.target->CommitGamescopePqPresentation(1, refresh, certificate),
            V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_EQ(capture.createdFormats.size(), 1U);
  EXPECT_EQ(capture.createdFormats[0].first, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(capture.createdFormats[0].second, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  ASSERT_TRUE(prepared.target->Target().IsReady());
  EXPECT_EQ(capture.metadataCalls, 1U);
  EXPECT_EQ(capture.metadataSwapchain,
            prepared.target->Target().Swapchain()->Swapchain());
  EXPECT_FLOAT_EQ(capture.lastMetadata.maxContentLightLevel, 1000.0F);
  EXPECT_FLOAT_EQ(capture.lastMetadata.maxFrameAverageLightLevel, 400.0F);
  EXPECT_EQ(state.presents, 0U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GamescopeB1cNativeTransactionRevocationDuringCreateCannotPublish)
{
  namespace V = KODI::RENDERING::VULKAN;
  namespace T = KODI::RENDERING::VULKAN::TEST;
  T::NativeGraphState state;
  GamescopeB1cCapture capture;
  GamescopeB1cCaptureScope capturing{capture};
  auto recipe = T::GuiOnlyRecipe();
  recipe.foundation.instanceApi.enumerateInstanceExtensionProperties =
      GamescopeB1cInstanceExtensions;
  auto baseline = T::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(baseline.Succeeded());
  auto prepared = GamescopeB1cPrepare(*baseline.bundle);
  ASSERT_EQ(prepared.createStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(prepared.target);
  ASSERT_TRUE(prepared.authority);
  ASSERT_EQ(prepared.prepareStatus, V::VulkanRuntimeWaylandTargetStatus::SUCCESS);
  const V::VulkanGamescopePqSignalCertificate certificate{
      *prepared.authority, 201, 202, KODI::VIDEO::VideoOutputSignalMetadata{}};
  ASSERT_TRUE(certificate.IsValid());
  auto live = prepared.authority;
  state.beforeSwapchainCreateContext = &live;
  state.beforeSwapchainCreate = [](void* context) noexcept {
    static_cast<std::optional<V::VulkanGamescopePqAuthorityCandidate>*>(context)->reset();
  };
  unsigned int refreshCalls{};
  const V::VulkanRuntimeWaylandTarget::GamescopePqAuthorityRefresh refresh =
      [&]() {
        ++refreshCalls;
        return live;
      };
  EXPECT_EQ(prepared.target->CommitGamescopePqPresentation(1, refresh, certificate),
            V::VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED);
  ASSERT_EQ(capture.createdFormats.size(), 1U);
  EXPECT_EQ(capture.createdFormats[0].second, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_GE(refreshCalls, 2U);
  EXPECT_FALSE(prepared.target->Target().IsReady());
  EXPECT_EQ(capture.metadataCalls, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_NE(std::find(state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain"),
            state.shutdownEvents.end()) << "Unpublished swapchain must be destroyed";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       LinearSdrCandidateRequiresExactDescriptionWithoutLegacyCommit)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;

  // F10: only the runtime's exact, unattached linear description admits the ordinary SDR
  // swapchain commitment. No legacy unset transition and no presentation before attachment.
  enum class DescriptionCase { MISSING, WRONG_WHITE, WRONG_DRAWABLE, RETIRED_AFTER_BUILD, EXACT };
  for (const auto scenario : {DescriptionCase::MISSING, DescriptionCase::WRONG_WHITE,
                              DescriptionCase::WRONG_DRAWABLE,
                              DescriptionCase::RETIRED_AFTER_BUILD, DescriptionCase::EXACT})
  {
    SCOPED_TRACE(static_cast<int>(scenario));
    KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
    KODI::RENDERING::VULKAN::TEST::ScopedNativeGraphStateBinding binding{state};
    auto recipe = KODI::RENDERING::VULKAN::TEST::GuiOnlyRecipe();
    recipe.runtimeOutputRequest = RuntimeOutputRequest{
        1, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::GUI_ONLY};
    auto apis = KODI::RENDERING::VULKAN::TEST::NativeApis();
    apis.surfaceFacts.getFormats = +[](VkPhysicalDevice, VkSurfaceKHR, uint32_t* count,
                                      VkSurfaceFormatKHR* formats) -> VkResult {
      if (formats)
        formats[0] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_PASS_THROUGH_EXT};
      *count = 1;
      return VK_SUCCESS;
    };
    auto executor = std::make_shared<CCandidateDescriptionExecutor>();
    CCandidateDescriptionBackend backend(*executor);
    CWaylandImageDescriptionPreparationFactory factory{backend, executor};
    std::shared_ptr<CWaylandCandidateImageDescriptionOwner> owner;
    const auto resolver = [&](VulkanRuntimeBundle& runtime,
                              const VulkanNativeRuntimeSnapshot& snapshot)
        -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
      const auto& environment = runtime.OutputEnvironment();
      const auto& policy = runtime.OutputPolicy();
      if (!environment || !policy || !environment->range ||
          !environment->guiReferenceWhiteNits || !runtime.CompositionGraph())
        return std::nullopt;
      const auto intent = policy->MakeRealizationIntent(environment->guiReferenceWhiteNits);
      const auto composition = runtime.CompositionGraph()->ObserveLogicalPreparation();
      if (!intent || !composition)
        return std::nullopt;
      auto transform = ResolveVulkanGuiOnlySdrOutputTransformContract(
          *composition, *intent, *environment->range, *environment, *recipe.runtimeOutputRequest);
      if (!transform.IsValid())
        return std::nullopt;
      transform.contract->channelDepth = 16;
      transform.contract->sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
      if (scenario != DescriptionCase::MISSING)
      {
        WaylandCandidateImageDescriptionIdentity identity{
            runtime.OwnerInstanceIdentity(), runtime.Generation(),
            {policy->authorityIdentity, policy->generation}, 81, 82, 83, 84,
            snapshot.surfaceIdentity, snapshot.drawableGeneration};
        if (scenario == DescriptionCase::WRONG_DRAWABLE)
          ++identity.drawable.value;
        OutputImageDescriptionContract parameters;
        parameters.linearSdrReferenceWhiteNits =
            static_cast<uint32_t>(*environment->guiReferenceWhiteNits) +
            (scenario == DescriptionCase::WRONG_WHITE ? 1U : 0U);
        owner = CWaylandCandidateImageDescriptionOwner::Prepare(identity, parameters, factory);
      }
      VulkanRuntimeBundle::OutputRealizationInput output;
      output.intent = *intent;
      output.contract = *transform.contract;
      output.runtimeOutputRequest = recipe.runtimeOutputRequest;
      output.presentationGeneration = snapshot.drawableGeneration.value;
      output.presentationTargetIdentity =
          KODI::RENDERING::VULKAN::TEST::PresentationIdentity(snapshot.surfaceIdentity, snapshot.drawableGeneration);
      output.candidateImageDescription = owner;
      return output;
    };
    auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
        recipe, KODI::RENDERING::VULKAN::TEST::GuiOnlySnapshot(recipe, 1), resolver, apis);
    EXPECT_EQ(state.swapchainCreates, 0U) << "building never realizes a swapchain";
    if (scenario == DescriptionCase::EXACT)
    {
      ASSERT_TRUE(result.Succeeded())
          << static_cast<int>(result.outputRealization.status);
      auto& runtime = *result.bundle;
      ASSERT_TRUE(runtime.OutputGraph());
      EXPECT_TRUE(runtime.OutputGraph()->Realization().IsLinearSdrStorage());
      EXPECT_EQ(runtime.CandidateImageDescription(), owner);
      ASSERT_TRUE(owner);
      EXPECT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::PENDING);
      EXPECT_TRUE(runtime.IsPreparedWithoutPresentation());
      executor->Drain();
      ASSERT_EQ(backend.callbacks.size(), 1U);
      ASSERT_EQ(backend.callbacks.front().Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
      EXPECT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);

      // F10: the exact unattached linear description makes the candidate eligible for the
      // ordinary SDR swapchain commitment. Commitment does not touch the surface description.
      EXPECT_TRUE(runtime.HasExactUnattachedLinearSdrDescription());
      EXPECT_EQ(runtime.PresentationEligibility(), VulkanRuntimePresentationEligibility::ELIGIBLE);
      // An unqualified transport caller cannot bypass the runtime's description gate.
      ASSERT_TRUE(runtime.WaylandTarget());
      EXPECT_EQ(runtime.WaylandTarget()->RealizeOutput(runtime.OutputTransform(), 1, 1),
                VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT);
      EXPECT_EQ(state.swapchainCreates, 0U);
      const auto commit = runtime.CommitPresentation(nullptr);
      ASSERT_TRUE(commit.Succeeded())
          << static_cast<int>(commit.status) << " target="
          << VulkanRuntimeWaylandTargetStatusToString(commit.waylandTargetStatus);
      EXPECT_EQ(state.swapchainCreates, 1U) << "exactly one linear swapchain realization";
      EXPECT_FALSE(runtime.IsPreparedWithoutPresentation());
      ASSERT_TRUE(runtime.WaylandTarget());
      EXPECT_TRUE(runtime.WaylandTarget()->Realization().IsLinearSdrStorage());
      EXPECT_EQ(runtime.WaylandTarget()->Realization().format, VK_FORMAT_R16G16B16A16_SFLOAT);
      EXPECT_EQ(runtime.OutputTransform().sdrPixelTransfer, VulkanSdrPixelTransfer::LINEAR);
      EXPECT_EQ(owner->GetSnapshot().attachmentState,
                WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED)
          << "commitment never requests attachment; the platform activation authority does";
      EXPECT_EQ(backend.facts.front()->setImageDescriptionCalls, 0U);
      ASSERT_TRUE(runtime.Activate());

      // Before the description is attached and marshalled, no linear frame may be presented:
      // the runtime-level present has no issue-time description owner, and the request carries
      // the exact description, which is not MARSHALLED.
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(runtime, state));
      const auto advanced = runtime.FrameCoordinator()->Advance(GuiOnlyFrameInput(runtime));
      ASSERT_TRUE(advanced == VulkanRuntimeFrameCoordinatorStatus::PENDING ||
                  advanced == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
          << static_cast<int>(advanced) << " fused="
          << runtime.FrameCoordinator()->LastFusedOutputFailureForDiagnostics();
      for (unsigned int i = 0; i < 16 && !runtime.OutputGraph()->Publication().Current(); ++i)
      {
        CompleteTimeline(state);
        static_cast<void>(runtime.FrameCoordinator()->Reconcile());
      }
      ASSERT_TRUE(runtime.OutputGraph()->Publication().Current())
          << runtime.FrameCoordinator()->LastFusedOutputJoinFailureForDiagnostics();
      const auto& output = *runtime.OutputGraph()->Publication().Current();
      EXPECT_EQ(output.sdrPixelTransfer, VulkanSdrPixelTransfer::LINEAR);
      EXPECT_EQ(output.view.format, VK_FORMAT_R16G16B16A16_SFLOAT);
      EXPECT_EQ(output.realizationGeneration, runtime.RealizationGeneration());
      for (unsigned int i = 0; i < 16; ++i)
      {
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
        runtime.ProgressNativeFrameWork();
        const auto attempt = runtime.PresentCompletedNativeFrame();
        EXPECT_NE(attempt.presentation,
                  VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
      }
      EXPECT_EQ(state.presents, 0U) << "no native presentation before attachment";
      EXPECT_EQ(state.swapchainCreates, 1U);
      EXPECT_EQ(backend.facts.front()->setImageDescriptionCalls, 0U);
      if (const auto& published = runtime.OutputGraph()->Publication().Current())
      {
        EXPECT_EQ(published->sdrPixelTransfer, VulkanSdrPixelTransfer::LINEAR);
        EXPECT_EQ(published->view.format, VK_FORMAT_R16G16B16A16_SFLOAT);
      }
    }
    else if (scenario == DescriptionCase::RETIRED_AFTER_BUILD)
    {
      // A description that stops being the exact unattached owner after build blocks commitment.
      ASSERT_TRUE(result.Succeeded())
          << static_cast<int>(result.outputRealization.status);
      auto& runtime = *result.bundle;
      ASSERT_TRUE(owner);
      executor->Drain();
      ASSERT_EQ(backend.callbacks.size(), 1U);
      ASSERT_EQ(backend.callbacks.front().Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
      static_cast<void>(owner->MarkStale());
      executor->Drain();
      EXPECT_FALSE(runtime.HasExactUnattachedLinearSdrDescription());
      EXPECT_EQ(runtime.PresentationEligibility(), VulkanRuntimePresentationEligibility::BLOCKED);
      const auto commit = runtime.CommitPresentation(nullptr);
      EXPECT_FALSE(commit.Succeeded());
      EXPECT_EQ(commit.status,
                VulkanRuntimeOutputRealizationStatus::PRESENTATION_CONTRACT_UNAVAILABLE);
      EXPECT_FALSE(runtime.Activate());
      EXPECT_TRUE(runtime.IsPreparedWithoutPresentation());
      EXPECT_EQ(state.swapchainCreates, 0U);
      EXPECT_EQ(state.presents, 0U);
      EXPECT_EQ(backend.facts.front()->setImageDescriptionCalls, 0U);
    }
    else
    {
      EXPECT_FALSE(result.Succeeded());
      EXPECT_EQ(result.outputRealization.status, VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT);
      EXPECT_EQ(state.presents, 0U);
    }
    if (owner)
    {
      const auto completion = owner->GetPhysicalCompletionRecord();
      ASSERT_TRUE(completion);
      static_cast<void>(owner->MarkStale());
      executor->Drain();
      EXPECT_TRUE(completion->GetSnapshot().complete);
      EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
    }
    if (result.bundle)
    {
      ASSERT_TRUE(result.bundle->BeginQuiesce());
      ASSERT_TRUE(DrainBundle(*result.bundle, state));
      ASSERT_TRUE(result.bundle->BeginRetire());
      ASSERT_TRUE(result.bundle->FinishRetire());
    }
  }
}

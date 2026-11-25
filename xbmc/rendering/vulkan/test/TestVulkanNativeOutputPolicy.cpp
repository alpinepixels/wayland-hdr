#include "../VulkanNativeOutputPolicy.h"
#include "../VulkanRuntimeFrameCoordinator.h"
#include "VulkanNativeRuntimeTestUtilities.h"
#include "VulkanNativeGraphTestFixture.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanNativeOutputPolicyTest, SealedCandidateCompositionCannotAdmitAnotherFrame)
{
  const VideoPictureIdentity sealed{12, 12, 17};
  EXPECT_TRUE(CanAdmitCandidateVideoSourceAfterSealing(std::nullopt, sealed));
  EXPECT_TRUE(CanAdmitCandidateVideoSourceAfterSealing(sealed, sealed));
  EXPECT_TRUE(CanAdmitCandidateVideoSourceAfterSealing(sealed, std::nullopt));
  EXPECT_FALSE(CanAdmitCandidateVideoSourceAfterSealing(sealed, VideoPictureIdentity{12, 13, 17}));
  EXPECT_FALSE(CanAdmitCandidateVideoSourceAfterSealing(sealed, VideoPictureIdentity{13, 12, 17}));
  EXPECT_FALSE(CanAdmitCandidateVideoSourceAfterSealing(sealed, VideoPictureIdentity{12, 12, 18}));
}

TEST(VulkanNativeOutputPolicyTest, SealedVideoFrameCanOnlyBeOvertakenOnSameTimeline)
{
  const VideoPictureIdentity sealed{12, 5, 17};
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(sealed, sealed));
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(sealed, VideoPictureIdentity{12, 4, 17}));
  EXPECT_TRUE(IsSealedCandidateVideoFrameOvertaken(sealed, VideoPictureIdentity{12, 7, 17}));
  // Epoch and timeline changes are not evidence that this particular T was overtaken;
  // they require their own existing reset/requalification path.
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(sealed, VideoPictureIdentity{13, 7, 17}));
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(sealed, VideoPictureIdentity{12, 7, 18}));
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(VideoPictureIdentity{}, sealed));
  EXPECT_FALSE(IsSealedCandidateVideoFrameOvertaken(sealed, VideoPictureIdentity{}));
}

TEST(VulkanNativeOutputPolicyTest, DefaultsToSystemNeutralSdr)
{
  const VulkanNativeOutputPolicyAuthority authority;
  const auto snapshot = authority.Current();
  ASSERT_TRUE(snapshot.IsValid());
  EXPECT_EQ(snapshot.owner, VulkanNativeOutputPolicyOwner::SYSTEM_NEUTRAL);
  EXPECT_EQ(snapshot.encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_EQ(snapshot.outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_EQ(snapshot.generation, 1U);
  EXPECT_TRUE(authority.IsCurrent(snapshot));
}

TEST(VulkanNativeOutputPolicyTest, AcceptsSystemNeutralSdrAndPqWithoutVideoOwner)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto sdr = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                   KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_EQ(sdr.status, VulkanNativeOutputPolicyRequestStatus::UNCHANGED);

  const auto pq = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                  KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_EQ(pq.status, VulkanNativeOutputPolicyRequestStatus::ACCEPTED);
  EXPECT_TRUE(pq.Succeeded());
  EXPECT_EQ(pq.snapshot.owner, VulkanNativeOutputPolicyOwner::SYSTEM_NEUTRAL);
  EXPECT_EQ(pq.snapshot.encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_EQ(pq.snapshot.outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(pq.snapshot.generation, sdr.snapshot.generation + 1);
  EXPECT_TRUE(authority.IsCurrent(pq.snapshot));
  EXPECT_FALSE(authority.IsCurrent(sdr.snapshot));
}

TEST(VulkanNativeOutputPolicyTest, RejectsUnsupportedPolicyWithoutChangingCurrentRequest)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto before = authority.Current();
  const auto result = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::HLG,
                                                      KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(result.status, VulkanNativeOutputPolicyRequestStatus::UNSUPPORTED_POLICY);
  EXPECT_EQ(authority.Current(), before);
}

TEST(VulkanNativeOutputPolicyTest, AuthorityIdentityDistinguishesIndependentLifetimes)
{
  const VulkanNativeOutputPolicyAuthority first;
  const VulkanNativeOutputPolicyAuthority second;
  EXPECT_NE(first.Current().authorityIdentity, second.Current().authorityIdentity);
  EXPECT_FALSE(second.IsCurrent(first.Current()));
}

TEST(VulkanNativeOutputPolicyTest,
     PqSelectionPreparesAndCommitsTheQualifiedWaylandTarget)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  auto recipe = TEST::GuiOnlyRecipe();
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::PQ,
                                                       OutputColorPrimaries::BT2020));
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);

  VideoColorPolicySnapshots colorPolicy;
  colorPolicy.hasOutputEnvironment = true;
  colorPolicy.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  colorPolicy.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  colorPolicy.outputEnvironment.range = recipe.outputEnvironment.range;
  colorPolicy.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  colorPolicy.outputEnvironment.guiReferenceWhiteNits =
      recipe.outputEnvironment.guiReferenceWhiteNits;
  colorPolicy.outputEnvironment.guiReferenceWhiteProvenance =
      recipe.outputEnvironment.guiReferenceWhiteProvenance;
  ASSERT_TRUE(system.GetVideoColorPolicyAuthority().Publish(std::move(colorPolicy))
                  .HasValidGenerations());
  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  ASSERT_EQ(system.PublishGuiPresentationTarget(snapshot.surfaceIdentity,
                                               snapshot.drawableGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto preparing = system.GetPresentationTargetAuthority().Snapshot().preparing;
  ASSERT_TRUE(preparing);
  ASSERT_EQ(preparing->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
  ASSERT_EQ(preparing->identity.output.primaries, OutputColorPrimaries::BT2020);

  std::optional<VulkanNativeOutputPolicySnapshot> candidatePolicy;
  std::optional<KODI::VIDEO::OutputRealizationIntent> resolvedIntent;
  std::optional<VulkanRuntimeBundle::OutputRealizationInput> resolvedOutput;
  auto nativeApis = TEST::NativeApis();
  nativeApis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormatsWithCapacityCheck;
  auto resolver = [&system, &candidatePolicy, &resolvedIntent, &resolvedOutput, &nativeApis](
                      VulkanRuntimeBundle& candidate,
                      const VulkanNativeRuntimeSnapshot& fresh)
                      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    candidatePolicy = candidate.OutputPolicy();
    auto intent = candidatePolicy->MakeRealizationIntent();
    if (!intent)
      return std::nullopt;
    resolvedIntent = *intent;
    const KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot native{
        fresh.display, fresh.surface, fresh.surfaceIdentity, fresh.geometry, std::nullopt, 0};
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

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS);
  ASSERT_NE(result.bundle, nullptr);
  ASSERT_TRUE(resolvedOutput);
  EXPECT_EQ(resolvedOutput->presentationGeneration, preparing->generation.value);
  EXPECT_EQ(resolvedOutput->presentationTargetIdentity, preparing->identity);
  EXPECT_TRUE(result.bundle->IsInternallyPrepared());
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  EXPECT_TRUE(result.bundle->IsPreparedWithoutPresentation());
  EXPECT_EQ(result.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_FALSE(result.bundle->PresentationCommitEntered());
  ASSERT_TRUE(result.bundle->PqOutputContract().has_value());
  EXPECT_EQ(result.bundle->PqOutputContract()->intent.transfer,
            KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(result.bundle->PqOutputContract()->intent.outputPrimaries,
            KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_NE(result.bundle->PqOutputGraph(), nullptr);
  EXPECT_EQ(result.bundle->OutputGraph(), nullptr);
  EXPECT_EQ(result.bundle->PresentationGraph(), nullptr);
  ASSERT_NE(result.bundle->WaylandTarget(), nullptr);
  EXPECT_FALSE(result.bundle->WaylandTarget()->Target().IsReady());
  EXPECT_EQ(state.swapchainCreates, 0U);

  const auto presentation = result.bundle->CommitPresentation(nullptr);
  ASSERT_TRUE(presentation.Succeeded());
  EXPECT_TRUE(presentation.irreversiblePresentationAttemptStarted);
  EXPECT_TRUE(result.bundle->WaylandTarget()->Target().IsReady());
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  EXPECT_FALSE(result.bundle->IsPreparedWithoutPresentation());
  EXPECT_EQ(result.bundle->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(state.swapchainCreates, 1U);
  ASSERT_TRUE(candidatePolicy);
  EXPECT_EQ(*candidatePolicy, recipe.outputPolicy);
  EXPECT_EQ(candidatePolicy->outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(resolvedIntent);
  EXPECT_EQ(resolvedIntent->transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(resolvedIntent->outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_FALSE(resolvedIntent->referenceWhiteNits);
  EXPECT_EQ(resolvedIntent->policy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{
                recipe.outputPolicy.authorityIdentity, recipe.outputPolicy.generation}));
  EXPECT_EQ(recipe.outputPolicy.authorityIdentity, candidatePolicy->authorityIdentity);
  EXPECT_EQ(recipe.outputPolicy.generation, candidatePolicy->generation);
  EXPECT_EQ(recipe.outputPolicy.outputPrimaries, candidatePolicy->outputPrimaries);
}

TEST(VulkanNativeOutputPolicyTest, RollbackToSdrCreatesNewSdrIntentGeneration)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto pq = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                  KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pq.Succeeded());
  const auto sdr = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                   KODI::VIDEO::OutputColorPrimaries::BT709);
  ASSERT_TRUE(sdr.Succeeded());
  ASSERT_NE(sdr.snapshot.generation, pq.snapshot.generation);
  ASSERT_TRUE(authority.IsCurrent(sdr.snapshot));
  EXPECT_FALSE(authority.IsCurrent(pq.snapshot));

  const auto intent = sdr.snapshot.MakeRealizationIntent(203.0F);
  ASSERT_TRUE(intent);
  EXPECT_EQ(intent->transfer, KODI::VIDEO::OutputColorTransfer::SDR);
  EXPECT_EQ(intent->outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_EQ(intent->referenceWhiteNits, std::optional<float>{203.0F});
  EXPECT_EQ(intent->policy.authorityIdentity, sdr.snapshot.authorityIdentity);
  EXPECT_EQ(intent->policy.generation, sdr.snapshot.generation);
}

TEST(VulkanNativeOutputPolicyTest,
     CorrelatedHdrAndSdrOutputTransitionsRequalifyRuntimeRecipePolicy)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::VIDEO::OutputEncoding;
  using KODI::VIDEO::OutputSurfaceEncoding;
  using KODI::VIDEO::OutputTransitionCorrelation;
  using KODI::VIDEO::VideoOutputColorState;
  using KODI::VIDEO::VideoOutputMode;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallRuntimeRecipeController(system));

  const auto initial = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  ASSERT_EQ(initial.encoding, OutputSurfaceEncoding::SDR);
  ASSERT_EQ(initial.outputPrimaries, OutputColorPrimaries::BT709);

  VideoOutputColorState hdr;
  hdr.encoding = OutputEncoding::PQ_BT2020;
  hdr.mode = VideoOutputMode::HDR_PQ;
  hdr.renderTarget.peakLuminanceNits = 1000.0F;
  hdr.renderTarget.luminanceSource = KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(hdr));

  const OutputTransitionCorrelation hdrCorrelation{{45}, 7};
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ApplyVideoOutputTransition(
      system, hdrCorrelation, &hdr));
  const auto& pqRecipe = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  EXPECT_EQ(pqRecipe.outputTransitionCorrelation, hdrCorrelation);
  EXPECT_EQ(pqRecipe.outputPolicy.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(pqRecipe.outputPolicy.outputPrimaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(pqRecipe.outputPolicy.generation, initial.generation + 1);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RecipeUpdatePending(system));

  VideoOutputColorState sdr;
  sdr.encoding = OutputEncoding::SDR_BT709;
  sdr.mode = VideoOutputMode::SDR;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(sdr));

  const OutputTransitionCorrelation sdrCorrelation{{45}, 8};
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ApplyVideoOutputTransition(
      system, sdrCorrelation, &sdr));
  const auto& sdrRecipe = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  EXPECT_EQ(sdrRecipe.outputTransitionCorrelation, sdrCorrelation);
  EXPECT_EQ(sdrRecipe.outputPolicy.encoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(sdrRecipe.outputPolicy.outputPrimaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(sdrRecipe.outputPolicy.generation, initial.generation + 2);
}

TEST(VulkanNativeOutputPolicyTest, NewSdrSourceReconcilesOldPreparationBeforeCorrelation)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallRuntimeRecipeController(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishActiveSdrPresentationTarget(system));

  const auto staleTargetIdentity = TEST::PresentationIdentity({1}, {3});
  const auto staleTargetGeneration =
      WaylandVulkanOutputRealizationTestAccess::BeginPreparingPresentationTargetForTesting(
          system, staleTargetIdentity);
  ASSERT_TRUE(staleTargetGeneration);
  const auto targetsBefore =
      WaylandVulkanOutputRealizationTestAccess::PresentationTargetSnapshot(system);
  ASSERT_TRUE(targetsBefore.active);
  ASSERT_TRUE(targetsBefore.preparing);
  EXPECT_EQ(targetsBefore.preparing->generation, *staleTargetGeneration);
  EXPECT_EQ(targetsBefore.preparing->identity, staleTargetIdentity);

  auto recipe = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  recipe.outputEnvironment = TEST::OutputEnvironment(6, 5);
  recipe.videoRequest = VulkanLibplaceboProducerBundleRequest{};
  VulkanVideoOutputPreparationIntent old;
  old.sourceIdentity = {12, 208, 16};
  old.intentGeneration = 7;
  old.rendererLifecycleGeneration = 1;
  old.rendererExecutionGeneration = 1;
  old.rendererPolicyGeneration = 1;
  old.displayPolicyGeneration = 6;
  old.settingsPolicyGeneration = 5;
  old.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
  old.outputPolicyGeneration = recipe.outputPolicy.generation;
  old.presentationTargetGeneration = *staleTargetGeneration;
  old.presentationTargetIdentity = staleTargetIdentity;
  old.desiredEncoding = OutputEncoding::SDR_BT709;
  old.desiredMode = VideoOutputMode::SDR;
  old.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, {}};
  old.desiredOutputState.encoding = OutputEncoding::SDR_BT709;
  old.desiredOutputState.mode = VideoOutputMode::SDR;
  old.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  ASSERT_TRUE(old.IsValid());
  recipe.videoOutputPreparationIntent = old;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SetRuntimeRecipe(system, recipe));

  // The flight's display/settings refresh precedes the new source's output request.
  recipe.outputEnvironment = TEST::OutputEnvironment(7, 6);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SetRuntimeRecipe(system, recipe));

  VideoOutputColorState output = old.desiredOutputState;
  const OutputTransitionCorrelation newCorrelation{{1}, 8};
  const VideoPictureIdentity newSource{14, 1, 19};
  auto unreconciledRecipe = recipe;
  unreconciledRecipe.outputTransitionCorrelation = newCorrelation;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::TryControllerRecipeForTesting(
      system, unreconciledRecipe))
      << "SetRecipe must keep rejecting a new correlation paired with the old preparation intent";
  auto controllerBeforeCorrection =
      WaylandVulkanOutputRealizationTestAccess::RuntimeControllerRecipeIdentity(system);
  EXPECT_FALSE(controllerBeforeCorrection.correlationPresent);
  EXPECT_TRUE(controllerBeforeCorrection.preparationPresent);

  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ApplyVideoOutputTransition(
      system, newCorrelation, &output, newSource));
  const auto& accepted = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  EXPECT_EQ(accepted.outputTransitionCorrelation, newCorrelation);
  EXPECT_FALSE(accepted.videoOutputPreparationIntent);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RecipeUpdatePending(system));
  const auto controllerIdentity =
      WaylandVulkanOutputRealizationTestAccess::RuntimeControllerRecipeIdentity(system);
  EXPECT_TRUE(controllerIdentity.correlationPresent);
  EXPECT_EQ(controllerIdentity.correlationLifetime, 1U);
  EXPECT_EQ(controllerIdentity.correlationGeneration, 8U);
  EXPECT_FALSE(controllerIdentity.preparationPresent);

  const auto targetsAfter =
      WaylandVulkanOutputRealizationTestAccess::PresentationTargetSnapshot(system);
  ASSERT_TRUE(targetsAfter.active);
  EXPECT_EQ(targetsAfter.active->identity, targetsBefore.active->identity)
      << "source requalification cannot replace the physical active target";
  EXPECT_EQ(targetsAfter.active->generation, targetsBefore.active->generation);
  EXPECT_EQ(targetsAfter.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_FALSE(targetsAfter.preparing)
      << "the exact old SDR preparation target must be canceled before the new correlation";
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::AbandonedVideoPreparationTarget(system),
            (std::array<uint64_t, 3>{}));
}

TEST(VulkanNativeOutputPolicyTest,
     NativeSdrVideoActivationAuthorityRequiresExactSdrDomainFacts)
{
  using namespace KODI::VIDEO;

  TEST::NativeGraphState state;
  auto built = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(built.Succeeded());
  auto& runtime = *built.bundle;
  ASSERT_TRUE(runtime.OutputPolicy());
  ASSERT_TRUE(runtime.OutputEnvironment());
  ASSERT_TRUE(runtime.CompositionGraph());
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
  intent.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  intent.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      intent.presentationTargetIdentity.output.range, {}};
  ASSERT_TRUE(intent.IsValid());

  const VideoOutputPreparationCandidateScope scope{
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
      intent.desiredOutputState, {}};
  ASSERT_TRUE(scope.IsValid());

  RendererOutputExecutionBinding executionBinding{
      scope.runtimeCandidateOwner, scope.runtimeGeneration, scope.outputPolicy,
      scope.outputEnvironment, scope.executionContextGeneration, scope.presentationGeneration,
      scope.presentationIdentity, scope.imageDescriptionResourceGeneration};
  const CandidateFrameExecutionAuthorization frameAuthorization{
      scope, executionBinding, intent.sourceIdentity, {2, 1},
      intent.rendererLifecycleGeneration, intent.rendererPolicyGeneration,
      intent.rendererExecutionGeneration, std::nullopt};
  ASSERT_TRUE(frameAuthorization.IsValid());

  VideoOutputAdapterPreparation preparation;
  preparation.surface = {1, OutputSurfaceEncoding::SDR, 8,
                         intent.presentationTargetIdentity.output.range};
  preparation.metadata = {1, OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                          OutputColorTransfer::SDR,
                          intent.presentationTargetIdentity.output.range,
                          OutputPreparationSupport::UNSUPPORTED,
                          OutputPreparationSupport::UNSUPPORTED, 0,
                          OutputMetadataPreparationKind::NATIVE_SDR};
  preparation.target = {1, scope.executionContextGeneration, OutputEncoding::SDR_BT709,
                        intent.presentationTargetIdentity.output.range, 64, 36,
                        VideoRenderTargetFormat::RGBA8,
                        OutputPreparationSupport::UNSUPPORTED};
  preparation.gui = {1, GuiCompositeEncoding::SDR_DIRECT,
                     *runtime.OutputEnvironment()->guiReferenceWhiteNits,
                     intent.presentationTargetIdentity.output.range,
                     OutputPreparationSupport::UNSUPPORTED, runtime.Generation()};

  const OutputTransitionCorrelation correlation{{7}, 9};
  VideoPresentationWorkTicket outputWorkTicket;
  outputWorkTicket.identity = {1, 1};
  outputWorkTicket.source = intent.sourceIdentity;
  outputWorkTicket.handle = frameAuthorization.frameHandle;
  outputWorkTicket.timelineGeneration = intent.sourceIdentity.timelineGeneration;
  outputWorkTicket.schedulerLifecycleGeneration = 1;
  outputWorkTicket.rendererLifecycleGeneration = intent.rendererLifecycleGeneration;
  outputWorkTicket.rendererExecutionGeneration = intent.rendererExecutionGeneration;
  outputWorkTicket.runtimeOwnerIdentity = scope.runtimeCandidateOwner.value;
  outputWorkTicket.runtimeGeneration = scope.runtimeGeneration;
  outputWorkTicket.executionContextGeneration = scope.executionContextGeneration;
  outputWorkTicket.presentationTargetGeneration = scope.presentationGeneration.value;
  outputWorkTicket.presentationTargetIdentity = scope.presentationIdentity;
  outputWorkTicket.outputPolicyAuthorityIdentity = scope.outputPolicy.authorityIdentity;
  outputWorkTicket.outputPolicyGeneration = scope.outputPolicy.generation;
  outputWorkTicket.rendererPolicyGeneration = intent.rendererPolicyGeneration;
  outputWorkTicket.displayPolicyGeneration = intent.displayPolicyGeneration;
  outputWorkTicket.settingsPolicyGeneration = intent.settingsPolicyGeneration;
  const auto outputContext = runtime.CompositionGraph()->ExecutionContext();
  const VulkanVideoOutputCandidateOutputIdentity outputIdentity{
      intent.sourceIdentity, outputWorkTicket,
      VulkanOutputTargetHandle{1, 0, 1, 1, 1, outputContext}, 1,
      runtime.OutputTransformGeneration(), 1, 0, std::nullopt, std::nullopt};
  const VulkanVideoOutputCandidatePreparation candidate{
      scope, preparation, correlation, frameAuthorization, intent.sourceIdentity, outputIdentity};
  ASSERT_TRUE(candidate.IsValid());

  // C4-R3 physical flight: a newer scope and a completed output can both be
  // individually valid while the composed picture differs from the frame
  // authorized for that candidate. Pre-quiescence admission must use the full
  // sealed tuple validator, not only the independent authority/owner checks.
  auto divergentComposition = candidate;
  ++divergentComposition.scope.sourceIdentity.sequence;
  divergentComposition.composedVideoSourceIdentity.sequence += 2;
  ASSERT_TRUE(divergentComposition.scope.IsValid());
  ASSERT_TRUE(divergentComposition.frameAuthorization->IsValid());
  EXPECT_FALSE(divergentComposition.IsValid());
  auto sameComposition = divergentComposition;
  sameComposition.composedVideoSourceIdentity =
      sameComposition.frameAuthorization->frameIdentity;
  EXPECT_TRUE(sameComposition.IsValid())
      << "a newer candidate scope may still qualify an exact earlier composed frame";

  const VulkanVideoOutputActivationAuthority authority{intent, candidate};
  EXPECT_TRUE(authority.IsValid());

  auto wrongGuiDomain = candidate;
  wrongGuiDomain.preparation.gui.encoding = GuiCompositeEncoding::SDR_IN_PQ;
  EXPECT_FALSE(wrongGuiDomain.IsValid());
  auto fabricatedDescriptionResource = candidate;
  fabricatedDescriptionResource.preparation.metadata.preparedResourceGeneration = 1;
  EXPECT_FALSE(fabricatedDescriptionResource.IsValid());
  auto wrongTargetDomain = candidate;
  wrongTargetDomain.preparation.target.encoding = OutputEncoding::PQ_BT2020;
  EXPECT_FALSE(wrongTargetDomain.IsValid());
}

TEST(VulkanNativeOutputPolicyTest, UnqualifiedOutputTransitionDoesNotInventPolicy)
{
  using KODI::VIDEO::OutputTransitionCorrelation;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallRuntimeRecipeController(system));
  const auto initial = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);

  const OutputTransitionCorrelation correlation{{46}, 3};
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ApplyVideoOutputTransition(
      system, correlation, nullptr));

  const auto& recipe = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
  EXPECT_EQ(recipe.outputTransitionCorrelation, correlation);
  EXPECT_EQ(recipe.outputPolicy, initial);
}

TEST(VulkanNativeOutputPolicyTest, MismatchedIntentGenerationIsRejectedBeforeRealization)
{
  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  VulkanNativeOutputPolicyAuthority authority;
  const auto pq = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                  KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pq.Succeeded());
  recipe.outputPolicy = pq.snapshot;

  auto resolver = [](VulkanRuntimeBundle& candidate,
                     const VulkanNativeRuntimeSnapshot& snapshot)
                      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    auto output = TEST::GuiOnlyOutputResolver()(candidate, snapshot);
    if (!output)
      return std::nullopt;
    output->intent = *candidate.OutputPolicy()->MakeRealizationIntent();
    --output->intent.policy.generation;
    return output;
  };

  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  const auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot, resolver, TEST::NativeApis());
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::OUTPUT_RESOLUTION_FAILED);
  EXPECT_FALSE(result.bundle);
}

TEST(VulkanNativeOutputPolicyTest, StalePolicyGenerationCannotEnterCandidateRealization)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  CWinSystemWaylandVulkan system;
  const auto pq = system.RequestSystemNeutralOutputPolicy(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pq);
  const auto stale =
      KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(
          system);
  ASSERT_EQ(stale.encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(
      KODI::VIDEO::OutputSurfaceEncoding::SDR, KODI::VIDEO::OutputColorPrimaries::BT709));

  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = stale;
  const auto result = system.BuildCandidate(recipe, {}, nullptr);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
  EXPECT_FALSE(result.outputRealization.Succeeded());
  const auto current =
      KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(
          system);
  EXPECT_EQ(current.encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_EQ(current.outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_NE(current.generation, stale.generation);
}

TEST(VulkanNativeOutputPolicyTest, SdrUnsetIsCarriedOnlyByAnSdrFrame)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CWinSystemWaylandVulkan system;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ShouldIssueSdrUnsetForTest(system, true))
      << "a PQ predecessor frame must leave the unissued reservation for the SDR successor";
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::ShouldIssueSdrUnsetForTest(system, false));
}

TEST(VulkanNativeOutputPolicyTest, UnsentSdrReservationAllowsRetryCommitButIssuedOneBlocksIt)
{
  using KODI::RENDERING::VULKAN::VulkanSdrDescriptionSettlementIdentity;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;
  using KODI::WINDOWING::PresentationSurfaceIdentity;

  const PresentationSurfaceIdentity surface{51};
  const PresentationSurfaceIdentity otherSurface{52};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ShouldDeferSdrRetryCommitForTest(
      false, surface, std::nullopt));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ShouldDeferSdrRetryCommitForTest(
      true, surface, std::nullopt))
      << "an unsent reservation has not changed buffered surface state and must not block retry "
         "or shutdown commits";

  const VulkanSdrDescriptionSettlementIdentity issued{{1}, 2, surface, {3}, 4, 5, 6, 7};
  ASSERT_TRUE(issued.IsValid());
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::ShouldDeferSdrRetryCommitForTest(
      true, surface, issued));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ShouldDeferSdrRetryCommitForTest(
      true, otherSurface, issued))
      << "an issued unset only blocks a commit for its exact surface generation";
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ShouldDeferSdrRetryCommitForTest(
      false, surface, issued));
}

TEST(VulkanNativeOutputPolicyTest, SystemNeutralGuiOnlyPathDoesNotRequireVideoPolicyOwner)
{
  const auto recipe = TEST::GuiOnlyRecipe();
  EXPECT_FALSE(recipe.videoRequest.has_value());
  const auto intent = recipe.outputPolicy.MakeRealizationIntent();
  ASSERT_TRUE(intent);
  EXPECT_EQ(intent->transfer, KODI::VIDEO::OutputColorTransfer::SDR);
  EXPECT_EQ(intent->outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_EQ(intent->policy.authorityIdentity, recipe.outputPolicy.authorityIdentity);
  EXPECT_EQ(intent->policy.generation, recipe.outputPolicy.generation);
}

TEST(VulkanNativeOutputPolicyTest, OutputPrimariesAreCopiedIndependentlyFromTransfer)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto request = authority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                       KODI::VIDEO::OutputColorPrimaries::BT709);
  ASSERT_EQ(request.status, VulkanNativeOutputPolicyRequestStatus::ACCEPTED);
  const auto intent = request.snapshot.MakeRealizationIntent();
  ASSERT_TRUE(intent);
  EXPECT_EQ(intent->transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(intent->outputPrimaries, KODI::VIDEO::OutputColorPrimaries::BT709);

  auto unresolved = *intent;
  unresolved.outputPrimaries.reset();
  EXPECT_TRUE(unresolved.IsValid());
  EXPECT_FALSE(unresolved.outputPrimaries);
}

TEST(VulkanNativeOutputPolicyTest, ChangingOnlyOutputPrimariesAdvancesPolicyGeneration)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto pqBt2020 = authority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_EQ(pqBt2020.status, VulkanNativeOutputPolicyRequestStatus::ACCEPTED);

  const auto pqBt709 = authority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT709);
  ASSERT_EQ(pqBt709.status, VulkanNativeOutputPolicyRequestStatus::ACCEPTED);
  EXPECT_EQ(pqBt709.snapshot.encoding, pqBt2020.snapshot.encoding);
  EXPECT_NE(pqBt709.snapshot.outputPrimaries, pqBt2020.snapshot.outputPrimaries);
  EXPECT_EQ(pqBt709.snapshot.generation, pqBt2020.snapshot.generation + 1);
  EXPECT_FALSE(authority.IsCurrent(pqBt2020.snapshot));
  EXPECT_TRUE(authority.IsCurrent(pqBt709.snapshot));
}

TEST(VulkanNativeOutputPolicyTest, InvalidOutputPrimariesDoNotChangeCurrentGeneration)
{
  VulkanNativeOutputPolicyAuthority authority;
  const auto before = authority.Current();
  const auto result = authority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ,
      static_cast<KODI::VIDEO::OutputColorPrimaries>(-1));
  EXPECT_EQ(result.status, VulkanNativeOutputPolicyRequestStatus::UNSUPPORTED_POLICY);
  EXPECT_EQ(authority.Current(), before);
}

TEST(VulkanNativeOutputPolicyTest, InvalidPolicySnapshotIsRejectedBeforeRuntimeConstruction)
{
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy.generation = 0;
  TEST::NativeGraphState state;
  const auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

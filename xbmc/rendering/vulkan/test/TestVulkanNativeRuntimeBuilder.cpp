#include "../VulkanNativeRuntimeBuilder.h"
#include "VulkanNativeGraphTestFixture.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
bool SubmitEmptyGuiFrame(VulkanRuntimeBundle& bundle)
{
  auto& frame = bundle.GuiGraph()->Frame();
  return frame.BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
         frame.EndFrame() == VulkanGuiFrameStatus::SUCCESS;
}

bool AdvanceToPendingPresentation(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state,
                                 unsigned int expectedPresentCount)
{
  for (unsigned int i = 0; i < 32 && state.presents == expectedPresentCount; ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    bundle.ProgressNativeFrameWork();
    static_cast<void>(bundle.PresentCompletedNativeFrame());
  }
  return state.presents == expectedPresentCount + 1 &&
         bundle.PresentationGraph()->Coordinator().IsPending();
}

bool DrainBundle(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state)
{
  for (unsigned int i = 0; i < 64 && !bundle.IsQuiescent(); ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(bundle.ProgressQuiesce());
  }
  return bundle.IsQuiescent();
}

VulkanRuntimeFrameInput GuiOnlyFrameInput()
{
  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  return input;
}

VulkanRuntimeFrameInput GuiOnlyFrameInput(const VulkanRuntimeBundle& bundle)
{
  auto input = GuiOnlyFrameInput();
  input.outputTransform = TEST::OutputContract(bundle.CompositionGraph()->ExecutionContext());
  input.outputTransformGeneration =
      input.outputTransform.generations.renderTargetAdapterGeneration;
  input.realizationGeneration = bundle.SwapchainGeneration();
  return input;
}

bool CompleteGuiAndStartComposition(VulkanRuntimeBundle& bundle,
                                    TEST::NativeGraphState& state)
{
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto polled = bundle.GuiGraph()->Frame().Poll();
  if (polled != VulkanGuiConsumerStatus::RECORDED)
    return false;
  return bundle.FrameCoordinator()->Advance(GuiOnlyFrameInput(bundle)) ==
         VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

bool CompleteCompositionAndAdvance(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state)
{
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  return bundle.FrameCoordinator()->Reconcile() ==
         VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

VulkanSdrWaylandPresentationReceipt PresentCurrentOutput(VulkanRuntimeBundle& bundle)
{
  const auto& native = bundle.WaylandTarget()->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &bundle.OutputGraph()->Publication();
  request.targetIdentity = TEST::PresentationIdentity(native.surface, native.drawable);
  request.targetGeneration = {native.presentationGeneration};
  request.geometry = bundle.WaylandTarget()->Geometry();
  request.surfaceIdentity = native.surface;
  request.drawableGeneration = native.drawable;
  request.realization = bundle.WaylandTarget()->Realization();
  request.executionContext = bundle.CompositionGraph()->ExecutionContext();
  request.realizationGeneration = native.swapchainGeneration;
  request.semaphoreIndex = 0;
  return bundle.PresentationGraph()->Coordinator().Present(request);
}
} // namespace

TEST(VulkanNativeRuntimeBuilderTest, RejectsMissingAdmissionDisplayBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

TEST(VulkanNativeRuntimeBuilderTest, RejectsMissingSurfaceBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.display = reinterpret_cast<wl_display*>(0x1);
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

TEST(VulkanNativeRuntimeBuilderTest, RecipeTransactionRejectsInvalidSnapshotBeforeResolution)
{
  VulkanNativeRuntimeRecipe recipe;
  VulkanNativeRuntimeSnapshot snapshot;
  bool resolverCalled = false;
  const auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot,
      [&resolverCalled](VulkanRuntimeBundle&, const VulkanNativeRuntimeSnapshot&)
          -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
        resolverCalled = true;
        return std::nullopt;
      });

  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
  EXPECT_FALSE(resolverCalled);
}

TEST(VulkanNativeRuntimeBuilderTest, BuildCompleteGuiOnlyNativeBundle)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS)
      << "wayland status=" << static_cast<int>(result.waylandTargetStatus);
  ASSERT_NE(result.bundle, nullptr);
  EXPECT_EQ(result.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_TRUE(result.bundle->HasNativeGraph());
  ASSERT_NE(result.bundle->GuiGraph(), nullptr);
  ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
  ASSERT_NE(result.bundle->OutputGraph(), nullptr);
  EXPECT_EQ(result.bundle->PresentationGraph(), nullptr);
  ASSERT_NE(result.bundle->WaylandTarget(), nullptr);
  EXPECT_EQ(state.swapchainCreates, 0U);
  EXPECT_TRUE(result.bundle->IsPreparedForActivation());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  EXPECT_EQ(result.bundle->State(), VulkanRuntimeState::READY);
  ASSERT_NE(result.bundle->PresentationGraph(), nullptr);
  EXPECT_TRUE(result.bundle->WaylandTarget()->Target().Identity().IsValid());
  ASSERT_NE(result.bundle->WaylandTarget()->Target().Swapchain(), nullptr);
  EXPECT_TRUE(result.bundle->WaylandTarget()->Target().Swapchain()->IsValid());
  EXPECT_NE(result.bundle->SwapchainGeneration(), 0u);
  EXPECT_EQ(state.instanceCreates, 1u);
  EXPECT_EQ(state.deviceCreates, 1u);
  EXPECT_EQ(state.surfaceCreates, 1u);
  EXPECT_EQ(state.swapchainCreates, 1u);
  EXPECT_EQ(state.acquisitions, 0u);
  EXPECT_EQ(state.presents, 0u);
}

TEST(VulkanNativeRuntimeBuilderTest, RecipeCorrelationIsPublishedOnTheExactCandidate)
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

TEST(VulkanNativeRuntimeBuilderTest, CompositionAndGuiGraphsAcceptProductionExtents)
{
  constexpr VkExtent2D extents[]{{2259, 1271}, {3840, 2160}, {3840, 2161}};
  for (uint64_t i = 0; i < std::size(extents); ++i)
  {
    SCOPED_TRACE(testing::Message() << extents[i].width << "x" << extents[i].height);
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state, i + 1, std::nullopt, extents[i]);
    ASSERT_TRUE(result.Succeeded()) << "builder status=" << static_cast<int>(result.status);
    ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
    const auto preparation = result.bundle->CompositionGraph()->ObserveTargetPreparation();
    ASSERT_TRUE(preparation);
    EXPECT_EQ(preparation->extent.width, extents[i].width);
    EXPECT_EQ(preparation->extent.height, extents[i].height);
    EXPECT_TRUE(preparation->view.IsStructurallyValid());
    EXPECT_FALSE(preparation->view.IsValid());
    EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_UNDEFINED);
    EXPECT_EQ(preparation->producedLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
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

TEST(VulkanNativeRuntimeBuilderTest,
     CompositionTargetPreparationIsCpuOnlyAndFreshTargetRetiresWithoutSubmission)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS);
  ASSERT_NE(result.bundle, nullptr);
  ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
  const auto preparation = result.bundle->CompositionGraph()->ObserveTargetPreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(preparation->producedLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_TRUE(preparation->view.IsStructurallyValid());
  EXPECT_FALSE(preparation->view.IsValid());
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

TEST(VulkanNativeRuntimeBuilderTest,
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

TEST(VulkanNativeRuntimeBuilderTest,
     WaylandOutputResolverUsesAuthoritySequenceWithDeferredPresentationSuccessor)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  constexpr VkExtent2D extent2{2259, 1271};
  constexpr VkExtent2D extent3{3840, 2161};
  auto runtime2 = TEST::BuildGuiOnlyRuntime(state, 2, recipe, extent2);
  ASSERT_TRUE(runtime2.Succeeded());

  CWinSystemWaylandVulkan system;
  const auto identity1 = TEST::PresentationIdentity({1}, {1});
  const auto identity2 = TEST::PresentationIdentity({1}, {2});
  const auto identity3 = TEST::PresentationIdentity({1}, {3});
  auto& presentationAuthority = system.GetPresentationTargetAuthority();
  ASSERT_EQ(presentationAuthority.PublishSemanticTarget(identity1),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(presentationAuthority.PublishSemanticTarget(identity2),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto beforeThird = presentationAuthority.Snapshot();
  ASSERT_TRUE(beforeThird.active);
  ASSERT_TRUE(beforeThird.retiring);
  ASSERT_EQ(beforeThird.active->identity, identity2);
  ASSERT_EQ(beforeThird.retiring->identity, identity1);
  ASSERT_EQ(presentationAuthority.PublishSemanticTarget(identity3),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);
  const auto deferred = presentationAuthority.Snapshot();
  ASSERT_TRUE(deferred.preparing);
  ASSERT_TRUE(deferred.active);
  ASSERT_TRUE(deferred.retiring);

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

  auto& outputAuthority = system.GetVideoOutputPreparationAuthority();
  ASSERT_EQ(outputAuthority.PublishSurface(
                {1, OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR, 8,
                 OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED})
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
                .PublishGui({1, OutputPreparationAvailability::AVAILABLE,
                             GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL,
                             OutputPreparationSupport::UNSUPPORTED, 0})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto snapshot2 = TEST::GuiOnlySnapshot(recipe, 2);
  snapshot2.guiExtent = extent2;
  const WaylandNativeSurfaceSnapshot native2{snapshot2.display, snapshot2.surface,
                                             snapshot2.surfaceIdentity, snapshot2.geometry,
                                             std::nullopt, 0};
  const auto output2 = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
      system, *runtime2.bundle, native2);
  ASSERT_TRUE(output2) << "initial runtime output resolver failed";

  // Reproduce the exact former production input: same logical publication generation, changed
  // extent and execution context. The collector must continue to reject it as STALE.
  const auto preparation2 = runtime2.bundle->CompositionGraph()->ObserveTargetPreparation();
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

  ASSERT_TRUE(runtime2.bundle->BeginQuiesce());
  ASSERT_TRUE(runtime2.bundle->IsQuiescent());
  ASSERT_TRUE(runtime2.bundle->BeginRetire());
  ASSERT_TRUE(runtime2.bundle->FinishRetire());
  runtime2.bundle.reset();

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
  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
  const auto runtime3 = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot3, resolver, TEST::NativeApis());
  ASSERT_TRUE(runtime3.Succeeded())
      << "generation-3 builder status=" << static_cast<int>(runtime3.status);
  ASSERT_TRUE(resolvedOutput);
  EXPECT_EQ(runtime3.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_EQ(resolvedOutput->presentationGeneration, deferred.preparing->generation.value);
  EXPECT_EQ(resolvedOutput->contract.inputExtent.width, extent3.width);
  EXPECT_EQ(resolvedOutput->contract.inputExtent.height, extent3.height);

  const auto targetStateAfterResolve = presentationAuthority.Snapshot();
  ASSERT_TRUE(targetStateAfterResolve.preparing);
  ASSERT_TRUE(targetStateAfterResolve.active);
  ASSERT_TRUE(targetStateAfterResolve.retiring);
  EXPECT_EQ(targetStateAfterResolve.preparing->generation, deferred.preparing->generation);
  EXPECT_EQ(targetStateAfterResolve.active->generation, deferred.active->generation);
  EXPECT_EQ(targetStateAfterResolve.retiring->generation, deferred.retiring->generation);

  ASSERT_TRUE(runtime3.bundle->CommitPresentation(nullptr).Succeeded());
  EXPECT_EQ(runtime3.bundle->State(), VulkanRuntimeState::READY);

  ASSERT_TRUE(runtime3.bundle->BeginQuiesce());
  ASSERT_TRUE(runtime3.bundle->IsQuiescent());
  ASSERT_TRUE(runtime3.bundle->BeginRetire());
  ASSERT_TRUE(runtime3.bundle->FinishRetire());
}

TEST(VulkanNativeRuntimeBuilderTest,
     DeferredPresentationSuccessorRemainsUsableAfterOldRuntimeDrains)
{
  using namespace KODI::VIDEO;
  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  constexpr VkExtent2D originalExtent{2259, 1271};
  auto oldRuntime = TEST::BuildGuiOnlyRuntime(state, 2, recipe, originalExtent);
  ASSERT_TRUE(oldRuntime.Succeeded());
  ASSERT_TRUE(oldRuntime.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(oldRuntime.bundle->Activate());

  PresentationTargetAuthority authority;
  const auto identity1 = TEST::PresentationIdentity({1}, {1});
  const auto identity2 = TEST::PresentationIdentity({1}, {2});
  const auto identity3 = TEST::PresentationIdentity({1}, {3});
  ASSERT_EQ(authority.PublishSemanticTarget(identity1),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(authority.PublishSemanticTarget(identity2),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto stateBeforeThird = authority.Snapshot();
  ASSERT_TRUE(stateBeforeThird.active);
  ASSERT_TRUE(stateBeforeThird.retiring);
  ASSERT_EQ(stateBeforeThird.active->identity, identity2);
  ASSERT_EQ(stateBeforeThird.retiring->identity, identity1);
  EXPECT_EQ(authority.PublishSemanticTarget(identity3),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);
  const auto deferred = authority.Snapshot();
  ASSERT_TRUE(deferred.preparing);
  ASSERT_TRUE(deferred.active);
  ASSERT_TRUE(deferred.retiring);
  EXPECT_EQ(deferred.preparing->identity, identity3);
  const auto successorGeneration = deferred.preparing->generation;
  const auto retiringGeneration = deferred.retiring->generation;

  KODI::VIDEO::VideoOutputPreparationAuthority outputPreparationAuthority;
  const auto makeSystemNeutralTarget = [](uint32_t width, uint32_t height,
                                          uint64_t executionGeneration)
  {
    return KODI::VIDEO::VideoRenderTargetPreparationPublication{
        0,
        KODI::VIDEO::OutputPreparationAvailability::AVAILABLE,
        {},
        ::RenderFrameHandle::ReservedPresentation(),
        7,
        executionGeneration,
        KODI::VIDEO::OutputEncoding::SDR_BT709,
        KODI::VIDEO::OutputColorRange::FULL,
        width,
        height,
        KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
        KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED,
        true};
  };
  auto gen2Facts = makeSystemNeutralTarget(originalExtent.width, originalExtent.height, 101);
  const auto gen2Publication = outputPreparationAuthority.PublishNextRenderTarget(gen2Facts);
  ASSERT_EQ(gen2Publication.status,
            KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(gen2Publication.publicationGeneration, 1U);
  auto gen3Facts = makeSystemNeutralTarget(3840, 2161, 202);
  gen3Facts.publicationGeneration = gen2Publication.publicationGeneration;
  EXPECT_EQ(outputPreparationAuthority.PublishRenderTarget(gen3Facts).status,
            KODI::VIDEO::OutputPreparationPublicationStatus::STALE)
      << "the former fixed publicationGeneration=1 behavior must remain rejected";

  // The old runtime has accepted GUI work. Quiescence drains that work before
  // its native bundle/Wayland surface is destroyed.
  state.autoComplete = false;
  ASSERT_TRUE(SubmitEmptyGuiFrame(*oldRuntime.bundle));
  ASSERT_TRUE(oldRuntime.bundle->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*oldRuntime.bundle, state));
  ASSERT_TRUE(oldRuntime.bundle->BeginRetire());
  ASSERT_TRUE(oldRuntime.bundle->FinishRetire());
  oldRuntime.bundle.reset();
  ASSERT_EQ(state.surfaceDestroys, 1u);
  EXPECT_EQ(state.draw.imageCreate, state.draw.imageDestroy);
  EXPECT_EQ(state.draw.viewCreate, state.draw.viewDestroy);
  EXPECT_EQ(state.draw.memoryAllocate, state.draw.memoryFree);
  EXPECT_EQ(state.draw.pipelineCreate, state.draw.pipelineDestroy);
  EXPECT_EQ(state.instanceCreates, 1u);
  EXPECT_EQ(state.deviceCreates, 1u);
  // A replacement VkDevice owns fresh timeline semaphores starting at zero;
  // the shared fake native API state must model that new execution domain.
  state.completedValue = 0;
  state.lastTimelineSignalValue = 0;

  constexpr VkExtent2D freshExtent{3840, 2161};
  state.autoComplete = true;
  state.surfaceExtent = freshExtent;
  state.draw.maxImageExtent = {freshExtent.width, freshExtent.height, 1};
  auto snapshot = TEST::GuiOnlySnapshot(recipe, 3);
  snapshot.geometry = {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                       KODI::WINDOWING::PresentationGeneration{3},
                       KODI::WINDOWING::PresentationDrawableGeneration{3}};
  snapshot.guiExtent = freshExtent;
  bool resolverSawDeferredSuccessor = false;
  KODI::VIDEO::OutputPreparationPublicationResult gen3Publication;
  auto resolver = [&authority, &outputPreparationAuthority, &gen3Facts,
                   &resolverSawDeferredSuccessor, &gen3Publication](
                      VulkanRuntimeBundle& candidate,
                      const VulkanNativeRuntimeSnapshot& fresh)
      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    const auto targets = authority.Snapshot();
    if (!targets.preparing || !targets.active || !targets.retiring ||
        fresh.drawableGeneration.value != 3 || fresh.guiExtent.width != 3840 ||
        fresh.guiExtent.height != 2161)
      return std::nullopt;
    resolverSawDeferredSuccessor = true;
    gen3Publication = outputPreparationAuthority.PublishNextRenderTarget(gen3Facts);
    if (gen3Publication.status !=
        KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED)
      return std::nullopt;
    auto contract = TEST::OutputContract(candidate.CompositionGraph()->ExecutionContext());
    contract.inputExtent = fresh.guiExtent;
    contract.outputWidth = fresh.guiExtent.width;
    contract.outputHeight = fresh.guiExtent.height;
    VulkanRuntimeBundle::OutputRealizationInput output;
    output.contract = contract;
    output.presentationGeneration = targets.preparing->generation.value;
    output.presentationTargetIdentity = targets.preparing->identity;
    output.outputPipelineApi = TEST::PipelineApi();
    output.outputImageApi = TEST::ImageApi();
    output.outputOffscreenApi = TEST::OffscreenApi();
    return output;
  };
  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
  auto replacement = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot, resolver, TEST::NativeApis());
  EXPECT_TRUE(resolverSawDeferredSuccessor)
      << "resolver was not reached; builder status=" << static_cast<int>(replacement.status);
  EXPECT_EQ(gen3Publication.status, KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(gen3Publication.publicationGeneration, gen2Publication.publicationGeneration + 1);
  ASSERT_TRUE(replacement.Succeeded())
      << "builder status=" << static_cast<int>(replacement.status);
  ASSERT_NE(replacement.bundle, nullptr);
  ASSERT_TRUE(replacement.bundle->CommitPresentation(nullptr).Succeeded());
  EXPECT_EQ(replacement.bundle->State(), VulkanRuntimeState::READY);
  EXPECT_EQ(replacement.bundle->WaylandTarget()->Geometry(), snapshot.geometry);
  EXPECT_EQ(replacement.bundle->WaylandTarget()->Target().Identity().drawable,
            snapshot.drawableGeneration);
  EXPECT_EQ(replacement.bundle->WaylandTarget()->Target().Identity().presentationGeneration,
            successorGeneration.value);
  EXPECT_EQ(replacement.bundle->WaylandTarget()->Target().Swapchain()->Extent().width,
            freshExtent.width);
  EXPECT_EQ(replacement.bundle->WaylandTarget()->Target().Swapchain()->Extent().height,
            freshExtent.height);
  EXPECT_EQ(state.surfaceCreates, 2u);
  // The current production factory rebuilds the runtime foundation per
  // generation; the next graph therefore receives a fresh device execution
  // domain after the old runtime-scoped owners have been destroyed.
  EXPECT_EQ(state.instanceCreates, 2u);
  EXPECT_EQ(state.deviceCreates, 2u);

  // Output preparation for the successor is independent of the presentation retirement slot.
  const auto stillDeferred = authority.Snapshot();
  ASSERT_TRUE(stillDeferred.preparing);
  ASSERT_TRUE(stillDeferred.active);
  ASSERT_TRUE(stillDeferred.retiring);
  EXPECT_EQ(stillDeferred.preparing->generation, successorGeneration);
  EXPECT_EQ(stillDeferred.active->identity, identity2);
  EXPECT_EQ(stillDeferred.retiring->identity, identity1);

  PresentationTargetRetirementEvidence retirement;
  retirement.generation = retiringGeneration;
  retirement.identity = identity1;
  retirement.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
  retirement.guiReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
  retirement.realization = PresentationTargetRetirementEvidenceState::COMPLETE;
  retirement.output = PresentationTargetRetirementEvidenceState::COMPLETE;
  ASSERT_EQ(authority.CompleteRetirement(retirement),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto afterRetirement = authority.Snapshot();
  ASSERT_TRUE(afterRetirement.preparing);
  ASSERT_TRUE(afterRetirement.active);
  EXPECT_FALSE(afterRetirement.retiring);
  EXPECT_EQ(afterRetirement.preparing->generation, successorGeneration);
  EXPECT_EQ(afterRetirement.preparing->identity, identity3);
  EXPECT_EQ(afterRetirement.active->identity, identity2);

  ASSERT_EQ(authority.ActivateSuccessor(
                {successorGeneration, identity3, PresentationTargetReadiness::READY,
                 PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
                stateBeforeThird.active->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto afterActivation = authority.Snapshot();
  ASSERT_TRUE(afterActivation.active);
  ASSERT_TRUE(afterActivation.retiring);
  EXPECT_EQ(afterActivation.active->generation, successorGeneration);
  EXPECT_EQ(afterActivation.retiring->identity, identity2);

  ASSERT_TRUE(replacement.bundle->Activate());
  auto& replacementFrame = replacement.bundle->GuiGraph()->Frame();
  ASSERT_EQ(replacementFrame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_FALSE(state.draw.attachmentLoadOps.empty());
  EXPECT_EQ(state.draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_CLEAR);
  ASSERT_EQ(replacementFrame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(replacementFrame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto completedLease = replacementFrame.TakeCompletedLease();
  ASSERT_TRUE(completedLease);
  ASSERT_EQ(replacement.bundle->GuiGraph()->Targets().ReleaseUnconsumed(*completedLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  completedLease.reset();
  ASSERT_EQ(replacementFrame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_GE(state.draw.attachmentLoadOps.size(), 2u);
  EXPECT_EQ(state.draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_LOAD);
  ASSERT_EQ(replacementFrame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(replacementFrame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto secondCompletedLease = replacementFrame.TakeCompletedLease();
  ASSERT_TRUE(secondCompletedLease);
  ASSERT_EQ(replacement.bundle->GuiGraph()->Targets().ReleaseUnconsumed(*secondCompletedLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  secondCompletedLease.reset();

  const auto identity4 = TEST::PresentationIdentity({1}, {4});
  EXPECT_EQ(authority.PublishSemanticTarget(identity4),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);
  auto deferredFourth = authority.Snapshot();
  ASSERT_TRUE(deferredFourth.preparing);
  ASSERT_TRUE(deferredFourth.active);
  ASSERT_TRUE(deferredFourth.retiring);
  const auto fourthGeneration = deferredFourth.preparing->generation;
  const auto secondRetiringGeneration = deferredFourth.retiring->generation;
  EXPECT_EQ(deferredFourth.preparing->identity, identity4);

  ASSERT_TRUE(replacement.bundle->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*replacement.bundle, state));
  ASSERT_TRUE(replacement.bundle->BeginRetire());
  ASSERT_TRUE(replacement.bundle->FinishRetire());
  replacement.bundle.reset();
  ASSERT_EQ(state.surfaceDestroys, 2u);
  EXPECT_EQ(state.draw.imageCreate, state.draw.imageDestroy);
  EXPECT_EQ(state.draw.viewCreate, state.draw.viewDestroy);
  EXPECT_EQ(state.draw.memoryAllocate, state.draw.memoryFree);
  EXPECT_EQ(state.draw.pipelineCreate, state.draw.pipelineDestroy);
  PresentationTargetRetirementEvidence secondRetirement;
  secondRetirement.generation = secondRetiringGeneration;
  secondRetirement.identity = identity2;
  secondRetirement.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
  secondRetirement.guiReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
  secondRetirement.realization = PresentationTargetRetirementEvidenceState::COMPLETE;
  secondRetirement.output = PresentationTargetRetirementEvidenceState::COMPLETE;
  ASSERT_EQ(authority.CompleteRetirement(secondRetirement),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto afterSecondRetirement = authority.Snapshot();
  ASSERT_TRUE(afterSecondRetirement.preparing);
  ASSERT_TRUE(afterSecondRetirement.active);
  EXPECT_FALSE(afterSecondRetirement.retiring);
  EXPECT_EQ(afterSecondRetirement.preparing->generation, fourthGeneration);
  EXPECT_EQ(afterSecondRetirement.preparing->identity, identity4);

  state.completedValue = 0;
  state.lastTimelineSignalValue = 0;
  constexpr VkExtent2D nextExtent{3840, 2161};
  auto nextSnapshot = TEST::GuiOnlySnapshot(recipe, 4);
  nextSnapshot.geometry = {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                           KODI::WINDOWING::PresentationGeneration{4},
                           KODI::WINDOWING::PresentationDrawableGeneration{4}};
  nextSnapshot.guiExtent = nextExtent;
  auto gen4Facts = makeSystemNeutralTarget(3840, 2161, 404);
  KODI::VIDEO::OutputPreparationPublicationResult gen4Publication;
  bool secondResolverSawDeferredSuccessor = false;
  auto secondResolver = [&authority, &outputPreparationAuthority, &gen4Facts,
                         &gen4Publication, &secondResolverSawDeferredSuccessor](
                            VulkanRuntimeBundle& candidate,
                            const VulkanNativeRuntimeSnapshot& fresh)
      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    const auto targets = authority.Snapshot();
    if (!targets.preparing || !targets.active || targets.retiring ||
        fresh.drawableGeneration.value != 4 || fresh.guiExtent.width != 3840 ||
        fresh.guiExtent.height != 2161)
      return std::nullopt;
    secondResolverSawDeferredSuccessor = true;
    gen4Publication = outputPreparationAuthority.PublishNextRenderTarget(gen4Facts);
    if (gen4Publication.status !=
        KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED)
      return std::nullopt;
    auto contract = TEST::OutputContract(candidate.CompositionGraph()->ExecutionContext());
    contract.inputExtent = fresh.guiExtent;
    contract.outputWidth = fresh.guiExtent.width;
    contract.outputHeight = fresh.guiExtent.height;
    VulkanRuntimeBundle::OutputRealizationInput output;
    output.contract = contract;
    output.presentationGeneration = targets.preparing->generation.value;
    output.presentationTargetIdentity = targets.preparing->identity;
    output.outputPipelineApi = TEST::PipelineApi();
    output.outputImageApi = TEST::ImageApi();
    output.outputOffscreenApi = TEST::OffscreenApi();
    return output;
  };
  const auto secondReplacement = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, nextSnapshot, secondResolver, TEST::NativeApis());
  EXPECT_TRUE(secondResolverSawDeferredSuccessor);
  EXPECT_EQ(gen4Publication.status, KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(gen4Publication.publicationGeneration, 3U);
  ASSERT_TRUE(secondReplacement.Succeeded())
      << "builder status=" << static_cast<int>(secondReplacement.status);
  ASSERT_NE(secondReplacement.bundle, nullptr);
  ASSERT_TRUE(secondReplacement.bundle->CommitPresentation(nullptr).Succeeded());
  EXPECT_EQ(secondReplacement.bundle->WaylandTarget()->Geometry(), nextSnapshot.geometry);
  EXPECT_EQ(secondReplacement.bundle->WaylandTarget()->Target().Identity().presentationGeneration,
            fourthGeneration.value);
  EXPECT_EQ(state.surfaceCreates, 3u);
  EXPECT_EQ(state.instanceCreates, 3u);
  EXPECT_EQ(state.deviceCreates, 3u);
  ASSERT_EQ(authority.ActivateSuccessor(
                {fourthGeneration, identity4, PresentationTargetReadiness::READY,
                 PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
                afterSecondRetirement.active->generation),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_TRUE(secondReplacement.bundle->Activate());
  auto& fourthFrame = secondReplacement.bundle->GuiGraph()->Frame();
  ASSERT_EQ(fourthFrame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state.draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_CLEAR);
  ASSERT_EQ(fourthFrame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(fourthFrame.Poll(), VulkanGuiConsumerStatus::RECORDED);
}

TEST(VulkanNativeRuntimeBuilderTest, AcceptedGuiCompletesAndDrainsAfterQuiesceBegins)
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
  EXPECT_GT(state.acquisitions, 0u);
  EXPECT_GT(state.presents, 0u);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
}

TEST(VulkanNativeRuntimeBuilderTest, DrainWithoutAcceptedWorkDoesNotCreateWork)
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

TEST(VulkanNativeRuntimeBuilderTest, NormalProgressReportsOnlyFreshPresentationSubmission)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  VulkanRuntimeBundle::VulkanNativeFrameProgressResult submitted;
  for (unsigned int i = 0; i < 32 && state.presents == 0; ++i)
  {
    result.bundle->ProgressNativeFrameWork();
    submitted = result.bundle->PresentCompletedNativeFrame();
  }
  EXPECT_EQ(submitted.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.presents, 1u);

  result.bundle->ProgressNativeFrameWork();
  const auto pending = result.bundle->PresentCompletedNativeFrame();
  EXPECT_EQ(pending.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.presents, 1u);
}

TEST(VulkanNativeRuntimeBuilderTest, WorkProgressionNeverAttemptsFreshPresentation)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  ASSERT_TRUE(SubmitEmptyGuiFrame(*result.bundle));

  result.bundle->ProgressNativeFrameWork();
  EXPECT_EQ(state.presents, 0u);
}

TEST(VulkanNativeRuntimeBuilderTest, PresentationOnlyProgressionDoesNotAdvanceAcceptedWork)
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
}

TEST(VulkanNativeRuntimeBuilderTest, NormalProgressReportsNoneWhenAcquireHasNoImage)
{
  TEST::NativeGraphState state;
  state.acquireResult = VK_NOT_READY;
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
  EXPECT_GT(state.acquisitions, 0u);
  EXPECT_EQ(progress.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.presents, 0u);
}

TEST(VulkanNativeRuntimeBuilderTest, NormalProgressTreatsSuboptimalPresentationAsSubmitted)
{
  TEST::NativeGraphState state;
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
}

TEST(VulkanNativeRuntimeBuilderTest, NormalProgressReportsFailureForHardPresentationError)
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

TEST(VulkanNativeRuntimeBuilderTest, PresentationInFlightRemainsOwnedUntilDrainReconcilesIt)
{
  TEST::NativeGraphState state;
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

TEST(VulkanNativeRuntimeBuilderTest, DrainReleasesPresentedOutputForRetainedComposition)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  state.autoComplete = false;
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.Activate());

  // Produce output A through the real GUI/composition/output executors, while
  // delaying the separate Wayland presentation submission until composition B
  // is accepted and retained behind the one-slot output pool.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(CompleteGuiAndStartComposition(bundle, state));
  ASSERT_TRUE(CompleteCompositionAndAdvance(bundle, state));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  ASSERT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 1u);
  EXPECT_EQ(state.outputDrawCalls, 1u);

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(CompleteGuiAndStartComposition(bundle, state));
  ASSERT_TRUE(CompleteCompositionAndAdvance(bundle, state));
  ASSERT_TRUE(bundle.FrameCoordinator()->HasRetainedComposition());
  EXPECT_EQ(bundle.FrameCoordinator()->State(),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.outputDrawCalls, 1u);

  const auto presentation = PresentCurrentOutput(bundle);
  EXPECT_EQ(presentation.result, VulkanSdrWaylandPresentationResult::PRESENTED);
  ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_TRUE(bundle.FrameCoordinator()->HasRetainedComposition());
  EXPECT_EQ(state.outputDrawCalls, 1u);

  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasRetainedComposition());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.outputDrawCalls, 2u);
  EXPECT_EQ(state.presents, 2u);
}

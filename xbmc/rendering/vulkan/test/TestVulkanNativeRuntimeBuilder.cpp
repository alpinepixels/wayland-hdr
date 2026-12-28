#include "VulkanNativeRuntimeTestSupport.h"

namespace
{
KODI::VIDEO::VideoPresentationWorkTicket MakeBuilderWorkTicket(
    KODI::RENDERING::VULKAN::VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& source,
    int slot,
    uint64_t slotGeneration,
    uint64_t ticketValue)
{
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, ticketValue};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{slot, slotGeneration};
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
  if (const auto policy = bundle.OutputPolicy())
  {
    ticket.outputPolicyAuthorityIdentity = policy->authorityIdentity;
    ticket.outputPolicyGeneration = policy->generation;
  }
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  return ticket;
}
} // namespace

TEST_F(VulkanNativeRuntimeBuilderTest, RejectsMissingAdmissionDisplayBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

TEST_F(VulkanNativeRuntimeBuilderTest, RejectsMissingSurfaceBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.display = reinterpret_cast<wl_display*>(0x1);
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ScopedNativeGraphStateBindingRestoresNestedAndEarlyExitBindings)
{
  TEST::NativeGraphState outerState;
  TEST::NativeGraphState nestedState;
  ASSERT_EQ(TEST::g_nativeGraphState, nullptr);
  ASSERT_EQ(TEST::g_state, nullptr);

  const auto createFakeInstance = [](TEST::NativeGraphState& expectedState,
                                     unsigned int expectedCreates)
  {
    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance instance{};
    EXPECT_EQ(TEST::CreateInstance(&createInfo, nullptr, &instance), VK_SUCCESS);
    EXPECT_NE(instance, VK_NULL_HANDLE);
    EXPECT_EQ(expectedState.instanceCreates, expectedCreates);
  };

  {
    TEST::ScopedNativeGraphStateBinding outerBinding{outerState};
    EXPECT_EQ(TEST::g_nativeGraphState, &outerState);
    EXPECT_EQ(TEST::g_state, &outerState.draw);
    createFakeInstance(outerState, 1U);

    {
      TEST::ScopedNativeGraphStateBinding nestedBinding{nestedState};
      EXPECT_EQ(TEST::g_nativeGraphState, &nestedState);
      EXPECT_EQ(TEST::g_state, &nestedState.draw);
      createFakeInstance(nestedState, 1U);
    }

    EXPECT_EQ(TEST::g_nativeGraphState, &outerState);
    EXPECT_EQ(TEST::g_state, &outerState.draw);
    createFakeInstance(outerState, 2U);

    const auto earlyExit = [&nestedState]
    {
      TEST::ScopedNativeGraphStateBinding earlyBinding{nestedState};
      EXPECT_EQ(TEST::g_nativeGraphState, &nestedState);
      EXPECT_EQ(TEST::g_state, &nestedState.draw);
      return;
    };
    earlyExit();
    EXPECT_EQ(TEST::g_nativeGraphState, &outerState);
    EXPECT_EQ(TEST::g_state, &outerState.draw);
  }

  EXPECT_EQ(TEST::g_nativeGraphState, nullptr);
  EXPECT_EQ(TEST::g_state, nullptr);
  {
    TEST::ScopedNativeGraphStateBinding repeatedBinding{nestedState};
    EXPECT_EQ(TEST::g_nativeGraphState, &nestedState);
  }
  EXPECT_EQ(TEST::g_nativeGraphState, nullptr);
  EXPECT_EQ(TEST::g_state, nullptr);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       NativeGraphCallbacksResolveExactResourceOwnerAcrossBindings)
{
  TEST::NativeGraphState first;
  TEST::NativeGraphState second;
  VkDevice firstDevice{};
  VkDevice secondDevice{};
  VkInstance firstInstance{};
  VkInstance secondInstance{};
  VkPipeline firstPipeline{};
  VkPipeline secondPipeline{};
  VkPipelineLayout firstLayout{};
  VkPipelineLayout secondLayout{};
  VkImage firstImage{};
  VkImage secondImage{};
  VkDeviceMemory firstMemory{};
  VkDeviceMemory secondMemory{};
  VkImageView firstView{};
  VkImageView secondView{};
  VkSurfaceKHR firstSurface{};
  VkSurfaceKHR secondSurface{};
  VkSwapchainKHR firstSwapchain{};
  VkSwapchainKHR secondSwapchain{};
  VkDeviceCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;

  {
    TEST::ScopedNativeGraphStateBinding binding{first};
    ASSERT_EQ(TEST::CreateInstance(nullptr, nullptr, &firstInstance), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateDevice(VK_NULL_HANDLE, &createInfo, nullptr, &firstDevice), VK_SUCCESS);
    ASSERT_EQ(TEST::PipelineCreate(firstDevice, VK_NULL_HANDLE, 0, nullptr, nullptr,
                                   &firstPipeline),
              VK_SUCCESS);
    ASSERT_EQ(TEST::LayoutCreate(firstDevice, nullptr, nullptr, &firstLayout), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateImage(firstDevice, nullptr, nullptr, &firstImage), VK_SUCCESS);
    ASSERT_EQ(TEST::AllocateMemory(firstDevice, nullptr, nullptr, &firstMemory), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateView(firstDevice, nullptr, nullptr, &firstView), VK_SUCCESS);
    VkWaylandSurfaceCreateInfoKHR surfaceInfo{};
    ASSERT_EQ(TEST::CreateWaylandSurface(VK_NULL_HANDLE, &surfaceInfo, nullptr, &firstSurface),
              VK_SUCCESS);
    VkSwapchainCreateInfoKHR swapchainInfo{};
    ASSERT_EQ(TEST::CreateSwapchain(firstDevice, &swapchainInfo, nullptr, &firstSwapchain),
              VK_SUCCESS);
  }
  {
    TEST::ScopedNativeGraphStateBinding binding{second};
    ASSERT_EQ(TEST::CreateInstance(nullptr, nullptr, &secondInstance), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateDevice(VK_NULL_HANDLE, &createInfo, nullptr, &secondDevice), VK_SUCCESS);
    ASSERT_EQ(TEST::PipelineCreate(secondDevice, VK_NULL_HANDLE, 0, nullptr, nullptr,
                                   &secondPipeline),
              VK_SUCCESS);
    ASSERT_EQ(TEST::LayoutCreate(secondDevice, nullptr, nullptr, &secondLayout), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateImage(secondDevice, nullptr, nullptr, &secondImage), VK_SUCCESS);
    ASSERT_EQ(TEST::AllocateMemory(secondDevice, nullptr, nullptr, &secondMemory), VK_SUCCESS);
    ASSERT_EQ(TEST::CreateView(secondDevice, nullptr, nullptr, &secondView), VK_SUCCESS);
    VkWaylandSurfaceCreateInfoKHR surfaceInfo{};
    ASSERT_EQ(TEST::CreateWaylandSurface(VK_NULL_HANDLE, &surfaceInfo, nullptr, &secondSurface),
              VK_SUCCESS);
    VkSwapchainCreateInfoKHR swapchainInfo{};
    ASSERT_EQ(TEST::CreateSwapchain(secondDevice, &swapchainInfo, nullptr, &secondSwapchain),
              VK_SUCCESS);
  }

  ASSERT_NE(firstDevice, VK_NULL_HANDLE);
  ASSERT_NE(secondDevice, VK_NULL_HANDLE);
  EXPECT_NE(firstDevice, secondDevice);
  EXPECT_NE(firstInstance, secondInstance);
  EXPECT_NE(firstPipeline, secondPipeline);
  EXPECT_NE(firstLayout, secondLayout);
  EXPECT_NE(firstImage, secondImage);
  EXPECT_NE(firstMemory, secondMemory);
  EXPECT_NE(firstView, secondView);
  EXPECT_NE(firstSurface, secondSurface);
  EXPECT_NE(firstSwapchain, secondSwapchain);

  // The active legacy binding intentionally names the second runtime. Destruction callbacks must
  // route by each exact resource identity created for the first runtime.
  {
    TEST::ScopedNativeGraphStateBinding binding{second};
    TEST::PipelineDestroy(firstDevice, firstPipeline, nullptr);
    TEST::LayoutDestroy(firstDevice, firstLayout, nullptr);
    TEST::DestroyView(firstDevice, firstView, nullptr);
    TEST::DestroyImage(firstDevice, firstImage, nullptr);
    TEST::FreeMemory(firstDevice, firstMemory, nullptr);
    TEST::DestroySwapchain(firstDevice, firstSwapchain, nullptr);
    TEST::DestroyWaylandSurface(VK_NULL_HANDLE, firstSurface, nullptr);
    TEST::DestroyDevice(firstDevice, nullptr);
    TEST::DestroyInstance(firstInstance, nullptr);
  }

  EXPECT_EQ(first.draw.pipelineCreate, 1);
  EXPECT_EQ(first.draw.pipelineDestroy, 1);
  EXPECT_EQ(first.draw.layoutDestroy, 1);
  EXPECT_EQ(first.draw.imageCreate, 1);
  EXPECT_EQ(first.draw.imageDestroy, 1);
  EXPECT_EQ(first.draw.memoryAllocate, 1);
  EXPECT_EQ(first.draw.memoryFree, 1);
  EXPECT_EQ(first.draw.viewCreate, 1);
  EXPECT_EQ(first.draw.viewDestroy, 1);
  EXPECT_EQ(first.shutdownEvents[first.shutdownEvents.size() - 1], "instance");
  EXPECT_EQ(first.shutdownEvents[first.shutdownEvents.size() - 2], "device");
  EXPECT_EQ(first.surfaceDestroys, 1U);
  EXPECT_EQ(first.shutdownEvents[first.shutdownEvents.size() - 3], "surface");
  EXPECT_EQ(first.shutdownEvents[first.shutdownEvents.size() - 4], "swapchain");
  EXPECT_EQ(second.draw.pipelineCreate, 1);
  EXPECT_EQ(second.draw.pipelineDestroy, 0);
  EXPECT_EQ(second.draw.layoutDestroy, 0);
  EXPECT_EQ(second.draw.imageDestroy, 0);
  EXPECT_EQ(second.draw.memoryFree, 0);
  EXPECT_EQ(second.draw.viewDestroy, 0);
  EXPECT_TRUE(TEST::NativeGraphStateForDevice(firstDevice) == nullptr);
  EXPECT_NE(TEST::NativeGraphStateForDevice(secondDevice), nullptr);

  TEST::PipelineDestroy(secondDevice, secondPipeline, nullptr);
  TEST::LayoutDestroy(secondDevice, secondLayout, nullptr);
  TEST::DestroyView(secondDevice, secondView, nullptr);
  TEST::DestroyImage(secondDevice, secondImage, nullptr);
  TEST::FreeMemory(secondDevice, secondMemory, nullptr);
  TEST::DestroySwapchain(secondDevice, secondSwapchain, nullptr);
  TEST::DestroyWaylandSurface(VK_NULL_HANDLE, secondSurface, nullptr);
  TEST::DestroyDevice(secondDevice, nullptr);
  TEST::DestroyInstance(secondInstance, nullptr);
  EXPECT_EQ(second.draw.pipelineDestroy, 1);
  EXPECT_EQ(second.draw.layoutDestroy, 1);
  EXPECT_EQ(second.draw.imageDestroy, 1);
  EXPECT_EQ(second.draw.memoryFree, 1);
  EXPECT_EQ(second.draw.viewDestroy, 1);
  EXPECT_EQ(second.shutdownEvents.back(), "instance");
  EXPECT_EQ(second.surfaceDestroys, 1U);
  EXPECT_TRUE(TEST::NativeGraphStateForDevice(secondDevice) == nullptr);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ScopedNativeGraphStateBindingOutlivesReturnedRuntimeBundle)
{
  TEST::NativeGraphState state;
  ASSERT_EQ(TEST::g_nativeGraphState, nullptr);
  ASSERT_EQ(TEST::g_state, nullptr);

  {
    auto runtime = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(runtime.Succeeded());
    ASSERT_NE(runtime.bundle, nullptr);
    EXPECT_EQ(TEST::g_nativeGraphState, &state);
    EXPECT_EQ(TEST::g_state, &state.draw);
  }

  EXPECT_EQ(TEST::g_nativeGraphState, nullptr);
  EXPECT_EQ(TEST::g_state, nullptr);
  EXPECT_NE(std::find(state.shutdownEvents.begin(), state.shutdownEvents.end(), "instance"),
            state.shutdownEvents.end());
}

TEST_F(VulkanNativeRuntimeBuilderTest, PreservedPredecessorBackingEvidenceIsExact)
{
  using Controller = VulkanRuntimeGenerationController;
  const KODI::RENDERING::GraphicsExecutionContextIdentity context{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{1}, 4};
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{7};
  const auto predecessorTarget = VulkanWaylandPresentationTargetIdentity{
      surface, KODI::WINDOWING::PresentationDrawableGeneration{3}, 11, 20, context};
  const auto successorTarget = VulkanWaylandPresentationTargetIdentity{
      surface, KODI::WINDOWING::PresentationDrawableGeneration{3}, 12, 21, context};
  Controller::PreservedPredecessorBackingEvidence evidence{
      {KODI::VIDEO::OutputOwnerInstanceIdentity{31}, 41},
      {KODI::VIDEO::OutputOwnerInstanceIdentity{32}, 42}, predecessorTarget,
      successorTarget, surface, true};

  EXPECT_TRUE(evidence.IsValid());

  auto changed = evidence;
  changed.sharedSurfaceDomain = false;
  EXPECT_FALSE(changed.IsValid());
  changed = evidence;
  ++changed.sharedSurface.generation;
  EXPECT_FALSE(changed.IsValid());
  changed = evidence;
  changed.successorNativeTarget.swapchainGeneration =
      changed.predecessorNativeTarget.swapchainGeneration;
  EXPECT_FALSE(changed.IsValid());
  changed = evidence;
  changed.successorRuntime = changed.predecessorRuntime;
  EXPECT_FALSE(changed.IsValid());
  changed = evidence;
  ++changed.successorNativeTarget.executionContext.contextGeneration;
  EXPECT_FALSE(changed.IsValid());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PreservedSuccessorSharesExactWaylandSurfaceDomainWithNewSwapchain)
{
  TEST::NativeGraphState state;
  auto predecessor = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(predecessor.Succeeded());
  ASSERT_TRUE(predecessor.bundle->CommitPresentation(nullptr).Succeeded());
  const auto predecessorIdentity = predecessor.bundle->WaylandTarget()->Target().Identity();
  const auto predecessorDomain = predecessor.bundle->WaylandTarget()->SurfaceDomain();
  ASSERT_TRUE(predecessorIdentity.IsValid());
  ASSERT_TRUE(predecessorDomain);

  ASSERT_TRUE(predecessor.bundle->BeginQuiesce());
  ASSERT_TRUE(DrainBundle(*predecessor.bundle, state));
  ASSERT_TRUE(predecessor.bundle->IsLocallyQuiescent());

  auto successor = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36},
                                              predecessor.bundle.get());
  ASSERT_TRUE(successor.Succeeded());
  ASSERT_EQ(successor.bundle->WaylandTarget()->SurfaceDomain(), predecessorDomain);
  ASSERT_TRUE(successor.bundle->CommitPresentation(predecessor.bundle.get()).Succeeded());

  const auto successorIdentity = successor.bundle->WaylandTarget()->Target().Identity();
  ASSERT_TRUE(successorIdentity.IsValid());
  EXPECT_EQ(successor.bundle->WaylandTarget()->SurfaceDomain(), predecessorDomain);
  EXPECT_EQ(successor.bundle->WaylandTarget()->SurfaceOwner()->SurfaceIdentity(),
            predecessorIdentity.surface);
  EXPECT_EQ(successorIdentity.surface, predecessorIdentity.surface);
  EXPECT_EQ(successorIdentity.drawable, predecessorIdentity.drawable);
  EXPECT_NE(successorIdentity.swapchainGeneration, predecessorIdentity.swapchainGeneration);
  EXPECT_TRUE(predecessor.bundle->WaylandTarget()->Target().IsReady());
  EXPECT_TRUE(successor.bundle->WaylandTarget()->Target().IsReady());

  using Controller = VulkanRuntimeGenerationController;
  const Controller::PreservedPredecessorBackingEvidence evidence{
      {predecessor.bundle->OwnerInstanceIdentity(), predecessor.bundle->Generation()},
      {successor.bundle->OwnerInstanceIdentity(), successor.bundle->Generation()},
      predecessorIdentity, successorIdentity, predecessorIdentity.surface, true};
  EXPECT_TRUE(evidence.IsValid());

  auto falseShare = evidence;
  falseShare.sharedSurfaceDomain = false;
  EXPECT_FALSE(falseShare.IsValid());
  auto wrongSuccessor = evidence;
  ++wrongSuccessor.successorNativeTarget.surface.generation;
  EXPECT_FALSE(wrongSuccessor.IsValid());
}

TEST_F(VulkanNativeRuntimeBuilderTest, RecipeTransactionRejectsInvalidSnapshotBeforeResolution)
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

TEST_F(VulkanNativeRuntimeBuilderTest, BuildCompleteGuiOnlyNativeBundle)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);

  ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS)
      << "wayland status=" << static_cast<int>(result.waylandTargetStatus);
  ASSERT_NE(result.bundle, nullptr);
  EXPECT_EQ(result.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_TRUE(result.bundle->HasNativeGraph());
  ASSERT_NE(result.bundle->GuiGraph(), nullptr);
  EXPECT_EQ(result.bundle->GuiGraph()->Targets().SlotCount(), 3U);
  ASSERT_NE(result.bundle->CompositionGraph(), nullptr);
  ASSERT_NE(result.bundle->OutputGraph(), nullptr);
  ASSERT_TRUE(result.bundle->OutputEnvironment());
  EXPECT_EQ(result.bundle->OutputEnvironment()->guiReferenceWhiteProvenance,
            KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY);
  EXPECT_EQ(result.bundle->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 1}));
  EXPECT_FLOAT_EQ(*result.bundle->OutputEnvironment()->guiReferenceWhiteNits, 203.0F);
  EXPECT_EQ(result.bundle->CompositionGraph()->WorkingDomain().mode,
            VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  ASSERT_TRUE(result.bundle->OutputPolicy().has_value());
  EXPECT_EQ(result.bundle->CompositionGraph()->WorkingDomain().policy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{
                result.bundle->OutputPolicy()->authorityIdentity,
                result.bundle->OutputPolicy()->generation}));
  EXPECT_EQ(result.bundle->VideoGraph(), nullptr);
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

TEST_F(VulkanNativeRuntimeBuilderTest, LogicalCompositionRetainsExactIncarnationWithoutImages)
{
  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.compositionPoolGeneration = 47;
  // A native fused graph must not attempt to construct the split pipelines.
  recipe.compositionPipelineApi.createGraphicsPipelines = nullptr;
  recipe.compositionPipelineApi.createShaderModule = nullptr;
  recipe.compositionImageApi.createImage = nullptr;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  auto& graph = *bundle.CompositionGraph();
  static_assert(![]<typename Graph>() constexpr { return requires(Graph& g) { g.Targets(); }; }
                    .template operator()<VulkanRuntimeCompositionGraph>());
  EXPECT_EQ(graph.LegacyExecutor(), nullptr);
  EXPECT_EQ(graph.LegacyStateForDiagnostics(), -1);
  const auto preparation = graph.ObserveLogicalPreparation();
  ASSERT_TRUE(preparation);
  ASSERT_TRUE(preparation->IsValid());
  EXPECT_EQ(preparation->executionContext, bundle.Foundation()->Device().ExecutionContext());
  EXPECT_EQ(preparation->extent.width, 64U);
  EXPECT_EQ(preparation->extent.height, 36U);
  EXPECT_EQ(preparation->generation, 47U);
  EXPECT_EQ(graph.Extent().width, preparation->extent.width);
  EXPECT_EQ(graph.Extent().height, preparation->extent.height);
  EXPECT_EQ(preparation->workingDomain, graph.WorkingDomain());
  EXPECT_EQ(preparation->workingDomain.policy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{bundle.OutputPolicy()->authorityIdentity,
                                                         bundle.OutputPolicy()->generation}));
  EXPECT_EQ(&graph.CompletionAuthority(), &bundle.Foundation()->Completion());
  auto stale = *preparation;
  ++stale.generation;
  EXPECT_NE(stale, *preparation);
  stale.generation = 0;
  EXPECT_FALSE(stale.IsValid());
  EXPECT_EQ(graph.ObserveLogicalPreparation(), preparation);

  const VulkanCompositionDescriptorImages images{
      TEST::Opaque<VkImageView>(0x1234), TEST::Opaque<VkImageView>(0x5678),
      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VulkanCompositionMode::VIDEO_GUI};
  auto descriptor = graph.CreateDescriptorSet(images);
  ASSERT_TRUE(descriptor);
  EXPECT_EQ(descriptor->Binding().executionContext, preparation->executionContext);
  auto invalid = images;
  invalid.mode = static_cast<VulkanCompositionMode>(-1);
  EXPECT_FALSE(graph.CreateDescriptorSet(invalid));
  invalid = images;
  invalid.videoLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  EXPECT_FALSE(graph.CreateDescriptorSet(invalid));
  invalid = images;
  invalid.guiImageView = VK_NULL_HANDLE;
  EXPECT_FALSE(graph.CreateDescriptorSet(invalid));
}

TEST_F(VulkanNativeRuntimeBuilderTest, CandidateCapturesReferenceWhiteWithoutChangingWorkingDomain)
{
  for (const float referenceWhite : {100.0F, 203.0F, 250.0F, 1000.0F})
  {
    TEST::NativeGraphState state;
    auto recipe = TEST::GuiOnlyRecipe();
    recipe.outputEnvironment = TEST::OutputEnvironment(4, 10, referenceWhite);
    auto result = TEST::BuildGuiOnlyRuntime(state, 1, recipe);
    ASSERT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::SUCCESS)
        << "referenceWhite=" << referenceWhite;
    ASSERT_TRUE(result.bundle->OutputEnvironment());
    EXPECT_EQ(result.bundle->OutputEnvironment()->guiReferenceWhiteStatus,
              KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE);
    EXPECT_EQ(result.bundle->OutputEnvironment()->guiReferenceWhiteProvenance,
              KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY);
    EXPECT_EQ(result.bundle->OutputEnvironment()->Identity(),
              (KODI::VIDEO::OutputEnvironmentIdentity{4, 10}));
    EXPECT_FLOAT_EQ(*result.bundle->OutputEnvironment()->guiReferenceWhiteNits,
                    referenceWhite);
    EXPECT_EQ(KODI::VIDEO::HdrLinearWorkingScale::ToNits(1.0F), 203.0F);
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CompositionWorkingDomainIsBoundToTheCandidatePolicyGeneration)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::VIDEO::OutputSurfaceEncoding;

  TEST::NativeGraphState state;
  auto recipe = TEST::GuiOnlyRecipe();
  VulkanNativeOutputPolicyAuthority policyAuthority;
  const auto pqPolicy = policyAuthority.RequestSystemNeutral(OutputSurfaceEncoding::PQ,
                                                              OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pqPolicy.Succeeded());
  recipe.outputPolicy = pqPolicy.snapshot;

  VulkanNativeRuntimeAdmissionFacts facts;
  facts.outputPolicy = recipe.outputPolicy;
  facts.outputEnvironment = recipe.outputEnvironment;
  facts.foundation = recipe.foundation;
  facts.surface = recipe.surface;
  facts.surfaceIdentity = recipe.surfaceIdentity;
  facts.drawableGeneration = {1};
  facts.geometry = TEST::GuiOnlySnapshot(recipe, 1).geometry;
  facts.guiExtent = {64, 36};
  facts.guiTargetGeneration = recipe.guiTargetGeneration;
  facts.guiPoolGeneration = recipe.guiPoolGeneration;
  facts.guiDescriptorCapacity = recipe.guiDescriptorCapacity;
  facts.samplerApi = recipe.samplerApi;
  facts.descriptorApi = recipe.descriptorApi;
  facts.guiPipelineApi = recipe.guiPipelineApi;
  facts.guiImageApi = recipe.guiImageApi;
  facts.guiOffscreenApi = recipe.guiOffscreenApi;
  facts.guiDrawApi = recipe.guiDrawApi;
  facts.compositionPoolGeneration = recipe.compositionPoolGeneration;
  facts.compositionPipelineApi = recipe.compositionPipelineApi;
  facts.compositionImageApi = recipe.compositionImageApi;
  facts.compositionOffscreenApi = recipe.compositionOffscreenApi;
  facts.compositionApi = recipe.compositionApi;

  TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
  auto candidate = VulkanNativeRuntimeBuilder::CreateCore(facts, TEST::NativeApis());
  ASSERT_TRUE(candidate.Succeeded());
  ASSERT_NE(candidate.bundle->CompositionGraph(), nullptr);
  ASSERT_TRUE(candidate.bundle->OutputPolicy().has_value());
  EXPECT_EQ(candidate.bundle->State(), VulkanRuntimeState::PREPARING);
  EXPECT_EQ(candidate.bundle->CompositionGraph()->WorkingDomain().mode,
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(candidate.bundle->CompositionGraph()->WorkingDomain().policy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{pqPolicy.snapshot.authorityIdentity,
                                                         pqPolicy.snapshot.generation}));
  EXPECT_EQ(*candidate.bundle->OutputPolicy(), pqPolicy.snapshot);
  EXPECT_EQ(candidate.bundle->OutputGraph(), nullptr);
  auto& graph = *candidate.bundle->CompositionGraph();
  auto& foundation = *candidate.bundle->Foundation();
  const auto logical = graph.ObserveLogicalPreparation();
  ASSERT_TRUE(logical);
  EXPECT_EQ(logical->generation, recipe.compositionPoolGeneration);
  EXPECT_EQ(logical->workingDomain, graph.WorkingDomain());
  EXPECT_EQ(logical->executionContext, foundation.Device().ExecutionContext());
  EXPECT_EQ(graph.LegacyExecutor(), nullptr);
  EXPECT_EQ(graph.LegacyStateForDiagnostics(), -1);
  VulkanRuntimePqOutputGraphInput pqInput{
      foundation.Device(), foundation.Commands(), foundation.Completion(), graph,
      candidate.bundle->OwnerInstanceIdentity(), candidate.bundle->Generation(),
      logical->extent, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1,
      TEST::PipelineApi(), TEST::ImageApi(), TEST::OffscreenApi(),
      TEST::PqOutputApi(), TEST::DescriptorApi()};
  pqInput.guiPool = &candidate.bundle->GuiGraph()->Targets();
  ++pqInput.extent.width;
  const auto imageCreates = state.draw.imageCreate;
  auto badExtent = VulkanRuntimePqOutputGraph::Create(pqInput);
  EXPECT_EQ(badExtent.first, VulkanRuntimePqOutputGraphStatus::INVALID_INPUT);
  EXPECT_FALSE(badExtent.second);
  EXPECT_EQ(state.draw.imageCreate, imageCreates);
  pqInput.extent = logical->extent;
  const auto pipelinesBefore = state.draw.pipelineCreate;
  const auto pipelineDestroysBefore = state.draw.pipelineDestroy;
  const auto imageDestroysBefore = state.draw.imageDestroy;
  const auto viewsBefore = state.draw.viewCreate;
  const auto viewDestroysBefore = state.draw.viewDestroy;
  const auto allocationsBefore = state.draw.memoryAllocate;
  const auto freesBefore = state.draw.memoryFree;
  auto validGraph = VulkanRuntimePqOutputGraph::Create(pqInput);
  ASSERT_EQ(validGraph.first, VulkanRuntimePqOutputGraphStatus::SUCCESS);
  ASSERT_TRUE(validGraph.second);
  ASSERT_NE(validGraph.second->FusedExecutor(), nullptr);
  ASSERT_NE(validGraph.second->FusedPreparationExecutor(), nullptr);
  EXPECT_NE(validGraph.second->FusedExecutor(), validGraph.second->FusedPreparationExecutor());
  EXPECT_TRUE(validGraph.second->NormalExecutionIdle());
  EXPECT_TRUE(validGraph.second->CanAcceptComposition());
  EXPECT_FALSE(validGraph.second->HasOutstandingOwnership());
  EXPECT_EQ(state.draw.pipelineCreate, pipelinesBefore + 3);
  validGraph.second.reset();
  EXPECT_EQ(state.draw.pipelineDestroy, pipelineDestroysBefore + 3);
  EXPECT_EQ(state.draw.imageCreate, imageCreates + 1);
  EXPECT_EQ(state.draw.imageDestroy, imageDestroysBefore + 1);
  EXPECT_EQ(state.draw.viewCreate, viewsBefore + 1);
  EXPECT_EQ(state.draw.viewDestroy, viewDestroysBefore + 1);
  EXPECT_EQ(state.draw.memoryAllocate, allocationsBefore + 1);
  EXPECT_EQ(state.draw.memoryFree, freesBefore + 1);

  // Missing fused authority is now rejected before constructing any physical resource.
  pqInput.guiPool = nullptr;
  const auto submittedBefore = state.submissions.size();
  auto splitOnly = VulkanRuntimePqOutputGraph::Create(pqInput);
  EXPECT_EQ(splitOnly.first, VulkanRuntimePqOutputGraphStatus::INVALID_INPUT);
  EXPECT_FALSE(splitOnly.second);
  EXPECT_EQ(state.draw.pipelineCreate, pipelinesBefore + 3);
  EXPECT_EQ(state.draw.imageCreate, imageCreates + 1);
  EXPECT_EQ(state.draw.viewCreate, viewsBefore + 1);
  EXPECT_EQ(state.draw.memoryAllocate, allocationsBefore + 1);
  EXPECT_EQ(state.submissions.size(), submittedBefore);
  EXPECT_EQ(graph.LegacyExecutor(), nullptr);

  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(OutputSurfaceEncoding::SDR,
                                                   OutputColorPrimaries::BT709)
                  .Succeeded());
  EXPECT_EQ(candidate.bundle->CompositionGraph()->WorkingDomain().mode,
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(candidate.bundle->OutputPolicy().value(), pqPolicy.snapshot);

  VulkanNativeOutputPolicyAuthority unsupportedAuthority;
  const auto mismatchedPolicy = unsupportedAuthority.RequestSystemNeutral(
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT709);
  ASSERT_TRUE(mismatchedPolicy.Succeeded());
  auto mismatchedFacts = facts;
  mismatchedFacts.outputPolicy = mismatchedPolicy.snapshot;
  const auto instanceCreatesBeforeReject = state.instanceCreates;
  auto rejected = VulkanNativeRuntimeBuilder::CreateCore(mismatchedFacts, TEST::NativeApis());
  EXPECT_EQ(rejected.status, VulkanNativeRuntimeBuilderStatus::OUTPUT_INTENT_UNSUPPORTED);
  EXPECT_FALSE(rejected.bundle);
  EXPECT_EQ(state.instanceCreates, instanceCreatesBeforeReject);
  EXPECT_EQ(candidate.bundle->CompositionGraph()->WorkingDomain().mode,
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);

  candidate.bundle.reset();
  EXPECT_EQ(state.draw.imageDestroy, state.draw.imageCreate);
  EXPECT_EQ(state.draw.viewDestroy, state.draw.viewCreate);
  EXPECT_EQ(state.draw.memoryFree, state.draw.memoryAllocate);
}

TEST_F(VulkanNativeRuntimeBuilderTest, FusedContainmentUsesExactAcceptedMarker)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto& gui = bundle.GuiGraph()->Targets();
  auto reader = gui.AcquireCurrentContentLease();
  ASSERT_TRUE(reader && reader->IsValid());
  const auto slot = reader->Identity().slot;
  const VulkanCompositionDescriptorImages images{VK_NULL_HANDLE, reader->View().ImageView(),
      VK_IMAGE_LAYOUT_UNDEFINED, reader->Layout(), VulkanCompositionMode::GUI_ONLY};
  auto descriptor = bundle.CompositionGraph()->CreateDescriptorSet(images);
  ASSERT_TRUE(descriptor);
  const auto descriptorSet = descriptor->Set();
  auto& authority = bundle.Foundation()->Completion();
  auto& retirement = bundle.Foundation()->Retirement();
  const auto before = retirement.PendingCount();
  const auto imageDestroys = state.draw.imageDestroy;
  state.autoComplete = false;
  VulkanCompletionToken older, exact;
  ASSERT_EQ(authority.IssueMarker(older), VulkanCompletionIssueStatus::SUCCESS);
  auto& commands = bundle.Foundation()->Commands();
  const auto& identity = authority.ExecutionContext();
  VulkanCommandRecording recording;
  VulkanGpuCompletionDependency accepted;
  ASSERT_EQ(commands.Begin(recording, identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(commands.End(recording, identity),
            VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(commands.Submit(recording, identity, authority, exact, accepted),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(accepted.IsValid());
  ASSERT_EQ(accepted.Token(), exact);
  ASSERT_GT(exact.timelineValue, older.timelineValue);
  EXPECT_EQ(gui.ContainConsumerAfterIssue(*reader, accepted),
            VulkanGuiTargetPoolStatus::CONTAINED);
  bundle.CompositionGraph()->ContainDescriptorAfterIssue(
      std::move(descriptor), accepted);
  EXPECT_EQ(gui.State(slot), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_FALSE(reader->IsValid());
  EXPECT_EQ(retirement.PendingCount(), before + 2);
  state.completedValue = older.timelineValue;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), before + 2);
  EXPECT_EQ(state.draw.imageDestroy, imageDestroys);
  auto other = bundle.CompositionGraph()->CreateDescriptorSet(images);
  ASSERT_TRUE(other);
  EXPECT_NE(other->Set(), descriptorSet);
  state.completedValue = exact.timelineValue;
  ASSERT_EQ(commands.Poll(recording, identity),
            VulkanCommandPollStatus::COMPLETE);
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), before);
  EXPECT_EQ(state.draw.imageDestroy, imageDestroys + 1);
  // The exact set is now recyclable, while the other remains independently held.
  // The fake image view is used only to inspect descriptor identity, not for a GPU draw.
  auto reused = bundle.CompositionGraph()->CreateDescriptorSet(images);
  ASSERT_TRUE(reused);
  EXPECT_EQ(reused->Set(), descriptorSet);
}

TEST_F(VulkanNativeRuntimeBuilderTest, FusedUncertainSubmissionContainsGuiAndDescriptor)
{
  for (const bool olderReader : {false, true})
  {
    SCOPED_TRACE(olderReader);
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(result.bundle->Activate());
    auto& bundle = *result.bundle;
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto& gui = bundle.GuiGraph()->Targets();
    const auto content = gui.CurrentContentIdentity();
    ASSERT_TRUE(content);
    auto* coordinator = bundle.FrameCoordinator();
    ASSERT_NE(coordinator, nullptr);
    auto& fused = bundle.OutputGraph()->FusedExecutor();
    auto& retirement = bundle.Foundation()->Retirement();
    const auto before = retirement.PendingCount();
    const auto destroyedBefore = state.draw.imageDestroy;
    const auto submissionsBefore = fused.SubmissionCount();
    const auto drawsBefore = state.fusedOutputDrawCalls;
    state.autoComplete = false;
    // The fused command's completion marker is part of its own submission, so a
    // command without completion evidence is one whose issue is uncertain.
    // A distinct, older read must not be used as evidence for that command.
    auto earlierValue = state.completedValue;
    if (olderReader)
    {
      auto olderRead = gui.AcquireCurrentContentLease();
      ASSERT_TRUE(olderRead && olderRead->IsValid());
      VulkanCompletionToken olderToken;
      ASSERT_EQ(bundle.Foundation()->Completion().IssueMarker(olderToken),
                VulkanCompletionIssueStatus::SUCCESS);
      ASSERT_EQ(gui.MarkConsumerPending(*olderRead, olderToken), VulkanGuiTargetPoolStatus::ACQUIRED);
      ASSERT_GT(olderToken.timelineValue, state.completedValue);
      earlierValue = olderToken.timelineValue;
    }
    state.nextCommandSubmitResult = VK_ERROR_UNKNOWN;

    EXPECT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
              VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
    EXPECT_FALSE(state.nextCommandSubmitResult.has_value());
    EXPECT_EQ(fused.SubmissionCount(), submissionsBefore);
    EXPECT_EQ(state.fusedOutputDrawCalls, drawsBefore + 1);
    EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::CONTAINED);
    EXPECT_FALSE(fused.CompletionToken().IsValid());
    EXPECT_EQ(gui.State(content->target.slot), VulkanGuiTargetSlotState::CONTAINED);
    EXPECT_FALSE(gui.HasCurrentContent());
    EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(state.draw.imageDestroy, destroyedBefore);
    // Both the GUI image and its descriptor set are still owned by retirement.
    EXPECT_EQ(retirement.PendingCount(), before + 2);
    state.completedValue = earlierValue;
    retirement.Poll();
    EXPECT_EQ(retirement.PendingCount(), before + 2);
    EXPECT_EQ(state.draw.imageDestroy, destroyedBefore);
    EXPECT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
              VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
    EXPECT_EQ(fused.SubmissionCount(), submissionsBefore);
    EXPECT_EQ(state.presents, 0U);
    ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, FusedDependentReadSettlesProducerIndependently)
{
  for (const bool cancel : {false, true})
  {
    SCOPED_TRACE(cancel);
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto* coordinator = bundle.FrameCoordinator();
    ASSERT_NE(coordinator, nullptr);
    auto& graph = *bundle.OutputGraph();
    auto& fused = graph.FusedExecutor();
    auto& gui = bundle.GuiGraph()->Targets();
    const auto content = gui.CurrentContentIdentity();
    ASSERT_TRUE(content && content->IsValid());
    state.autoComplete = false;
    ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
    const auto producer = fused.AcceptedCompletion();
    const auto handle = fused.OutputHandle();
    ASSERT_TRUE(producer.IsValid());
    ASSERT_TRUE(handle.IsValid());
    ASSERT_GT(producer.Token().timelineValue, state.completedValue);
    VulkanOutputTargetView view;
    auto wrong = handle;
    ++wrong.slotGeneration;
    EXPECT_FALSE(fused.ReservePendingOutputRead(wrong, producer, view));
    EXPECT_FALSE(fused.ReservePendingOutputRead(handle, {}, view));
    ASSERT_TRUE(fused.ReservePendingOutputRead(handle, producer, view));
    EXPECT_EQ(view.handle, handle);
    EXPECT_EQ(view.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VulkanOutputTargetView duplicate;
    EXPECT_FALSE(fused.ReservePendingOutputRead(handle, producer, duplicate));
    auto& commands = bundle.Foundation()->Commands();
    auto& authority = bundle.Foundation()->Completion();
    const auto identity = authority.ExecutionContext();
    VulkanCommandRecording consumer;
    ASSERT_EQ(commands.Begin(consumer, identity), VulkanCommandBeginStatus::SUCCESS);
    ASSERT_TRUE(fused.RecordPendingOutputReadBarrier(consumer,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
    ASSERT_TRUE(fused.RecordPendingOutputReadBarrier(consumer,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    ASSERT_EQ(commands.End(consumer, identity), VulkanCommandEndStatus::SUCCESS);
    VulkanAcceptedTransferContinuation accepted;
    if (!cancel)
    {
      ASSERT_EQ(commands.SubmitTransferContinuation(consumer, identity, authority,
          producer, {}, accepted), VulkanCommandSubmitStatus::SUCCESS);
      ASSERT_TRUE(fused.MarkPendingOutputReadSubmitted(accepted));
      EXPECT_FALSE(fused.CancelUnsubmittedPendingOutputRead());
      EXPECT_EQ(graph.Targets().ObserveSlot(handle.slot)->completion,
                accepted.Consumer().Token());
    }
    EXPECT_TRUE(fused.HasAcceptedGuiReadFor(*content));
    EXPECT_FALSE(fused.ProducerSettled());
    EXPECT_EQ(fused.Reconcile(), VulkanFusedOutputExecutorStatus::PENDING);
    state.completedValue = producer.Token().timelineValue;
    EXPECT_EQ(fused.Reconcile(), VulkanFusedOutputExecutorStatus::PENDING);
    EXPECT_TRUE(fused.ProducerSettled());
    EXPECT_FALSE(fused.OwnsPendingGuiReadFor(*content));
    EXPECT_TRUE(fused.HasAcceptedGuiReadFor(*content));
    EXPECT_FALSE(fused.HasCompletedResult());
    EXPECT_FALSE(graph.Publication().Current());
    EXPECT_EQ(graph.Targets().State(handle.slot), VulkanOutputTargetState::PENDING);
    // Repeated reconciliation must not poll the already recycled producer command again.
    EXPECT_EQ(fused.Reconcile(), VulkanFusedOutputExecutorStatus::PENDING);
    if (cancel)
    {
      ASSERT_TRUE(commands.DiscardUnsubmitted(consumer, identity));
      ASSERT_TRUE(fused.CancelUnsubmittedPendingOutputRead());
    }
    else
    {
      state.completedValue = accepted.Consumer().Token().timelineValue;
      ASSERT_EQ(commands.Poll(consumer, identity), VulkanCommandPollStatus::COMPLETE);
    }
    ASSERT_EQ(fused.Reconcile(), VulkanFusedOutputExecutorStatus::COMPLETE);
    ASSERT_TRUE(fused.HasCompletedResult());
    EXPECT_EQ(graph.Targets().ObserveSlot(handle.slot)->committedLayout,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    ASSERT_TRUE(graph.Publication().Current());
    EXPECT_EQ(graph.Publication().Current()->view.handle, handle);
    EXPECT_EQ(graph.Publication().Current()->completion, producer.Token());
    EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
    EXPECT_FALSE(fused.ProducerSettled());
    EXPECT_EQ(state.presents, 0U);
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     AttachVideoGraphAfterGuiConsumerSettlementBeforeFusedReconcile)
{
  ScopedVideoGraphAttachState attachState;
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  auto& gui = bundle.GuiGraph()->Targets();
  const auto content = gui.CurrentContentIdentity();
  ASSERT_TRUE(content && content->IsValid());
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*content));
  EXPECT_TRUE(fused.HasAcceptedGuiReadFor(*content));
  const auto completion = fused.CompletionToken();
  const auto output = fused.OutputHandle();
  const auto submissions = fused.SubmissionCount();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_TRUE(output.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);

  // The independent GUI bridge can settle its exact consumer before the
  // coordinator or fused executor observes the same completion.
  CompleteTimeline(state);
  static_cast<void>(gui.Poll());
  ASSERT_FALSE(fused.OwnsPendingGuiReadFor(*content));
  EXPECT_TRUE(fused.HasAcceptedGuiReadFor(*content));
  auto wrongContent = *content;
  ++wrongContent.contentGeneration;
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(wrongContent));
  auto wrongImage = *content;
  ++wrongImage.imageGeneration;
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(wrongImage));
  auto wrongTarget = *content;
  ++wrongTarget.target.slotGeneration;
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(wrongTarget));
  // A missing pool reader cannot substitute for the original completion authority.
  // Inject query failures only into the read-only predicate, then restore the fixture.
  state.counterResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(*content));
  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(*content));
  state.counterResult = VK_SUCCESS;
  EXPECT_TRUE(fused.HasAcceptedGuiReadFor(*content));
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  ASSERT_EQ(fused.CompletionToken(), completion);
  ASSERT_EQ(fused.OutputHandle(), output);

  const auto attached = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  EXPECT_EQ(attached.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION)
      << "ATTACH_AFTER_GUI_SETTLEMENT: " << attached.reason;
  if (attached.IsAccepted())
  {
    ASSERT_NE(bundle.VideoGraph(), nullptr);
    EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);
    EXPECT_TRUE(coordinator->HasPendingVideoGraphAttachment());
    EXPECT_TRUE(fused.VideoProviderMatches(nullptr));
  }
  EXPECT_EQ(fused.SubmissionCount(), submissions);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), output);
  CompleteTimeline(state);
  static_cast<void>(coordinator->Reconcile());
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasAcceptedGuiReadFor(*content));
  EXPECT_EQ(fused.SubmissionCount(), submissions);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, output);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  if (attached.IsAccepted())
  {
    EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
    EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
    EXPECT_TRUE(fused.VideoProviderMatches(bundle.VideoGraph()));
    EXPECT_TRUE(bundle.OutputGraph()->FusedPreparationExecutor().VideoProviderMatches(
        bundle.VideoGraph()));
  }
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     AttachVideoGraphPreservesPendingGuiCompositionTransaction)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());

  auto& bundle = *result.bundle;
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  auto& preparation = bundle.OutputGraph()->FusedPreparationExecutor();
  ASSERT_TRUE(fused.VideoProviderMatches(nullptr));
  ASSERT_TRUE(preparation.VideoProviderMatches(nullptr));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto fusedSubmissionCount = fused.SubmissionCount();
  const auto lastTimelineSignalValue = state.lastTimelineSignalValue;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  auto* const attachedGraph = bundle.VideoGraph();
  const auto importCount = attachState.imports;
  const auto duplicateAttach = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  EXPECT_EQ(duplicateAttach.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::REJECTED);
  EXPECT_EQ(bundle.VideoGraph(), attachedGraph);
  EXPECT_EQ(attachState.imports, importCount);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);
  EXPECT_TRUE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_TRUE(fused.VideoProviderMatches(nullptr));
  EXPECT_TRUE(preparation.VideoProviderMatches(nullptr));
  VulkanVideoRenderer pendingRenderer(*bundle.VideoGraph(),
                                     bundle.VideoGraph()->RuntimeValidityToken());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN)
      << "a graph attachment waiting on a GUI/output transaction is not producer capacity "
         "exhaustion; its wake belongs to the runtime transition owner";

  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionCount);
  EXPECT_EQ(state.lastTimelineSignalValue, lastTimelineSignalValue);

  for (unsigned int i = 0; i < 8 && coordinator->State() !=
                                      VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
       ++i)
  {
    CompleteTimeline(state);
    bundle.ProgressNativeFrameWork();
  }

  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_TRUE(fused.VideoProviderMatches(attachedGraph));
  EXPECT_TRUE(preparation.VideoProviderMatches(attachedGraph));
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionCount);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_FALSE(bundle.GuiGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.GuiGraph()->Targets().State(0), VulkanGuiTargetSlotState::FREE);

  const auto completedState = coordinator->State();
  EXPECT_EQ(coordinator->Reconcile(), completedState);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionCount);

  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  auto videoInput = GuiOnlyFrameInput(bundle);
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  videoInput.videoExpected = true;
  const VideoPictureIdentity source{1, 2, 3};
  const auto ticket = MakeBuilderWorkTicket(bundle, source, 0, 1, 3);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 1, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB,
                                  KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                                 1.0F, 203.0F, ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(videoInput.videoFrame->IsValid());
  ASSERT_EQ(videoInput.videoFrame->workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoInput.videoFrame));
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "compositionDecision=" << coordinator->LastCompositionDecisionForDiagnostics()
      << " videoFrameValid=" << videoInput.videoFrame->IsValid()
      << " fusedStatusPresent="
      << coordinator->LastFusedOutputStatusForDiagnostics().has_value()
      << " fusedFailure=" << coordinator->LastFusedOutputFailureForDiagnostics()
      << " fusedJoinFailure=" << coordinator->LastFusedOutputJoinFailureForDiagnostics()
      << " exactPublication="
      << static_cast<bool>(bundle.VideoGraph()->ObserveExactPublication(
             source, videoInput.videoFrame->fieldOperation,
             videoInput.videoFrame->rendererExecutionGeneration));
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);

  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

// The fused SDR operation owns composition and output as one exact GPU transaction. Two
// independently identified source transactions may execute at once, but their completed output
// remains FIFO in the single-current publication and each lease retires independently.
TEST_F(VulkanNativeRuntimeBuilderTest,
       VideoGuiFusedSdrRunsTwoTransactionsAndPreservesSingleCurrentPublication)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 3);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  ASSERT_TRUE(bundle.OutputPolicy());
  auto& videoPublication =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
          *bundle.VideoGraph())
          .Publication();

  const VideoPictureIdentity sourceA{9, 100, 9};
  const VideoPictureIdentity sourceB{9, 101, 9};
  const VideoPictureIdentity sourceC{9, 102, 9};
  const auto ticketA = MakeBuilderWorkTicket(bundle, sourceA, 0, 9, 100);
  const auto ticketB = MakeBuilderWorkTicket(bundle, sourceB, 1, 10, 101);
  const auto ticketC = MakeBuilderWorkTicket(bundle, sourceC, 2, 11, 102);
  ASSERT_TRUE(ticketA.IsValid());
  ASSERT_TRUE(ticketB.IsValid());
  ASSERT_TRUE(ticketC.IsValid());
  const KODI::VIDEO::GuiCompositionColorDomain sdrVideoDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceA, 9, 0,
                                 sdrVideoDomain, 1.0F, 203.0F, ticketA));
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceB, 10, 1,
                                 sdrVideoDomain, 1.0F, 203.0F, ticketB));
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceC, 11, 2,
                                 sdrVideoDomain, 1.0F, 203.0F, ticketC));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  const auto guiContent = bundle.GuiGraph()->Targets().CurrentContentIdentity();
  ASSERT_TRUE(guiContent);

  auto frameA = GuiOnlyFrameInput(bundle);
  frameA.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameA.videoExpected = true;
  frameA.videoFrame = MakeCanonicalVideoFrame(bundle, sourceA);
  ASSERT_TRUE(frameA.videoFrame->IsValid());
  ASSERT_EQ(frameA.videoFrame->workTicket, std::optional{ticketA});

  auto frameB = GuiOnlyFrameInput(bundle);
  frameB.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameB.videoExpected = true;
  frameB.videoFrame = MakeCanonicalVideoFrame(bundle, sourceB);
  ASSERT_TRUE(frameB.videoFrame->IsValid());
  ASSERT_EQ(frameB.videoFrame->workTicket, std::optional{ticketB});

  auto frameC = GuiOnlyFrameInput(bundle);
  frameC.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameC.videoExpected = true;
  frameC.videoFrame = MakeCanonicalVideoFrame(bundle, sourceC);
  ASSERT_TRUE(frameC.videoFrame->IsValid());
  ASSERT_EQ(frameC.videoFrame->workTicket, std::optional{ticketC});

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frameA.videoFrame));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN));
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fusedA = *bundle.OutputGraph()->FusedExecutor(0);
  ASSERT_EQ(fusedA.State(), VulkanFusedOutputExecutorStatus::PENDING);
  // Submission transfers video and GUI reads to their respective completion-owned
  // records; neither lease remains stored on the fused executor.
  EXPECT_FALSE(fusedA.HasVideoLease());
  ASSERT_TRUE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_FALSE(fusedA.HasGuiLease());
  ASSERT_TRUE(bundle.GuiGraph()->Targets().HasOutstandingOwnership());
  ASSERT_TRUE(fusedA.HasOutputLease());
  const auto completionA = fusedA.CompletionToken();
  ASSERT_TRUE(completionA.IsValid());
  ASSERT_GT(completionA.timelineValue, state.completedValue);
  ASSERT_EQ(coordinator->InputVideoSourceForDiagnostics(), std::optional{sourceA});
  ASSERT_EQ(coordinator->InputVideoWorkTicketForDiagnostics(), std::optional{ticketA});
  const auto submissionsA = fusedA.SubmissionCount();
  ASSERT_EQ(submissionsA, 1U);

  // Selecting B admits a second lane while A still owns its exact source, GUI and output leases.
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frameB.videoFrame));
  ASSERT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});
  EXPECT_TRUE(bundle.IsActive());
  EXPECT_TRUE(bundle.HasNativeGraph());
  EXPECT_TRUE(bundle.IsVideoFrameExpected());
  EXPECT_TRUE(bundle.HasPresentedVideoFrameExact(sourceB, ticketB));
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_FALSE(coordinator->HasQueuedVideoGuiTransaction());
  EXPECT_EQ(ticketB.runtimeOwnerIdentity, bundle.OwnerInstanceIdentity().value);
  EXPECT_EQ(ticketB.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(ticketB.presentationTargetIdentity, bundle.OutputPresentationTargetIdentity());
  EXPECT_EQ(ticketB.presentationTargetGeneration, bundle.OutputPresentationTargetGeneration());
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticketB, sourceB));
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
  auto& fusedB = *bundle.OutputGraph()->FusedExecutor(1);
  ASSERT_EQ(fusedB.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completionB = fusedB.CompletionToken();
  ASSERT_TRUE(completionB.IsValid());
  ASSERT_GT(completionB.timelineValue, completionA.timelineValue);
  const auto outputAHandle = fusedA.OutputHandle();
  ASSERT_NE(fusedB.OutputHandle(), outputAHandle);
  ASSERT_EQ(fusedA.SubmissionCount(), submissionsA);
  ASSERT_EQ(fusedB.SubmissionCount(), 1U);
  ASSERT_EQ(state.fusedOutputDrawCalls, 2U);

  // A third exact source is valid and has a free output target, but the two execution lanes and
  // authoritative ledger are full. Rejection must not alter either accepted transaction.
  const auto drawsBeforeThird = state.fusedOutputDrawCalls;
  const auto submissionsBeforeThird = state.submissions.size();
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(frameC));
  EXPECT_EQ(coordinator->ProgressAccepted(frameC), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
  EXPECT_EQ(state.fusedOutputDrawCalls, drawsBeforeThird);
  EXPECT_EQ(state.submissions.size(), submissionsBeforeThird);
  EXPECT_EQ(fusedA.CompletionToken(), completionA);
  EXPECT_EQ(fusedB.CompletionToken(), completionB);
  EXPECT_TRUE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_FALSE(fusedA.HasGuiLease());
  EXPECT_FALSE(fusedB.HasGuiLease());
  EXPECT_TRUE(bundle.GuiGraph()->Targets().HasOutstandingOwnership());
  EXPECT_EQ(state.presents, 0U);

  // The test queue signals one monotonic completion timeline. Observe B's exact completion first,
  // then let the coordinator observe A. FIFO publication prevents the newer result from replacing
  // the earlier transaction while it remains the current authoritative source.
  state.completedValue = std::max(state.completedValue, completionB.timelineValue);
  ASSERT_EQ(bundle.OutputGraph()->ReconcileFusedExecution(1),
            VulkanFusedOutputProgressStatus::COMPLETE);
  EXPECT_EQ(fusedA.State(), VulkanFusedOutputExecutorStatus::PENDING)
      << "B's CPU completion observation is independent of A's executor state";
  EXPECT_TRUE(fusedB.HasCompletedResult());
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership());
  ASSERT_TRUE(fusedB.HasCompletedResult())
      << "B remains completion-owned until A's single-current publication retires";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto& publicationA = bundle.OutputGraph()->Publication().Current();
  ASSERT_EQ(publicationA->videoSourceIdentity, std::optional{sourceA});
  ASSERT_EQ(publicationA->workTicket, std::optional{ticketA});
  ASSERT_EQ(publicationA->guiContentIdentity, guiContent);
  ASSERT_EQ(publicationA->completion, completionA);
  EXPECT_EQ(publicationA->view.handle, outputAHandle);
  EXPECT_TRUE(bundle.HasCompletedVideoSdrOutputForPresentation());
  EXPECT_TRUE(bundle.ObserveOwnerSdrVideoOutput(ticketA));

  VulkanCompletedSdrOutputReadLease readerA;
  ASSERT_TRUE(bundle.OutputGraph()->Publication().AcquireRead(readerA));
  ASSERT_TRUE(readerA.IsValid());
  ASSERT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 1U);

  // An external presentation reader prevents A's target from being reused. Repeated exact joins
  // leave A current and B's already-completed target independently owned.
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_TRUE(fusedB.HasCompletedResult());
  EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 1U);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{sourceA});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputAHandle);

  // An occupied publication is a retained completion obligation, not a failure or
  // permission to replace A. Repeated owner reconciliation must remain idempotent.
  for (int i = 0; i < 3; ++i)
  {
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_TRUE(fusedB.HasCompletedResult());
    EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputAHandle);
  }

  readerA.Release();
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(fusedB.HasCompletedResult());
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 0U);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto& publicationB = bundle.OutputGraph()->Publication().Current();
  EXPECT_EQ(publicationB->videoSourceIdentity, std::optional{sourceB});
  EXPECT_EQ(publicationB->workTicket, std::optional{ticketB});
  EXPECT_EQ(publicationB->guiContentIdentity, guiContent);
  EXPECT_EQ(publicationB->completion, completionB);
  EXPECT_NE(publicationB->view.handle, outputAHandle);
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});
  EXPECT_EQ(state.presents, 0U);

  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, OwnerProgressiveSdrChainsExactAcceptedComposition)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  const VideoPictureIdentity source{15, 202, 15};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 22};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 22};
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
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
      {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      1.0F, 203.0F, ticket));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  state.autoComplete = false;
  auto stale = ticket;
  ++stale.identity.value;
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(stale, source, true, true));
  const auto before = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, std::nullopt, true, true));
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, source, false, true));
  EXPECT_FALSE(
      bundle.ProgressOwnerVideoComposition(ticket, VideoPictureIdentity{15, 203, 15}, true, true));
  EXPECT_EQ(state.submissions.size(), before);
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  const auto accepted = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  EXPECT_EQ(state.submissions.size(), accepted);
  auto& executor = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(executor.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(executor.HasOutputLease());
  const auto consumer = executor.CompletionToken();
  ASSERT_TRUE(consumer.IsValid());
  ASSERT_LT(state.completedValue, consumer.timelineValue);
  const TEST::NativeGraphSubmission* fusedSubmission{};
  size_t fusedSubmissions{};
  size_t completionOnlySubmissions{};
  for (size_t index = before; index < state.submissions.size(); ++index)
  {
    const auto& candidate = state.submissions[index];
    if (candidate.commandBufferCount == 1)
    {
      fusedSubmission = &candidate;
      ++fusedSubmissions;
    }
    if (candidate.commandBufferCount == 0 &&
        candidate.signalValues == std::vector<uint64_t>{consumer.timelineValue})
      ++completionOnlySubmissions;
  }
  ASSERT_EQ(fusedSubmissions, 1U);
  ASSERT_NE(fusedSubmission, nullptr);
  // The fused command signals its own completion; no separate marker follows it.
  EXPECT_EQ(completionOnlySubmissions, 0U);
  const auto& submission = *fusedSubmission;
  EXPECT_EQ(submission.commandBufferCount, 1U);
  EXPECT_TRUE(submission.waitValues.empty());
  EXPECT_TRUE(submission.waitSemaphores.empty());
  EXPECT_TRUE(submission.waitStages.empty());
  EXPECT_EQ(submission.signalValues, std::vector<uint64_t>{consumer.timelineValue});
  EXPECT_EQ(submission.signalSemaphores, std::vector<VkSemaphore>{consumer.semaphore});
  const auto observed = bundle.ObservePendingExecutionCompletion();
  ASSERT_TRUE(observed);
  EXPECT_EQ(observed->Token(), consumer);
  EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{consumer});
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(consumer));
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(executor.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(executor.HasOutputLease());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  auto foreign = consumer;
  ++foreign.executionContext.contextGeneration;
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(foreign), VulkanOwnerFrameProgress::REJECTED);
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED)
      << "fusedJoinFailure=" << coordinator->LastFusedOutputJoinFailureForDiagnostics();
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
      << "fusedFailure=" << coordinator->LastFusedOutputJoinFailureForDiagnostics()
      << " executorState=" << static_cast<int>(executor.State())
      << " outputLease=" << executor.HasOutputLease()
      << " completedResult=" << executor.HasCompletedResult()
      << " publication=" << bundle.OutputGraph()->Publication().Current().has_value();
  EXPECT_STREQ(coordinator->LastFusedOutputJoinFailureForDiagnostics(), "NONE");
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->workTicket, std::optional{ticket});
  EXPECT_EQ(executor.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(executor.HasOutputLease());
  EXPECT_FALSE(executor.HasCompletedResult());
  const auto exact = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->completion, consumer);
  EXPECT_EQ(exact->source, source);
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_FALSE(coordinator->ObservePendingFrameExecutionCompletion());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(stale));
  EXPECT_EQ(state.presents, 0U);
  // DrainBundle only progresses an already quiescing runtime.
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, OwnerProgressiveSdrChainDrainsWithoutNativeIssue)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  const VideoPictureIdentity source{15, 202, 15};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 22};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 22};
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
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
      {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      1.0F, 203.0F, ticket));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true));
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  ASSERT_TRUE(fused.CompletionToken().IsValid());
  const auto consumer = fused.CompletionToken();
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_EQ(state.outputDrawCalls, 0U); // no split SDR encoder submission
  EXPECT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.ObservePendingSdrFrameCompletion(), std::optional{consumer});
  EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{consumer});
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket))
      << "an accepted fused token is not a published output";
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, OwnerPendingSdrReleaseRequiresActualCompletion)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  const VideoPictureIdentity source{15, 202, 15};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 22};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 22};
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
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
      {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      1.0F, 203.0F, ticket));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true));
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto consumer = fused.CompletionToken();
  const auto fusedSubmissions = fused.SubmissionCount();
  ASSERT_TRUE(consumer.IsValid());
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_EQ(state.outputDrawCalls, 0U); // no split SDR encoder submission
  EXPECT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());
  ASSERT_EQ(bundle.ObservePendingSdrFrameCompletion(), std::optional{consumer});
  EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{consumer});
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions);
  auto foreign = consumer;
  ++foreign.timelineValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(foreign));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(bundle.VideoGraph()->HasOutstandingOwnership());
  EXPECT_EQ(state.presents, 0U);
  CompleteTimeline(state);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(foreign));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(bundle.ReconcileCompletedSdrVideoForOwnerWait(consumer),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  const auto completed = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->completion, consumer);
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_FALSE(coordinator->ObservePendingFrameExecutionCompletion());
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  EXPECT_FALSE(bundle.VideoGraph()->HasOutstandingOwnership())
      << "the fused executor settles the accepted video read at its exact completed token";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, consumer);
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN));
  EXPECT_FALSE(bundle.VideoGraph()->HasOutstandingOwnership())
      << "the ordinary runtime owner polls the exact completed video read";
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions)
      << "owner retirement of the completed source must not duplicate the output transaction";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, consumer);
  EXPECT_EQ(state.presents, 0U);
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, OwnerSdrCompositionContinuationOnlyAdvancesToExactOutput)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  const VideoPictureIdentity source{15, 202, 15};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 22};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 22};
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
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
      {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      1.0F, 203.0F, ticket));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  state.autoComplete = false;
  auto staleAdmission = ticket;
  ++staleAdmission.identity.value;
  const auto beforeAdmission = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(staleAdmission));
  for (const auto wrong : {VideoPictureIdentity{16, 202, 15}, VideoPictureIdentity{15, 203, 15},
                           VideoPictureIdentity{15, 202, 16}})
    EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, wrong));
  EXPECT_EQ(state.submissions.size(), beforeAdmission);
  EXPECT_EQ(state.presents, 0U);
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  const auto admittedSubmissions = state.submissions.size();
  EXPECT_GT(admittedSubmissions, beforeAdmission);
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_EQ(state.submissions.size(), admittedSubmissions);
  const auto pending = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(pending);
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  ASSERT_TRUE(coordinator->CanReconcileAcceptedSdrVideo(bundle.Generation()));
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(*pending));
  const auto before = state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*pending), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_EQ(state.lastTimelineSignalValue, before);
  CompleteTimeline(state);
  for (const auto wrong : {VideoPictureIdentity{16, 202, 15}, VideoPictureIdentity{15, 203, 15},
                           VideoPictureIdentity{15, 202, 16}})
  {
    EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*pending, wrong),
              VulkanOwnerFrameProgress::REJECTED);
    EXPECT_EQ(state.lastTimelineSignalValue, before);
    EXPECT_EQ(bundle.ObservePendingSdrFrameCompletion(), pending);
    EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(state.presents, 0U);
  }
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*pending, source),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  const auto output = *pending;
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().State(),
            VulkanFusedOutputExecutorStatus::IDLE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, output);
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(output));
  EXPECT_TRUE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*pending), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{source});
  const auto exact = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->source, source);
  EXPECT_EQ(exact->target, bundle.OutputGraph()->Publication().Current()->view.handle);
  EXPECT_EQ(exact->completion, output);
  auto stale = ticket;
  ++stale.identity.value;
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(stale));
  stale = ticket;
  ++stale.runtimeGeneration;
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(stale));
  stale = ticket;
  ++stale.presentationTargetGeneration;
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(stale));
  EXPECT_EQ(bundle.ObserveOwnerSdrVideoOutput(ticket), exact);
  EXPECT_EQ(state.presents, 0U); // observation never issues a native transaction
  EXPECT_FALSE(bundle.ObserveSubmittedNativePresentationCopyCompletion());
  using namespace KODI::VIDEO;
  struct PermitProbe
  {
    std::optional<VideoPresentationPermit> reserved;
    unsigned int begun{};
    unsigned int finished{};
    unsigned int cancelled{};
    VideoPresentationIssueResult result{VideoPresentationIssueResult::UNCERTAIN};
    VideoPresentationNativeAttemptIdentity attempt;
  } probe;
  VideoPresentationPermitCallbacks callbacks;
  callbacks.context = &probe;
  callbacks.reserveIssue = [](void* context, const VideoPresentationWorkTicket& work,
                              const VideoPresentationOutputIdentity& identity,
                              uint64_t feedback) -> std::optional<VideoPresentationPermit>
  {
    auto& p = *static_cast<PermitProbe*>(context);
    VideoPresentationPermit permit;
    permit.identity = {work.identity.authorityGeneration, 100};
    permit.workTicket = work;
    permit.workTicketIdentity = work.identity;
    permit.source = work.source;
    permit.handle = work.handle;
    permit.timelineGeneration = work.timelineGeneration;
    permit.schedulerLifecycleGeneration = work.schedulerLifecycleGeneration;
    permit.workTicketAuthorityGeneration = work.identity.authorityGeneration;
    permit.rendererLifecycleGeneration = work.rendererLifecycleGeneration;
    permit.rendererExecutionGeneration = work.rendererExecutionGeneration;
    permit.runtimeOwnerIdentity = work.runtimeOwnerIdentity;
    permit.runtimeGeneration = work.runtimeGeneration;
    permit.executionContextGeneration = work.executionContextGeneration;
    permit.presentationTargetGeneration = work.presentationTargetGeneration;
    permit.presentationTargetIdentity = work.presentationTargetIdentity;
    permit.output = identity;
    permit.feedbackId = feedback;
    p.reserved = permit;
    return permit;
  };
  callbacks.beginIssue = [](void* context, const VideoPresentationPermit& permit) noexcept
  {
    auto& p = *static_cast<PermitProbe*>(context);
    ++p.begun;
    return p.reserved == std::optional{permit};
  };
  callbacks.finishIssue = [](void* context, const VideoPresentationPermit&,
                             VideoPresentationIssueResult result,
                             const VideoPresentationNativeAttemptIdentity& attempt) noexcept
  {
    auto& p = *static_cast<PermitProbe*>(context);
    ++p.finished;
    p.result = result;
    p.attempt = attempt;
  };
  callbacks.cancelIssue = [](void* context, const VideoPresentationPermit&) noexcept
  { ++static_cast<PermitProbe*>(context)->cancelled; };
  VulkanWaylandNativeFeedbackOwner feedback;
  feedback.beginIssue = [](const VulkanWaylandPresentOperationIdentity&, bool& created)
  {
    created = true;
    return true;
  };
  const auto expectedPermitOutput =
      MakeSdrVideoPresentationOutputIdentity(*bundle.OutputGraph()->Publication().Current());
  ASSERT_TRUE(expectedPermitOutput);
  state.acquireResult = VK_NOT_READY;
  const auto deferred = bundle.PresentCompletedOutputForPresentationTarget(
      {bundle.OutputPresentationTargetGeneration()}, bundle.OutputPresentationTargetIdentity(),
      4401, {}, callbacks, 0, nullptr, {}, {}, feedback);
  EXPECT_EQ(deferred.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK);
  EXPECT_FALSE(probe.reserved);
  EXPECT_EQ(probe.begun, 0U);
  EXPECT_EQ(probe.finished, 0U);
  EXPECT_EQ(state.presents, 0U);
  state.acquireResult = VK_SUCCESS;
  const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
      {bundle.OutputPresentationTargetGeneration()}, bundle.OutputPresentationTargetIdentity(),
      4401, {}, callbacks, 0, nullptr, {}, {}, feedback);
  ASSERT_EQ(receipt.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(receipt.submittedVideoWorkTicket, std::optional{ticket});
  ASSERT_TRUE(probe.reserved);
  EXPECT_EQ(probe.reserved->workTicket, ticket);
  EXPECT_EQ(probe.reserved->output, *expectedPermitOutput);
  EXPECT_EQ(probe.reserved->feedbackId, 4401U);
  EXPECT_EQ(probe.begun, 1U);
  EXPECT_EQ(probe.finished, 1U);
  EXPECT_EQ(probe.cancelled, 0U);
  EXPECT_EQ(probe.result, VideoPresentationIssueResult::ACCEPTED);
  EXPECT_TRUE(probe.attempt.IsValid());
  EXPECT_EQ(state.presents, 1U);
  const auto duplicate = bundle.PresentCompletedNativeFrame();
  EXPECT_NE(duplicate.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_FALSE(duplicate.submittedVideoWorkTicket);
  const auto copy = bundle.PresentationGraph()->Coordinator().ObserveSubmittedCopyCompletion();
  ASSERT_TRUE(copy);
  EXPECT_EQ(bundle.ObserveSubmittedNativePresentationCopyCompletion(), copy);
  const auto dependency = bundle.ObservePendingExecutionCompletion();
  ASSERT_TRUE(dependency);
  const auto marker = dependency->Token();
  ASSERT_NE(copy->presentationGeneration, 0U);
  EXPECT_EQ(marker.presentationGeneration, 0U);
  auto projectedCopy = *copy;
  projectedCopy.presentationGeneration = 0;
  ASSERT_EQ(marker, projectedCopy);
  EXPECT_EQ(bundle.ObserveSubmittedSdrCopyForExecutionCompletion(marker), copy);
  EXPECT_TRUE(bundle.CanDeferSubmittedSdrCopyCompletion(marker));
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(*copy));
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(output));
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(VulkanCompletionToken{}));
  auto foreign = marker;
  ++foreign.timelineValue;
  EXPECT_FALSE(bundle.ObserveSubmittedSdrCopyForExecutionCompletion(foreign));
  ++foreign.queue.index;
  foreign.timelineValue = marker.timelineValue;
  EXPECT_FALSE(bundle.ObserveSubmittedSdrCopyForExecutionCompletion(foreign));
  foreign = *copy;
  ++foreign.presentationGeneration;
  EXPECT_FALSE(bundle.ObserveSubmittedSdrCopyForExecutionCompletion(foreign));
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  // Early callback settlement must preserve the exact accepted dependency.
  EXPECT_TRUE(bundle.CanDeferSubmittedSdrCopyCompletion(marker));
  EXPECT_EQ(bundle.ObserveSubmittedSdrCopyForDeferredSettlement(), copy);
  EXPECT_FALSE(bundle.ObserveCompletedSubmittedSdrCopyForDeferredSettlement());
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ObserveCompletedSubmittedSdrCopyForDeferredSettlement(), copy);
  EXPECT_EQ(bundle.ObserveSubmittedNativePresentationCopyCompletion(), copy);
  const auto settlement = bundle.ObserveSubmittedSdrCopyForExecutionCompletion(marker);
  ASSERT_EQ(settlement, copy);
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(marker));
  ASSERT_TRUE(bundle.ReconcileCompletedNativePresentationCopy(*settlement));
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_FALSE(bundle.ObserveSubmittedNativePresentationCopyCompletion());
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(marker));
  EXPECT_FALSE(bundle.ObserveSubmittedSdrCopyForDeferredSettlement());
  EXPECT_FALSE(bundle.ObserveCompletedSubmittedSdrCopyForDeferredSettlement());
  EXPECT_FALSE(bundle.ObserveSubmittedSdrCopyForExecutionCompletion(marker));
  ASSERT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());

  // A new immutable SDR GUI publication can compose the same exact video
  // source on the independent owner. It does not require a new media ticket.
  const auto firstFusedSubmissionCount = bundle.OutputGraph()->FusedExecutor().SubmissionCount();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), firstFusedSubmissionCount);
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(staleAdmission));
  // The selected-source continuation cannot consume GUI-only refresh demand.
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), firstFusedSubmissionCount);
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  const auto refreshOutput = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(refreshOutput);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().State(), VulkanFusedOutputExecutorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*refreshOutput, source),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), firstFusedSubmissionCount + 1);
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{source});
  ASSERT_TRUE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(state.presents, 1U); // no presentation permission was created by the refresh
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  state.presentFenceStatus = VK_SUCCESS;
  ASSERT_EQ(bundle.WaitForFinalShutdownPresentationRelease(),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 1U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, OwnerSdrContinuationRejectsQuiescingRuntime)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  const VideoPictureIdentity source{15, 202, 15};
  const auto ticket = MakeBuilderWorkTicket(bundle, source, 0, 22, 202);
  ASSERT_TRUE(ticket.IsValid());
  const KODI::VIDEO::GuiCompositionColorDomain sdrVideoDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
                                 sdrVideoDomain, 1.0F, 203.0F, ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(input.videoFrame->IsValid());
  ASSERT_EQ(input.videoFrame->workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  state.autoComplete = false;
  VulkanVideoAdmissionObservation admission;
  const auto initialAdvance = coordinator->ProgressAccepted(input, 1, &admission);
  ASSERT_EQ(initialAdvance, VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "first video admission decision="
      << coordinator->LastCompositionDecisionForDiagnostics()
      << " rejection=" << static_cast<int>(admission.rejection)
      << " frameValid=" << input.videoFrame->IsValid()
      << " frameHasTicket=" << input.videoFrame->workTicket.has_value()
      << " compositionExtent=" << bundle.CompositionGraph()->Extent().width << 'x'
      << bundle.CompositionGraph()->Extent().height
      << " outputExtent=" << bundle.OutputGraph()->Targets().Extent().width << 'x'
      << bundle.OutputGraph()->Targets().Extent().height
      << " requestedExtent=" << input.outputTransform.outputWidth << 'x'
      << input.outputTransform.outputHeight;
  const auto pending = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(pending);
  ASSERT_TRUE(coordinator->CanReconcileAcceptedSdrVideo(bundle.Generation()));
  CompleteTimeline(state);
  ASSERT_TRUE(bundle.BeginQuiesce());
  const auto before = state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*pending), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*pending));
  EXPECT_EQ(state.lastTimelineSignalValue, before);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

// Quiescence drains both bounded fused VIDEO_GUI executions through their exact
// GPU completions. The former separate composition/output owners are not present on this path.
TEST_F(VulkanNativeRuntimeBuilderTest,
       VideoGuiFusedSdrAcceptedWorkDrainsBeforePhysicalRuntimeReplacement)
{
  for (const int scenario : {0, 1, 2})
  {
  SCOPED_TRACE(scenario == 0 ? "playback stop" : scenario == 1 ? "physical runtime replacement"
                                                               : "runtime shutdown");
  TEST::NativeGraphState state;
  ScopedVideoGraphAttachState attachState;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 3);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  ASSERT_TRUE(bundle.OutputPolicy());
  auto& videoPublication =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
          *bundle.VideoGraph())
          .Publication();

  const VideoPictureIdentity source{15, 200, 15};
  const VideoPictureIdentity sourceB{15, 201, 15};
  const auto ticket = MakeBuilderWorkTicket(bundle, source, 0, 20, 200);
  const auto ticketB = MakeBuilderWorkTicket(bundle, sourceB, 1, 21, 201);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(ticketB.IsValid());
  const KODI::VIDEO::GuiCompositionColorDomain sdrVideoDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 20, 0,
                                 sdrVideoDomain, 1.0F, 203.0F, ticket));
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceB, 21, 1,
                                 sdrVideoDomain, 1.0F, 203.0F, ticketB));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(input.videoFrame->IsValid());
  ASSERT_EQ(input.videoFrame->workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));

  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_FALSE(fused.HasVideoLease());
  ASSERT_TRUE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_FALSE(fused.HasGuiLease());
  ASSERT_TRUE(bundle.GuiGraph()->Targets().HasOutstandingOwnership());
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  ASSERT_EQ(coordinator->InputVideoSourceForDiagnostics(), std::optional{source});
  ASSERT_EQ(coordinator->InputVideoWorkTicketForDiagnostics(), std::optional{ticket});

  auto inputB = GuiOnlyFrameInput(bundle);
  inputB.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  inputB.videoExpected = true;
  inputB.videoFrame = MakeCanonicalVideoFrame(bundle, sourceB);
  ASSERT_TRUE(inputB.videoFrame->IsValid());
  ASSERT_EQ(inputB.videoFrame->workTicket, std::optional{ticketB});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, inputB.videoFrame));
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticketB, sourceB));
  ASSERT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
  auto& fusedB = *bundle.OutputGraph()->FusedExecutor(1);
  ASSERT_EQ(fusedB.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completionB = fusedB.CompletionToken();
  ASSERT_TRUE(completionB.IsValid());
  ASSERT_GT(completionB.timelineValue, completion.timelineValue);
  ASSERT_TRUE(bundle.GuiGraph()->Targets().HasOutstandingOwnership());
  ASSERT_TRUE(videoPublication.HasOutstandingReadOwnership());

  if (scenario == 0)
  {
    // Stop closes video admission immediately, then the detach-drain owner observes both exact
    // completions before releasing the producer graph.
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
    EXPECT_FALSE(bundle.DetachVideoGraph());
    EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
    EXPECT_EQ(fused.CompletionToken(), completion);
    EXPECT_EQ(fusedB.CompletionToken(), completionB);
    state.completedValue = completionB.timelineValue;
    bundle.ProgressNativeVideoGraphDetach();
    EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 0U);
    EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership());
    ASSERT_TRUE(bundle.DetachVideoGraph());
    ASSERT_TRUE(bundle.BeginQuiesce());
  }
  else
  {
    if (scenario == 1)
    {
      // Both completions remain outstanding when the exact physical replacement owner asks
      // the predecessor to quiesce. The successor cannot inherit either command or resource lease.
      const KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessor{
          bundle.OwnerInstanceIdentity(), bundle.Generation()};
      const KODI::VIDEO::PresentationTargetUseCorrelation correlation{
          KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
          bundle.OutputPresentationTargetIdentity()};
      ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::BeginQuiesceForPhysicalReplacement(
          bundle, predecessor, correlation));
    }
    else
      ASSERT_TRUE(bundle.BeginQuiesce());

    EXPECT_FALSE(bundle.IsQuiescent());
    EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
    EXPECT_EQ(fused.CompletionToken(), completion);
    EXPECT_EQ(fusedB.State(), VulkanFusedOutputExecutorStatus::PENDING);
    EXPECT_EQ(fusedB.CompletionToken(), completionB);
    EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
    EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(completion),
              VulkanOwnerFrameProgress::REJECTED);
    EXPECT_EQ(state.presents, 0U);
  }

  ASSERT_TRUE(DrainBundle(bundle, state));
  EXPECT_GE(state.completedValue, completion.timelineValue);
  EXPECT_TRUE(bundle.IsQuiescent());
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_EQ(fusedB.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 0U);
  if (scenario != 0)
  {
    EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership());
  }
  EXPECT_FALSE(fused.HasVideoLease());
  EXPECT_FALSE(fused.HasGuiLease());
  EXPECT_FALSE(fused.HasOutputLease());
  EXPECT_FALSE(fused.HasCompletedResult());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlySdrCompletedBWaitsForPublishedAWithoutReader)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  // Publish A without acquiring a reader. Native presentation may not yet have
  // admitted a read, and absence of a reader does not make occupancy an error.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  for (unsigned int pass = 0;
       pass < 8 && coordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING; ++pass)
  {
    CompleteTimeline(state);
    static_cast<void>(coordinator->Reconcile());
  }
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto a = bundle.OutputGraph()->Publication().Current()->view.handle;
  ASSERT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 0U);
  ASSERT_TRUE(bundle.OutputGraph()->Targets().HasFreeTarget());

  // B completes on its own fused output target, but A still owns the mailbox.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  for (unsigned int pass = 0; pass < 8; ++pass)
  {
    CompleteTimeline(state);
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING)
        << "ordinary zero-reader publication contention must not become OUTPUT_FAILED";
  }
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::COMPLETE);
  EXPECT_TRUE(fused.HasCompletedResult());
  const auto bOutput = fused.OutputHandle();
  EXPECT_TRUE(bOutput.IsValid());
  EXPECT_NE(bOutput, a);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, a);
  EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 0U);

  // Only explicit exact A retirement opens publication capacity for B.
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasCompletedResult());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto b = bundle.OutputGraph()->Publication().Current()->view.handle;
  EXPECT_EQ(b, bOutput);
  EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 0U);
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, SdrFrameCompletionObservationTracksIssuedStages)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completion = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(completion);
  EXPECT_EQ(*completion, fused.CompletionToken());
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_EQ(bundle.ObservePendingSdrFrameCompletion(), completion);

  // A completion token identifies the fused composition/output operation; it is not
  // evidence of completion until the runtime authority polls it as complete.
  const auto before = state.lastTimelineSignalValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*completion));
  EXPECT_EQ(state.lastTimelineSignalValue, before);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, *completion);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     DeferredVideoAttachmentSurvivesCompositionCompleteOutputPending)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto outputCompletion = fused.CompletionToken();
  ASSERT_TRUE(outputCompletion.IsValid());
  ASSERT_GT(outputCompletion.timelineValue, state.completedValue);
  const auto fusedSubmissions = fused.SubmissionCount();
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());

  // The accepted GUI_ONLY work is one fused output transaction. Keep its exact GPU
  // completion pending while video graph attachment is deferred.
  ASSERT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  ASSERT_EQ(bundle.ObservePendingSdrFrameCompletion(), std::optional{outputCompletion});
  const auto outputDraws = state.outputDrawCalls;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), outputCompletion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions);

  VulkanVideoRenderer pendingRenderer(*bundle.VideoGraph(),
                                     bundle.VideoGraph()->RuntimeValidityToken());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN)
      << "pending attachment is a runtime-transition state, not a producer-capacity block";

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, outputCompletion);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);

  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  const VideoPictureIdentity source{9, 23, 9};
  const auto ticket = MakeBuilderWorkTicket(bundle, source, 0, 23, 230);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 23, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB,
                                  KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                                 1.0F, 203.0F, ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto videoInput = GuiOnlyFrameInput(bundle);
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  videoInput.videoExpected = true;
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(videoInput.videoFrame->IsValid());
  ASSERT_EQ(videoInput.videoFrame->workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoInput.videoFrame));
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto videoCompletion = fused.CompletionToken();
  ASSERT_TRUE(videoCompletion.IsValid());
  CompleteTimeline(state);
  static_cast<void>(coordinator->Reconcile());
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{source});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->workTicket, std::optional{ticket});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, videoCompletion);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ScopedExecutionGraphPinDefersDetachAndOwnerRetryDestroysAfterRelease)
{
  ScopedVideoGraphAttachState attachState;
  TEST::NativeGraphState state;
  auto built = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_NE(runtime, nullptr);
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(runtime->VideoGraph(), nullptr);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(output));
  auto lease = authority->AcquireForOutput(output);
  ASSERT_TRUE(lease);
  ASSERT_EQ(lease.Runtime(), runtime.get());
  auto pin = TEST::VulkanRuntimeExecutionAuthorityTestAccess::PinGraph(
      *authority, lease, runtime->VideoGraph());
  ASSERT_TRUE(pin);
  auto* const pinnedGraph = pin.Graph();
  ASSERT_EQ(pinnedGraph, runtime->VideoGraph());

  // Detach closes new storage-pin acquisition and returns to its existing owner retry path. The
  // current graph remains alive until this synchronous admission scope releases its pin.
  EXPECT_FALSE(runtime->DetachVideoGraph());
  EXPECT_EQ(runtime->VideoGraph(), pinnedGraph);
  EXPECT_FALSE(TEST::VulkanRuntimeExecutionAuthorityTestAccess::PinGraph(
      *authority, lease, pinnedGraph));

  pin = VulkanRuntimeExecutionAuthority::GraphLifetimePin{};
  EXPECT_TRUE(runtime->DetachVideoGraph());
  EXPECT_EQ(runtime->VideoGraph(), nullptr);
  EXPECT_EQ(lease.Runtime(), runtime.get());
  EXPECT_FALSE(authority->AcquireExecutableForOutput(output));

  // A later player can attach a fresh graph to the still-live GUI runtime after the owner retry.
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(runtime->VideoGraph(), nullptr);
  EXPECT_TRUE(runtime->DetachVideoGraph());
  authority->ClearAll("TEST_COMPLETE");
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     DeferredVideoAttachmentSurvivesCompositionCompleteOutputTargetBackpressure)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  VulkanOutputTargetLease occupiedTarget;
  ASSERT_EQ(bundle.OutputGraph()->Targets().Acquire(occupiedTarget),
            VulkanOutputTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(bundle.OutputGraph()->Targets().HasFreeTarget());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  ASSERT_FALSE(bundle.OutputGraph()->Targets().HasFreeTarget());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(fused.SubmissionCount(), 1U);
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_FALSE(bundle.VideoGraph()->HasPendingSubmission());
  EXPECT_FALSE(bundle.OutputGraph()->Targets().HasFreeTarget());

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  ASSERT_EQ(occupiedTarget.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.OutputGraph()->Targets().HasFreeTarget());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest, RuntimeQuiesceCancelsPendingVideoAttachmentExactlyOnce)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  auto* const video = bundle.VideoGraph();
  ASSERT_NE(video, nullptr);
  ASSERT_TRUE(bundle.BeginQuiesce());

  for (unsigned int i = 0; i < 16 && coordinator->HasPendingVideoGraphAttachment(); ++i)
  {
    CompleteTimeline(state);
    static_cast<void>(bundle.ProgressQuiesce());
  }
  EXPECT_EQ(video->AttachmentState(), VulkanVideoGraphAttachmentState::CANCELLED);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_FALSE(coordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
  EXPECT_EQ(attachState.imports, 1U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ActiveVideoParticipantCanDetachAndReattachWithoutRetiringGuiRuntime)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  auto* const gui = bundle.GuiGraph();
  auto* const composition = bundle.CompositionGraph();
  auto* const coordinator = bundle.FrameCoordinator();
  ASSERT_NE(gui, nullptr);
  ASSERT_NE(composition, nullptr);
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(bundle.OutputGraph(), nullptr);
  auto* const normalExecution = &bundle.OutputGraph()->FusedExecutor();
  auto* const preparationExecution = &bundle.OutputGraph()->FusedPreparationExecutor();
  ASSERT_NE(normalExecution, preparationExecution);
  EXPECT_TRUE(normalExecution->VideoProviderMatches(nullptr));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(nullptr));
  EXPECT_EQ(preparationExecution->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_EQ(preparationExecution->SubmissionCount(), 0U);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_TRUE(bundle.AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_TRUE(normalExecution->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);

  // Model Stop arriving while a runtime-owned GUI/composition transaction is still in flight.
  // Detachment must close new video admission, retain the exact graph while it owns frame state,
  // and succeed only after that existing transaction reaches its normal completion boundary.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(gui->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(normalExecution->State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completion = normalExecution->CompletionToken();
  const auto outputHandle = normalExecution->OutputHandle();
  const auto submissions = normalExecution->SubmissionCount();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_TRUE(outputHandle.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  ASSERT_FALSE(bundle.DetachVideoGraph());
  EXPECT_EQ(normalExecution->CompletionToken(), completion);
  EXPECT_EQ(normalExecution->OutputHandle(), outputHandle);
  EXPECT_EQ(normalExecution->SubmissionCount(), submissions);
  EXPECT_EQ(normalExecution->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(normalExecution->HasOutputLease());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_TRUE(normalExecution->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(bundle.VideoGraph()));
  auto inFlightStatus = VulkanRuntimeFrameCoordinatorStatus::PENDING;
  for (unsigned int attempt = 0;
       attempt < 8 && inFlightStatus != VulkanRuntimeFrameCoordinatorStatus::COMPLETE; ++attempt)
  {
    CompleteTimeline(state);
    inFlightStatus = coordinator->Reconcile();
  }
  ASSERT_EQ(inFlightStatus, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(normalExecution->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(normalExecution->HasOutputLease());
  EXPECT_FALSE(normalExecution->HasPendingCompletionToken());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  ASSERT_TRUE(bundle.DetachVideoGraph());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(normalExecution->SubmissionCount(), submissions);
  state.autoComplete = true;
  EXPECT_TRUE(normalExecution->VideoProviderMatches(nullptr));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(nullptr));
  EXPECT_EQ(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.GuiGraph(), gui);
  EXPECT_EQ(bundle.CompositionGraph(), composition);
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(&bundle.OutputGraph()->FusedExecutor(), normalExecution);
  EXPECT_EQ(&bundle.OutputGraph()->FusedPreparationExecutor(), preparationExecution);
  EXPECT_EQ(preparationExecution->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(preparationExecution->HasVideoLease());
  EXPECT_FALSE(preparationExecution->HasOutputLease());

  // The retained GUI/composition authorities remain able to accept GUI-only work.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  // A later player gets a fresh graph in the same still-active GUI runtime.
  ASSERT_TRUE(bundle.AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_TRUE(normalExecution->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(attachState.imports, 2U);
  ASSERT_TRUE(bundle.DetachVideoGraph());
  EXPECT_TRUE(normalExecution->VideoProviderMatches(nullptr));
  EXPECT_TRUE(preparationExecution->VideoProviderMatches(nullptr));
  EXPECT_EQ(&bundle.OutputGraph()->FusedExecutor(), normalExecution);
  EXPECT_EQ(&bundle.OutputGraph()->FusedPreparationExecutor(), preparationExecution);
  EXPECT_EQ(preparationExecution->SubmissionCount(), 0U);

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PendingVideoAttachmentIsCancelledWhenRuntimeGenerationChanges)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  const auto submissionCount = fused.SubmissionCount();

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  auto* const video = bundle.VideoGraph();
  const auto oldGeneration = bundle.Generation();
  ASSERT_TRUE(bundle.Reset(800, 600));
  ASSERT_NE(bundle.Generation(), oldGeneration);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(fused.SubmissionCount(), submissionCount)
      << "generation reset must not duplicate or silently replace accepted GPU work";

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(video->AttachmentState(), VulkanVideoGraphAttachmentState::CANCELLED);
  EXPECT_FALSE(video->RuntimeValidityToken()->load(std::memory_order_acquire));
  EXPECT_NE(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Retire());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlySdrOutputSubmitsWithExactPendingCompositionTimelineWait)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  auto* const coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  auto input = GuiOnlyFrameInput(bundle);
  input.realizationGeneration = 0;
  EXPECT_EQ(coordinator->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::WAITING_FOR_REALIZATION);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.outputDrawCalls, 0U);

  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_NE(input.realizationGeneration, 0U);

  state.autoComplete = false;
  const auto firstSubmission = state.submissions.size();
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  const auto fusedSubmissions = fused.SubmissionCount();
  // Exercise the ordinary renderer-owner route, not just the coordinator API. Fused
  // composition/output must be admitted as one operation without an intermediate target or
  // producer timeline.
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 804));
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::GUI_ONLY);
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions + 1);
  const auto submissionsAfterAdmission = state.submissions.size();
  EXPECT_GT(submissionsAfterAdmission, firstSubmission);
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_EQ(state.outputDrawCalls, 0U); // no split SDR encoder submission
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(state.submissions.size(), submissionsAfterAdmission)
      << "pending reconciliation must not issue duplicate fused work";
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current())
      << "submission is not completion or output publication";
  EXPECT_EQ(state.presents, 0U)
      << "GPU completion observation does not grant native presentation authority";

  CompleteTimeline(state);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 805));
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(fused.HasOutputLease());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(state.submissions.size(), submissionsAfterAdmission);
  EXPECT_EQ(state.presents, 0U);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PresentRenderSdrObservationStopsAfterOnePendingCoordinatorReconcile)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1201));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlySdr());
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  const auto fusedSubmissions = fused.SubmissionCount();

  const auto queriesBefore = state.counterQueries;
  const auto submissionsBefore = state.submissions.size();
  const auto observation = bundle.ReconcilePendingGuiOnlySdrForPresentRender(1202);

  ASSERT_TRUE(observation);
  EXPECT_EQ(*observation, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_GT(state.counterQueries, queriesBefore)
      << "the one bounded observation must query the submitted fused completion";
  EXPECT_LE(state.counterQueries, queriesBefore + 4)
      << "one observation must not become a retry/poll loop";
  EXPECT_EQ(state.submissions.size(), submissionsBefore)
      << "a still-pending dependency must not resubmit work";
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U)
      << "completion observation alone has no native presentation authority";

  CompleteTimeline(state);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1203));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       FirstCandidateSdrCancellationDrainsPendingFusedOutputWithoutPublication)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                   12401));
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlySdr());
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());
  const auto completion = fused.CompletionToken();
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_TRUE(outputHandle.IsValid());

  const auto identity = bundle.OutputPresentationTargetIdentity();
  const KODI::VIDEO::PresentationTargetInstance candidateTarget{
      identity, {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
      401, 402, {bundle.OwnerInstanceIdentity(), bundle.Generation()}, candidateTarget};
  ASSERT_TRUE(binding.IsValid());
  EXPECT_EQ(bundle.ObserveFirstCandidateGuiOnlySdr(binding, 12402),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::PENDING});

  // Supersession revokes use immediately but cannot release an output lease before the exact
  // fused GPU completion. The owner must later observe that completion and retire the result.
  auto staleBinding = binding;
  ++staleBinding.feedbackProvenance;
  EXPECT_FALSE(bundle.CancelFirstCandidateGuiOnlySdr(staleBinding));
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  ASSERT_TRUE(bundle.CancelFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);

  const auto pending = bundle.ReconcilePendingGuiOnlySdrForPresentRender(12403);
  ASSERT_TRUE(pending);
  EXPECT_EQ(*pending, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  state.completedValue = completion.timelineValue;
  const auto retired = bundle.ReconcilePendingGuiOnlySdrForPresentRender(12404);
  ASSERT_TRUE(retired);
  EXPECT_EQ(*retired, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     FirstCandidateSdrObservationHoldsExactOutputUntilAuthorizedFinalization)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                   1241));
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlySdr());
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused.HasOutputLease());

  const auto identity = bundle.OutputPresentationTargetIdentity();
  const KODI::VIDEO::PresentationTargetInstance candidateTarget{
      identity, {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
      41, 42,
      {bundle.OwnerInstanceIdentity(), bundle.Generation()},
      candidateTarget};
  ASSERT_TRUE(binding.IsValid());
  const auto submits = state.submissions.size();
  const auto pendingPolls = state.counterQueries;
  const auto acceptedCompletion = fused.CompletionToken();
  ASSERT_TRUE(acceptedCompletion.IsValid());
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1242),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.counterQueries, pendingPolls + 1)
      << "only the issued fused command is polled";
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));

  auto mismatchedBinding = binding;
  ++mismatchedBinding.feedbackProvenance;
  EXPECT_FALSE(bundle.FrameCoordinator()->CanObserveFirstCandidateGuiOnlySdr(mismatchedBinding));
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(mismatchedBinding, 12421),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.counterQueries, pendingPolls + 1);
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_TRUE(fused.HasOutputLease());
  EXPECT_EQ(fused.CompletionToken(), acceptedCompletion);

  // The exact already-issued fused output becomes available. Fused completion and its exact
  // binding transfer directly into candidate-owned publication; there is no physical
  // composition target or separate held-output finalization stage.
  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1243),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  auto* const candidatePublication =
      bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(candidatePublication, nullptr);
  ASSERT_TRUE(candidatePublication->Current());
  EXPECT_TRUE(candidatePublication->Current()->IsValid());
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);

  const auto heldPolls = state.counterQueries;
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 12431),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.counterQueries, heldPolls)
      << "an exact candidate publication is observed without another GPU poll";
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(mismatchedBinding, 12432),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto exactHandle = candidatePublication->Current()->view.handle;
  const auto exactCompletion = candidatePublication->Current()->completion;
  EXPECT_EQ(exactCompletion, acceptedCompletion);
  EXPECT_FALSE(bundle.FrameCoordinator()->AdoptPublishedFirstCandidateGuiOnlySdr(mismatchedBinding));
  EXPECT_FALSE(bundle.FrameCoordinator()->AdoptPublishedFirstCandidateGuiOnlySdr(binding));
  ASSERT_TRUE(candidatePublication->Current());
  EXPECT_EQ(candidatePublication->Current()->view.handle, exactHandle);
  EXPECT_EQ(candidatePublication->Current()->completion, exactCompletion);
  EXPECT_EQ(state.counterQueries, heldPolls);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current())
      << "candidate output must never become visible in the generic SDR publication mailbox";
  ASSERT_TRUE(candidatePublication->Current());
  EXPECT_TRUE(candidatePublication->Current()->IsValid());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);

  // The ordinary feedbackId=0 path has no visibility of the candidate-owned result.
  EXPECT_EQ(bundle.PresentCompletedNativeFrame().presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  // Only the exact candidate binding reaches the shared target-qualified SDR presenter.
  const auto candidateAttempt = bundle.PresentCompletedOutputForPresentationTarget(
      {candidateTarget.generation.value}, candidateTarget.identity, 9001, {}, {}, 1245, &binding);
  EXPECT_EQ(candidateAttempt.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.acquisitions, 1U);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(candidatePublication->ReaderCount(), 1U);

  const auto candidateHandle = candidatePublication->Current()->view.handle;
  const auto incompleteCopyTimeline = state.lastTimelineSignalValue;
  ASSERT_GT(incompleteCopyTimeline, state.completedValue);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1246));
  EXPECT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(candidatePublication->ReaderCount(), 1U)
      << "an unresolved presentation-copy consumer retains the exact candidate output";
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(candidateHandle.slot),
            VulkanOutputTargetState::COMPLETE);

  // Model the exact already-issued copy completion. This only releases the consumer; candidate
  // retirement remains a separate owner decision after matching first-presentation feedback.
  state.completedValue = incompleteCopyTimeline;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1247));
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(candidatePublication->ReaderCount(), 0U);
  ASSERT_TRUE(candidatePublication->Current());
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(candidateHandle.slot),
            VulkanOutputTargetState::COMPLETE);

  // After the owner receives a matching DISCARDED result, the FPA may authorize a fresh exact
  // attempt. The same completed output is reusable only because its first copy reader completed;
  // this candidate-only route is still distinct from generic feedbackId=0 presentation.
  const auto retry = bundle.PresentCompletedOutputForPresentationTarget(
      {candidateTarget.generation.value}, candidateTarget.identity, 9002, {}, {}, 1248, &binding);
  EXPECT_EQ(retry.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.acquisitions, 2U);
  EXPECT_EQ(state.presents, 2U);
  EXPECT_EQ(candidatePublication->ReaderCount(), 1U);
  const auto retryCopyTimeline = state.lastTimelineSignalValue;
  ASSERT_GT(retryCopyTimeline, state.completedValue);
  state.completedValue = retryCopyTimeline;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1249));
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_EQ(candidatePublication->ReaderCount(), 0U);

  ASSERT_TRUE(bundle.CancelFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(candidateHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       FirstCandidateSdrAdoptionRequiresCompletedUnreadExactOutput)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 3);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  ASSERT_EQ(bundle.FrameCoordinator()->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(bundle.FrameCoordinator()->Reconcile(12501),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto predecessorOutputHandle =
      bundle.OutputGraph()->Publication().Current()->view.handle;
  const auto predecessorGuiIdentity =
      bundle.OutputGraph()->Publication().Current()->guiContentIdentity;
  ASSERT_TRUE(predecessorGuiIdentity);

  const auto targetIdentity = bundle.OutputPresentationTargetIdentity();
  const KODI::VIDEO::PresentationTargetInstance candidateTarget{
      targetIdentity, {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const VulkanFirstCandidateSdrBinding binding{
      1251, 1252, {bundle.OwnerInstanceIdentity(), bundle.Generation()}, candidateTarget};
  ASSERT_TRUE(binding.IsValid());
  EXPECT_FALSE(bundle.IsFirstCandidateGuiOnlySdrOutputReady(binding));
  EXPECT_TRUE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(binding));

  VulkanCompletedSdrOutputReadLease ordinaryReader;
  ASSERT_TRUE(bundle.OutputGraph()->Publication().AcquireRead(ordinaryReader));
  EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 1U);
  EXPECT_FALSE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.AdoptPublishedFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.IsFirstCandidateGuiOnlySdrOutputReady(binding));
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, predecessorOutputHandle);
  EXPECT_EQ(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding), nullptr);
  EXPECT_EQ(bundle.PresentCompletedOutputForPresentationTarget(
                candidateTarget.generation, candidateTarget.identity, 1253, {}, {}, 1254, &binding)
                .presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);

  // Begin a real newer GUI transaction while the older generic publication remains retained.
  // Its accepted output must not make that old publication eligible for this candidate.
  state.autoComplete = false;
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_FALSE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(binding))
      << "a generic output cannot be adopted while another coordinator transaction is pending";
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, predecessorOutputHandle);

  CompleteTimeline(state);
  static_cast<void>(bundle.FrameCoordinator()->Reconcile(1255));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "the completed newer output remains coordinator-owned while the old publication exists";
  EXPECT_FALSE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(binding));
  ordinaryReader.Release();
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_EQ(bundle.FrameCoordinator()->Reconcile(1256),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto exactGuiIdentity =
      bundle.OutputGraph()->Publication().Current()->guiContentIdentity;
  ASSERT_TRUE(exactGuiIdentity);
  EXPECT_NE(exactGuiIdentity, predecessorGuiIdentity);

  ASSERT_TRUE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(binding));
  ASSERT_TRUE(bundle.AdoptPublishedFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_TRUE(bundle.IsFirstCandidateGuiOnlySdrOutputReady(binding));
  auto* const candidatePublication =
      bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(candidatePublication, nullptr);
  ASSERT_TRUE(candidatePublication->Current());
  EXPECT_EQ(candidatePublication->Current()->guiContentIdentity, exactGuiIdentity)
      << "candidate ownership preserves the exact nine-field identity of the encoded GUI "
         "snapshot, independently of the GUI graph's current snapshot";

  auto wrongTarget = binding;
  ++wrongTarget.target.identity.drawable.value;
  EXPECT_FALSE(bundle.IsFirstCandidateGuiOnlySdrOutputReady(wrongTarget));
  EXPECT_FALSE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(wrongTarget));
  auto wrongRuntime = binding;
  ++wrongRuntime.runtime.runtimeGeneration;
  EXPECT_FALSE(bundle.IsFirstCandidateGuiOnlySdrOutputReady(wrongRuntime));
  EXPECT_FALSE(bundle.CanAdoptPublishedFirstCandidateGuiOnlySdr(wrongRuntime));

  ASSERT_TRUE(bundle.CancelFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

// Regression for startup DISCARD: ordinary GUI_ONLY work can advance after the candidate's
// first native submission, occupying the second SDR output slot. A fresh first-present attempt
// must select the exact already-published candidate output, not wait for another ordinary
// output transaction whose target capacity may be exhausted.
TEST_F(VulkanNativeRuntimeBuilderTest,
     PublishedFirstCandidateSdrRemainsReadyDuringIndependentPendingGuiOutput)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  // The candidate publication owns the first output target. This scenario specifically requires
  // the independent later GUI transaction to use the second target while the candidate remains
  // retained; a one-target fixture can only prove backpressure, not concurrent pending work.
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 12491));
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlySdr());

  const KODI::VIDEO::PresentationTargetInstance target{
      bundle.OutputPresentationTargetIdentity(),
      {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
      71, 72, {bundle.OwnerInstanceIdentity(), bundle.Generation()}, target};
  ASSERT_TRUE(binding.IsValid());
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 12492),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  auto* const publication = bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(publication, nullptr);
  ASSERT_TRUE(publication->Current());
  const auto candidateHandle = publication->Current()->view.handle;

  // B is an independent later GUI_ONLY transaction. Do not finish its GPU commands: the
  // coordinator must remain PENDING, even though A's candidate-scoped publication is ready.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  const auto later = bundle.FrameCoordinator()->Advance(GuiOnlyFrameInput(bundle));
  ASSERT_EQ(later, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto submissionsBeforeObservation = state.submissions.size();
  const auto acquisitionsBeforeObservation = state.acquisitions;
  const auto presentsBeforeObservation = state.presents;

  // Wrong authority may not promote A. The matching candidate must remain ready despite B.
  auto wrong = binding;
  ++wrong.feedbackProvenance;
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(wrong, 12494),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 12495),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_NE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding), nullptr);
  ASSERT_TRUE(publication->Current());
  EXPECT_EQ(publication->Current()->view.handle, candidateHandle);
  EXPECT_EQ(state.submissions.size(), submissionsBeforeObservation)
      << "candidate observation must not resubmit unrelated GPU work";
  EXPECT_EQ(state.acquisitions, acquisitionsBeforeObservation);
  EXPECT_EQ(state.presents, presentsBeforeObservation);

  // The exact target-qualified presenter must submit the retained A even though B is pending.
  const auto retry = bundle.PresentCompletedOutputForPresentationTarget(
      {target.generation.value}, target.identity, 9102, {}, {}, 12496, &binding);
  EXPECT_EQ(retry.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.acquisitions, acquisitionsBeforeObservation + 1);
  EXPECT_EQ(state.presents, presentsBeforeObservation + 1);
  EXPECT_EQ(publication->ReaderCount(), 1U);
  EXPECT_EQ(publication->Current()->view.handle, candidateHandle);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     FirstCandidateSdrHeldOutputCancellationRetiresExactCompletedTarget)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                   1251));
  const KODI::VIDEO::PresentationTargetInstance candidateTarget{
      bundle.OutputPresentationTargetIdentity(),
      {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
      51, 52, {bundle.OwnerInstanceIdentity(), bundle.Generation()}, candidateTarget};
  ASSERT_TRUE(binding.IsValid());
  ASSERT_EQ(bundle.ObserveFirstCandidateGuiOnlySdr(binding, 12515),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::PENDING});
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(bundle.ObserveFirstCandidateGuiOnlySdr(binding, 1252),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  auto* const publication = bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(publication, nullptr);
  ASSERT_TRUE(publication->Current());
  const auto outputHandle = publication->Current()->view.handle;
  ASSERT_TRUE(outputHandle.IsValid());
  ASSERT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::COMPLETE);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  ASSERT_TRUE(bundle.BeginQuiesce());
  static_cast<void>(TEST::VulkanRuntimeBundleTestAccess::ProgressShutdownDrain(bundle, 1253));
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_EQ(state.presents, 0U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     FirstCandidateSdrPublishedOutputCancellationRetiresExactCandidateTarget)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                   1261));
  const KODI::VIDEO::PresentationTargetInstance candidateTarget{
      bundle.OutputPresentationTargetIdentity(),
      {bundle.OutputPresentationTargetGeneration()},
      KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
  const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
      61, 62, {bundle.OwnerInstanceIdentity(), bundle.Generation()}, candidateTarget};
  ASSERT_TRUE(binding.IsValid());
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1262),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  auto* const publication = bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(publication, nullptr);
  ASSERT_TRUE(publication->Current());
  const auto handle = publication->Current()->view.handle;
  ASSERT_TRUE(handle.IsValid());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  ASSERT_EQ(bundle.OutputGraph()->Targets().State(handle.slot), VulkanOutputTargetState::COMPLETE);
  const auto submissionsBeforeCancellation = state.submissions.size();

  // Exact candidate invalidation before native issue consumes the completed lease once. There is
  // no generic publication, WSI acquire, native submission, or presentation-reader release.
  ASSERT_TRUE(bundle.CancelFirstCandidateGuiOnlySdr(binding));
  EXPECT_FALSE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(handle.slot), VulkanOutputTargetState::FREE);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(state.submissions.size(), submissionsBeforeCancellation)
      << "candidate cancellation cannot submit additional GPU/native work";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PresentRenderSdrObservationPublishesCompletedOutputWithoutIssuingWsi)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1211));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlySdr());
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completion = fused.CompletionToken();
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_TRUE(outputHandle.IsValid());
  const auto submittedCommands = state.submissions.size();
  state.completedValue = completion.timelineValue;

  const auto queriesBefore = state.counterQueries;
  const auto observation = bundle.ReconcilePendingGuiOnlySdrForPresentRender(1212);

  ASSERT_TRUE(observation);
  EXPECT_EQ(*observation, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_GT(state.counterQueries, queriesBefore)
      << "the fused coordinator observes the submitted output completion";
  EXPECT_LE(state.counterQueries, queriesBefore + 4)
      << "one owner opportunity is bounded and cannot become a retry loop";
  EXPECT_EQ(state.submissions.size(), submittedCommands)
      << "reconciliation may publish the accepted output but cannot duplicate its GPU work";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current()->IsValid());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U)
      << "the caller must preserve callback pacing before invoking the existing presenter";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PresentRenderSdrPostCallbackObservationPublishesExactPendingTransactionOnce)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1231));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completion = fused.CompletionToken();
  const auto outputHandle = fused.OutputHandle();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_TRUE(outputHandle.IsValid());

  // The pre-callback opportunity sees the exact transaction still pending.
  const auto preCallbackQueries = state.counterQueries;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1232),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::PENDING});
  EXPECT_GT(state.counterQueries, preCallbackQueries);
  EXPECT_LE(state.counterQueries, preCallbackQueries + 4)
      << "the pre-callback fused owner opportunity is bounded";
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), outputHandle);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  // Model the completion provider reporting the submitted token after the callback interval;
  // no production wait or additional completion authority is involved.
  state.completedValue = completion.timelineValue;
  const auto postCallbackQueries = state.counterQueries;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1233),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  EXPECT_GT(state.counterQueries, postCallbackQueries);
  EXPECT_LE(state.counterQueries, postCallbackQueries + 4)
      << "completed fused output is observed in one bounded owner opportunity";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);

  const auto terminalQueries = state.counterQueries;
  const auto terminalSubmissions = state.submissions.size();
  EXPECT_FALSE(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1234));
  EXPECT_EQ(state.counterQueries, terminalQueries);
  EXPECT_EQ(state.submissions.size(), terminalSubmissions);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     PresentRenderSdrObservationLeavesWsiAcquirePendingAtExistingBoundary)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 1221));
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1222),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});

  state.acquireResult = VK_NOT_READY;
  const auto acquireCount = state.acquisitions;
  const auto presentation = bundle.PresentCompletedNativeFrame();

  EXPECT_EQ(state.acquisitions, acquireCount + 1);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(presentation.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK);
  EXPECT_FALSE(presentation.nativePresentOperation);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
}

namespace
{
void PublishChangedGuiContent(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state,
                              uint32_t argb)
{
  auto& frame = bundle.GuiGraph()->Frame();
  const auto before = frame.ObserveCurrentContent();
  ASSERT_TRUE(before);
  ASSERT_EQ(frame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame.RecordClear(argb), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  CompleteTimeline(state);
  ASSERT_EQ(frame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto after = frame.ObserveCurrentContent();
  ASSERT_TRUE(after);
  EXPECT_NE(after->contentGeneration, before->contentGeneration);
}
} // namespace

TEST_F(VulkanNativeRuntimeBuilderTest, OrdinaryGuiDemandSettlesExactFeedbackAndSuppressesUnchangedContent)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto* const coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  CompleteTimeline(state);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  using State = VulkanGuiPresentationDemand::State;
  ASSERT_EQ(coordinator->GuiPresentationDemand().CurrentState(), State::CLAIMED);
  ASSERT_TRUE(bundle.GuiGraph()->Frame().ObserveCurrentContent());
  EXPECT_EQ(coordinator->GuiPresentationDemand().ClaimedContentGenerationForDiagnostics(),
            bundle.GuiGraph()->Frame().ObserveCurrentContent()->contentGeneration);
  EXPECT_EQ(coordinator->GuiPresentationDemand().FeedbackIdentityForDiagnostics(), 0u);
  EXPECT_FALSE(bundle.IsCurrentOrdinaryGuiDemandSettled());
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  const auto submissions = fused.SubmissionCount();
  VulkanWaylandNativeFeedbackOwner owner;
  owner.beginIssue = [](const VulkanWaylandPresentOperationIdentity&, bool& created) {
    created = true;
    return true;
  };
  const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
      KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
      bundle.OutputPresentationTargetIdentity(), 701, {}, {}, 0, nullptr, {}, {}, owner, true);
  ASSERT_EQ(receipt.presentation, VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  ASSERT_EQ(coordinator->GuiPresentationDemand().CurrentState(), State::AWAITING_FEEDBACK);
  EXPECT_EQ(coordinator->GuiPresentationDemand().FeedbackIdentityForDiagnostics(), 701u);
  EXPECT_FALSE(bundle.IsCurrentOrdinaryGuiDemandSettled());
  CompleteTimeline(state);
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  EXPECT_EQ(fused.SubmissionCount(), submissions);
  const auto surface = bundle.WaylandTarget()->Target().Identity().surface;
  EXPECT_FALSE(bundle.ObserveOrdinaryGuiPresentationFeedback(702, surface, true));
  EXPECT_FALSE(bundle.ObserveOrdinaryGuiPresentationFeedback(701, {}, true));
  EXPECT_TRUE(bundle.ObserveOrdinaryGuiPresentationFeedback(701, surface, true));
  EXPECT_FALSE(bundle.ObserveOrdinaryGuiPresentationFeedback(701, surface, false));
  EXPECT_EQ(coordinator->GuiPresentationDemand().CurrentState(), State::PRESENTED);
  EXPECT_TRUE(bundle.IsCurrentOrdinaryGuiDemandSettled());
  const auto content = bundle.GuiGraph()->Frame().ObserveCurrentContent();
  ASSERT_TRUE(content);
  const VulkanGuiPresentationDemandIdentity changedContract{
      *content, bundle.WaylandTarget()->Target().Identity(),
      bundle.OutputTransformGeneration() + 1, bundle.RealizationGeneration()};
  EXPECT_FALSE(coordinator->GuiPresentationDemand().IsSettled(changedContract));
  for (int i = 0; i < 4; ++i)
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  EXPECT_EQ(fused.SubmissionCount(), submissions);
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  EXPECT_FALSE(bundle.IsCurrentOrdinaryGuiDemandSettled());
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  EXPECT_EQ(fused.SubmissionCount(), submissions + 1);
  EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(fused.HasOutputLease());
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, OrdinaryGuiDemandSettlesExactNativeAcquisition)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  CompleteTimeline(state);
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  const auto& output = bundle.OutputGraph()->Publication().Current();
  ASSERT_TRUE(output);
  ASSERT_TRUE(output->guiContentIdentity);
  ASSERT_TRUE(output->logicalComposition);
  const auto& target = bundle.WaylandTarget()->Target().Identity();
  const VulkanGuiPresentationDemandIdentity demand{*output->guiContentIdentity, target,
      output->outputTransformGeneration, output->realizationGeneration};
  const auto& composition = *output->logicalComposition;
  VulkanGuiPresentationDemand tracker;
  using State = VulkanGuiPresentationDemand::State;
  ASSERT_TRUE(tracker.Accept(demand, composition));
  VulkanWaylandAcquiredImage acquired{};
  acquired.index = 1;
  acquired.swapchainGeneration = target.swapchainGeneration;
  acquired.imageGeneration = 23;
  acquired.acquireSerial = 37;
  const VulkanWaylandPresentOperationIdentity operation{target.executionContext,
      target.surface.generation, target.swapchainGeneration, acquired.imageGeneration, 41};
  VulkanWaylandPresentOperation receipt{};
  receipt.identity = operation;
  receipt.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  receipt.result = VK_SUCCESS;
  auto stale = acquired;
  ++stale.imageGeneration;
  EXPECT_FALSE(tracker.BeginNativeIssue(demand, composition, stale, 701, operation));
  EXPECT_EQ(tracker.CurrentState(), State::CLAIMED);
  ASSERT_TRUE(tracker.BeginNativeIssue(demand, composition, acquired, 701, operation));
  EXPECT_FALSE(tracker.BeginNativeIssue(demand, composition, acquired, 701, operation));
  stale = acquired;
  ++stale.acquireSerial;
  EXPECT_FALSE(tracker.FinishNativeIssue(demand, composition, stale, operation, receipt));
  EXPECT_FALSE(tracker.FinishIssue(demand, composition, output->view.handle, 0, operation, receipt));
  ASSERT_TRUE(tracker.FinishNativeIssue(demand, composition, acquired, operation, receipt));
  EXPECT_EQ(tracker.CurrentState(), State::AWAITING_FEEDBACK);
  tracker.ReleaseUnissued();
  EXPECT_FALSE(tracker.ObserveFeedback(702, target.surface, true));
  EXPECT_FALSE(tracker.IsSettled(demand));
  ASSERT_TRUE(tracker.ObserveFeedback(701, target.surface, true));
  EXPECT_TRUE(tracker.IsSettled(demand));
  EXPECT_FALSE(tracker.Accept(demand, composition));

  auto successor = demand;
  ++successor.realizationGeneration;
  ASSERT_TRUE(tracker.Accept(successor, composition));
  ASSERT_TRUE(tracker.BeginNativeIssue(successor, composition, acquired, 0, operation));
  EXPECT_FALSE(tracker.FinishNativeIssue(demand, composition, acquired, operation, receipt));
  receipt.enqueue = VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED;
  ASSERT_TRUE(tracker.FinishNativeIssue(successor, composition, acquired, operation, receipt));
  EXPECT_EQ(tracker.CurrentState(), State::NONE);
  ASSERT_TRUE(tracker.Accept(successor, composition));
  ASSERT_TRUE(tracker.BeginNativeIssue(successor, composition, acquired, 0, operation));
  receipt.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  ASSERT_TRUE(tracker.FinishNativeIssue(successor, composition, acquired, operation, receipt));
  EXPECT_EQ(tracker.CurrentState(), State::NATIVE_ACCEPTED);
  EXPECT_TRUE(tracker.IsSettled(successor));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlySdrPendingSubmissionRetainsCompositionAcrossTargetPressure)
{
  const auto qualifyTargetCount = [](std::size_t targetCount) {
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr,
                                            targetCount);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    auto* const coordinator = bundle.FrameCoordinator();
    ASSERT_NE(coordinator, nullptr);
    auto& output = *bundle.OutputGraph();
    auto& publication = output.Publication();
    auto& fused = output.FusedExecutor();
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());

    // Produce and publish A through the real fused GUI/output transaction.
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    static_cast<void>(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::RENDERER_BEGIN, 810 + targetCount));
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
    const auto completionA = fused.CompletionToken();
    ASSERT_TRUE(completionA.IsValid());
    state.completedValue = completionA.timelineValue;
    static_cast<void>(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::RENDERER_BEGIN, 811 + targetCount));
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    const auto* const publicationA = publication.Current()
                                        ? &*publication.Current()
                                        : nullptr;
    ASSERT_NE(publicationA, nullptr);
    const auto handleA = publicationA->view.handle;
    ASSERT_TRUE(publicationA->guiContentIdentity);
    const auto guiA = *publicationA->guiContentIdentity;
    ASSERT_EQ(bundle.OutputGraph()->Targets().TargetCount(), targetCount);
    ASSERT_EQ(handleA.slot, 0U);
    const auto fusedSubmissionsBeforeB = fused.SubmissionCount();

    // B is a distinct immutable GUI snapshot; source provenance travels in the fused output
    // rather than through an intermediate composition image.
    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
    const auto guiB = bundle.GuiGraph()->Frame().ObserveCurrentContent();
    ASSERT_TRUE(guiB);
    ASSERT_NE(*guiB, guiA);

    // A is accepted by the real target-qualified presenter, but its exact copy completion is
    // deliberately left outstanding. Its publication read lease must keep target 0 owned.
    state.autoComplete = false;
    const auto receiptA = PresentCurrentOutput(bundle);
    ASSERT_EQ(receiptA.result, VulkanSdrWaylandPresentationResult::PRESENTED);
    ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
    ASSERT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 1U);
    ASSERT_FALSE(bundle.OutputGraph()->Publication().Retire());
    const auto aPresentationCompletion = receiptA.applicationCompletion.timelineValue;
    ASSERT_NE(aPresentationCompletion, 0U);
    EXPECT_EQ(publication.Current()->view.handle, handleA);

    // The active runtime owner gets one progression opportunity for B while A's WSI copy
    // still owns the current publication. With one output slot, admission must remain unissued;
    // with two, B may execute independently while A remains the published output.
    const auto outputDrawsBeforeB = state.fusedOutputDrawCalls;
    static_cast<void>(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::RENDERER_BEGIN, 820 + targetCount));
    VulkanOutputTargetHandle handleB;
    if (targetCount == 1)
    {
      EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
          << "no output lease was available, so B was not accepted as GPU work";
      EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
      EXPECT_FALSE(fused.HasOutputLease());
      EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionsBeforeB);
      EXPECT_EQ(state.fusedOutputDrawCalls, outputDrawsBeforeB);
      EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
      EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership())
          << "the fused route must not invent a physical intermediate to reserve B";
      ASSERT_TRUE(bundle.GuiGraph()->Frame().ObserveCurrentContent());
      EXPECT_EQ(*bundle.GuiGraph()->Frame().ObserveCurrentContent(), *guiB)
          << "the exact B content remains current for the next owner opportunity";
    }
    else
    {
      ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
      EXPECT_EQ(state.fusedOutputDrawCalls, outputDrawsBeforeB + 1);
      ASSERT_TRUE(fused.HasOutputLease());
      ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*guiB));
      handleB = fused.OutputHandle();
      ASSERT_TRUE(handleB.IsValid());
      EXPECT_EQ(handleB.slot, 1U);
      EXPECT_NE(handleB.targetGeneration, handleA.targetGeneration);
      EXPECT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 2U);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::PENDING);
      EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
      EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
    }
    EXPECT_EQ(publication.Current()->view.handle, handleA);
    EXPECT_EQ(publication.ReaderCount(), 1U);
    EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionsBeforeB + (targetCount == 2 ? 1U : 0U));

    if (targetCount == 1)
    {
      // Only A's exact copy completion frees the sole output target. The same normal owner
      // progression then admits B; no synthetic intermediate completion or pool expansion is
      // used to make the frame fit.
      ASSERT_GT(aPresentationCompletion, state.completedValue);
      state.completedValue = aPresentationCompletion;
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 830 + targetCount));
      EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
      EXPECT_EQ(publication.ReaderCount(), 0U);
      ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
      ASSERT_TRUE(fused.HasOutputLease());
      ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*guiB));
      handleB = fused.OutputHandle();
      ASSERT_TRUE(handleB.IsValid());
      EXPECT_EQ(handleB.slot, 0U);
      EXPECT_NE(handleB.targetGeneration, handleA.targetGeneration);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::PENDING);
    }
    else
    {
      // B completes while the exact A publication reader remains outstanding. The coordinator
      // retains B's completed fused result and lease; A is not overwritten or retired early.
      const auto completionB = fused.CompletionToken();
      ASSERT_TRUE(completionB.IsValid());
      ASSERT_GT(completionB.timelineValue, aPresentationCompletion);
      state.completedValue = completionB.timelineValue;
      EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_TRUE(fused.HasCompletedResult());
      EXPECT_TRUE(fused.HasGuiLeaseFor(*guiB));
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::COMPLETE);
      EXPECT_EQ(publication.Current()->view.handle, handleA);
      EXPECT_EQ(publication.ReaderCount(), 1U);

      // The presentation owner now resolves A's exact copy obligation. This is the first event
      // that permits B's already-completed result to become the current publication.
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 830 + targetCount));
      EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
    }

    if (targetCount == 1)
    {
      const auto completionB = fused.CompletionToken();
      ASSERT_TRUE(completionB.IsValid());
      state.completedValue = completionB.timelineValue;
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 831 + targetCount));
    }
    const auto* const publicationB = publication.Current() ? &*publication.Current() : nullptr;
    ASSERT_NE(publicationB, nullptr);
    EXPECT_EQ(publicationB->view.handle, handleB);
    EXPECT_EQ(publicationB->guiContentIdentity, std::optional{*guiB});
    ASSERT_TRUE(publicationB->logicalComposition);
    EXPECT_TRUE(publicationB->logicalComposition->IsValid());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
    EXPECT_FALSE(fused.HasOutputLease());
    EXPECT_EQ(fused.SubmissionCount(), fusedSubmissionsBeforeB + 1);
    EXPECT_EQ(state.fusedOutputDrawCalls, outputDrawsBeforeB + (targetCount == 2 ? 1U : 0U) +
                                                (targetCount == 1 ? 1U : 0U));
    ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot), VulkanOutputTargetState::FREE);
  };

  qualifyTargetCount(1);
  qualifyTargetCount(2);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CompletedGuiOnlySdrOutputWaitsForExactPresentationReaderThenPublishesOrCancels)
{
  for (const int scenario : {0, 1, 2, 3})
  {
    const bool cancelB = scenario != 0;
    const bool retainGuiForReplacement = scenario == 2;
    SCOPED_TRACE(scenario == 0 ? "publish completed B"
                               : scenario == 1 ? "cancel exact completed B"
                               : scenario == 2 ? "replace runtime while completed GUI B is retained"
                                               : "replace runtime while fused output B is pending");
    TEST::NativeGraphState state;
    // The two retirement cases must model the production exact WSI release witness. Without
    // swapchain-maintenance present fences, an accepted queue-present remains an unknown live
    // owner and neither final shutdown nor physical-successor quiescence may retire it.
    state.enableSwapchainMaintenance1 = cancelB;
    auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    auto* const coordinator = bundle.FrameCoordinator();
    ASSERT_NE(coordinator, nullptr);
    auto& output = *bundle.OutputGraph();
    auto& fused = output.FusedExecutor();
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());

    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18801));
    state.completedValue = state.lastTimelineSignalValue;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    auto& publication = output.Publication();
    ASSERT_TRUE(publication.Current());
    const auto handleA = publication.Current()->view.handle;
    const auto tokenA = publication.Current()->completion.timelineValue;
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessorRuntime{
        bundle.OwnerInstanceIdentity(), bundle.Generation()};
    const KODI::VIDEO::PresentationTargetUseCorrelation predecessorTarget{
        KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
        bundle.OutputPresentationTargetIdentity()};
    ASSERT_TRUE(predecessorRuntime.IsValid());
    ASSERT_TRUE(predecessorTarget.IsValid());
    ASSERT_TRUE(publication.Current()->guiContentIdentity);
    const auto guiA = *publication.Current()->guiContentIdentity;

    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
    const auto guiB = bundle.GuiGraph()->Frame().ObserveCurrentContent();
    ASSERT_TRUE(guiB);
    ASSERT_NE(*guiB, guiA);
    const auto submissionsBeforeB = fused.SubmissionCount();
    VulkanOutputTargetHandle handleB{};
    uint64_t tokenB{};
    if (retainGuiForReplacement)
    {
      // Keep B at the genuine completed-GUI / not-yet-consumed boundary. This is the only
      // state that can be retained as a reusable GUI lease for a physical successor; after a
      // fused output samples B, that read lease belongs to the fused operation and is not
      // eligible for transfer.
      ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
      ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
      ASSERT_FALSE(fused.HasOutputLease());
      EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeB);
      EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
      EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
    }
    else
    {
      // Start B while A remains published. The fused transaction owns B's exact GUI read and
      // encoded output target; no physical composition intermediate is submitted.
      state.autoComplete = false;
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 18802));
      ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
      ASSERT_TRUE(fused.HasOutputLease());
      ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*guiB));
      handleB = fused.OutputHandle();
      tokenB = fused.CompletionToken().timelineValue;
      ASSERT_NE(handleA, handleB);
      ASSERT_GT(tokenB, tokenA);
      ASSERT_EQ(fused.SubmissionCount(), submissionsBeforeB + 1);
      EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
      EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
    }

    const auto receiptA = PresentCurrentOutput(bundle);
    ASSERT_EQ(receiptA.result, VulkanSdrWaylandPresentationResult::PRESENTED);
    if (cancelB)
    {
      ASSERT_TRUE(bundle.WaylandTarget()->Target().Swapchain()->PresentFenceEnabled());
      ASSERT_EQ(state.presentFences.size(), 1U)
          << "the queued WSI present has an exact release-fence identity";
    }
    const auto copyA = receiptA.applicationCompletion.timelineValue;
    ASSERT_GT(copyA, tokenA);
    if (retainGuiForReplacement)
    {
      // Settle A's actual copy and publication reader before quiescing. The exact WSI release
      // remains queued and is separately represented by its maintenance1 present fence.
      if (bundle.PresentationGraph()->Coordinator().IsPending())
      {
        state.completedValue = copyA;
        ASSERT_EQ(bundle.PresentationGraph()->Coordinator().Reconcile().result,
                  VulkanSdrWaylandPresentationResult::PRESENTED);
      }
      ASSERT_EQ(publication.ReaderCount(), 0U);
      ASSERT_TRUE(publication.Retire());
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
                VulkanOutputTargetState::FREE);
      ASSERT_TRUE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
      ASSERT_TRUE(bundle.GuiGraph()->ObserveRetainableCurrentContent());
    }
    else
    {
      ASSERT_GT(copyA, tokenB);
      ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
      ASSERT_EQ(publication.ReaderCount(), 1U);
    }

    if (retainGuiForReplacement)
    {
      ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::BeginQuiesceForPhysicalReplacement(
          bundle, predecessorRuntime, predecessorTarget));
      ASSERT_TRUE(bundle.IsLocallyQuiescent());
      ASSERT_TRUE(bundle.LocalQuiescenceCertificate());
      ASSERT_TRUE(bundle.LocalQuiescenceCertificate()->deferredNativePresentRelease);
      ASSERT_TRUE(bundle.LocalQuiescenceCertificate()->retainedGuiContent);
      EXPECT_EQ(bundle.LocalQuiescenceCertificate()->retainedGuiContent->content, *guiB);
      EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
      EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
      EXPECT_EQ(bundle.ObserveOutstandingOwnership().gui, true);
      EXPECT_FALSE(bundle.ObserveOutstandingOwnership().composition);
      EXPECT_FALSE(bundle.ObserveOutstandingOwnership().output);
      EXPECT_FALSE(bundle.ObserveOutstandingOwnership().video);

      // The owner consumes only the exact queued WSI release witness; it does not discard the
      // retained GUI lease that the successor still needs.
      state.presentFenceStatus = VK_SUCCESS;
      EXPECT_TRUE(bundle.ProgressQuiesce());
      EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
      EXPECT_EQ(bundle.LocalQuiescenceCertificate()->retainedGuiContent->content, *guiB);
      EXPECT_TRUE(bundle.GuiGraph()->HasOutstandingOwnership());
      continue;
    }

    if (scenario == 3)
    {
      // Supersede while B's GPU work is pending. The accepted output remains owned until its
      // exact completion event; quiescence cannot pretend an unsubmitted presentation means
      // GPU idle.
      ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::BeginQuiesceForPhysicalReplacement(
          bundle, predecessorRuntime, predecessorTarget));
      static_cast<void>(bundle.ProgressQuiesce());
      EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
      EXPECT_TRUE(fused.HasOutputLease());
      EXPECT_EQ(publication.Current()->view.handle, handleA);
      EXPECT_EQ(publication.ReaderCount(), 1U);
      state.completedValue = tokenB;
      static_cast<void>(bundle.ProgressQuiesce());
      ASSERT_TRUE(fused.HasCompletedResult());
    }
    else
    {
      state.completedValue = tokenB;
      ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_TRUE(fused.HasCompletedResult());
      EXPECT_TRUE(fused.HasGuiLeaseFor(*guiB));
      ASSERT_TRUE(publication.Current());
      EXPECT_EQ(publication.Current()->view.handle, handleA);
      EXPECT_EQ(publication.ReaderCount(), 1U);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::COMPLETE);
      EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      EXPECT_TRUE(fused.HasGuiLeaseFor(*guiB));
      EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeB + 1);
    }

    if (scenario == 1)
    {
      // A completed, unpresented B is cancelled only through normal runtime quiescence. The
      // publication reader on A is still an independent blocking obligation.
      bundle.AuthorizeFinalShutdownGuiRetirement();
      ASSERT_TRUE(bundle.BeginQuiesce());
      static_cast<void>(bundle.ProgressQuiesce());
      EXPECT_TRUE(fused.HasCompletedResult());
      EXPECT_EQ(publication.Current()->view.handle, handleA);
      EXPECT_EQ(publication.ReaderCount(), 1U);
    }

    if (cancelB)
    {
      state.completedValue = copyA;
      for (unsigned int ownerStep = 0; ownerStep < 8 && !bundle.IsQuiescent(); ++ownerStep)
        static_cast<void>(bundle.ProgressQuiesce());
      if (scenario == 1)
        EXPECT_TRUE(bundle.IsQuiescent());
      else if (scenario == 3)
      {
        EXPECT_TRUE(bundle.IsLocallyQuiescent());
        const auto remaining = bundle.ObserveOutstandingOwnership();
        EXPECT_FALSE(remaining.composition);
        EXPECT_FALSE(remaining.output);
        EXPECT_FALSE(remaining.presentation);
        EXPECT_FALSE(remaining.video);
        EXPECT_FALSE(remaining.gui)
            << "B's exact GUI read was consumed by the fused output and drained before retirement";
        EXPECT_FALSE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
        EXPECT_FALSE(fused.HasGuiLeaseFor(*guiB));
      }
      EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
      EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership())
          << "retirement consumes the exact WSI release witness independently of GPU completion";
      EXPECT_EQ(publication.ReaderCount(), 0U);
      EXPECT_FALSE(publication.Current());
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
                VulkanOutputTargetState::FREE);
      if (scenario != 2)
      {
        EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                  VulkanOutputTargetState::FREE);
      }
      continue;
    }

    // A distinct GUI materialization C is required before the next producer is admitted.
    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff604020));
    const auto guiC = bundle.GuiGraph()->Frame().ObserveCurrentContent();
    ASSERT_TRUE(guiC);
    EXPECT_NE(*guiC, *guiB);
    const auto nativeSubmissionsBeforeB = state.presents;
    const auto nativeAcquisitionsBeforeB = state.acquisitions;
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18803));
    // The renderer-begin opportunity owns reconciliation and publication, not WSI issue.
    ASSERT_TRUE(publication.Current());
    EXPECT_EQ(publication.Current()->view.handle, handleB);
    EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
    EXPECT_EQ(state.presents, nativeSubmissionsBeforeB);
    EXPECT_EQ(state.acquisitions, nativeAcquisitionsBeforeB);
    EXPECT_EQ(publication.Current()->guiContentIdentity, std::optional{*guiB});
    // The next ordinary renderer owner iteration admits C as a distinct fused output while B
    // remains the exact publication selected for WSI. This preserves overlap without a physical
    // composition producer or output dependency token.
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18804));
    ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
    ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*guiC));
    EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeB + 2);
    // A distinct, exact target-qualified owner opportunity must present the published B.
    const auto bReceipt = bundle.PresentCompletedOutputForPresentationTarget(
        KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
        bundle.OutputPresentationTargetIdentity(), 18805, {}, {}, 18805);
    ASSERT_EQ(bReceipt.presentation,
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
    ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
    EXPECT_EQ(publication.Current()->view.handle, handleB);
    EXPECT_EQ(publication.ReaderCount(), 1U);
    ASSERT_TRUE(fused.HasOutputLease());
    const auto handleC = fused.OutputHandle();
    EXPECT_NE(handleC, handleB)
        << "the active fused output lease belongs to advancing C, not published B";
    ASSERT_TRUE(fused.OwnsPendingGuiReadFor(*guiC));
    EXPECT_EQ(handleC.slot, handleA.slot);
    EXPECT_NE(handleC.slotGeneration, handleA.slotGeneration)
        << "A's retired storage may be reused only with a fresh generation";
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleC.slot),
              VulkanOutputTargetState::PENDING);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_EQ(state.presents, nativeSubmissionsBeforeB + 1);
    EXPECT_FALSE(publication.Retire());
    const auto copyB = state.lastTimelineSignalValue;
    ASSERT_GT(copyB, copyA);
    state.completedValue = copyB;
    ASSERT_EQ(bundle.PresentationGraph()->Coordinator().Reconcile().result,
              VulkanSdrWaylandPresentationResult::PRESENTED);
    ASSERT_EQ(publication.ReaderCount(), 0U);
    ASSERT_TRUE(publication.Retire());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::FREE);

    // B's exact PRESENTED feedback releases the old publication. The completed C result may
    // then publish from its own fused lease and receive a separate target-qualified native use.
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18806));
    ASSERT_TRUE(publication.Current());
    EXPECT_EQ(publication.Current()->view.handle, handleC);
    EXPECT_EQ(publication.Current()->guiContentIdentity, std::optional{*guiC});
    EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    const auto nativeSubmissionsBeforeC = state.presents;
    const auto cReceipt = bundle.PresentCompletedOutputForPresentationTarget(
        KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
        bundle.OutputPresentationTargetIdentity(), 18807, {}, {}, 18807);
    ASSERT_EQ(cReceipt.presentation,
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
    EXPECT_EQ(state.presents, nativeSubmissionsBeforeC + 1);
    const auto copyC = state.lastTimelineSignalValue;
    ASSERT_GT(copyC, copyB);
    state.completedValue = copyC;
    ASSERT_EQ(bundle.PresentationGraph()->Coordinator().Reconcile().result,
              VulkanSdrWaylandPresentationResult::PRESENTED);
    ASSERT_EQ(publication.ReaderCount(), 0U);
    ASSERT_TRUE(publication.Retire());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleC.slot),
              VulkanOutputTargetState::FREE);
    EXPECT_EQ(fused.SubmissionCount(), submissionsBeforeB + 2);
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlyPqOutputSubmitsWithExactPendingCompositionTimelineWait)
{
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 0,
                                      NativeGuiTextureUploadApi(), NativeGuiDrawApi());
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.WaylandTarget());
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  ASSERT_TRUE(bundle.IsActive());
  ASSERT_NE(bundle.FrameCoordinator(), nullptr);
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);

  KODI::RENDERING::VULKAN::TEST::ScopedVulkanGuiTextureTestServices guiServices;
  NativeRuntimeGuiTexture guiTexture{0x2d};
  state.autoComplete = false;
  ASSERT_TRUE(SubmitFreshTexturedGuiFrame(bundle, state, guiTexture));

  auto input = GuiOnlyFrameInput();
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_TRUE(input.outputTransform.IsValid());
  EXPECT_EQ(input.compositionMode, VulkanCompositionMode::GUI_ONLY);
  EXPECT_FALSE(input.videoExpected);
  EXPECT_FALSE(input.videoFrame);

  const auto firstSubmission = state.submissions.size();
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  const auto fusedSubmissions = fused->SubmissionCount();
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());
  EXPECT_FALSE(bundle.PqOutputGraph()->HasExecutionCapacity(false));
  EXPECT_FALSE(bundle.PqOutputGraph()->CanAcceptComposition());
  EXPECT_TRUE(bundle.PqOutputGraph()->HasOutstandingOwnership());
  const auto completion = fused->CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  ASSERT_GT(completion.timelineValue, state.completedValue);
  const auto outputHandle = fused->OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  EXPECT_EQ(fused->SubmissionCount(), fusedSubmissions + 1);
  const auto submissionsAfterAdmission = state.submissions.size();
  EXPECT_GT(submissionsAfterAdmission, firstSubmission);
  EXPECT_FALSE(bundle.CompositionGraph()->LegacyPendingCompletionToken());
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_FALSE(fused->HasVideoLease());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused->CompletionToken(), completion);
  EXPECT_EQ(fused->OutputHandle(), outputHandle);
  EXPECT_EQ(fused->SubmissionCount(), fusedSubmissions + 1);
  EXPECT_EQ(state.submissions.size(), submissionsAfterAdmission)
      << "pending observation must not duplicate the fused PQ operation";
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  CompleteTimeline(state);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 2969));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_TRUE(bundle.PqOutputGraph()->NormalExecutionIdle());
  EXPECT_FALSE(fused->HasOutputLease());
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  EXPECT_FALSE(fused->HasVideoLease());
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  auto published = bundle.PqOutputGraph()->Publication().Take();
  ASSERT_TRUE(published);
  EXPECT_TRUE(published->IsValid());
  EXPECT_FALSE(published->source.IsValid());
  ASSERT_TRUE(published->logicalComposition);
  EXPECT_TRUE(published->logicalComposition->IsValid());
  EXPECT_EQ(published->view.handle, outputHandle);
  EXPECT_EQ(published->completion, completion);
  EXPECT_FALSE(published->videoSourceIdentity);
  EXPECT_FALSE(published->workTicket);
  EXPECT_EQ(published->candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(published->runtimeGeneration, bundle.Generation());
  EXPECT_EQ(published->realizationGeneration, bundle.SwapchainGeneration());
  EXPECT_LE(published->completion.timelineValue, state.completedValue);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused->SubmissionCount(), fusedSubmissions + 1);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(published->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlyPqPostCallbackOwnerOpportunityReconcilesOnceAndStopsWhenPending)
{
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.WaylandTarget());
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  ASSERT_TRUE(bundle.IsActive());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  state.autoComplete = false;
  auto input = GuiOnlyFrameInput();
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());
  const auto completion = fused->CompletionToken();
  ASSERT_TRUE(completion.IsValid());
  const auto outputToken = completion.timelineValue;
  ASSERT_GT(outputToken, state.completedValue);
  const auto outputHandle = fused->OutputHandle();
  ASSERT_TRUE(outputHandle.IsValid());
  const auto fusedSubmissions = fused->SubmissionCount();
  ASSERT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  // This is the single owner opportunity after the existing Wayland callback pacing interval.
  // While the exact GPU dependency is unresolved it must remain pending and submit nothing new.
  const auto submissionsBeforePendingOpportunity = state.submissions.size();
  const auto pendingObservation = bundle.ReconcilePendingGuiOnlyPqForPresentRender(9011);
  ASSERT_TRUE(pendingObservation);
  EXPECT_EQ(*pendingObservation, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(fused->CompletionToken(), completion);
  EXPECT_EQ(fused->OutputHandle(), outputHandle);
  EXPECT_EQ(fused->SubmissionCount(), fusedSubmissions);
  EXPECT_EQ(state.submissions.size(), submissionsBeforePendingOpportunity);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);

  // Completion becomes visible through the existing completion authority. A single subsequent
  // owner opportunity reconciles and publishes; it does not replay composition/PQ work.
  state.completedValue = outputToken;
  const auto submissionsBeforeCompletionOpportunity = state.submissions.size();
  const auto completedObservation = bundle.ReconcilePendingGuiOnlyPqForPresentRender(9012);
  ASSERT_TRUE(completedObservation);
  EXPECT_EQ(*completedObservation, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  const auto& publication = *bundle.PqOutputGraph()->Publication().Current();
  EXPECT_TRUE(publication.IsValid());
  EXPECT_FALSE(publication.videoSourceIdentity);
  EXPECT_EQ(publication.candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(publication.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(publication.completion.timelineValue, outputToken);
  EXPECT_EQ(publication.view.handle, outputHandle);
  ASSERT_TRUE(publication.logicalComposition);
  EXPECT_TRUE(publication.logicalComposition->IsValid());
  EXPECT_EQ(state.submissions.size(), submissionsBeforeCompletionOpportunity);
  EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_EQ(fused->SubmissionCount(), fusedSubmissions);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);

  // Repeated owner entry after the terminal transition cannot duplicate the transaction.
  const auto terminalSubmissions = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ, 9013));
  EXPECT_EQ(state.submissions.size(), terminalSubmissions);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  auto published = bundle.PqOutputGraph()->Publication().Take();
  ASSERT_TRUE(published);
  EXPECT_EQ(published->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     OwnerGuiOnlyPqSettlementReconcilesAcceptedOutputWithoutBroadProgression)
{
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.WaylandTarget());
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  ASSERT_TRUE(bundle.IsActive());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  EXPECT_FALSE(bundle.ReconcilePendingGuiOnlyPqForPresentRender(9010));
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput();
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());
  const auto outputToken = fused->CompletionToken().timelineValue;
  ASSERT_NE(outputToken, 0U);
  ASSERT_LT(state.completedValue, outputToken);
  ASSERT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  // This is the single owner opportunity after the existing Wayland callback pacing interval.
  // While the exact GPU dependency is unresolved it must remain pending and submit nothing new.
  const auto submissionsBeforePendingOpportunity = state.submissions.size();
  ASSERT_TRUE(bundle.FrameCoordinator()->HasPendingGuiOnlyPq());
  EXPECT_EQ(bundle.ReconcilePendingGuiOnlyPqForPresentRender(9011),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.submissions.size(), submissionsBeforePendingOpportunity);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);

  // Completion becomes visible through the existing completion authority. A single subsequent
  // owner opportunity reconciles and publishes; it does not replay composition/PQ work.
  state.completedValue = outputToken;
  const auto submissionsBeforeCompletionOpportunity = state.submissions.size();
  EXPECT_EQ(bundle.ReconcilePendingGuiOnlyPqForPresentRender(9012),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  const auto& publication = *bundle.PqOutputGraph()->Publication().Current();
  EXPECT_TRUE(publication.IsValid());
  EXPECT_FALSE(publication.videoSourceIdentity);
  EXPECT_EQ(publication.candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(publication.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(publication.completion.timelineValue, outputToken);
  EXPECT_EQ(state.submissions.size(), submissionsBeforeCompletionOpportunity);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);

  // Repeated owner entry after the terminal transition cannot duplicate the transaction.
  const auto terminalSubmissions = state.submissions.size();
  EXPECT_FALSE(bundle.FrameCoordinator()->HasPendingGuiOnlyPq());
  EXPECT_FALSE(bundle.ReconcilePendingGuiOnlyPqForPresentRender(9013));
  EXPECT_EQ(state.submissions.size(), terminalSubmissions);
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
}


TEST_F(VulkanNativeRuntimeBuilderTest, G5W1aNativePresentReceiptPreservesEnqueueDisposition)
{
  using Disposition = VulkanWaylandPresentEnqueueDisposition;
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  struct Case
  {
    VkResult result;
    Disposition enqueue;
  };
  const Case cases[]{
      {VK_SUCCESS, Disposition::ENQUEUED},
      {VK_ERROR_OUT_OF_DATE_KHR, Disposition::ENQUEUED},
      {VK_ERROR_OUT_OF_HOST_MEMORY, Disposition::NOT_ENQUEUED},
      {VK_ERROR_DEVICE_LOST, Disposition::UNKNOWN},
  };
  for (bool pq : {false, true})
  {
    for (const auto& test : cases)
    {
      SCOPED_TRACE(::testing::Message() << "pq=" << pq << " result=" << test.result);
      TEST::NativeGraphState state;
      state.enableSwapchainMaintenance1 = true;
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
      auto built = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                      : TEST::BuildGuiOnlyRuntime(state);
      ASSERT_TRUE(built.Succeeded());
      auto& bundle = *built.bundle;
      ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
      ASSERT_TRUE(bundle.Activate());
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
      auto input = GuiOnlyFrameInput(bundle);
      if (pq)
      {
        input.outputTransform = bundle.OutputTransform();
        input.outputTransformGeneration = bundle.OutputTransformGeneration();
      }
      state.autoComplete = false;
      ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
                VulkanRuntimeFrameCoordinatorStatus::PENDING);
      CompleteTimeline(state);
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
      ASSERT_TRUE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                     : bundle.OutputGraph()->Publication().Current().has_value());
      state.queuePresentResult = test.result;
      const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
          {bundle.OutputPresentationTargetGeneration()},
          bundle.OutputPresentationTargetIdentity(), 701, {}, {}, 0);
      ASSERT_EQ(state.presents, 1U);
      ASSERT_TRUE(receipt.nativePresentOperation);
      EXPECT_EQ(receipt.nativePresentOperation->result, test.result);
      EXPECT_EQ(receipt.nativePresentOperation->enqueue, test.enqueue);
      EXPECT_EQ(receipt.nativePresentOperation->identity.IsValid(),
                test.enqueue != Disposition::NOT_ENQUEUED);
      EXPECT_EQ(receipt.presentation,
                test.result == VK_SUCCESS ? NativeDisposition::SUBMITTED
                                          : NativeDisposition::FAILED);
      ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
    }
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, G5W1cNativeFeedbackOwnerReceivesExactAttemptAndEnqueueDisposition)
{
  using Disposition = VulkanWaylandPresentEnqueueDisposition;
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  struct Case
  {
    VkResult result;
    Disposition enqueue;
  };
  const Case cases[]{
      {VK_SUCCESS, Disposition::ENQUEUED},
      {VK_SUBOPTIMAL_KHR, Disposition::ENQUEUED},
      {VK_ERROR_OUT_OF_DATE_KHR, Disposition::ENQUEUED},
      {VK_ERROR_OUT_OF_HOST_MEMORY, Disposition::NOT_ENQUEUED},
      {VK_ERROR_DEVICE_LOST, Disposition::UNKNOWN},
  };
  for (bool pq : {false, true})
  {
    for (const auto& test : cases)
    {
      SCOPED_TRACE(::testing::Message() << "pq=" << pq << " result=" << test.result);
      TEST::NativeGraphState state;
      state.enableSwapchainMaintenance1 = true;
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
      auto built = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                      : TEST::BuildGuiOnlyRuntime(state);
      ASSERT_TRUE(built.Succeeded());
      auto& bundle = *built.bundle;
      ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
      ASSERT_TRUE(bundle.Activate());
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
      auto input = GuiOnlyFrameInput(bundle);
      if (pq)
      {
        input.outputTransform = bundle.OutputTransform();
        input.outputTransformGeneration = bundle.OutputTransformGeneration();
      }
      state.autoComplete = false;
      ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
                VulkanRuntimeFrameCoordinatorStatus::PENDING);
      CompleteTimeline(state);
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
      ASSERT_TRUE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                     : bundle.OutputGraph()->Publication().Current().has_value());
      state.queuePresentResult = test.result;
      unsigned int begins{};
      unsigned int finishes{};
      VulkanWaylandPresentOperationIdentity attempted;
      VulkanWaylandNativeFeedbackOwner owner;
      owner.beginIssue = [&](const VulkanWaylandPresentOperationIdentity& identity,
                             bool& feedbackCreated) {
        ++begins;
        EXPECT_EQ(state.presents, 0U);
        EXPECT_TRUE(identity.IsValid());
        attempted = identity;
        feedbackCreated = true;
        return true;
      };
      owner.finishIssue = [&](const VulkanWaylandPresentOperationIdentity& identity,
                              const VulkanWaylandPresentOperation& operation) {
        ++finishes;
        EXPECT_EQ(state.presents, 1U);
        EXPECT_EQ(identity, attempted);
        EXPECT_TRUE(identity.IsValid());
        EXPECT_EQ(operation.result, test.result);
        EXPECT_EQ(operation.enqueue, test.enqueue);
      };
      const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
          {bundle.OutputPresentationTargetGeneration()},
          bundle.OutputPresentationTargetIdentity(), 701, {}, {}, 0, nullptr, {}, {}, owner);
      EXPECT_EQ(begins, 1U);
      EXPECT_EQ(finishes, 1U);
      ASSERT_EQ(state.presents, 1U);
      ASSERT_TRUE(receipt.nativePresentOperation);
      EXPECT_EQ(receipt.nativePresentOperation->result, test.result);
      EXPECT_EQ(receipt.nativePresentOperation->enqueue, test.enqueue);
      EXPECT_EQ(receipt.nativePresentOperation->identity.IsValid(),
                test.enqueue != Disposition::NOT_ENQUEUED);
      EXPECT_EQ(receipt.presentation,
                (test.result == VK_SUCCESS || test.result == VK_SUBOPTIMAL_KHR)
                    ? NativeDisposition::SUBMITTED : NativeDisposition::FAILED);
      ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
    }
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, G5W1bNativeIssueHookIsExactAndSynchronous)
{
  using Disposition = VulkanWaylandPresentEnqueueDisposition;
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  using Hook = std::function<bool(const VulkanWaylandPresentOperationIdentity&)>;
  for (bool pq : {false, true})
  {
    for (bool allow : {false, true})
    {
      SCOPED_TRACE(::testing::Message() << "pq=" << pq << " allow=" << allow);
      TEST::NativeGraphState state;
      state.enableSwapchainMaintenance1 = true;
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
      auto built = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                      : TEST::BuildGuiOnlyRuntime(state);
      ASSERT_TRUE(built.Succeeded());
      auto& bundle = *built.bundle;
      ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
      ASSERT_TRUE(bundle.Activate());
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
      auto input = GuiOnlyFrameInput(bundle);
      if (pq)
      {
        input.outputTransform = bundle.OutputTransform();
        input.outputTransformGeneration = bundle.OutputTransformGeneration();
      }
      state.autoComplete = false;
      ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
                VulkanRuntimeFrameCoordinatorStatus::PENDING);
      CompleteTimeline(state);
      static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN));
      ASSERT_TRUE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                     : bundle.OutputGraph()->Publication().Current().has_value());
      unsigned calls{};
      VulkanWaylandPresentOperationIdentity witnessed;
      const Hook selected = [&](const VulkanWaylandPresentOperationIdentity& operation) {
        ++calls;
        EXPECT_EQ(state.presents, 0U);
        EXPECT_TRUE(operation.IsValid());
        witnessed = operation;
        return allow;
      };
      const Hook wrongRoute = [&](const VulkanWaylandPresentOperationIdentity&) {
        ADD_FAILURE() << "other encoding's hook must not run";
        return false;
      };
      const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
          {bundle.OutputPresentationTargetGeneration()},
          bundle.OutputPresentationTargetIdentity(), 702, {}, {}, 0, nullptr,
          pq ? wrongRoute : selected, pq ? selected : wrongRoute);
      EXPECT_EQ(calls, 1U);
      EXPECT_EQ(state.presents, allow ? 1U : 0U);
      ASSERT_TRUE(receipt.nativePresentOperation);
      EXPECT_EQ(receipt.nativePresentOperation->identity, witnessed);
      EXPECT_EQ(receipt.nativePresentOperation->enqueue,
                allow ? Disposition::ENQUEUED : Disposition::NOT_ENQUEUED);
      EXPECT_EQ(receipt.presentation,
                allow ? NativeDisposition::SUBMITTED : NativeDisposition::FAILED);
      ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
    }
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlyPqPublicationFromRendererOwnerUsesExactTargetPresenterWithoutPresentOpportunity)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(bundle.IsActive());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  auto input = GuiOnlyFrameInput();
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_TRUE(input.outputTransform.IsValid());
  input.ordinaryGuiDemandTarget = bundle.WaylandTarget()->Target().Identity();
  state.autoComplete = false;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  const auto outputToken = fused->CompletionToken().timelineValue;
  ASSERT_NE(outputToken, 0U);
  ASSERT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  ASSERT_TRUE(fused->HasOutputLease());

  // Renderer-begin is a legitimate publication owner route with no PresentRender opportunity.
  // Publication remains authoritative in the PQ graph; the later presentation decision uses
  // the existing exact-target-qualified presenter and must not invent an opportunity identity.
  CompleteTimeline(state);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  const auto* const publication = bundle.PqOutputGraph()->Publication().Current()
                                      ? &*bundle.PqOutputGraph()->Publication().Current()
                                      : nullptr;
  ASSERT_NE(publication, nullptr);
  ASSERT_TRUE(publication->IsValid());
  EXPECT_FALSE(publication->videoSourceIdentity);
  EXPECT_FALSE(publication->workTicket);
  EXPECT_EQ(publication->completion.timelineValue, outputToken);
  const auto outputHandle = publication->view.handle;
  const auto publicationGeneration = publication->publicationGeneration;
  EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
  EXPECT_EQ(state.presents, 0U);

  const auto presented = bundle.PresentCompletedOutputForPresentationTarget(
      KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
      bundle.OutputPresentationTargetIdentity(), 701, {}, {}, 0);
  EXPECT_EQ(presented.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_TRUE(presented.submittedSourceLessPqOutput);
  EXPECT_EQ(bundle.PqPresentationGraph()->ReadyOutput(), nullptr);
  ASSERT_NE(bundle.PqPresentationGraph()->SubmittedOutput(), nullptr);
  EXPECT_EQ(bundle.PqPresentationGraph()->SubmittedOutput()->view.handle, outputHandle);
  EXPECT_EQ(presented.submittedPqOutputHandle, outputHandle);
  EXPECT_EQ(presented.submittedPqPublicationGeneration, publicationGeneration);

  // A pre-take or stale identity cannot start work. The exact successfully submitted
  // source-less output frees publication capacity; it does not itself create GUI demand.
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration + 1,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 702),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  const auto unchangedSubmissions = fused->SubmissionCount();
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 702),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(fused->SubmissionCount(), unchangedSubmissions);
  // A still belongs to the presentation executor. Materializing B is independent of
  // releasing that owner, even if the shared GPU timeline has now signalled A's copy.
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  const auto exactContinuationBlocker =
      TEST::VulkanRuntimeBundleTestAccess::GuiOnlyPqCompositionAdmissionBlocker(
          bundle, bundle.OutputPresentationTargetGeneration(),
          bundle.OutputPresentationTargetIdentity(), outputHandle, publicationGeneration);
  const auto started = TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
      bundle, outputHandle, publicationGeneration,
      bundle.OutputPresentationTargetGeneration(), bundle.OutputPresentationTargetIdentity(),
      703);
  GTEST_LOG_(INFO) << "GUI_ONLY_PQ_CONTINUATION gate=" << exactContinuationBlocker
                   << " result=" << static_cast<int>(started)
                   << " coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State())
                   << " pqCanAccept=" << bundle.PqOutputGraph()->CanAcceptComposition()
                   << " pqTargets=" << bundle.PqOutputGraph()->Targets().TargetCount()
                   << " presentationPending=" << bundle.PqPresentationGraph()->IsPending()
                   << " presentationOwnership="
                   << bundle.PqPresentationGraph()->HasOutstandingOwnership()
                   << " outputTransformValid=" << bundle.OutputTransform().IsValid()
                   << " outputTransformGeneration=" << bundle.OutputTransformGeneration()
                   << " realizationGeneration=" << bundle.RealizationGeneration()
                   << " targetGeneration=" << bundle.OutputPresentationTargetGeneration();
  EXPECT_EQ(started, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto nextOutputToken = fused->CompletionToken();
  ASSERT_TRUE(nextOutputToken.IsValid());
  const auto nextOutputSubmits = state.lastTimelineSignalValue;
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 704),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused->CompletionToken(), nextOutputToken);
  EXPECT_EQ(state.lastTimelineSignalValue, nextOutputSubmits);
  EXPECT_EQ(state.presents, 1U);

  // Re-entering the exact presenter while its executor owns the request cannot duplicate native
  // issue. GPU completion, compositor feedback and WSI release remain independently owned.
  const auto duplicate = bundle.PresentCompletedOutputForPresentationTarget(
      KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
      bundle.OutputPresentationTargetIdentity(), 701, {}, {}, 0);
  EXPECT_NE(duplicate.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_FALSE(duplicate.nativePresentOperation);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_NE(bundle.PqPresentationGraph()->SubmittedOutput(), nullptr);
  EXPECT_EQ(bundle.PqPresentationGraph()->SubmittedOutput()->view.handle, outputHandle);
  ASSERT_NO_FATAL_FAILURE(FinalizeIsolatedMockRuntime(bundle, state));
}

TEST_F(VulkanNativeRuntimeBuilderTest, PqFusedAndPresentationCopySettleExactIndependentTargets)
{
  using GraphStatus = VulkanRuntimePqPresentationGraphStatus;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto built = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto& bundle = *built.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  auto& pq = *bundle.PqOutputGraph();
  auto& present = *bundle.PqPresentationGraph();
  auto& coordinator = *bundle.FrameCoordinator();
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput(bundle);
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleA = pq.Publication().Current()->view.handle;
  ASSERT_EQ(present.PresentCompletedOutput(), GraphStatus::SUBMITTED);
  ASSERT_TRUE(present.HasSubmittedPresentationWork());
  EXPECT_FALSE(present.CanAcceptDirect());
  const auto beforeDirect = state.submissions.size();
  std::optional<VulkanWaylandPresentOperation> directOperation;
  EXPECT_EQ(present.PresentDirect({}, {}, {}, 0, {}, {}, 0, {}, {}, &directOperation),
            GraphStatus::PENDING);
  EXPECT_FALSE(directOperation);
  EXPECT_EQ(state.submissions.size(), beforeDirect);
  ASSERT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::PENDING);
  ASSERT_EQ(state.presents, 1U);

  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleB = pq.Publication().Current()->view.handle;
  ASSERT_NE(handleA.slot, handleB.slot);
  EXPECT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::PENDING)
      << "PQ_FUSED_EXACT_TARGET_ONLY";
  ASSERT_EQ(pq.Targets().State(handleB.slot), VulkanOutputTargetState::COMPLETE);

  // An independent pool observer may already have settled the accepted copy's exact target.
  // That is completion evidence, not retirement or permission to submit another presentation.
  static_cast<void>(pq.Targets().Poll());
  ASSERT_TRUE(pq.Targets().IsExactHandleCurrent(handleA));
  ASSERT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::COMPLETE);
  const auto submissions = state.submissions.size();
  const auto acquisitions = state.acquisitions;
  ASSERT_EQ(present.Reconcile(), GraphStatus::COMPLETE) << "PQ_COPY_PRESETTLED_TARGET";
  EXPECT_FALSE(present.HasOutstandingOwnership());
  EXPECT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::FREE);
  EXPECT_FALSE(pq.Targets().IsExactHandleCurrent(handleA));
  ASSERT_TRUE(pq.Publication().Current());
  EXPECT_EQ(pq.Publication().Current()->view.handle, handleB);
  EXPECT_EQ(pq.Targets().State(handleB.slot), VulkanOutputTargetState::COMPLETE);
  EXPECT_EQ(present.Reconcile(), GraphStatus::COMPLETE);
  EXPECT_EQ(state.submissions.size(), submissions);
  EXPECT_EQ(state.acquisitions, acquisitions);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
}

TEST_F(VulkanNativeRuntimeBuilderTest, PqCopySettlesBeforeIndependentFusionReconcile)
{
  using GraphStatus = VulkanRuntimePqPresentationGraphStatus;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto built = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto& bundle = *built.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  auto& pq = *bundle.PqOutputGraph();
  auto& present = *bundle.PqPresentationGraph();
  auto& coordinator = *bundle.FrameCoordinator();
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput(bundle);
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleA = pq.Publication().Current()->view.handle;
  ASSERT_EQ(present.PresentCompletedOutput(), GraphStatus::SUBMITTED);
  ASSERT_TRUE(present.HasSubmittedPresentationWork());
  ASSERT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::PENDING);
  ASSERT_EQ(state.presents, 1U);

  const auto copy = bundle.ObserveSubmittedNativePresentationCopyCompletion();
  ASSERT_TRUE(copy);
  ASSERT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  ASSERT_TRUE(present.IsPending());
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto fusion = coordinator.ObservePendingFrameExecutionCompletion();
  ASSERT_TRUE(fusion);
  const auto submissions = state.submissions.size();
  const auto acquisitions = state.acquisitions;
  const auto releases = state.releasedSwapchainImages;
  CompleteTimeline(state);
  auto wrongCopy = *copy;
  ++wrongCopy.presentationGeneration;
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(wrongCopy));
  EXPECT_TRUE(present.IsPending());
  ASSERT_TRUE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  EXPECT_FALSE(present.IsPending());
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  EXPECT_EQ(coordinator.ObservePendingFrameExecutionCompletion(), fusion);
  EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_FALSE(pq.Publication().Current());
  EXPECT_EQ(pq.Targets().State(handleA.slot), VulkanOutputTargetState::FREE);
  EXPECT_EQ(state.submissions.size(), submissions);
  EXPECT_EQ(state.acquisitions, acquisitions);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(state.releasedSwapchainImages, releases);
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleB = pq.Publication().Current()->view.handle;
  ASSERT_NE(handleA.slot, handleB.slot);
  EXPECT_FALSE(pq.Targets().IsExactHandleCurrent(handleA));
  EXPECT_EQ(pq.Targets().State(handleB.slot), VulkanOutputTargetState::COMPLETE);
  EXPECT_EQ(state.submissions.size(), submissions);
  EXPECT_EQ(state.acquisitions, acquisitions);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_TRUE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
}

TEST_F(VulkanNativeRuntimeBuilderTest, PqReplacementDrainsMailboxAndAcquireIndependentlyOfQueuedPresent)
{
  using GraphStatus = VulkanRuntimePqPresentationGraphStatus;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto built = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto& bundle = *built.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  auto& pq = *bundle.PqOutputGraph();
  auto& present = *bundle.PqPresentationGraph();
  auto& coordinator = *bundle.FrameCoordinator();
  auto& target = bundle.WaylandTarget()->Target();
  auto& lifecycle = *target.Lifecycle();
  ASSERT_TRUE(target.Swapchain()->PresentFenceEnabled());
  ASSERT_TRUE(target.Swapchain()->HostObservableAcquireEnabled());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  state.autoComplete = false;
  auto input = GuiOnlyFrameInput(bundle);
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().HasCurrent());
  ASSERT_EQ(present.PresentCompletedOutput(), GraphStatus::SUBMITTED);
  ASSERT_EQ(state.presents, 1U);
  CompleteTimeline(state);
  ASSERT_EQ(present.Reconcile(), GraphStatus::COMPLETE);
  ASSERT_FALSE(present.HasOutstandingOwnership());
  ASSERT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  ASSERT_TRUE(lifecycle.HasOnlyKnownQueuedPresentReleases());

  // A is still queued in the WSI. B owns a different, host-observable acquire.
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleB = pq.Publication().Current()->view.handle;
  state.acquireFenceStatus = VK_NOT_READY;
  ASSERT_EQ(present.PresentCompletedOutput(), GraphStatus::WAITING_FOR_ACQUIRE);
  ASSERT_TRUE(present.HasPendingAcquire());
  ASSERT_TRUE(present.HasOutstandingOwnership());
  ASSERT_FALSE(pq.Publication().HasCurrent());
  ASSERT_EQ(state.acquisitions, 2U);
  ASSERT_EQ(lifecycle.State(1), VulkanWaylandImageState::ACQUIRED);
  const auto* record = lifecycle.Record(1);
  ASSERT_NE(record, nullptr);
  const VulkanWaylandAcquiredImage acquireB{
      record->index, record->acquireSemaphore, record->swapchainGeneration,
      record->imageGeneration, record->acquireFence, record->acquireFenceIndex,
      record->acquireSerial};
  ASSERT_TRUE(acquireB.IsValid());
  auto stale = acquireB;
  ++stale.imageGeneration;
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(stale));
  stale = acquireB;
  ++stale.acquireFenceIndex;
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(stale));
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire({}));
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(acquireB))
      << "PQ_QUIESCE_INDEPENDENT_ACQUIRE";

  // C never entered presentation. Keep it in the independent publication mailbox.
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff406020));
  ASSERT_EQ(coordinator.Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  CompleteTimeline(state);
  ASSERT_EQ(coordinator.Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq.Publication().Current());
  const auto handleC = pq.Publication().Current()->view.handle;
  ASSERT_NE(handleB, handleC);
  const auto submissions = state.submissions.size();
  const auto copies = state.copyImageCalls;
  const auto releases = state.releasedSwapchainImages;
  const KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessor{
      bundle.OwnerInstanceIdentity(), bundle.Generation()};
  const KODI::VIDEO::PresentationTargetUseCorrelation correlation{
      KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
      bundle.OutputPresentationTargetIdentity()};
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::BeginQuiesceForPhysicalReplacement(
      bundle, predecessor, correlation));
  EXPECT_FALSE(bundle.ProgressQuiesce());
  ASSERT_FALSE(pq.Publication().HasCurrent()) << "PQ_QUIESCE_INDEPENDENT_MAILBOX";
  EXPECT_EQ(pq.Targets().State(handleC.slot), VulkanOutputTargetState::FREE);
  EXPECT_EQ(pq.Targets().State(handleB.slot), VulkanOutputTargetState::COMPLETE);
  EXPECT_TRUE(present.HasOutstandingOwnership());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(lifecycle.State(1), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(state.releasedSwapchainImages, releases);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(state.copyImageCalls, copies);
  EXPECT_EQ(state.acquisitions, 2U);

  // B's exact acquire fence is ready. Cancel B, without waiting for A's unrelated present.
  // This must not re-enter the normal presenter even though the acquire is now usable.
  state.acquireFenceStatus = VK_SUCCESS;
  ASSERT_TRUE(bundle.ProgressQuiesce());
  EXPECT_TRUE(bundle.IsLocallyQuiescent());
  ASSERT_TRUE(bundle.LocalQuiescenceCertificate());
  EXPECT_TRUE(bundle.LocalQuiescenceCertificate()->deferredNativePresentRelease);
  EXPECT_FALSE(present.HasOutstandingOwnership());
  EXPECT_FALSE(pq.HasOutstandingOwnership());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(lifecycle.State(1), VulkanWaylandImageState::FREE);
  EXPECT_EQ(state.releasedSwapchainImages, releases + 1);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(state.copyImageCalls, copies);
  EXPECT_EQ(state.acquisitions, 2U);
  EXPECT_EQ(state.submissions.size(), submissions);
  // Local handoff and shared command quiescence do not certify native WSI retirement.
  EXPECT_TRUE(bundle.HasOutstandingPresentationOwnership());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().presentation);
  EXPECT_FALSE(bundle.LocalQuiescenceCertificate()->IsComplete());
  EXPECT_TRUE(bundle.LocalQuiescenceCertificate()->IsCompleteForSuccessorHandoff());

  // Only A's exact release fence retires the retained native presentation.
  state.presentFenceStatus = VK_SUCCESS;
  EXPECT_TRUE(bundle.ProgressQuiesce());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_FALSE(bundle.WaylandTarget()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(state.releasedSwapchainImages, releases + 1);
  EXPECT_EQ(state.presents, 1U);
}

namespace
{
class DrainRecordingSoftwareImporter final : public KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter
{
public:
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind Kind() const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE;
  }
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission CanImport(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest&) const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult Import(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest&) override
  {
    return {KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  }
  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus Retire(
      KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceBundle&,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot&) override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
  }
  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus DrainReusableTextures(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot& backend) override
  {
    ++drains;
    lastBackendReady = backend.IsReady();
    return drainResult;
  }

  int drains{};
  bool lastBackendReady{};
  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus drainResult{
      KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS};
};
} // namespace

TEST_F(VulkanNativeRuntimeBuilderTest, VideoGraphRetirementDrainsSoftwareImporterPool)
{
  TEST::NativeGraphState state;
  auto runtimeResult = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(runtimeResult.Succeeded());
  auto& runtime = *runtimeResult.bundle;
  ASSERT_TRUE(runtime.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime.Activate());

  VideoGraphAttachState attachState;
  struct AttachStateReset
  {
    ~AttachStateReset() { g_videoGraphAttachState = nullptr; }
  } attachStateReset;
  g_videoGraphAttachState = &attachState;
  auto graphRequest = VideoGraphAttachRequest();
  graphRequest.targetPoolCapacity = 2;
  auto [graphStatus, graph] = VulkanRuntimeVideoGraph::Create(
      {*runtime.Foundation(), std::move(graphRequest), runtime.Generation(), runtime.OutputPolicy()});
  ASSERT_EQ(graphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(graph, nullptr);
  auto importerOwner = std::make_unique<DrainRecordingSoftwareImporter>();
  auto* const importer = importerOwner.get();
  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(*graph, std::move(importerOwner));
  ASSERT_TRUE(graph->CanRetireBackend());

  // A pool that cannot be drained keeps the graph alive for the owner's retry.
  importer->drainResult = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_CONTEXT;
  EXPECT_FALSE(graph->RetireBackendResources());
  EXPECT_EQ(importer->drains, 1);

  importer->drainResult = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
  EXPECT_TRUE(graph->RetireBackendResources());
  EXPECT_EQ(importer->drains, 2);
  EXPECT_TRUE(importer->lastBackendReady);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     DeferredJoinedSourceRetainsExactTicketUntilSchedulerRetirement)
{
  TEST::NativeGraphState state;
  auto runtimeResult = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(runtimeResult.Succeeded());
  auto& runtime = *runtimeResult.bundle;
  ASSERT_TRUE(runtime.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime.Activate());

  VideoGraphAttachState attachState;
  struct AttachStateReset
  {
    ~AttachStateReset() { g_videoGraphAttachState = nullptr; }
  } attachStateReset;
  g_videoGraphAttachState = &attachState;
  auto graphRequest = VideoGraphAttachRequest();
  graphRequest.targetPoolCapacity = 2;
  auto [graphStatus, graph] = VulkanRuntimeVideoGraph::Create(
      {*runtime.Foundation(), std::move(graphRequest), runtime.Generation(), runtime.OutputPolicy()});
  ASSERT_EQ(graphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(graph, nullptr);
  auto sourceImporter = std::make_unique<Hdr10TestSourceImporter>();
  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(*graph,
                                                               std::move(sourceImporter));

  const VideoPictureIdentity source{42, 7, 3};
  const KODI::VIDEO::VideoSourceColorEncoding encoding{
      AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sourceState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P, encoding);
  sourceState.classification = KODI::VIDEO::VideoSourceClassification::SDR;

  VideoPicture picture;
  picture.identity = source;
  picture.sourceColorState = sourceState;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.sourceTemporalState = KODI::VIDEO::MakeVideoSourceTemporalState(25, 1, false, false, 0);
  picture.iWidth = 64;
  picture.iHeight = 36;
  picture.iDisplayWidth = 64;
  picture.iDisplayHeight = 36;

  KODI::VIDEO::VideoColorRenderRequest color;
  color.identity = source;
  color.handle = {1, 1};
  color.source = sourceState;
  color.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  color.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  color.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::OFF;
  color.processing.colorMap.toneMapParameter = 1.0;
  color.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  color.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  color.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  color.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  color.reason = KODI::VIDEO::PolicyReason::NONE;
  color.rendererGeneration = 1;
  color.rendererExecutionGeneration = 7;
  color.displayGeneration = 1;
  color.settingsGeneration = 1;
  color.scanMode = KODI::VIDEO::SourceScanMode::PROGRESSIVE;
  color.desiredOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  const auto resolvedRequirement = KODI::VIDEO::MakeResolvedVideoFieldProcessingRequirement(
      picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
      KODI::VIDEO::VideoScanDeinterlaceIntent::NONE, false, source, 2'000'000);
  ASSERT_TRUE(resolvedRequirement);
  color.fieldRequirement = *resolvedRequirement;
  ASSERT_TRUE(color.IsGenerationQualified());

  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = source;
  ticket.handle = color.handle;
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = color.rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = runtime.OwnerInstanceIdentity().value;
  ticket.runtimeGeneration = graph->RuntimeGeneration();
  ticket.executionContextGeneration = graph->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = runtime.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = runtime.OutputPresentationTargetIdentity();
  ticket.outputPolicyAuthorityIdentity = runtime.OutputPolicy()
                                             ? runtime.OutputPolicy()->authorityIdentity
                                             : 1;
  ticket.outputPolicyGeneration = runtime.OutputPolicy() ? runtime.OutputPolicy()->generation : 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());

  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.presentationWorkTicket = ticket;
  const auto execution = KODI::VIDEO::QualifiedVideoExecution::Process(color, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());
  const KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field{
      KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL,
      KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FRAME};
  using KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  graph->SetCanonicalSourceLifetimeAuthority({source.epoch, source.timelineGeneration});
  VulkanVideoRenderer capacityRenderer(*graph, graph->RuntimeValidityToken());
  EXPECT_FALSE(graph->JoinedSubmissionBlocksCapacity());
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(color.desiredOutput),
            RendererSubmissionCapacity::UNKNOWN);
  const auto signals = state.timelineSignals.size();
  {
    VulkanRuntimeVideoGraph::OperationClaim claim;
    ASSERT_EQ(graph->TryAcquireOperationClaim(claim),
              VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);
    auto stale = ticket;
    ++stale.runtimeGeneration;
    auto wrong = contributors;
    wrong.presentationWorkTicket = stale;
    EXPECT_EQ(graph->AdmitDeferredJoinedSourceOwned(
                  claim, picture, KODI::VIDEO::QualifiedVideoExecution::Process(color, wrong),
                  field, 64, 36), LibplaceboOperationStatus::INVALID_REQUEST);
    // F14: an enhancement contributor is admitted only as the exact layered Dolby Vision FEL
    // source (S08.4 request, required auxiliary resource and the picture's own contributor). On
    // any other execution it is a foreign contributor and nothing is retained.
    auto foreignEnhancement = contributors;
    foreignEnhancement.enhancement = KODI::VIDEO::EnhancedVideoContributorExecutionFacts{
        {source.sequence, source.timelineGeneration}, 1, 0.0, 0.0, sourceState};
    EXPECT_NE(graph->AdmitDeferredJoinedSourceOwned(
                  claim, picture,
                  KODI::VIDEO::QualifiedVideoExecution::Process(color, foreignEnhancement), field,
                  64, 36),
              LibplaceboOperationStatus::SUCCESS);
    {
      const auto rejectedState = graph->ObserveProducerStateOwned(claim);
      ASSERT_TRUE(rejectedState.facts);
      EXPECT_FALSE(rejectedState.facts->deferredJoinedTicket);
    }
    ASSERT_EQ(graph->AdmitDeferredJoinedSourceOwned(claim, picture, execution, field, 64, 36),
              LibplaceboOperationStatus::SUCCESS);
    const auto state = graph->ObserveProducerStateOwned(claim);
    ASSERT_TRUE(state.facts);
    EXPECT_EQ(state.facts->deferredJoinedTicket, std::optional{ticket});
    EXPECT_FALSE(state.facts->pendingSubmission);
    EXPECT_FALSE(state.facts->producerTransactionActive);
    EXPECT_FALSE(state.facts->HasAcceptedSelectionTimingSubmission());
    EXPECT_FALSE(state.facts->HasOnlySelectionInputs(false));
    // The unissued source certifies only the exact scheduler head it holds.
    EXPECT_TRUE(state.facts->HasOnlyDeferredSelectionHead(ticket.handle));
    EXPECT_FALSE(state.facts->HasOnlyDeferredSelectionHead(
        RenderFrameHandle{ticket.handle.index, ticket.handle.generation + 1}));
    EXPECT_FALSE(state.facts->HasOnlyDeferredSelectionHead(RenderFrameHandle{}));
    auto attempted = *state.facts;
    attempted.deferredJoinedAttempted = true;
    EXPECT_FALSE(attempted.HasOnlyDeferredSelectionHead(ticket.handle));
    auto retiring = *state.facts;
    retiring.deferredJoinedRetiring = true;
    EXPECT_FALSE(retiring.HasOnlyDeferredSelectionHead(ticket.handle));
    auto active = *state.facts;
    active.producerTransactionActive = true;
    EXPECT_FALSE(active.HasOnlyDeferredSelectionHead(ticket.handle));
    // Behind a retained completed composition for the head, the same unissued source is only
    // that head's successor: a later frame of the same timeline, never the head itself.
    auto retainedHead = ticket;
    retainedHead.handle = RenderFrameHandle{ticket.handle.index + 1, ticket.handle.generation};
    retainedHead.source.sequence = ticket.source.sequence - 1;
    ASSERT_TRUE(retainedHead.IsValid());
    EXPECT_TRUE(state.facts->HasOnlyDeferredSuccessorOf(retainedHead));
    EXPECT_FALSE(state.facts->HasOnlyDeferredSuccessorOf(ticket)) << "the head itself";
    auto earlier = retainedHead;
    earlier.source.sequence = ticket.source.sequence + 1;
    EXPECT_FALSE(state.facts->HasOnlyDeferredSuccessorOf(earlier)) << "not a successor";
    auto otherTimeline = retainedHead;
    ++otherTimeline.source.timelineGeneration;
    EXPECT_FALSE(state.facts->HasOnlyDeferredSuccessorOf(otherTimeline));
    auto otherEpoch = retainedHead;
    ++otherEpoch.source.epoch;
    EXPECT_FALSE(state.facts->HasOnlyDeferredSuccessorOf(otherEpoch));
    EXPECT_FALSE(attempted.HasOnlyDeferredSuccessorOf(retainedHead));
    EXPECT_FALSE(retiring.HasOnlyDeferredSuccessorOf(retainedHead));
    EXPECT_FALSE(active.HasOnlyDeferredSuccessorOf(retainedHead));
    auto withCandidate = *state.facts;
    withCandidate.preparedCandidateTicket = retainedHead;
    EXPECT_FALSE(withCandidate.HasOnlyDeferredSuccessorOf(retainedHead));
    auto withRead = *state.facts;
    withRead.outstandingReadOwnership = true;
    EXPECT_FALSE(withRead.HasOnlyDeferredSuccessorOf(retainedHead));
    auto withResource = *state.facts;
    withResource.outstandingPreparationResource = true;
    EXPECT_FALSE(withResource.HasOnlyDeferredSuccessorOf(retainedHead));
    auto withSubmission = *state.facts;
    withSubmission.pendingSubmission = true;
    EXPECT_FALSE(withSubmission.HasOnlyDeferredSuccessorOf(retainedHead));
    EXPECT_EQ(graph->ReconcileJoinedPreparation(ticket).status,
              RendererCompletionReconcileStatus::CPU_BUSY);
    KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
    snapshot.workTicket = ticket;
    EXPECT_EQ(graph->TransferJoinedPreparationReceipt(nullptr, snapshot, {}).disposition,
              VulkanRuntimeVideoGraph::JoinedReceiptDisposition::BUSY);
    EXPECT_EQ(graph->AdmitDeferredJoinedSourceOwned(claim, picture, execution, field, 64, 36),
              LibplaceboOperationStatus::RETRY_LATER);
    EXPECT_EQ(graph->SubmitOwned(claim, picture, execution, field, color, 64, 36).status,
              LibplaceboOperationStatus::RETRY_LATER);
  }
  EXPECT_TRUE(graph->HasOutstandingOwnership());
  EXPECT_TRUE(graph->JoinedSubmissionBlocksCapacity());
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(color.desiredOutput),
            RendererSubmissionCapacity::BLOCKED);
  auto unrelatedOutput = color.desiredOutput;
  unrelatedOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(unrelatedOutput),
            RendererSubmissionCapacity::UNKNOWN);
  // The joined producer serves native PQ through the same single deferred owner. A decoder
  // targeting PQ must observe the same exact occupancy, never reserve a slot to be refused.
  auto joinedPqOutput = color.desiredOutput;
  joinedPqOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  joinedPqOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(joinedPqOutput),
            RendererSubmissionCapacity::BLOCKED);
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_FALSE(graph->CanRetireBackend());
  EXPECT_EQ(graph->ReconcilePendingSubmission().status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(graph->ReconcileJoinedPreparation(ticket).status,
            RendererCompletionReconcileStatus::STALE_IDENTITY);
  auto wrongTicket = ticket;
  ++wrongTicket.identity.value;
  EXPECT_EQ(graph->ReconcileJoinedPreparation(wrongTicket).status,
            RendererCompletionReconcileStatus::STALE_IDENTITY);
  EXPECT_EQ(graph->ObserveProducerState().facts->deferredJoinedTicket, std::optional{ticket});
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  snapshot.workTicket = ticket;
  const VulkanOutputTargetHandle output{1, 0, 1, 1, 1, graph->ExecutionContext()};
  const auto receipt = graph->TransferJoinedPreparationReceipt(nullptr, snapshot, output);
  EXPECT_EQ(receipt.disposition, VulkanRuntimeVideoGraph::JoinedReceiptDisposition::NOT_READY);
  EXPECT_FALSE(receipt.receipt);
  EXPECT_EQ(graph->ObserveProducerState().facts->deferredJoinedTicket, std::optional{ticket});
  EXPECT_EQ(graph->TryReleaseBuffer(ticket.handle), RendererReleaseStatus::PENDING);
  const RenderFrameHandle wrongGeneration{ticket.handle.index, ticket.handle.generation + 1};
  EXPECT_EQ(graph->RetireFrame(wrongGeneration, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::STALE_HANDLE);
  EXPECT_EQ(graph->RetireFrame(ticket.handle, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(graph->RetireFrame(ticket.handle, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ALREADY_RETIRING);
  EXPECT_EQ(graph->TryReleaseBuffer(ticket.handle), RendererReleaseStatus::RELEASED);
  EXPECT_FALSE(graph->HasOutstandingOwnership());
  EXPECT_FALSE(graph->ObserveProducerState().facts->deferredJoinedTicket);
  EXPECT_FALSE(graph->ObserveProducerState().facts->HasOnlyDeferredSelectionHead(ticket.handle));
  EXPECT_FALSE(graph->JoinedSubmissionBlocksCapacity());
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(color.desiredOutput),
            RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(capacityRenderer.GetSubmissionCapacityForOutput(joinedPqOutput),
            RendererSubmissionCapacity::UNKNOWN);
  // A legitimate new scheduler generation can progress after the old source is released.
  auto nextColor = color;
  ++nextColor.handle.generation;
  auto nextTicket = ticket;
  nextTicket.handle = nextColor.handle;
  auto nextContributors = contributors;
  nextContributors.presentationWorkTicket = nextTicket;
  {
    VulkanRuntimeVideoGraph::OperationClaim claim;
    ASSERT_EQ(graph->TryAcquireOperationClaim(claim),
              VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED);
    KODI::VIDEO::DirectVideoExecutionAuthorization direct;
    direct.identity = nextColor.identity;
    direct.handle = nextColor.handle;
    direct.source = nextColor.source;
    direct.processing = nextColor.processing;
    direct.desiredOutput = nextColor.desiredOutput;
    direct.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
    direct.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
    direct.reason = nextColor.reason;
    direct.rendererGeneration = nextColor.rendererGeneration;
    direct.rendererExecutionGeneration = nextColor.rendererExecutionGeneration;
    direct.displayGeneration = nextColor.displayGeneration;
    direct.settingsGeneration = nextColor.settingsGeneration;
    direct.scanMode = nextColor.scanMode;
    direct.visibleCrop = nextColor.visibleCrop;
    direct.displayPeakLuminanceNits = nextColor.displayPeakLuminanceNits;
    direct.outputEnvironment = nextColor.outputEnvironment;
    direct.fieldRequirement = nextColor.fieldRequirement;
    const auto directExecution = KODI::VIDEO::QualifiedVideoExecution::Direct(direct, nextContributors);
    ASSERT_TRUE(directExecution.IsGenerationQualified());
    std::shared_ptr<const VulkanRuntimeVideoGraph::ProcessingReexecutionInputs> retained;
    EXPECT_EQ(graph->AdmitDeferredJoinedSourceOwned(claim, picture, directExecution, field,
                                                    64, 36, &retained),
              LibplaceboOperationStatus::SUCCESS);
    EXPECT_TRUE(retained);
  }
  EXPECT_EQ(graph->RetireFrame(nextTicket.handle, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(graph->TryReleaseBuffer(nextTicket.handle), RendererReleaseStatus::RELEASED);
  // M3: a paused refresh of a picture last written directly is proven only by its exact retained
  // source marked as that direct write. A pool product's retained source, a foreign ticket or a
  // retiring record never qualifies.
  using Access = TEST::VulkanRuntimeVideoGraphTestAccess;
  EXPECT_FALSE(graph->ObserveHeldDirectRecoverySource(nextTicket));
  Access::SeedRetainedJoinedSource(*graph, nextTicket, false);
  EXPECT_FALSE(graph->ObserveHeldDirectRecoverySource(nextTicket));
  Access::SeedRetainedJoinedSource(*graph, nextTicket, true);
  EXPECT_TRUE(graph->ObserveHeldDirectRecoverySource(nextTicket));
  auto foreignHeld = nextTicket;
  ++foreignHeld.identity.value;
  EXPECT_FALSE(graph->ObserveHeldDirectRecoverySource(foreignHeld));
  auto reusedSlot = nextTicket;
  ++reusedSlot.handle.generation;
  EXPECT_FALSE(graph->ObserveHeldDirectRecoverySource(reusedSlot));
  Access::SeedRetainedJoinedSource(*graph, nextTicket, true, true);
  EXPECT_FALSE(graph->ObserveHeldDirectRecoverySource(nextTicket));
  Access::ClearRetainedJoinedSources(*graph);
  EXPECT_EQ(attachState.renderCalls, 0U);
  EXPECT_EQ(state.timelineSignals.size(), signals);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     RuntimeOwnerProgressesBobFieldPairFromOneSourceWithoutRenderUpdate)
{
  TEST::NativeGraphState state;
  auto runtimeResult = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(runtimeResult.Succeeded());
  auto& runtime = *runtimeResult.bundle;
  ASSERT_TRUE(runtime.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime.Activate());

  VideoGraphAttachState attachState;
  struct AttachStateReset
  {
    ~AttachStateReset() { g_videoGraphAttachState = nullptr; }
  } attachStateReset;
  g_videoGraphAttachState = &attachState;
  auto graphRequest = VideoGraphAttachRequest();
  graphRequest.targetPoolCapacity = 2;
  auto [graphStatus, graph] = VulkanRuntimeVideoGraph::Create(
      {*runtime.Foundation(), std::move(graphRequest), runtime.Generation(), runtime.OutputPolicy()});
  ASSERT_EQ(graphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(graph, nullptr);
  auto sourceImporter = std::make_unique<Hdr10TestSourceImporter>();
  TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(*graph,
                                                               std::move(sourceImporter));

  VIDEOPLAYER::CProcessInfoWayland processInfo;
  processInfo.ResetVideoCodecInfo();
  processInfo.SetSwDeinterlacingMethods();
  const CVideoSettings playerDefaults;
  const auto selectedMethod =
      processInfo.ResolveVideoDeinterlacingMethod(playerDefaults.m_InterlaceMethod);
  ASSERT_EQ(playerDefaults.m_InterlaceMethod, VS_INTERLACEMETHOD_AUTO);
  ASSERT_EQ(selectedMethod, VS_INTERLACEMETHOD_DEINTERLACE);

  VulkanVideoRenderer renderer(*graph, graph->RuntimeValidityToken());
  ASSERT_TRUE(renderer.WantsDoublePass());
  const auto rendererInfo = renderer.GetRenderInfo();
  EXPECT_NE(std::ranges::find(rendererInfo.m_deintMethods, VS_INTERLACEMETHOD_RENDER_BOB),
            rendererInfo.m_deintMethods.end());

  const VideoPictureIdentity source{42, 7, 3};
  const KODI::VIDEO::VideoSourceColorEncoding encoding{
      AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto sourceState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      64, 36, 64, 36, AV_PIX_FMT_YUV420P, encoding);
  sourceState.classification = KODI::VIDEO::VideoSourceClassification::SDR;

  VideoPicture picture;
  picture.identity = source;
  picture.sourceColorState = sourceState;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.sourceTemporalState = KODI::VIDEO::MakeVideoSourceTemporalState(25, 1, false, false, 0);
  picture.iWidth = 64;
  picture.iHeight = 36;
  picture.iDisplayWidth = 64;
  picture.iDisplayHeight = 36;

  KODI::VIDEO::VideoColorRenderRequest color;
  color.identity = source;
  color.handle = {0, 1};
  color.source = sourceState;
  color.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  color.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  color.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::OFF;
  color.processing.colorMap.toneMapParameter = 1.0;
  color.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  color.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  color.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  color.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  color.reason = KODI::VIDEO::PolicyReason::NONE;
  color.rendererGeneration = 1;
  color.rendererExecutionGeneration = 7;
  color.displayGeneration = 1;
  color.settingsGeneration = 1;
  color.scanMode = KODI::VIDEO::SourceScanMode::INTERLACED;
  const auto selectedIntent =
      KODI::VIDEO::ResolveVideoScanDeinterlaceIntent(selectedMethod);
  ASSERT_EQ(selectedIntent, KODI::VIDEO::VideoScanDeinterlaceIntent::OTHER);
  const auto resolvedRequirement = KODI::VIDEO::MakeResolvedVideoFieldProcessingRequirement(
      picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
      selectedIntent, renderer.WantsDoublePass(), source, 2'000'000);
  ASSERT_TRUE(resolvedRequirement);
  color.fieldRequirement = *resolvedRequirement;
  ASSERT_EQ(color.fieldRequirement.deinterlace,
            KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB);
  ASSERT_TRUE(color.IsGenerationQualified());

  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = source;
  ticket.handle = color.handle;
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = color.rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = runtime.OwnerInstanceIdentity().value;
  ticket.runtimeGeneration = graph->RuntimeGeneration();
  ticket.executionContextGeneration = graph->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = runtime.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = runtime.OutputPresentationTargetIdentity();
  ticket.outputPolicyAuthorityIdentity = runtime.OutputPolicy()
                                             ? runtime.OutputPolicy()->authorityIdentity
                                             : 1;
  ticket.outputPolicyGeneration = runtime.OutputPolicy() ? runtime.OutputPolicy()->generation : 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());

  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.presentationWorkTicket = ticket;
  const auto execution = KODI::VIDEO::QualifiedVideoExecution::Process(color, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());
  const auto fieldSequence = KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
      color.fieldRequirement, source, color.rendererExecutionGeneration,
      graph->RuntimeGeneration());
  ASSERT_TRUE(fieldSequence);
  ASSERT_TRUE(fieldSequence->successor);
  const auto field0Operation = fieldSequence->first.outputOperation;
  const auto field1Operation = fieldSequence->successor->outputOperation;
  ASSERT_TRUE(field0Operation);
  ASSERT_TRUE(field1Operation);
  EXPECT_EQ(fieldSequence->first.pass, KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FIELD0);
  EXPECT_EQ(fieldSequence->successor->pass, KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FIELD1);
  EXPECT_TRUE(field0Operation->sample.IsTopField());
  EXPECT_FALSE(field1Operation->sample.IsTopField());

  graph->SetCanonicalSourceLifetimeAuthority({source.epoch, source.timelineGeneration});
  state.autoComplete = false;

  const auto expectBobAdmissionReject = [&](
      const KODI::VIDEO::QualifiedVideoExecution& rejectedExecution,
      const KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity& rejectedField,
      std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity> rejectedSuccessor,
      const char* expectedPredicate)
  {
    const auto rejected = graph->Submit(picture, rejectedExecution, rejectedField, color, 64, 36,
                                        std::move(rejectedSuccessor));
    EXPECT_EQ(rejected.status,
              KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::INVALID_REQUEST);
    EXPECT_EQ(rejected.rejectionPredicate, expectedPredicate);
    EXPECT_EQ(attachState.renderCalls, 0U)
        << "rejected ticket/field authority must not reach libplacebo execution";
    EXPECT_FALSE(graph->HasPendingSubmission());
  };
  const auto missingTicketExecution =
      KODI::VIDEO::QualifiedVideoExecution::Process(color);
  expectBobAdmissionReject(missingTicketExecution, fieldSequence->first,
                           fieldSequence->successor, "BOB_WORK_TICKET_MISSING");

  auto invalidTicket = ticket;
  invalidTicket.identity = {};
  KODI::VIDEO::QualifiedVideoExecutionContributors invalidTicketContributors;
  invalidTicketContributors.presentationWorkTicket = invalidTicket;
  expectBobAdmissionReject(
      KODI::VIDEO::QualifiedVideoExecution::Process(color, invalidTicketContributors),
      fieldSequence->first, fieldSequence->successor, "BOB_WORK_TICKET_INVALID");

  auto wrongSourceTicket = ticket;
  ++wrongSourceTicket.source.sequence;
  KODI::VIDEO::QualifiedVideoExecutionContributors wrongSourceContributors;
  wrongSourceContributors.presentationWorkTicket = wrongSourceTicket;
  expectBobAdmissionReject(
      KODI::VIDEO::QualifiedVideoExecution::Process(color, wrongSourceContributors),
      fieldSequence->first, fieldSequence->successor, "BOB_WORK_TICKET_SOURCE_MISMATCH");

  auto wrongRuntimeTicket = ticket;
  ++wrongRuntimeTicket.runtimeGeneration;
  KODI::VIDEO::QualifiedVideoExecutionContributors wrongRuntimeContributors;
  wrongRuntimeContributors.presentationWorkTicket = wrongRuntimeTicket;
  expectBobAdmissionReject(
      KODI::VIDEO::QualifiedVideoExecution::Process(color, wrongRuntimeContributors),
      fieldSequence->first, fieldSequence->successor,
      "BOB_WORK_TICKET_RUNTIME_GENERATION_MISMATCH");

  auto wrongField0 = fieldSequence->first;
  wrongField0.outputOperation = field1Operation;
  expectBobAdmissionReject(execution, wrongField0, fieldSequence->successor,
                           "BOB_FIELD0_OPERATION_IDENTITY_MISMATCH");
  expectBobAdmissionReject(execution, fieldSequence->first, std::nullopt,
                           "BOB_FIELD1_OPERATION_MISSING");
  auto wrongField1 = *fieldSequence->successor;
  wrongField1.outputOperation = field0Operation;
  expectBobAdmissionReject(execution, fieldSequence->first, wrongField1,
                           "BOB_FIELD1_OPERATION_IDENTITY_MISMATCH");

  const auto submitted = graph->Submit(picture, execution, fieldSequence->first, color, 64, 36,
                                       fieldSequence->successor);
  ASSERT_EQ(submitted.status, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(attachState.renderCalls, 1U);
  ASSERT_TRUE(graph->HasPendingSubmission());
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::PendingSubmissionSource(*graph),
            std::optional{source});
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Publication().FindExact(source, *field0Operation));

  // The normal graph owner observes field 0's exact completion, publishes it and submits field 1
  // on that owner turn. No GUI redraw, RenderUpdate call or second renderer admission is needed.
  EXPECT_EQ(graph->ReconcilePendingSubmission().status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(attachState.renderCalls, 1U)
      << "an incomplete field 0 cannot authorize field 1";
  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(graph->ReconcilePendingSubmission().status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(attachState.renderCalls, 2U)
      << "completion-owner progression submits the exact second field once";
  ASSERT_TRUE(graph->HasPendingSubmission());
  EXPECT_EQ(TEST::VulkanRuntimeVideoGraphTestAccess::PendingSubmissionSource(*graph),
            std::optional{source});
  EXPECT_EQ(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Target()->CurrentContent()->identity.renderedWork.fieldRealization
                .outputOperation,
            field1Operation);
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Publication().FindExact(source, *field0Operation));
  EXPECT_FALSE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Publication().FindExact(source, *field1Operation));

  EXPECT_EQ(graph->ReconcilePendingSubmission().status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(attachState.renderCalls, 2U)
      << "repeated owner polling cannot duplicate the pending second field";
  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(graph->ReconcilePendingSubmission().status,
            KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(attachState.renderCalls, 2U);
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Publication().FindExact(source, *field0Operation));
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*graph).Publication().FindExact(source, *field1Operation));

  graph.reset();
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     ConsecutiveVideoGuiTransactionsBothExecuteAndPublishSdrOutput)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  auto& bundle = *result.bundle;
  VulkanRuntimeFrameCoordinator coordinator(*bundle.GuiGraph(), *bundle.CompositionGraph(),
                                             *bundle.OutputGraph());
  auto [mismatchedGraphStatus, mismatchedGraph] = VulkanRuntimeVideoGraph::Create(
      {*bundle.Foundation(), VideoGraphAttachRequest(), bundle.Generation() + 1});
  ASSERT_EQ(mismatchedGraphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(mismatchedGraph, nullptr);
  const auto mismatchedAttach = coordinator.AttachVideoGraph(*mismatchedGraph,
                                                              bundle.Generation());
  EXPECT_EQ(mismatchedAttach.disposition, VulkanRuntimeVideoGraphAttachDisposition::REJECTED);
  ASSERT_NE(mismatchedAttach.reason, nullptr);
  EXPECT_STREQ(mismatchedAttach.reason, "RUNTIME_GENERATION_MISMATCH");
  EXPECT_TRUE(bundle.OutputGraph()->FusedExecutor().VideoProviderMatches(nullptr));
  EXPECT_TRUE(bundle.OutputGraph()->FusedPreparationExecutor().VideoProviderMatches(nullptr));
  mismatchedGraph.reset();

  auto [videoGraphStatus, videoGraph] = VulkanRuntimeVideoGraph::Create(
      {*bundle.Foundation(), VideoGraphAttachRequest(), bundle.Generation()});
  ASSERT_EQ(videoGraphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(videoGraph, nullptr);
  ASSERT_EQ(attachState.imports, 2U);
  const auto attach = coordinator.AttachVideoGraph(*videoGraph, bundle.Generation());
  ASSERT_TRUE(attach) << attach.reason;
  EXPECT_TRUE(bundle.OutputGraph()->FusedExecutor().VideoProviderMatches(videoGraph.get()));
  EXPECT_TRUE(bundle.OutputGraph()->FusedPreparationExecutor().VideoProviderMatches(videoGraph.get()));

  const VideoPictureIdentity sourceN{1, 101, 1};
  const VideoPictureIdentity sourceNext{1, 102, 1};
  // Keep source, frame-handle, runtime and presentation-target authority exact while this
  // coordinator-level regression exercises the real fused output transaction.
  const auto ticketN = MakeBuilderWorkTicket(bundle, sourceN, 0, 1, 1);
  const auto ticketNext = MakeBuilderWorkTicket(bundle, sourceNext, 1, 2, 2);
  ASSERT_TRUE(ticketN.IsValid());
  ASSERT_TRUE(ticketNext.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*videoGraph, *bundle.Foundation(), sourceN, 1, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                                 1.0F, 203.0F, ticketN));

  auto runVideoGuiTransaction = [&](const VideoPictureIdentity& source,
                                    uint64_t expectedDrawCount,
                                    VulkanOutputTargetHandle& outputHandle,
                                    uint64_t& outputCompletionValue,
                                    bool sameSourceGuiRefresh = false)
  {
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    ASSERT_TRUE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());

    auto input = GuiOnlyFrameInput(bundle);
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoExpected = true;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source, videoGraph.get());
    state.autoComplete = false;
    EXPECT_EQ(coordinator.HasEligibleCurrentGuiRefresh(input), sameSourceGuiRefresh);
    ASSERT_EQ(sameSourceGuiRefresh ? coordinator.ProgressCurrentGuiRefresh(input)
                                   : coordinator.Advance(input),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(input))
        << "pending composition must block another refresh";
    EXPECT_FALSE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
    EXPECT_EQ(coordinator.LastAcceptedCompositionMode(),
              VulkanCompositionMode::VIDEO_GUI);
    auto& fused = bundle.OutputGraph()->FusedExecutor();
    ASSERT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::PENDING);
    ASSERT_TRUE(fused.HasOutputLease());
    outputCompletionValue = fused.CompletionToken().timelineValue;
    ASSERT_NE(outputCompletionValue, 0U);
    ASSERT_GT(outputCompletionValue, state.completedValue);
    EXPECT_EQ(fused.SubmissionCount(), expectedDrawCount);
    EXPECT_EQ(state.fusedOutputDrawCalls, expectedDrawCount);
    EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), 0U)
        << "the qualified route composes directly into the encoded output";
    EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());

    CompleteTimeline(state);
    ASSERT_EQ(coordinator.Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
    const auto& publication = *bundle.OutputGraph()->Publication().Current();
    ASSERT_TRUE(publication.IsValid());
    EXPECT_EQ(publication.videoSourceIdentity, std::optional{source});
    EXPECT_EQ(publication.workTicket, input.videoFrame->workTicket);
    EXPECT_EQ(publication.completion.timelineValue, outputCompletionValue);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(publication.view.handle.slot),
              VulkanOutputTargetState::COMPLETE);
    outputHandle = publication.view.handle;
    EXPECT_FALSE(fused.HasOutputLease());
    EXPECT_EQ(fused.State(), VulkanFusedOutputExecutorStatus::IDLE);
    EXPECT_EQ(fused.SubmissionCount(), expectedDrawCount);
    EXPECT_EQ(state.fusedOutputDrawCalls, expectedDrawCount);
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Retire());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
              VulkanOutputTargetState::FREE);
    EXPECT_FALSE(bundle.OutputGraph()->Targets().HasOutstandingOwnership());
    EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(input));
    EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(input))
        << "unchanged GUI content must not generate a duplicate refresh";
  };

  VulkanOutputTargetHandle firstOutputHandle;
  uint64_t firstOutputCompletionValue{};
  runVideoGuiTransaction(sourceN, 1, firstOutputHandle, firstOutputCompletionValue);
  ASSERT_TRUE(firstOutputHandle.IsValid());

  // G2: the renderer has *not* decoded or selected a new picture. A new
  // immutable GUI image must nevertheless compose against sourceN and produce
  // a second, distinct output, without rewriting the video input identity.
  auto unchangedVideo = GuiOnlyFrameInput(bundle);
  unchangedVideo.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  unchangedVideo.videoExpected = true;
  unchangedVideo.videoFrame = MakeCanonicalVideoFrame(bundle, sourceN, videoGraph.get());
  EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(unchangedVideo));
  EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(unchangedVideo));
  const auto submittedBeforeRefresh = bundle.OutputGraph()->FusedExecutor().SubmissionCount();
  EXPECT_EQ(coordinator.ProgressCurrentGuiRefresh(unchangedVideo),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->FusedExecutor().SubmissionCount(), submittedBeforeRefresh)
      << "a repeated content identity must not borrow or submit a duplicate";
  auto wrongMode = unchangedVideo;
  wrongMode.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(wrongMode));
  auto noTicket = unchangedVideo;
  noTicket.videoFrame->workTicket.reset();
  EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(noTicket));
  VulkanOutputTargetHandle refreshedOutputHandle;
  uint64_t refreshedOutputCompletionValue{};
  runVideoGuiTransaction(sourceN, 2, refreshedOutputHandle,
                         refreshedOutputCompletionValue, true);
  EXPECT_NE(refreshedOutputHandle.targetGeneration, firstOutputHandle.targetGeneration);
  EXPECT_GT(refreshedOutputCompletionValue, firstOutputCompletionValue);
  EXPECT_EQ(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*videoGraph).Publication().Current()->source, sourceN);

  ASSERT_TRUE(PublishVideoTarget(*videoGraph, *bundle.Foundation(), sourceNext, 2, 1,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                                 1.0F, 203.0F, ticketNext));
  auto nextInput = GuiOnlyFrameInput(bundle);
  nextInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  nextInput.videoExpected = true;
  nextInput.videoFrame = MakeCanonicalVideoFrame(bundle, sourceNext, videoGraph.get());
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(nextInput));
  VulkanOutputTargetHandle secondOutputHandle;
  uint64_t secondOutputCompletionValue{};
  runVideoGuiTransaction(sourceNext, 3, secondOutputHandle, secondOutputCompletionValue);
  EXPECT_TRUE(secondOutputHandle.IsValid());
  EXPECT_NE(secondOutputHandle.targetGeneration, firstOutputHandle.targetGeneration);
  EXPECT_NE(secondOutputHandle.slotGeneration, firstOutputHandle.slotGeneration);
  EXPECT_GT(secondOutputCompletionValue, refreshedOutputCompletionValue);
  EXPECT_EQ(state.fusedOutputDrawCalls, 3U);
  EXPECT_EQ(bundle.CompositionGraph()->LegacySubmissionCount(), 0U);
  EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  auto geometryOnlyInput = GuiOnlyFrameInput(bundle);
  geometryOnlyInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  geometryOnlyInput.videoExpected = true;
  geometryOnlyInput.videoFrame =
      MakeCanonicalVideoFrame(bundle, sourceNext, videoGraph.get());
  EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  const auto acceptedRuntimeGeneration = geometryOnlyInput.videoFrame->runtimeGeneration;
  geometryOnlyInput.videoFrame->geometry->destination.x1 = 3.0;
  geometryOnlyInput.videoFrame->geometry->destination.x2 = 60.0;
  geometryOnlyInput.videoFrame->placement = *MakeVulkanCompositionVideoPlacement(
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Extent());
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  auto modeChangedInput = geometryOnlyInput;
  modeChangedInput.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(modeChangedInput))
      << "changing between source-bearing composition contracts is a new transaction";
  EXPECT_EQ(geometryOnlyInput.videoFrame->runtimeGeneration, acceptedRuntimeGeneration);
  geometryOnlyInput.videoFrame->geometry->destination.x1 = 4.0;
  geometryOnlyInput.videoFrame->geometry->destination.x2 = 61.0;
  geometryOnlyInput.videoFrame->placement = *MakeVulkanCompositionVideoPlacement(
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Extent());
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*videoGraph).Publication().Current());
  const auto publishedVideoSource = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*videoGraph).Publication().Current()->source;
  EXPECT_EQ(publishedVideoSource.epoch, sourceNext.epoch);
  EXPECT_EQ(publishedVideoSource.sequence, sourceNext.sequence);
  EXPECT_EQ(publishedVideoSource.timelineGeneration, sourceNext.timelineGeneration);

  videoGraph.reset();
  g_videoGraphAttachState = nullptr;
}

// Exact GPU completion must settle source-bearing PQ output without a renderer pass.
TEST_F(VulkanNativeRuntimeBuilderTest,
       PendingPqVideoReadBindsExactCoordinatorTransaction)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());
  ScopedVideoGraphAttachState attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  auto* coordinator = bundle.FrameCoordinator();
  auto* pq = bundle.PqOutputGraph();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(pq, nullptr);
  ASSERT_TRUE(pq->NormalExecutionIdle());
  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const VideoPictureIdentity first{8, 71, 4};
  auto* const fused = pq->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  const auto ticket = MakeBuilderWorkTicket(bundle, first, 0, first.sequence, first.sequence);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), first, first.sequence, 0, hdrDomain,
      KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
      KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.RealizationGeneration();
  input.videoExpected = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, first);
  ASSERT_TRUE(input.videoFrame->IsValid());
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
  const auto binding = coordinator->ObservePendingVideoOutputRead(ticket);
  ASSERT_TRUE(binding);
  EXPECT_TRUE(binding->pq);
  EXPECT_EQ(binding->handle, fused->OutputHandle());
  EXPECT_EQ(binding->producer, fused->AcceptedCompletion());
  ASSERT_LT(state.completedValue, binding->producer.Token().timelineValue);
  EXPECT_FALSE(pq->Publication().Current());
  auto stale = ticket;
  ++stale.identity.value;
  EXPECT_FALSE(coordinator->ObservePendingVideoOutputRead(stale));
  auto wrong = *binding;
  ++wrong.transactionIdentity;
  EXPECT_FALSE(coordinator->ReservePendingPqPresentationIdentity(wrong));
  const auto reserved = coordinator->ReservePendingPqPresentationIdentity(*binding);
  ASSERT_TRUE(reserved);
  EXPECT_TRUE(reserved->IsValid());
  EXPECT_EQ(reserved->workTicketIdentity, ticket.identity);
  EXPECT_EQ(reserved->source, ticket.source);
  EXPECT_EQ(reserved->completionTimelineValue, binding->producer.Token().timelineValue);
  EXPECT_EQ(reserved->outputTransformGeneration, binding->outputTransformGeneration);
  EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
  EXPECT_EQ(coordinator->ReservePendingPqPresentationIdentity(*binding), reserved);
  EXPECT_FALSE(pq->Publication().Current());
  EXPECT_FALSE(pq->Publication().CanPublish());
  EXPECT_TRUE(pq->Publication().CanPublish(reserved));
  auto wrongReservation = *reserved;
  ++wrongReservation.slotGeneration;
  EXPECT_FALSE(pq->Publication().CanPublish(wrongReservation));
  EXPECT_FALSE(pq->Publication().CancelReservedIdentity(wrongReservation));
  VulkanCompletedPqOutputPublication cancelledPublication;
  auto provisional = *reserved;
  provisional.publicationGeneration = 0;
  const auto cancelled = cancelledPublication.ReservePendingIdentity(provisional);
  ASSERT_TRUE(cancelled);
  EXPECT_FALSE(cancelledPublication.ReservePendingIdentity(provisional));
  EXPECT_FALSE(cancelledPublication.Current());
  EXPECT_TRUE(cancelledPublication.CancelReservedIdentity(*cancelled));
  EXPECT_FALSE(cancelledPublication.CancelReservedIdentity(*cancelled));
  const auto replacement = cancelledPublication.ReservePendingIdentity(provisional);
  ASSERT_TRUE(replacement);
  EXPECT_GT(replacement->publicationGeneration, cancelled->publicationGeneration);
  EXPECT_FALSE(cancelledPublication.CancelReservedIdentity(*cancelled));
  EXPECT_TRUE(cancelledPublication.CancelReservedIdentity(*replacement));
  VulkanOutputTargetView view;
  EXPECT_FALSE(coordinator->ReservePendingVideoOutputRead(wrong, view));
  ASSERT_TRUE(coordinator->ReservePendingVideoOutputRead(*binding, view));
  EXPECT_EQ(view.handle, binding->handle);
  EXPECT_EQ(view.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  VulkanOutputTargetView duplicate;
  EXPECT_FALSE(coordinator->ReservePendingVideoOutputRead(*binding, duplicate));
  EXPECT_FALSE(coordinator->CancelUnsubmittedPendingVideoOutputRead(wrong));
  ASSERT_TRUE(coordinator->CancelUnsubmittedPendingVideoOutputRead(*binding));
  ASSERT_TRUE(coordinator->ReservePendingVideoOutputRead(*binding, view));
  auto& commands = bundle.Foundation()->Commands();
  auto& authority = bundle.Foundation()->Completion();
  const auto identity = authority.ExecutionContext();
  VulkanCommandRecording consumer;
  ASSERT_EQ(commands.Begin(consumer, identity), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_FALSE(coordinator->RecordPendingVideoOutputReadBarrier(wrong, consumer,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  ASSERT_TRUE(coordinator->RecordPendingVideoOutputReadBarrier(*binding, consumer,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  ASSERT_TRUE(coordinator->RecordPendingVideoOutputReadBarrier(*binding, consumer,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  ASSERT_EQ(commands.End(consumer, identity), VulkanCommandEndStatus::SUCCESS);
  VulkanAcceptedTransferContinuation accepted;
  ASSERT_EQ(commands.SubmitTransferContinuation(consumer, identity, authority,
      binding->producer, {}, accepted), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(coordinator->MarkPendingVideoOutputReadSubmitted(*binding, accepted));
  EXPECT_FALSE(coordinator->CancelUnsubmittedPendingVideoOutputRead(*binding));
  EXPECT_FALSE(pq->Publication().Current());
  state.completedValue = binding->producer.Token().timelineValue;
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_TRUE(fused->ProducerSettled());
  EXPECT_FALSE(coordinator->ObservePendingVideoOutputRead(ticket));
  EXPECT_FALSE(pq->Publication().Current());
  EXPECT_EQ(pq->Targets().ObserveSlot(binding->handle.slot)->completion,
            accepted.Consumer().Token());
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  state.completedValue = accepted.Consumer().Token().timelineValue;
  ASSERT_EQ(commands.Poll(consumer, identity), VulkanCommandPollStatus::COMPLETE);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq->Publication().Current());
  EXPECT_EQ(pq->Publication().Current()->view.handle, binding->handle);
  EXPECT_EQ(pq->Publication().Current()->completion, binding->producer.Token());
  EXPECT_EQ(pq->Publication().Current()->workTicket, std::optional{ticket});
  EXPECT_EQ(pq->Publication().Current()->ExactPresentationOutputIdentity(), reserved);
  EXPECT_FALSE(pq->Publication().ReservedIdentity());
  EXPECT_FALSE(coordinator->ReservePendingPqPresentationIdentity(*binding));
  EXPECT_FALSE(coordinator->ReservePendingVideoOutputRead(*binding, view));
  EXPECT_EQ(state.presents, 0U);
  auto last = pq->Publication().Take();
  ASSERT_TRUE(last);
  ASSERT_EQ(last->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  result.bundle.reset();
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       PendingPqNativeCopyConsumesExactPublicationOpportunity)
{
  for (const unsigned scenario : {0U, 1U, 2U})
  {
    SCOPED_TRACE(scenario);
    const bool allowIssue = scenario != 0;
    const bool releaseBeforeCopySettlement = scenario == 2;
    CScopedRuntimeProgressGuiRegistration guiRegistration;
    TEST::NativeGraphState state;
    state.enableSwapchainMaintenance1 = true;
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
    struct IssueProbe
    {
      unsigned validations{};
      bool rejectPreSubmit{};
      unsigned begun{};
      unsigned finished{};
      bool allow{};
      KODI::VIDEO::VideoPresentationIssueResult result{KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN};
      KODI::VIDEO::VideoPresentationNativeAttemptIdentity attempt;
    } probe;
    probe.allow = allowIssue;
    auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
              VulkanRuntimeWaylandTargetStatus::SUCCESS);
    ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
    TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
        bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
        bundle.SwapchainGeneration());
    ASSERT_TRUE(bundle.Activate());
    ScopedVideoGraphAttachState attachState;
    ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
              VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
    auto* coordinator = bundle.FrameCoordinator();
    auto* pq = bundle.PqOutputGraph();
    ASSERT_NE(coordinator, nullptr);
    ASSERT_NE(pq, nullptr);
    ASSERT_TRUE(pq->NormalExecutionIdle());
    const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
        KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
        KODI::VIDEO::GuiColorTransfer::LINEAR,
        KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    const VideoPictureIdentity first{8, 71, 4};
    auto* const fused = pq->FusedExecutor();
    ASSERT_NE(fused, nullptr);
    const auto ticket = MakeBuilderWorkTicket(bundle, first, 0, first.sequence, first.sequence);
    ASSERT_TRUE(ticket.IsValid());
    ASSERT_TRUE(PublishVideoTarget(
        *bundle.VideoGraph(), *bundle.Foundation(), first, first.sequence, 0, hdrDomain,
        KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
            static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
        KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, first);
    ASSERT_TRUE(input.videoFrame->IsValid());
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
    state.autoComplete = false;
    ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
    const auto binding = coordinator->ObservePendingVideoOutputRead(ticket);
    ASSERT_TRUE(binding);
    EXPECT_TRUE(binding->pq);
    EXPECT_EQ(binding->handle, fused->OutputHandle());
    EXPECT_EQ(binding->producer, fused->AcceptedCompletion());
    ASSERT_LT(state.completedValue, binding->producer.Token().timelineValue);
    EXPECT_FALSE(pq->Publication().Current());
    auto stale = ticket;
    ++stale.identity.value;
    EXPECT_FALSE(coordinator->ObservePendingVideoOutputRead(stale));
    EXPECT_FALSE(bundle.ReserveOwnerPendingPqPresentationIdentity(stale));
    const auto reserved = bundle.ReserveOwnerPendingPqPresentationIdentity(ticket);
    ASSERT_TRUE(reserved);
    EXPECT_EQ(bundle.ReserveOwnerPendingPqPresentationIdentity(ticket), reserved);
    EXPECT_FALSE(pq->Publication().Current());
    using namespace KODI::VIDEO;
    VideoPresentationPermit permit;
    permit.identity = {ticket.identity.authorityGeneration, 101};
    permit.workTicket = ticket;
    permit.workTicketIdentity = ticket.identity;
    permit.source = ticket.source;
    permit.handle = ticket.handle;
    permit.timelineGeneration = ticket.timelineGeneration;
    permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
    permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
    permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
    permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
    permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
    permit.runtimeGeneration = ticket.runtimeGeneration;
    permit.executionContextGeneration = ticket.executionContextGeneration;
    permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
    permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
    permit.output = *reserved;
    permit.feedbackId = 101;
    ASSERT_TRUE(permit.IsValid());
    auto wrongPermit = permit;
    ++wrongPermit.output.slotGeneration;
    VulkanOutputTargetView view;
    EXPECT_FALSE(coordinator->ReservePendingPqPresentationCopy(*binding, wrongPermit, view));
    ASSERT_TRUE(coordinator->ReservePendingPqPresentationCopy(*binding, permit, view));
    EXPECT_EQ(view.handle, binding->handle);
    // A cancelled recording never consumes the publication. The same transaction may retry.
    ASSERT_TRUE(coordinator->CancelUnsubmittedPendingVideoOutputRead(*binding));
    EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
    ASSERT_TRUE(coordinator->ReservePendingPqPresentationCopy(*binding, permit, view));
    VulkanOutputTargetView duplicate;
    EXPECT_FALSE(coordinator->ReservePendingPqPresentationCopy(*binding, permit, duplicate));
    ASSERT_TRUE(coordinator->CancelUnsubmittedPendingVideoOutputRead(*binding));
    auto& commands = bundle.Foundation()->Commands();
    auto& graph = *bundle.PqPresentationGraph();
    const auto identity = bundle.Foundation()->Completion().ExecutionContext();
    auto& target = *bundle.WaylandTarget();
    auto& swapchain = *target.Target().Swapchain();
    auto& lifecycle = *target.Target().Lifecycle();
    VulkanWaylandAcquiredImage acquired;
    VideoPresentationPermitCallbacks callbacks;
    callbacks.context = &probe;
    callbacks.validateIssue = [](void* context, const VideoPresentationPermit&) noexcept
    {
      auto& p = *static_cast<IssueProbe*>(context);
      ++p.validations;
      return !p.rejectPreSubmit || p.validations != 2;
    };
    callbacks.beginIssue = [](void* context, const VideoPresentationPermit&) noexcept
    {
      auto& p = *static_cast<IssueProbe*>(context);
      ++p.begun;
      return p.allow;
    };
    callbacks.finishIssue = [](void* context, const VideoPresentationPermit&,
                               VideoPresentationIssueResult result,
                               const VideoPresentationNativeAttemptIdentity& attempt) noexcept
    {
      auto& p = *static_cast<IssueProbe*>(context);
      ++p.finished;
      p.result = result;
      p.attempt = attempt;
    };
    callbacks.cancelIssue = [](void*, const VideoPresentationPermit&) noexcept {};
    // Exercise exact graph-owned acquisition before the copy's permit-revocation probe.
    const auto acquisitionsBefore = state.acquisitions;
    ASSERT_TRUE(swapchain.HostObservableAcquireEnabled());
    state.acquireFenceStatus = VK_NOT_READY;
    ASSERT_EQ(graph.AcquirePendingOutputImage(*coordinator, *binding, permit, callbacks, acquired),
              VulkanWaylandFrameStatus::ACQUIRE_PENDING);
    ASSERT_TRUE(acquired.IsValid());
    EXPECT_TRUE(graph.HasPendingAcquire());
    EXPECT_TRUE(graph.HasOutstandingOwnership());
    EXPECT_FALSE(graph.HasSubmittedPresentationWork());
    EXPECT_EQ(graph.ActivePermit(), std::optional{permit});
    ASSERT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::PENDING);
    EXPECT_EQ(graph.PresentCompletedOutput(), VulkanRuntimePqPresentationGraphStatus::PENDING);
    const auto firstAcquire = acquired;
    VulkanWaylandAcquiredImage wrongAcquire;
    EXPECT_EQ(graph.AcquirePendingOutputImage(*coordinator, *binding, wrongPermit, callbacks,
                                              wrongAcquire), VulkanWaylandFrameStatus::INVALID_REQUEST);
    EXPECT_FALSE(wrongAcquire.IsValid());
    EXPECT_EQ(state.acquisitions, acquisitionsBefore + 1);
    state.acquireFenceStatus = VK_SUCCESS;
    probe.validations = 0;
    ASSERT_EQ(graph.AcquirePendingOutputImage(*coordinator, *binding, permit, callbacks, acquired),
              VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_EQ(acquired, firstAcquire);
    EXPECT_EQ(state.acquisitions, acquisitionsBefore + 1);
    if (scenario == 0)
    {
      // Explicit cancellation returns the exact acquire without consuming the producer.
      ASSERT_EQ(graph.CancelPendingAcquire(), VulkanRuntimePqPresentationGraphStatus::CANCELLED);
      EXPECT_FALSE(graph.HasOutstandingOwnership());
      EXPECT_FALSE(graph.ActivePermit());
      EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
      EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
      ++permit.identity.value;
      ++permit.feedbackId;
      probe.validations = 0;
      ASSERT_TRUE(permit.IsValid());
      ASSERT_EQ(graph.AcquirePendingOutputImage(*coordinator, *binding, permit, callbacks, acquired),
                VulkanWaylandFrameStatus::SUCCESS);
      EXPECT_EQ(state.acquisitions, acquisitionsBefore + 2);
    }
    probe.validations = 0;
    const auto submissions = state.submissions.size();
    const auto copies = state.copyImageCalls;
    auto submit = [&]()
    {
      return graph.SubmitPendingOutputCopy(*coordinator, *binding, permit, callbacks, acquired);
    };
    // Revocation after command recording must discard the unissued recording and
    // leave the same acquisition and publication opportunity intact.
    probe.rejectPreSubmit = true;
    ASSERT_EQ(submit(), VulkanPendingPqNativeCopyStatus::REJECTED);
    EXPECT_EQ(probe.validations, 2U);
    probe.rejectPreSubmit = false;
    EXPECT_TRUE(graph.HasOutstandingOwnership());
    EXPECT_TRUE(graph.HasPendingAcquire());
    EXPECT_EQ(graph.ActivePermit(), std::optional{permit});
    EXPECT_EQ(state.submissions.size(), submissions);
    EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
    EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
    ASSERT_EQ(submit(), VulkanPendingPqNativeCopyStatus::SUBMITTED);
    ASSERT_NE(graph.PendingOutputCopy(), nullptr);
    const auto nativeCopy = *graph.PendingOutputCopy();
    const auto& consumer = nativeCopy.recording;
    const auto& accepted = nativeCopy.accepted;
    EXPECT_TRUE(graph.IsPending());
    EXPECT_TRUE(graph.HasOutstandingOwnership());
    EXPECT_TRUE(graph.HasSubmittedPresentationWork());
    EXPECT_FALSE(graph.HasPendingAcquire());
    EXPECT_EQ(graph.ActivePermit(), std::optional{permit});
    EXPECT_EQ(graph.ReadyOutput(), nullptr);
    EXPECT_EQ(graph.SubmittedOutput(), nullptr);
    ASSERT_NE(graph.PendingCopyCompletionToken(), nullptr);
    EXPECT_EQ(*graph.PendingCopyCompletionToken(), nativeCopy.presentationCompletion);
    EXPECT_EQ(graph.PresentCompletedOutput(), VulkanRuntimePqPresentationGraphStatus::PENDING);
    EXPECT_EQ(graph.CancelPendingAcquire(), VulkanRuntimePqPresentationGraphStatus::FAILED);
    EXPECT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::PENDING);
    EXPECT_EQ(submit(), VulkanPendingPqNativeCopyStatus::REJECTED);
    ASSERT_TRUE(accepted.IsValid());
    EXPECT_EQ(accepted.Producer(), binding->producer);
    EXPECT_EQ(state.copyImageCalls, copies + 2);
    ASSERT_GT(state.submissions.size(), submissions);
    const auto& submission = state.submissions.back();
    const auto& producer = binding->producer.Token();
    const auto wait = std::find(submission.waitSemaphores.begin(),
                                submission.waitSemaphores.end(), producer.semaphore);
    ASSERT_NE(wait, submission.waitSemaphores.end());
    const auto index = static_cast<std::size_t>(wait - submission.waitSemaphores.begin());
    EXPECT_EQ(submission.waitValues.at(index), producer.timelineValue);
    EXPECT_EQ(submission.waitStages.at(index), VK_PIPELINE_STAGE_TRANSFER_BIT);
    EXPECT_NE(std::find(submission.signalSemaphores.begin(), submission.signalSemaphores.end(),
                        swapchain.RenderFinishedSemaphore(acquired.index)),
              submission.signalSemaphores.end());
    EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::SUBMITTED);
    EXPECT_EQ(lifecycle.Record(acquired.index)->completion, nativeCopy.presentationCompletion);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_FALSE(coordinator->MarkPendingPqPresentationCopySubmitted(*binding, permit, accepted));
    EXPECT_FALSE(coordinator->CancelUnsubmittedPendingVideoOutputRead(*binding));
    unsigned feedbackBegun{}, feedbackFinished{}, attemptsFinished{};
    VulkanWaylandNativeFeedbackOwner feedback;
    feedback.beginIssue = [&](const VulkanWaylandPresentOperationIdentity&, bool& created)
    {
      ++feedbackBegun;
      EXPECT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::PENDING);
      created = true;
      return true;
    };
    feedback.finishIssue = [&](const VulkanWaylandPresentOperationIdentity& attempted,
                               const VulkanWaylandPresentOperation& operation)
    {
      ++feedbackFinished;
      EXPECT_EQ(attempted, operation.identity);
    };
    feedback.finishAttempt = [&](const VulkanWaylandPresentOperationIdentity& attempted,
                                 const VulkanWaylandPresentOperation& operation)
    {
      ++attemptsFinished;
      EXPECT_EQ(attempted, operation.identity);
    };
    const auto issue = [&](const VideoPresentationPermit& candidate,
                           const VulkanWaylandAcquiredImage& image,
                           VulkanWaylandPresentOperation& operation)
    {
      return graph.IssuePendingOutputCopy(candidate, callbacks, image, operation, feedback);
    };
    VulkanWaylandPresentOperation operation;
    auto wrongImage = acquired;
    ++wrongImage.imageGeneration;
    EXPECT_EQ(issue(wrongPermit, acquired, operation), VulkanWaylandPresentationStatus::INVALID_INPUT);
    EXPECT_EQ(issue(permit, wrongImage, operation), VulkanWaylandPresentationStatus::INVALID_INPUT);
    EXPECT_EQ(probe.begun, 0U);
    ASSERT_LT(state.completedValue, producer.timelineValue);
    EXPECT_EQ(issue(permit, acquired, operation), allowIssue
        ? VulkanWaylandPresentationStatus::SUCCESS
        : VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED);
    EXPECT_EQ(probe.begun, 1U);
    EXPECT_EQ(probe.finished, allowIssue ? 1U : 0U);
    EXPECT_EQ(feedbackBegun, allowIssue ? 1U : 0U);
    EXPECT_EQ(feedbackFinished, allowIssue ? 1U : 0U);
    EXPECT_EQ(attemptsFinished, allowIssue ? 1U : 0U);
    EXPECT_EQ(state.presents, allowIssue ? 1U : 0U);
    if (allowIssue)
    {
      EXPECT_EQ(probe.result, VideoPresentationIssueResult::ACCEPTED);
      EXPECT_TRUE(probe.attempt.IsValid());
      EXPECT_EQ(probe.attempt.serial, operation.identity.serial);
      EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
      EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::PRESENT_QUEUED);
    }
    else
      EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::SUBMITTED);
    VulkanWaylandPresentOperation duplicateOperation;
    EXPECT_EQ(issue(permit, acquired, duplicateOperation), VulkanWaylandPresentationStatus::INVALID_INPUT);
    EXPECT_EQ(probe.begun, 1U);
    EXPECT_EQ(state.presents, allowIssue ? 1U : 0U);
    state.completedValue = binding->producer.Token().timelineValue;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_TRUE(fused->ProducerSettled());
    EXPECT_FALSE(pq->Publication().Current());
    EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
    EXPECT_EQ(pq->Targets().ObserveSlot(binding->handle.slot)->completion,
              accepted.Consumer().Token());
    EXPECT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::PENDING);
    state.completedValue = accepted.Consumer().Token().timelineValue;
    if (releaseBeforeCopySettlement)
    {
      ASSERT_EQ(lifecycle.ProgressExactPresentRelease(swapchain, operation.identity),
                VulkanWaylandFrameStatus::SUCCESS);
    }
    ASSERT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::COMPLETE);
    EXPECT_FALSE(graph.IsPending());
    EXPECT_FALSE(graph.HasOutstandingOwnership());
    EXPECT_FALSE(graph.ActivePermit());
    EXPECT_EQ(graph.PendingCopyCompletionToken(), nullptr);
    EXPECT_EQ(graph.PendingOutputCopy(), nullptr);
    EXPECT_EQ(commands.Poll(consumer, identity), VulkanCommandPollStatus::INVALID_COMMAND);
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(pq->Publication().Current());
    EXPECT_FALSE(pq->Publication().ReservedIdentity());
    EXPECT_TRUE(pq->NormalExecutionIdle());
    EXPECT_FALSE(pq->Targets().HasOutstandingOwnership());
    EXPECT_FALSE(bundle.ReserveOwnerPendingPqPresentationIdentity(ticket));
    EXPECT_EQ(state.presents, allowIssue ? 1U : 0U);
    if (allowIssue)
    {
      EXPECT_EQ(lifecycle.State(acquired.index), releaseBeforeCopySettlement
          ? VulkanWaylandImageState::PRESENT_RELEASED : VulkanWaylandImageState::PRESENT_QUEUED);
      EXPECT_EQ(lifecycle.ProgressExactPresentRelease(swapchain, operation.identity),
                VulkanWaylandFrameStatus::SUCCESS);
    }
    else
      EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
    result.bundle.reset();
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, PendingPqNativeCopyUsesPresentationOwnerDispatch)
{
  for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U})
  {
    SCOPED_TRACE(scenario);
    CScopedRuntimeProgressGuiRegistration guiRegistration;
    TEST::NativeGraphState state;
    state.enableSwapchainMaintenance1 = scenario != 3;
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
    struct Probe
    {
      unsigned begun{}, finished{}, cancelled{};
      bool valid{true};
      KODI::VIDEO::VideoPresentationIssueResult result{KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN};
    } probe;
    auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
              VulkanRuntimeWaylandTargetStatus::SUCCESS);
    ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
    TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
        bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
        bundle.SwapchainGeneration());
    ASSERT_TRUE(bundle.Activate());
    ScopedVideoGraphAttachState attachState;
    ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
              VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
    auto* coordinator = bundle.FrameCoordinator();
    auto* pq = bundle.PqOutputGraph();
    ASSERT_NE(coordinator, nullptr);
    ASSERT_NE(pq, nullptr);
    ASSERT_TRUE(pq->NormalExecutionIdle());
    const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
        KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
        KODI::VIDEO::GuiColorTransfer::LINEAR,
        KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    const VideoPictureIdentity first{8, 71, 4};
    auto* const fused = pq->FusedExecutor();
    ASSERT_NE(fused, nullptr);
    const auto ticket = MakeBuilderWorkTicket(bundle, first, 0, first.sequence, first.sequence);
    ASSERT_TRUE(ticket.IsValid());
    const std::optional<bool> expectedRpu = scenario == 0 ? std::optional{true}
        : scenario == 1 ? std::optional{false} : std::nullopt;
    ASSERT_TRUE(PublishVideoTarget(
        *bundle.VideoGraph(), *bundle.Foundation(), first, first.sequence, 0, hdrDomain,
        KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
            static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
        KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket, true, expectedRpu));
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, first);
    ASSERT_TRUE(input.videoFrame->IsValid());
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
    state.autoComplete = false;
    ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
    const auto binding = coordinator->ObservePendingVideoOutputRead(ticket);
    ASSERT_TRUE(binding);
    EXPECT_TRUE(binding->pq);
    EXPECT_EQ(binding->handle, fused->OutputHandle());
    EXPECT_EQ(binding->producer, fused->AcceptedCompletion());
    ASSERT_LT(state.completedValue, binding->producer.Token().timelineValue);
    EXPECT_FALSE(pq->Publication().Current());
    auto stale = ticket;
    ++stale.identity.value;
    EXPECT_FALSE(coordinator->ObservePendingVideoOutputRead(stale));
    EXPECT_FALSE(bundle.ReserveOwnerPendingPqPresentationIdentity(stale));
    EXPECT_EQ(bundle.PqPresentationGraph()->SupportsPendingOutputAcquire(), scenario != 3);
    const auto reserved = bundle.ReserveOwnerPendingPqPresentationIdentity(ticket);
    if (scenario == 3)
    {
      EXPECT_FALSE(reserved);
      EXPECT_FALSE(pq->Publication().ReservedIdentity());
      EXPECT_FALSE(pq->Publication().Current());
      state.completedValue = binding->producer.Token().timelineValue;
      ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      auto completed = pq->Publication().Take();
      ASSERT_TRUE(completed);
      ASSERT_EQ(completed->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      result.bundle.reset();
      continue;
    }
    ASSERT_TRUE(reserved);
    EXPECT_EQ(bundle.ReserveOwnerPendingPqPresentationIdentity(ticket), reserved);
    EXPECT_FALSE(pq->Publication().Current());
    using namespace KODI::VIDEO;
    VideoPresentationPermit permit;
    permit.identity = {ticket.identity.authorityGeneration, 101};
    permit.workTicket = ticket;
    permit.workTicketIdentity = ticket.identity;
    permit.source = ticket.source;
    permit.handle = ticket.handle;
    permit.timelineGeneration = ticket.timelineGeneration;
    permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
    permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
    permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
    permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
    permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
    permit.runtimeGeneration = ticket.runtimeGeneration;
    permit.executionContextGeneration = ticket.executionContextGeneration;
    permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
    permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
    permit.output = *reserved;
    permit.feedbackId = 101;
    ASSERT_TRUE(permit.IsValid());
    const auto evidence = coordinator->ObservePendingPqRpuEvidence(permit);
    ASSERT_TRUE(evidence);
    EXPECT_EQ(evidence->qualifiedRpuRenderInputAttached, expectedRpu);
    EXPECT_EQ(evidence->outputHandle, binding->handle);
    EXPECT_EQ(evidence->outputPublicationGeneration, reserved->publicationGeneration);
    EXPECT_EQ(evidence->workTicket, ticket);
    EXPECT_EQ(evidence->feedbackId, permit.feedbackId);
    EXPECT_FALSE(evidence->ResolvePresented(permit.feedbackId, binding->handle,
                                            reserved->publicationGeneration, true, false));
    EXPECT_FALSE(evidence->ResolvePresented(permit.feedbackId, binding->handle,
                                            reserved->publicationGeneration, false, true));
    const auto presented = evidence->ResolvePresented(permit.feedbackId, binding->handle,
                                                       reserved->publicationGeneration, true, true);
    ASSERT_TRUE(presented);
    EXPECT_EQ(*presented, expectedRpu);
    auto wrongPermit = permit;
    ++wrongPermit.output.slotGeneration;
    EXPECT_FALSE(coordinator->ObservePendingPqRpuEvidence(wrongPermit));
    EXPECT_FALSE(pq->Publication().Current());
    auto& graph = *bundle.PqPresentationGraph();
    auto& target = *bundle.WaylandTarget();
    auto& swapchain = *target.Target().Swapchain();
    auto& lifecycle = *target.Target().Lifecycle();
    VideoPresentationPermitCallbacks callbacks;
    callbacks.context = &probe;
    callbacks.validateIssue = [](void* context, const VideoPresentationPermit&) noexcept
    {
      return static_cast<Probe*>(context)->valid;
    };
    callbacks.beginIssue = [](void* context, const VideoPresentationPermit&) noexcept
    {
      ++static_cast<Probe*>(context)->begun;
      return true;
    };
    callbacks.finishIssue = [](void* context, const VideoPresentationPermit&,
                               VideoPresentationIssueResult result,
                               const VideoPresentationNativeAttemptIdentity&) noexcept
    {
      auto& p = *static_cast<Probe*>(context);
      ++p.finished;
      p.result = result;
    };
    callbacks.cancelIssue = [](void* context, const VideoPresentationPermit&) noexcept
    {
      ++static_cast<Probe*>(context)->cancelled;
    };
    using Disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
    const auto present = [&]()
    {
      return bundle.PresentCompletedOutputForPresentationTarget(
          PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
          bundle.OutputPresentationTargetIdentity(), permit.feedbackId, permit, callbacks);
    };
    const auto acquisitions = state.acquisitions;
    if (scenario != 0)
    {
      state.acquireFenceStatus = VK_NOT_READY;
      EXPECT_EQ(present().presentation, Disposition::NONE);
      EXPECT_EQ(graph.PendingOutputAcquirePermit(), std::optional{permit});
      EXPECT_FALSE(graph.ObservePendingOutputAcquireReady());
      EXPECT_EQ(state.acquisitions, acquisitions + 1);
      EXPECT_EQ(state.presents, 0U);
      EXPECT_EQ(probe.begun, 0U);
      EXPECT_FALSE(pq->Publication().Current());
      if (scenario == 5)
      {
        // Genuine revocation while the WSI fence is pending: cancel exactly once,
        // retain the acquired image until release is proven, and preserve the producer.
        probe.valid = false;
        ASSERT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE);
        EXPECT_EQ(probe.cancelled, 1U);
        EXPECT_TRUE(graph.HasPendingAcquire());
        EXPECT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE);
        EXPECT_EQ(probe.cancelled, 1U);
        state.acquireFenceStatus = VK_SUCCESS;
        ASSERT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::CANCELLED);
        EXPECT_FALSE(graph.HasPendingAcquire());
        EXPECT_EQ(probe.cancelled, 1U);
        EXPECT_EQ(probe.begun, 0U);
        EXPECT_EQ(state.presents, 0U);
        EXPECT_EQ(state.acquisitions, acquisitions + 1);
        EXPECT_EQ(pq->Publication().ReservedIdentity(), reserved);
        EXPECT_FALSE(pq->Publication().Current());
        EXPECT_EQ(coordinator->ObservePendingVideoOutputRead(ticket), binding);
        state.completedValue = binding->producer.Token().timelineValue;
        ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
        auto completed = pq->Publication().Take();
        ASSERT_TRUE(completed);
        EXPECT_EQ(completed->publicationGeneration, reserved->publicationGeneration);
        ASSERT_EQ(completed->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
        result.bundle.reset();
        continue;
      }
      state.acquireFenceStatus = VK_SUCCESS;
      EXPECT_TRUE(graph.ObservePendingOutputAcquireReady());
      EXPECT_EQ(graph.PendingOutputAcquirePermit(), std::optional{permit});
      EXPECT_EQ(state.acquisitions, acquisitions + 1);
    }
    if (scenario == 2 || scenario == 4)
    {
      // Completion during deferred acquire must not strand the normal mailbox.
      state.completedValue = binding->producer.Token().timelineValue;
      ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_FALSE(coordinator->ObservePendingPqRpuEvidence(permit));
      const auto completedEvidence = MakeVulkanPqPresentationRpuEvidence(
          *pq->Publication().Current(), permit.feedbackId);
      ASSERT_TRUE(completedEvidence);
      EXPECT_EQ(completedEvidence->qualifiedRpuRenderInputAttached, expectedRpu);
      EXPECT_EQ(completedEvidence->videoPublicationKey, evidence->videoPublicationKey);
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration,
                reserved->publicationGeneration);
      if (scenario == 2)
        EXPECT_EQ(present().presentation, Disposition::FAILED);
      else
        EXPECT_EQ(graph.Reconcile(), VulkanRuntimePqPresentationGraphStatus::CANCELLED);
      EXPECT_FALSE(graph.HasPendingAcquire());
      EXPECT_FALSE(graph.PendingOutputAcquirePermit());
      EXPECT_EQ(probe.cancelled, 1U);
      EXPECT_EQ(probe.begun, 0U);
      EXPECT_EQ(state.presents, 0U);
      EXPECT_EQ(state.acquisitions, acquisitions + 1);
      EXPECT_TRUE(pq->Publication().Current());
      auto completed = pq->Publication().Take();
      ASSERT_TRUE(completed);
      ASSERT_EQ(completed->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      result.bundle.reset();
      continue;
    }
    ASSERT_LT(state.completedValue, binding->producer.Token().timelineValue);
    const auto receipt = present();
    ASSERT_EQ(receipt.presentation, Disposition::SUBMITTED);
    EXPECT_EQ(receipt.submittedVideoWorkTicket, std::optional{ticket});
    EXPECT_EQ(receipt.submittedPqOutputHandle, binding->handle);
    EXPECT_EQ(receipt.submittedPqPublicationGeneration, reserved->publicationGeneration);
    EXPECT_FALSE(receipt.submittedSourceLessPqOutput);
    ASSERT_TRUE(receipt.nativePresentOperation);
    EXPECT_EQ(probe.begun, 1U);
    EXPECT_EQ(probe.finished, 1U);
    EXPECT_EQ(probe.result, VideoPresentationIssueResult::ACCEPTED);
    EXPECT_EQ(probe.cancelled, 0U);
    EXPECT_EQ(state.acquisitions, acquisitions + 1);
    EXPECT_EQ(state.presents, 1U);
    EXPECT_FALSE(pq->Publication().Current());
    EXPECT_EQ(graph.SubmittedOutput(), nullptr);
    ASSERT_NE(graph.PendingOutputCopy(), nullptr);
    const auto copy = *graph.PendingOutputCopy();
    EXPECT_EQ(bundle.ObserveSubmittedNativePresentationCopyCompletion(),
              std::optional{copy.presentationCompletion});
    EXPECT_NE(present().presentation, Disposition::SUBMITTED);
    EXPECT_EQ(state.presents, 1U);
    state.completedValue = binding->producer.Token().timelineValue;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    state.completedValue = copy.accepted.Consumer().Token().timelineValue;
    ASSERT_TRUE(bundle.ReconcileCompletedNativePresentationCopy(copy.presentationCompletion));
    EXPECT_FALSE(graph.PendingOutputCopy());
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(pq->Publication().Current());
    EXPECT_FALSE(pq->Publication().ReservedIdentity());
    EXPECT_EQ(lifecycle.ProgressExactPresentRelease(swapchain,
                  receipt.nativePresentOperation->identity), VulkanWaylandFrameStatus::SUCCESS);
    result.bundle.reset();
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       OwnerVideoPqSettlementPublishesExactSuccessorWithoutBroadProgression)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  auto* coordinator = bundle.FrameCoordinator();
  auto* pq = bundle.PqOutputGraph();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(pq, nullptr);
  ASSERT_TRUE(pq->NormalExecutionIdle());
  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const VideoPictureIdentity first{8, 71, 4};
  const VideoPictureIdentity second{8, 72, 4};
  auto* const fused = pq->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  uint64_t firstGeneration{};
  uint64_t previousOutputCompletion{};
  for (const auto& source : {first, second})
  {
    SCOPED_TRACE(source.sequence);
    const std::size_t slot = source == first ? 0 : 1;
    const auto ticket = MakeBuilderWorkTicket(bundle, source, static_cast<int>(slot),
                                              source.sequence, source.sequence);
    ASSERT_TRUE(ticket.IsValid());
    ASSERT_TRUE(PublishVideoTarget(
        *bundle.VideoGraph(), *bundle.Foundation(), source, source.sequence, slot, hdrDomain,
        KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
            static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
        KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
    ASSERT_TRUE(input.videoFrame->IsValid());
    ASSERT_EQ(input.videoFrame->workTicket, std::optional{ticket});
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
    state.autoComplete = false;
    auto staleAdmission = ticket;
    ++staleAdmission.identity.value;
    const auto beforeAdmission = state.submissions.size();
    EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(staleAdmission));
    EXPECT_EQ(state.submissions.size(), beforeAdmission);
    ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
    const auto admittedSubmissions = state.submissions.size();
    EXPECT_GT(admittedSubmissions, beforeAdmission);
    EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
    EXPECT_EQ(state.submissions.size(), admittedSubmissions);
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::PENDING);
    ASSERT_TRUE(fused->HasOutputLease());
    EXPECT_EQ(coordinator->InputVideoSourceForDiagnostics(), std::optional{source});
    EXPECT_EQ(coordinator->InputVideoWorkTicketForDiagnostics(), std::optional{ticket});
    const auto output = fused->CompletionToken();
    ASSERT_TRUE(output.IsValid());
    EXPECT_GT(output.timelineValue, previousOutputCompletion);
    EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{output});
    const auto dependency = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(dependency);
    EXPECT_EQ(dependency->Token(), output);
    EXPECT_EQ(bundle.ObserveRuntimeCommands().runtimeOutstanding, 1U);
    const auto submissions = state.submissions.size();
    const auto draws = state.fusedOutputDrawCalls;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(output));
    auto wrongTicket = ticket;
    ++wrongTicket.identity.value;
    EXPECT_FALSE(bundle.ObserveOwnerPendingPqOutput(wrongTicket));
    if (source == first)
      EXPECT_EQ(bundle.ObserveOwnerPendingPqOutput(ticket), std::optional{output})
          << "ACCEPTED_FUSED_PQ_OUTPUT_MUST_ADMIT_EXACT_RELEASE_OBSERVATION";
    else
      EXPECT_FALSE(bundle.ObserveOwnerPendingPqOutput(ticket))
          << "An occupied predecessor publication must preserve independent observation";
    EXPECT_EQ(state.submissions.size(), submissions);
    auto wrongCompletion = output;
    --wrongCompletion.timelineValue;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(wrongCompletion));
    auto foreign = output;
    ++foreign.presentationGeneration;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(foreign));
    ASSERT_LT(state.completedValue, output.timelineValue);
    EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{output});
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(output));
    EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_FALSE(fused->HasCompletedResult());
    if (source == first)
      EXPECT_FALSE(pq->Publication().HasCurrent());
    else
    {
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
    }
    state.completedValue = output.timelineValue;
    const auto terminal = bundle.ReconcileCompletedFrameExecution(output);
    if (source == first)
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
      EXPECT_EQ(pq->Publication().Current()->workTicket, std::optional{ticket});
      EXPECT_EQ(pq->Publication().Current()->completion, output);
      firstGeneration = pq->Publication().Current()->publicationGeneration;
    }
    else
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_TRUE(fused->HasCompletedResult());
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      auto predecessor = pq->Publication().Take();
      ASSERT_TRUE(predecessor);
      ASSERT_EQ(predecessor->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      // The consumer released mailbox capacity. Reconcile only the already accepted
      // successor; no renderer begin or unrelated runtime progression is required.
      ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_GT(pq->Publication().Current()->publicationGeneration, firstGeneration);
    }
    const auto& publication = pq->Publication().Current();
    ASSERT_TRUE(publication);
    EXPECT_EQ(publication->videoSourceIdentity, std::optional{source});
    EXPECT_EQ(publication->workTicket, std::optional{ticket});
    EXPECT_EQ(publication->completion, output);
    EXPECT_FALSE(fused->HasCompletedResult());
    EXPECT_FALSE(bundle.ObserveOwnerPendingPqOutput(ticket));
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(output));
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_EQ(state.submissions.size(), submissions);
    EXPECT_EQ(state.fusedOutputDrawCalls, draws);
    EXPECT_EQ(state.presents, 0U);
    previousOutputCompletion = output.timelineValue;
    state.autoComplete = true;
  }
  auto last = pq->Publication().Take();
  ASSERT_TRUE(last);
  ASSERT_EQ(last->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

static void VerifyOwnerVideoPqBoundedTransactions(bool exactFreshPqOnly)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 3);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  auto* const coordinator = bundle.FrameCoordinator();
  auto* const pq = bundle.PqOutputGraph();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(pq, nullptr);
  ASSERT_EQ(pq->NormalLaneCount(), 2U);

  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const auto maximum = KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
      static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS));
  const VideoPictureIdentity sourceA{8, 81, 4};
  const VideoPictureIdentity sourceB{8, 82, 4};
  const VideoPictureIdentity sourceC{8, 83, 4};
  const std::array sources{sourceA, sourceB, sourceC};
  std::array<KODI::VIDEO::VideoPresentationWorkTicket, 3> tickets;
  std::array<VulkanRuntimeFrameInput, 3> inputs;
  for (std::size_t index = 0; index < sources.size(); ++index)
  {
    const auto& source = sources[index];
    auto& ticket = tickets[index];
    ticket = MakeBuilderWorkTicket(bundle, source, static_cast<int>(index), source.sequence,
                                   source.sequence);
    ASSERT_TRUE(ticket.IsValid());
    ASSERT_TRUE(PublishVideoTarget(
        *bundle.VideoGraph(), *bundle.Foundation(), source, source.sequence, index, hdrDomain,
        maximum, KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
    auto& input = inputs[index];
    input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
    ASSERT_TRUE(input.videoFrame->IsValid());
    ASSERT_EQ(input.videoFrame->workTicket, std::optional{ticket});
  }
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  for (auto& input : inputs)
  {
    // All three immutable requests use the same completed retained GUI snapshot and the exact
    // same output contract. Only the source ticket changes.
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
  }

  const auto fusedDrawsBeforeA = state.fusedOutputDrawCalls;
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, inputs[0].videoFrame));
  state.autoComplete = false;
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(tickets[0], sourceA));
  auto* const executorA = pq->FusedExecutor(0);
  ASSERT_NE(executorA, nullptr);
  ASSERT_EQ(executorA->State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto completionA = executorA->CompletionToken();
  const auto handleA = executorA->OutputHandle();

  const auto duplicateDrawCount = state.fusedOutputDrawCalls;
  if (exactFreshPqOnly)
  {
    EXPECT_FALSE(coordinator->CanAcceptFreshOwnerPqSecondTransaction(inputs[0]));
    EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(tickets[0], sourceA, false, false, true));
    EXPECT_EQ(state.fusedOutputDrawCalls, duplicateDrawCount);
    EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  }
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(inputs[0]));
  EXPECT_EQ(coordinator->ProgressAccepted(inputs[0]),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  EXPECT_EQ(state.fusedOutputDrawCalls, duplicateDrawCount);

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, inputs[1].videoFrame));
  EXPECT_TRUE(bundle.IsActive());
  EXPECT_TRUE(bundle.HasNativeGraph());
  EXPECT_TRUE(bundle.IsVideoFrameExpected());
  EXPECT_TRUE(bundle.HasPresentedVideoFrameExact(sourceB, tickets[1]));
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_FALSE(coordinator->HasQueuedVideoGuiTransaction());
  EXPECT_EQ(tickets[1].runtimeOwnerIdentity, bundle.OwnerInstanceIdentity().value);
  EXPECT_EQ(tickets[1].runtimeGeneration, bundle.Generation());
  EXPECT_EQ(tickets[1].presentationTargetIdentity, bundle.OutputPresentationTargetIdentity());
  EXPECT_EQ(tickets[1].presentationTargetGeneration, bundle.OutputPresentationTargetGeneration());

  auto drawableChanged = inputs[1];
  ++drawableChanged.realizationGeneration;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(drawableChanged))
      << "the second transaction must retain the exact committed drawable generation";
  auto drawableIdentityChanged = inputs[1];
  ++drawableIdentityChanged.videoFrame->workTicket->presentationTargetIdentity.drawable.value;
  ++drawableIdentityChanged.videoFrame->geometry->targetIdentity.drawable.value;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(drawableIdentityChanged))
      << "the exact Wayland drawable identity is part of the transaction scope";
  auto policyChanged = inputs[1];
  policyChanged.outputTransform.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(policyChanged))
      << "the second transaction must retain the active PQ output policy";
  auto outputTransformGenerationChanged = inputs[1];
  ++outputTransformGenerationChanged.outputTransformGeneration;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(outputTransformGenerationChanged));
  auto outputPolicyAuthorityChanged = inputs[1];
  ++outputPolicyAuthorityChanged.videoFrame->workTicket->outputPolicyGeneration;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(outputPolicyAuthorityChanged))
      << "a matching transform value does not bridge distinct output-policy authorities";
  auto runtimeOwnerChanged = inputs[1];
  ++runtimeOwnerChanged.videoFrame->workTicket->runtimeOwnerIdentity;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(runtimeOwnerChanged))
      << "transactions from different runtime owners cannot share an execution window";
  auto guiOnly = inputs[1];
  guiOnly.videoExpected = false;
  guiOnly.videoFrame.reset();
  guiOnly.compositionMode = VulkanCompositionMode::GUI_ONLY;
  const auto drawsBeforeGuiOnly = state.fusedOutputDrawCalls;
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(guiOnly));
  EXPECT_EQ(coordinator->ProgressAccepted(guiOnly), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  EXPECT_EQ(state.fusedOutputDrawCalls, drawsBeforeGuiOnly)
      << "retained GUI refresh demand cannot become a second fused transaction";

  // A proven pre-submit queue rejection releases only B's provisional leases. A remains
  // independently submitted and keeps its exact target, token and source read until completion.
  auto* const foundation = bundle.Foundation();
  ASSERT_NE(foundation, nullptr);
  const auto freeCommandSlotsBeforeRejectedB = foundation->Commands().FreeSlots();
  const auto drawCallsBeforeRejectedB = state.fusedOutputDrawCalls;
  state.nextCommandSubmitResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  const auto submitsBeforeRejectedB = state.submissions.size();
  if (exactFreshPqOnly)
  {
    ASSERT_TRUE(coordinator->CanAcceptFreshOwnerPqSecondTransaction(inputs[1]));
  }
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(tickets[1], sourceB, false, false,
                                                    exactFreshPqOnly));
  EXPECT_FALSE(state.nextCommandSubmitResult);
  EXPECT_EQ(state.submissions.size(), submitsBeforeRejectedB);
  EXPECT_EQ(state.fusedOutputDrawCalls, drawCallsBeforeRejectedB + 1U)
      << "recording can finish before queue submission proves that work was not issued";
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  EXPECT_EQ(executorA->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(executorA->CompletionToken(), completionA);
  EXPECT_EQ(executorA->OutputHandle(), handleA);
  auto* const executorB = pq->FusedExecutor(1);
  ASSERT_NE(executorB, nullptr);
  EXPECT_EQ(executorB->State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(executorB->HasRecording());
  EXPECT_FALSE(executorB->HasOutputLease());
  EXPECT_FALSE(executorB->HasCompletedResult());
  EXPECT_EQ(foundation->Commands().FreeSlots(), freeCommandSlotsBeforeRejectedB)
      << "a queue error proven not submitted must return its exact command slot";
  EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(
                  *bundle.VideoGraph())
                  .Publication()
                  .HasOutstandingReadOwnership());

  if (exactFreshPqOnly)
  {
    ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(tickets[1], sourceB, false, false, true));
    const auto accepted = coordinator->ObservePendingFusedExecutionDependency(tickets[1]);
    ASSERT_TRUE(accepted);
    const auto beforeRepeat = state.submissions.size();
    EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(tickets[1], sourceB, false, false, true));
    EXPECT_EQ(state.submissions.size(), beforeRepeat);
  }
  else
    ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(tickets[1], sourceB, true, true));
  ASSERT_NE(executorB, nullptr);
  ASSERT_EQ(executorB->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_EQ(state.submissions.size(), submitsBeforeRejectedB + 1U)
      << "the accepted fused transaction submits its command with its exact completion marker";
  const auto completionB = executorB->CompletionToken();
  const auto handleB = executorB->OutputHandle();
  ASSERT_TRUE(completionA.IsValid());
  ASSERT_TRUE(completionB.IsValid());
  ASSERT_NE(completionA, completionB);
  ASSERT_LT(completionA.timelineValue, completionB.timelineValue);
  ASSERT_NE(handleA, handleB);
  ASSERT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
  EXPECT_EQ(bundle.ObserveRuntimeCommands().runtimeOutstanding, 2U);
  EXPECT_EQ(state.fusedOutputDrawCalls, fusedDrawsBeforeA + 3U)
      << "two issued commands plus one recorded pre-submit rejection";
  EXPECT_FALSE(coordinator->ObservePendingFusedExecutionDependency(tickets[2]));
  auto mismatchedCompletion = completionB;
  ++mismatchedCompletion.timelineValue;
  EXPECT_FALSE(coordinator->OwnsPendingFrameExecutionCompletion(mismatchedCompletion));

  // C is an independently valid future source with the same runtime and output contract. The
  // third command cannot acquire an executor lane, even though the output pool has capacity.
  const auto drawCount = state.fusedOutputDrawCalls;
  const auto submissionCount = state.submissions.size();
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(inputs[2]));
  if (exactFreshPqOnly)
  {
    EXPECT_FALSE(coordinator->CanAcceptFreshOwnerPqSecondTransaction(inputs[2]));
  }
  EXPECT_EQ(coordinator->ProgressAccepted(inputs[2]),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 2U);
  EXPECT_EQ(state.fusedOutputDrawCalls, drawCount);
  EXPECT_EQ(state.submissions.size(), submissionCount);
  EXPECT_EQ(executorA->CompletionToken(), completionA);
  EXPECT_EQ(executorB->CompletionToken(), completionB);
  const auto dependencyB = coordinator->ObservePendingFusedExecutionDependency(tickets[1]);
  ASSERT_TRUE(dependencyB);
  EXPECT_EQ(dependencyB->Token(), completionB);

  // Completion signals share one monotonic queue timeline, so B's signal proves GPU completion
  // of the prefix. Observe B's exact executor first while leaving A's host observation untouched.
  state.completedValue = std::max(state.completedValue, completionB.timelineValue);
  ASSERT_EQ(pq->ReconcileFusedExecution(1), VulkanFusedOutputProgressStatus::COMPLETE);
  EXPECT_EQ(executorA->State(), VulkanFusedOutputExecutorStatus::PENDING);
  EXPECT_TRUE(executorB->HasCompletedResult());

  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 1U);
  EXPECT_TRUE(executorB->HasCompletedResult());
  ASSERT_TRUE(pq->Publication().Current());
  const auto& publicationA = *pq->Publication().Current();
  ASSERT_EQ(publicationA.videoSourceIdentity, std::optional{sourceA});
  ASSERT_EQ(publicationA.workTicket, std::optional{tickets[0]});
  ASSERT_EQ(publicationA.completion, completionA);
  EXPECT_EQ(publicationA.view.handle, handleA)
      << "the older exact completion remains current; B cannot replace its publication";
  EXPECT_TRUE(bundle.HasCompletedPqOutputForPresentation());
  EXPECT_TRUE(bundle.HasCompletedVideoPqOutputForPresentation());

  // A disposition change remains scoped to the exact published output. It retires A through its
  // existing lease owner; only then may the already-completed B become the single current output.
  const auto outputIdentity = publicationA.ExactPresentationOutputIdentity();
  ASSERT_TRUE(outputIdentity);
  ASSERT_TRUE(outputIdentity->IsValid());
  KODI::VIDEO::VideoPresentationOutputDisposition terminal;
  terminal.state = KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
  terminal.reason = KODI::VIDEO::VideoPresentationEligibilityReason::WORK_TERMINAL;
  terminal.workTicket = tickets[0];
  terminal.output = *outputIdentity;
  auto mismatchedDisposition = terminal;
  ++mismatchedDisposition.output.outputTransformGeneration;
  EXPECT_FALSE(pq->RetireCompletedVideoOutputForDisposition(mismatchedDisposition));
  auto mismatchedLease = terminal;
  ++mismatchedLease.output.slotGeneration;
  EXPECT_FALSE(pq->RetireCompletedVideoOutputForDisposition(mismatchedLease));
  ASSERT_TRUE(pq->Publication().Current());
  EXPECT_EQ(pq->Publication().Current()->view.handle, handleA);
  bundle.SetVideoPresentationOutputDisposition(terminal);
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_OUTPUT_DISPOSITION));
  EXPECT_FALSE(pq->Publication().Current())
      << "the exact terminal disposition released only A's completed publication";
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq->Publication().Current());
  EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{sourceB});
  EXPECT_EQ(pq->Publication().Current()->workTicket, std::optional{tickets[1]});
  EXPECT_EQ(pq->Publication().Current()->completion, completionB);
  EXPECT_EQ(pq->Publication().Current()->view.handle, handleB);
  EXPECT_FALSE(executorB->HasCompletedResult());

  auto last = pq->Publication().Take();
  ASSERT_TRUE(last);
  ASSERT_EQ(last->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       OwnerVideoPqAdmitsTwoBoundedTransactionsAndKeepsPublicationAuthoritative)
{
  VerifyOwnerVideoPqBoundedTransactions(false);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       ExactLateCurrentPqSecondLaneAdmitsNewTicketWithoutReplacingPredecessor)
{
  VerifyOwnerVideoPqBoundedTransactions(true);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       OwnerPqSingleTargetBlocksNewExecutionWhileCurrentPublicationOwnsIt)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  ScopedVideoGraphAttachState graphAttach;
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);

  auto* const coordinator = bundle.FrameCoordinator();
  auto* const pq = bundle.PqOutputGraph();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(pq, nullptr);
  ASSERT_EQ(pq->Targets().TargetCount(), 1U);

  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const auto maximum = KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
      static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS));
  const VideoPictureIdentity sourceA{9, 91, 5};
  const VideoPictureIdentity sourceB{9, 92, 5};
  const auto ticketA = MakeBuilderWorkTicket(bundle, sourceA, 0, sourceA.sequence, 91);
  const auto ticketB = MakeBuilderWorkTicket(bundle, sourceB, 1, sourceB.sequence, 92);
  ASSERT_TRUE(ticketA.IsValid());
  ASSERT_TRUE(ticketB.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceA,
                                 sourceA.sequence, 0, hdrDomain, maximum,
                                 KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticketA));
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceB,
                                 sourceB.sequence, 1, hdrDomain, maximum,
                                 KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticketB));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  const auto makeInput = [&bundle](VideoPictureIdentity source,
                                   const KODI::VIDEO::VideoPresentationWorkTicket& ticket)
  {
    auto input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
    EXPECT_EQ(input.videoFrame->workTicket, std::optional{ticket});
    return input;
  };
  const auto inputA = makeInput(sourceA, ticketA);
  const auto inputB = makeInput(sourceB, ticketB);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, inputA.videoFrame));
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticketA, sourceA));
  auto* const executorA = pq->FusedExecutor(0);
  ASSERT_NE(executorA, nullptr);
  ASSERT_EQ(executorA->State(), VulkanFusedOutputExecutorStatus::PENDING);
  const auto handleA = executorA->OutputHandle();
  const auto completionA = executorA->CompletionToken();
  ASSERT_TRUE(handleA.IsValid());
  ASSERT_TRUE(completionA.IsValid());
  state.completedValue = std::max(state.completedValue, completionA.timelineValue);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(pq->Publication().Current());
  ASSERT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{sourceA});
  ASSERT_EQ(pq->Publication().Current()->workTicket, std::optional{ticketA});
  ASSERT_EQ(pq->Publication().Current()->view.handle, handleA);
  ASSERT_EQ(pq->Targets().State(handleA.slot), VulkanOutputTargetState::COMPLETE);

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, inputB.videoFrame));
  const auto drawCount = state.fusedOutputDrawCalls;
  const auto submissionCount = state.submissions.size();
  EXPECT_FALSE(coordinator->CanAcceptTransactionInput(inputB));
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticketB, sourceB));
  EXPECT_EQ(coordinator->PendingFusedTransactionCount(), 0U);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.fusedOutputDrawCalls, drawCount);
  EXPECT_EQ(state.submissions.size(), submissionCount);
  EXPECT_FALSE(pq->Targets().HasFreeTarget());
  ASSERT_TRUE(pq->Publication().Current());
  EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{sourceA});
  EXPECT_EQ(pq->Publication().Current()->workTicket, std::optional{ticketA});
  EXPECT_EQ(pq->Publication().Current()->view.handle, handleA)
      << "the sole output target remains leased to A until its publication owner retires it";
  EXPECT_TRUE(pq->Targets().IsExactHandleCurrent(handleA));

  const auto exactOutput = pq->Publication().Current()->ExactPresentationOutputIdentity();
  ASSERT_TRUE(exactOutput);
  KODI::VIDEO::VideoPresentationOutputDisposition terminal;
  terminal.state = KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
  terminal.reason = KODI::VIDEO::VideoPresentationEligibilityReason::WORK_TERMINAL;
  terminal.workTicket = ticketA;
  terminal.output = *exactOutput;
  ASSERT_TRUE(pq->RetireCompletedVideoOutputForDisposition(terminal));
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  result.bundle.reset();
}

// Pre-issue signal rejection must retire only its producer, not poison the ACTIVE runtime.
static void QualifyActivePqRejectedProducerRetirement(bool unknownEnvelope)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  ScopedVideoGraphAttachState attachState;
  TEST::NativeGraphState state;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  auto* coordinator = bundle.FrameCoordinator();
  auto* pq = bundle.PqOutputGraph();
  ASSERT_NE(coordinator, nullptr);
  ASSERT_NE(pq, nullptr);
  auto* const fused = pq->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  ASSERT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::IDLE);
  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const VideoPictureIdentity first{8, 71, 4};
  const VideoPictureIdentity rejected{8, 72, 4};
  const VideoPictureIdentity next{8, 73, 4};
  const auto maximum = KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
      static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS));
  uint64_t firstGeneration{};
  for (const auto& source : {first, rejected, next})
  {
    SCOPED_TRACE(source.sequence);
    const std::size_t slot = source.sequence - first.sequence;
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    ticket.identity = {1, source.sequence};
    ticket.source = source;
    ticket.handle = RenderFrameHandle{static_cast<int>(slot), source.sequence};
    ticket.timelineGeneration = source.timelineGeneration;
    ticket.schedulerLifecycleGeneration = 1;
    ticket.rendererLifecycleGeneration = 1;
    ticket.rendererExecutionGeneration = 7;
    ticket.runtimeOwnerIdentity = bundle.OwnerInstanceIdentity().value;
    ticket.runtimeGeneration = bundle.Generation();
    ticket.executionContextGeneration = bundle.CompositionGraph()->ExecutionContext().contextGeneration;
    ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
    ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
    ticket.outputPolicyAuthorityIdentity = 1;
    ticket.outputPolicyGeneration = 1;
    ticket.rendererPolicyGeneration = 1;
    ticket.displayPolicyGeneration = 1;
    ticket.settingsPolicyGeneration = 1;
    ASSERT_TRUE(ticket.IsValid());
    const bool bad = source == rejected;
    ASSERT_TRUE(PublishVideoTarget(
        *bundle.VideoGraph(), *bundle.Foundation(), source, source.sequence, slot, hdrDomain,
        bad && !unknownEnvelope ? maximum * 2.0F : maximum,
        KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket,
        !bad || !unknownEnvelope));
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    input.outputTransform = bundle.OutputTransform();
    input.outputTransformGeneration = bundle.OutputTransformGeneration();
    input.realizationGeneration = bundle.RealizationGeneration();
    input.videoExpected = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
    ASSERT_TRUE(input.videoFrame->IsValid());
    ASSERT_EQ(input.videoFrame->workTicket, std::optional{ticket});
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
    state.autoComplete = false;
    const auto drawsBefore = state.pqOutputDrawCalls;
    const auto submissionsBefore = state.submissions.size();
    const auto fusedBefore = fused->SubmissionCount();
    const bool admitted = bundle.ProgressOwnerVideoComposition(ticket);
    if (bad)
    {
      EXPECT_FALSE(admitted);
      EXPECT_EQ(coordinator->LastFusedOutputStatusForDiagnostics(), std::optional{
          unknownEnvelope ? VulkanFusedOutputExecutorStatus::UNKNOWN_PQ_INPUT_ENVELOPE
                          : VulkanFusedOutputExecutorStatus::PQ_INPUT_OUT_OF_SIGNAL_DOMAIN});
      EXPECT_EQ(state.submissions.size(), submissionsBefore);
      EXPECT_EQ(fused->SubmissionCount(), fusedBefore);
      EXPECT_EQ(state.pqOutputDrawCalls, drawsBefore);
      EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      EXPECT_EQ(fused->State(), VulkanFusedOutputExecutorStatus::IDLE);
      EXPECT_FALSE(fused->HasOutputLease());
      EXPECT_FALSE(fused->HasGuiLease());
      EXPECT_FALSE(fused->HasVideoLease());
      EXPECT_FALSE(coordinator->ObservePendingFrameExecutionCompletion());
      EXPECT_FALSE(coordinator->HasAcceptedVideoCompositionSource(source));
      EXPECT_FALSE(coordinator->HasUnconsumedAcceptedVideoInput(input));
      EXPECT_FALSE(coordinator->HasCurrentVideoGuiComposition(input));
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
      EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
      EXPECT_EQ(state.submissions.size(), submissionsBefore);
      state.autoComplete = true;
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
      const auto afterGui = state.submissions.size();
      EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
      EXPECT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      EXPECT_EQ(state.submissions.size(), afterGui);
      EXPECT_EQ(fused->SubmissionCount(), fusedBefore);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      continue;
    }

    ASSERT_TRUE(admitted);
    EXPECT_EQ(fused->SubmissionCount(), fusedBefore + 1);
    const auto outputToken = coordinator->ObservePendingPqOutputForTicket(ticket);
    ASSERT_TRUE(outputToken);
    EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), outputToken);
    const auto output = *outputToken;
    state.completedValue = output.timelineValue;
    const auto terminal = bundle.ReconcileCompletedFrameExecution(output);
    if (source == first)
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(pq->Publication().Current());
      firstGeneration = pq->Publication().Current()->publicationGeneration;
    }
    else
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      auto prior = pq->Publication().Take();
      ASSERT_TRUE(prior);
      ASSERT_EQ(prior->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    }
    ASSERT_TRUE(pq->Publication().Current());
    EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{source});
    EXPECT_EQ(pq->Publication().Current()->workTicket, std::optional{ticket});
    EXPECT_EQ(pq->Publication().Current()->completion, output);
    state.autoComplete = true;
  }
  auto last = pq->Publication().Take();
  ASSERT_TRUE(last);
  ASSERT_EQ(last->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  result.bundle.reset();
}

TEST_F(VulkanNativeRuntimeBuilderTest, UnknownPqEnvelopeRetiresExactProducerAndAdmitsSuccessor)
{
  QualifyActivePqRejectedProducerRetirement(true);
}

TEST_F(VulkanNativeRuntimeBuilderTest, OutOfDomainPqEnvelopeRetiresExactProducerAndAdmitsSuccessor)
{
  QualifyActivePqRejectedProducerRetirement(false);
}

// G3: a GUI mutation against the same CURRENT HDR picture must enter the real
// ACTIVE runtime's VIDEO_GUI -> PQ output path without inventing a decoded frame
// or bypassing source/ticket checks. This fixture consumes the completed PQ
// publication using its exact lease; it does not forge a Wayland present permit.
TEST_F(VulkanNativeRuntimeBuilderTest,
     ActivePqCurrentGuiRefreshPublishesTwoExactSameSourceOutputs)
{
  CScopedRuntimeProgressGuiRegistration guiRegistration;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  auto* const preparation = bundle.PqOutputGraph()->FusedPreparationExecutor();
  ASSERT_NE(preparation, nullptr);
  EXPECT_TRUE(fused->VideoProviderMatches(nullptr));
  EXPECT_TRUE(preparation->VideoProviderMatches(nullptr));
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  // The simulated ACTIVE helper bypasses production RealizeOutput and therefore
  // does not initialise the bundle's realization generation. Mirror the exact
  // committed Wayland swapchain identity before running active frame work.
  ASSERT_NE(bundle.SwapchainGeneration(), 0U);
  TEST::VulkanRuntimeBundleTestAccess::SetOutputTransformForTest(
      bundle, bundle.OutputTransform(), bundle.OutputTransformGeneration(),
      bundle.SwapchainGeneration());
  ASSERT_EQ(bundle.RealizationGeneration(), bundle.SwapchainGeneration());
  ASSERT_TRUE(bundle.Activate());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_EQ(bundle.AttachVideoGraph(VideoGraphAttachRequest()).disposition,
            VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_TRUE(fused->VideoProviderMatches(bundle.VideoGraph()));
  EXPECT_TRUE(preparation->VideoProviderMatches(bundle.VideoGraph()));

  const VideoPictureIdentity source{8, 71, 4};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 71};
  ticket.source = source;
  ticket.handle = RenderFrameHandle{0, 71};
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
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  ASSERT_TRUE(PublishVideoTarget(
      *bundle.VideoGraph(), *bundle.Foundation(), source, 71, 0, hdrDomain,
      KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)),
      KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, ticket));
  const auto frame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(frame.IsValid());
  ASSERT_EQ(frame.workTicket, std::optional{ticket});
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frame));

  auto progressToPqPublication = [&]() {
    for (int pass = 0; pass < 24 && !bundle.PqOutputGraph()->Publication().HasCurrent(); ++pass)
    {
      CompleteTimeline(state);
      static_cast<void>(bundle.ProgressNativeFrameWork(
          VulkanNativeProgressOrigin::RENDERER_BEGIN));
    }
    return bundle.PqOutputGraph()->Publication().HasCurrent();
  };
  auto consumeCompletedPq = [&]() -> uint64_t {
    auto output = bundle.PqOutputGraph()->Publication().Take();
    if (!output || !output->IsValid())
    {
      ADD_FAILURE() << "expected an exact completed PQ output";
      return 0;
    }
    EXPECT_EQ(output->videoSourceIdentity, std::optional{source});
    EXPECT_EQ(output->workTicket, std::optional{ticket});
    const auto generation = output->publicationGeneration;
    CompleteTimeline(state);
    EXPECT_EQ(output->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
    return generation;
  };

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  ASSERT_TRUE(progressToPqPublication());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_TRUE(bundle.FrameCoordinator()->HasExactVideoGuiBaselineForDiagnostics(source, ticket));
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());
  const auto firstOutputGeneration = consumeCompletedPq();
  ASSERT_NE(firstOutputGeneration, 0U);
  const auto firstFusedSubmissionCount = fused->SubmissionCount();
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{source});

  // No new immutable GUI content: the renderer cannot create duplicate PQ work.
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN));
  EXPECT_EQ(fused->SubmissionCount(), firstFusedSubmissionCount);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto sameSourceInput = GuiOnlyFrameInput(bundle);
  // The generic GUI-only helper constructs a synthetic SDR transform. This fixture
  // runs the ACTIVE PQ runtime, whose accepted VIDEO_GUI baseline carries the
  // negotiated output transform and exact output/realization generations.
  // Probe refresh eligibility using those same runtime-owned values, rather than
  // fabricating a generation mismatch that the production gate must reject.
  sameSourceInput.outputTransform = bundle.OutputTransform();
  sameSourceInput.outputTransformGeneration = bundle.OutputTransformGeneration();
  sameSourceInput.realizationGeneration = bundle.RealizationGeneration();
  ASSERT_TRUE(sameSourceInput.outputTransform.IsValid());
  ASSERT_NE(sameSourceInput.outputTransformGeneration, 0U);
  ASSERT_NE(sameSourceInput.realizationGeneration, 0U);
  sameSourceInput.videoExpected = true;
  sameSourceInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  sameSourceInput.videoFrame = frame;
  ASSERT_FALSE(bundle.FrameCoordinator()->HasUnconsumedAcceptedVideoInput(sameSourceInput));
  ASSERT_TRUE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(sameSourceInput));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  auto wrongTicket = sameSourceInput;
  ++wrongTicket.videoFrame->workTicket->identity.value;
  EXPECT_FALSE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(wrongTicket));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasCurrentVideoGuiComposition(wrongTicket));
  auto staleTransform = sameSourceInput;
  ++staleTransform.outputTransformGeneration;
  EXPECT_FALSE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(staleTransform));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasCurrentVideoGuiComposition(staleTransform));
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_FALSE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(sameSourceInput))
      << "an already-submitted GUI refresh cannot be admitted again";
  ASSERT_TRUE(progressToPqPublication());
  EXPECT_EQ(fused->SubmissionCount(), firstFusedSubmissionCount + 1);
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{source})
      << "a GUI refresh does not advance RenderManager video identity";
  const auto secondOutputGeneration = consumeCompletedPq();
  EXPECT_GT(secondOutputGeneration, firstOutputGeneration);
  EXPECT_FALSE(bundle.FrameCoordinator()->HasEligibleCurrentGuiRefresh(sameSourceInput));
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());

  // The fixture consumes already-completed outputs, not WSI feedback; presentation
  // eligibility remains owned by the existing Wayland/PQ presentation path.
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GuiOnlySdrReplacementFirstPresentationRequiresExactPreservedPredecessor)
{
  using Controller = VulkanRuntimeGenerationController;
  using namespace KODI::VIDEO;
  const KODI::RENDERING::GraphicsExecutionContextIdentity context{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{1}, 4};
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{7};
  const KODI::WINDOWING::PresentationDrawableGeneration drawable{3};
  const PresentationTargetOutputProjection sdr{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto alpha = BuildPresentationTargetFormatAlphaRequirements(sdr);
  ASSERT_TRUE(alpha);
  const auto identity = BuildPresentationTargetIdentity(surface, drawable, sdr, *alpha);
  ASSERT_TRUE(identity);

  const PresentationTargetInstance predecessor{
      *identity, {11}, PresentationTargetLifecycle::ACTIVE,
      PresentationTargetUseAdmission::CLOSED};
  const PresentationTargetInstance successor{
      *identity, {12}, PresentationTargetLifecycle::PREPARING,
      PresentationTargetUseAdmission::CLOSED};
  const VulkanWaylandPresentationTargetIdentity priorNative{surface, drawable, 11, 20, context};
  const VulkanWaylandPresentationTargetIdentity nextNative{surface, drawable, 12, 21, context};

  Controller::FirstPresentationAuthority authority;
  authority.provenance = Controller::FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT;
  authority.feedbackProvenanceIdentity = 8;
  // This structural test never dereferences the ticket's runtime pointer.
  authority.hostTicket = {1, reinterpret_cast<VulkanRuntimeBundle*>(0x1),
                          PresentationTargetActivationTicket{PresentationTargetGeneration{12}, *identity,
                                                             PresentationTargetGeneration{11},
                                                             9, false}};
  authority.candidateRuntime = {OutputOwnerInstanceIdentity{32}, 42};
  authority.candidateTarget = successor;
  authority.predecessorTarget = predecessor;
  authority.predecessorBacking = Controller::PredecessorBackingDisposition::PRESERVED;
  authority.preservedPredecessorBacking = Controller::PreservedPredecessorBackingEvidence{
      {OutputOwnerInstanceIdentity{31}, 41}, authority.candidateRuntime, priorNative,
      nextNative, surface, true};
  authority.initialRealization =
      VulkanRuntimeRealizationKey{surface, KODI::WINDOWING::PresentationGeneration{2}, drawable,
                                  context.physicalDevice};
  authority.initialNativeTarget = nextNative;
  authority.initialCompositionPreparation = VulkanLogicalCompositionPreparation{
      context, {1920, 1080},
      {VulkanCompositionWorkingMode::SDR_LINEAR_BT709, {1, 1}}, 1};
  ASSERT_TRUE(authority.IsValid());

  auto wrong = authority;
  wrong.hostTicket.presentation->expectedActive.reset();
  EXPECT_FALSE(wrong.IsValid()) << "replacement requires actual previous ACTIVE PTA";
  wrong = authority;
  wrong.predecessorTarget->lifecycle = PresentationTargetLifecycle::RETIRING;
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.predecessorTarget->identity.output.surfaceEncoding = OutputSurfaceEncoding::PQ;
  EXPECT_FALSE(wrong.IsValid()) << "HDR predecessors cannot enter SDR GUI-only handoff";
  wrong = authority;
  wrong.candidateTarget.identity.output.surfaceEncoding = OutputSurfaceEncoding::PQ;
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.candidateTarget.generation.value++;
  EXPECT_FALSE(wrong.IsValid()) << "stale successor PTA must not inherit presentation proof";
  wrong = authority;
  wrong.preservedPredecessorBacking->predecessorNativeTarget.swapchainGeneration = 21;
  EXPECT_FALSE(wrong.IsValid()) << "one swapchain cannot be both predecessor and successor";
  wrong = authority;
  wrong.preservedPredecessorBacking->sharedSurfaceDomain = false;
  EXPECT_FALSE(wrong.IsValid()) << "replacement requires the exact same native surface";
  wrong = authority;
  wrong.runtimeOutputCandidateScope.emplace();
  EXPECT_FALSE(wrong.IsValid()) << "a video transition must use the existing correlated path";
  wrong = authority;
  wrong.feedbackProvenanceIdentity = 0;
  EXPECT_FALSE(wrong.IsValid()) << "no presentation without independent feedback authority";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GuiOnlyGeometryReplacementRequiresExactDrawableOnlySuccessor)
{
  using Controller = VulkanRuntimeGenerationController;
  using namespace KODI::VIDEO;
  const KODI::RENDERING::GraphicsExecutionContextIdentity context{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{1}, 4};
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{7};
  const PresentationTargetOutputProjection sdr{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto alpha = BuildPresentationTargetFormatAlphaRequirements(sdr);
  ASSERT_TRUE(alpha);
  const auto predecessorIdentity =
      BuildPresentationTargetIdentity(surface, KODI::WINDOWING::PresentationDrawableGeneration{3},
                                      sdr, *alpha);
  const auto candidateIdentity =
      BuildPresentationTargetIdentity(surface, KODI::WINDOWING::PresentationDrawableGeneration{4},
                                      sdr, *alpha);
  ASSERT_TRUE(predecessorIdentity);
  ASSERT_TRUE(candidateIdentity);
  const PresentationTargetInstance predecessor{
      *predecessorIdentity, {3}, PresentationTargetLifecycle::ACTIVE,
      PresentationTargetUseAdmission::CLOSED};
  const PresentationTargetInstance candidate{
      *candidateIdentity, {4}, PresentationTargetLifecycle::PREPARING,
      PresentationTargetUseAdmission::CLOSED};
  const VulkanWaylandPresentationTargetIdentity predecessorNative{surface, {3}, 3, 20, context};
  const VulkanWaylandPresentationTargetIdentity candidateNative{surface, {4}, 4, 21, context};

  Controller::FirstPresentationAuthority authority;
  authority.provenance =
      Controller::FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT;
  authority.feedbackProvenanceIdentity = 18;
  authority.hostTicket = {
      8, reinterpret_cast<VulkanRuntimeBundle*>(0x1),
      PresentationTargetActivationTicket{PresentationTargetGeneration{4}, *candidateIdentity,
                                         PresentationTargetGeneration{3}, 9, false}};
  authority.candidateRuntime = {OutputOwnerInstanceIdentity{32}, 42};
  authority.candidateTarget = candidate;
  authority.predecessorTarget = predecessor;
  authority.predecessorBacking = Controller::PredecessorBackingDisposition::PRESERVED;
  authority.preservedPredecessorBacking = Controller::PreservedPredecessorBackingEvidence{
      {OutputOwnerInstanceIdentity{31}, 41}, authority.candidateRuntime, predecessorNative,
      candidateNative, surface, true};
  authority.initialRealization = VulkanRuntimeRealizationKey{
      surface, KODI::WINDOWING::PresentationGeneration{9}, candidateIdentity->drawable,
      context.physicalDevice};
  authority.initialNativeTarget = candidateNative;
  authority.initialCompositionPreparation = VulkanLogicalCompositionPreparation{
      context, {1920, 1080},
      {VulkanCompositionWorkingMode::SDR_LINEAR_BT709, {1, 1}}, 1};

  EXPECT_TRUE(authority.hostTicket.IsValid());
  ASSERT_TRUE(authority.hostTicket.presentation);
  EXPECT_TRUE(authority.hostTicket.presentation->IsValid());
  EXPECT_TRUE(authority.candidateRuntime.IsValid());
  EXPECT_TRUE(authority.candidateTarget.IsStructurallyValid());
  EXPECT_TRUE(authority.predecessorTarget->IsStructurallyValid());
  EXPECT_TRUE(authority.preservedPredecessorBacking->IsValid());
  EXPECT_FALSE(authority.plan.IsValid());
  EXPECT_FALSE(authority.reservation.IsValid());
  EXPECT_FALSE(authority.runtimeOutputCandidateScope);
  EXPECT_FALSE(authority.videoOutputActivationAuthority);
  EXPECT_EQ(authority.candidateTarget.identity, authority.hostTicket.presentation->identity);
  EXPECT_EQ(authority.candidateTarget.generation, authority.hostTicket.presentation->generation);
  EXPECT_EQ(authority.predecessorTarget->generation,
            authority.hostTicket.presentation->expectedActive);
  EXPECT_EQ(authority.preservedPredecessorBacking->successorRuntime,
            authority.candidateRuntime);
  EXPECT_EQ(authority.preservedPredecessorBacking->predecessorNativeTarget.presentationGeneration,
            authority.predecessorTarget->generation.value);
  EXPECT_EQ(authority.preservedPredecessorBacking->successorNativeTarget.presentationGeneration,
            authority.candidateTarget.generation.value);
  EXPECT_EQ(authority.initialNativeTarget,
            authority.preservedPredecessorBacking->successorNativeTarget);
  ASSERT_TRUE(authority.initialRealization);
  ASSERT_TRUE(authority.initialNativeTarget);
  ASSERT_TRUE(authority.initialCompositionPreparation);
  EXPECT_EQ(authority.initialRealization->physicalDevice,
            authority.initialNativeTarget->executionContext.physicalDevice);
  EXPECT_EQ(authority.initialCompositionPreparation->executionContext,
            authority.initialNativeTarget->executionContext);
  auto expectedGeometryIdentity = authority.predecessorTarget->identity;
  expectedGeometryIdentity.drawable = authority.candidateTarget.identity.drawable;
  EXPECT_EQ(expectedGeometryIdentity, authority.candidateTarget.identity);

  ASSERT_TRUE(authority.IsValid());
  auto drawableOnly = predecessor.identity;
  drawableOnly.drawable = candidate.identity.drawable;
  EXPECT_EQ(drawableOnly, candidate.identity)
      << "the output projection and storage/alpha requirements are identical";

  auto wrong = authority;
  wrong.candidateTarget.identity.drawable = predecessor.identity.drawable;
  wrong.hostTicket.presentation->identity.drawable = predecessor.identity.drawable;
  wrong.initialNativeTarget->drawable = predecessor.identity.drawable;
  wrong.preservedPredecessorBacking->successorNativeTarget.drawable =
      predecessor.identity.drawable;
  EXPECT_FALSE(wrong.IsValid()) << "same-drawable replacement keeps the distinct old provenance";

  wrong = authority;
  wrong.candidateTarget.identity.formatAlpha.alpha =
      wrong.candidateTarget.identity.formatAlpha.alpha == PresentationTargetAlphaRequirement::REQUIRED
          ? PresentationTargetAlphaRequirement::NOT_REQUIRED
          : PresentationTargetAlphaRequirement::REQUIRED;
  wrong.hostTicket.presentation->identity = wrong.candidateTarget.identity;
  wrong.initialNativeTarget->drawable = candidate.identity.drawable;
  EXPECT_FALSE(wrong.IsValid()) << "format/alpha changes are not geometry-only replacements";

  wrong = authority;
  wrong.candidateTarget.identity.surface = KODI::WINDOWING::PresentationSurfaceIdentity{8};
  wrong.hostTicket.presentation->identity = wrong.candidateTarget.identity;
  wrong.initialNativeTarget->surface = wrong.candidateTarget.identity.surface;
  wrong.preservedPredecessorBacking->successorNativeTarget.surface =
      wrong.candidateTarget.identity.surface;
  EXPECT_FALSE(wrong.IsValid()) << "cross-surface replacement is rejected";

  wrong = authority;
  wrong.predecessorTarget->lifecycle = PresentationTargetLifecycle::RETIRING;
  EXPECT_FALSE(wrong.IsValid()) << "the predecessor must remain the exact ACTIVE target";
  wrong = authority;
  wrong.candidateTarget.useAdmission = PresentationTargetUseAdmission::OPEN;
  EXPECT_FALSE(wrong.IsValid()) << "the successor remains closed until exact presentation";
  wrong = authority;
  wrong.hostTicket.presentation->expectedActive = PresentationTargetGeneration{99};
  EXPECT_FALSE(wrong.IsValid()) << "the host ticket binds the exact predecessor generation";
  wrong = authority;
  wrong.preservedPredecessorBacking->successorNativeTarget.swapchainGeneration =
      predecessorNative.swapchainGeneration;
  EXPECT_FALSE(wrong.IsValid()) << "predecessor and successor swapchains stay distinct";
  wrong = authority;
  wrong.preservedPredecessorBacking->successorNativeTarget.executionContext.contextGeneration++;
  wrong.initialNativeTarget->executionContext.contextGeneration++;
  wrong.initialCompositionPreparation->executionContext.contextGeneration++;
  EXPECT_FALSE(wrong.IsValid()) << "native and composition execution contexts must match";
  wrong = authority;
  wrong.plan.generation = 1;
  wrong.plan.correlation = {{1}, 1};
  wrong.plan.requestGeneration = 1;
  EXPECT_FALSE(wrong.IsValid()) << "a GUI-only geometry replacement has no transition plan";
  wrong = authority;
  wrong.reservation.correlation = {{1}, 2};
  wrong.reservation.coordinator = {1, 2, 3, std::nullopt, std::nullopt,
                                   OutputActiveOwnerIdentity{4}, 0};
  wrong.reservation.ownerBindings.correlation = wrong.reservation.correlation;
  wrong.reservation.ownerBindings.activation = wrong.reservation.coordinator;
  wrong.reservation.ownerBindings.bindingRevision = 1;
  EXPECT_FALSE(wrong.IsValid()) << "a geometry-only replacement has no output reservation";
  wrong = authority;
  wrong.runtimeOutputCandidateScope.emplace();
  EXPECT_FALSE(wrong.IsValid()) << "a real output transition uses its correlated route";
  wrong = authority;
  wrong.feedbackProvenanceIdentity = 0;
  EXPECT_FALSE(wrong.IsValid()) << "feedback authority remains unique and nonzero";
}

TEST_F(VulkanNativeRuntimeBuilderTest,
       GuiOnlyGeometryReplacementFirstPresentationRequiresExactDrawableOnlySuccessor)
{
  using Controller = VulkanRuntimeGenerationController;
  using namespace KODI::VIDEO;
  const KODI::RENDERING::GraphicsExecutionContextIdentity context{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{1}, 4};
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{7};
  const KODI::WINDOWING::PresentationDrawableGeneration priorDrawable{3};
  const KODI::WINDOWING::PresentationDrawableGeneration nextDrawable{4};
  const PresentationTargetOutputProjection sdr{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto alpha = BuildPresentationTargetFormatAlphaRequirements(sdr);
  ASSERT_TRUE(alpha);
  const auto predecessorIdentity =
      BuildPresentationTargetIdentity(surface, priorDrawable, sdr, *alpha);
  const auto candidateIdentity = BuildPresentationTargetIdentity(surface, nextDrawable, sdr, *alpha);
  ASSERT_TRUE(predecessorIdentity);
  ASSERT_TRUE(candidateIdentity);

  const PresentationTargetInstance predecessor{
      *predecessorIdentity, {11}, PresentationTargetLifecycle::ACTIVE,
      PresentationTargetUseAdmission::CLOSED};
  const PresentationTargetInstance candidate{
      *candidateIdentity, {12}, PresentationTargetLifecycle::PREPARING,
      PresentationTargetUseAdmission::CLOSED};
  const VulkanWaylandPresentationTargetIdentity priorNative{surface, priorDrawable, 11, 20, context};
  const VulkanWaylandPresentationTargetIdentity nextNative{surface, nextDrawable, 12, 21, context};

  Controller::FirstPresentationAuthority authority;
  authority.provenance = Controller::FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT;
  authority.feedbackProvenanceIdentity = 18;
  authority.hostTicket = {2, reinterpret_cast<VulkanRuntimeBundle*>(0x1),
                          PresentationTargetActivationTicket{PresentationTargetGeneration{12},
                                                             *candidateIdentity,
                                                             PresentationTargetGeneration{11},
                                                             10, false}};
  authority.candidateRuntime = {OutputOwnerInstanceIdentity{32}, 42};
  authority.candidateTarget = candidate;
  authority.predecessorTarget = predecessor;
  authority.predecessorBacking = Controller::PredecessorBackingDisposition::PRESERVED;
  authority.preservedPredecessorBacking = Controller::PreservedPredecessorBackingEvidence{
      {OutputOwnerInstanceIdentity{31}, 41}, authority.candidateRuntime, priorNative,
      nextNative, surface, true};
  authority.initialRealization = VulkanRuntimeRealizationKey{
      surface, KODI::WINDOWING::PresentationGeneration{3}, nextDrawable, context.physicalDevice};
  authority.initialNativeTarget = nextNative;
  authority.initialCompositionPreparation = VulkanLogicalCompositionPreparation{
      context, {1920, 1080},
      {VulkanCompositionWorkingMode::SDR_LINEAR_BT709, {1, 1}}, 1};
  ASSERT_TRUE(authority.IsValid());

  auto wrong = authority;
  wrong.candidateTarget.identity.drawable = priorDrawable;
  wrong.hostTicket.presentation->identity.drawable = priorDrawable;
  EXPECT_FALSE(wrong.IsValid()) << "the geometry route requires a different drawable";
  wrong = authority;
  wrong.candidateTarget.lifecycle = PresentationTargetLifecycle::RETIRING;
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.predecessorTarget->lifecycle = PresentationTargetLifecycle::RETIRING;
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.hostTicket.presentation->expectedActive = PresentationTargetGeneration{10};
  EXPECT_FALSE(wrong.IsValid()) << "the ticket must name the exact ACTIVE predecessor";
  wrong = authority;
  wrong.preservedPredecessorBacking->successorNativeTarget.swapchainGeneration = 20;
  EXPECT_FALSE(wrong.IsValid()) << "the predecessor and successor need distinct WSI ownership";
  wrong = authority;
  wrong.preservedPredecessorBacking->sharedSurfaceDomain = false;
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.candidateTarget.identity.surface = KODI::WINDOWING::PresentationSurfaceIdentity{8};
  wrong.hostTicket.presentation->identity.surface = KODI::WINDOWING::PresentationSurfaceIdentity{8};
  EXPECT_FALSE(wrong.IsValid()) << "drawable changes cannot change the surface identity";
  wrong = authority;
  const PresentationTargetOutputProjection changedOutput{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::LIMITED, OutputEncoding::SDR_BT709};
  const auto changedAlpha = BuildPresentationTargetFormatAlphaRequirements(changedOutput);
  ASSERT_TRUE(changedAlpha);
  const auto changedIdentity = BuildPresentationTargetIdentity(
      surface, nextDrawable, changedOutput, *changedAlpha);
  ASSERT_TRUE(changedIdentity);
  wrong.candidateTarget.identity = *changedIdentity;
  wrong.hostTicket.presentation->identity = *changedIdentity;
  EXPECT_FALSE(wrong.IsValid()) << "range and format/alpha contract are part of target identity";
  wrong = authority;
  wrong.candidateTarget.identity.formatAlpha.alpha = PresentationTargetAlphaRequirement::REQUIRED;
  wrong.hostTicket.presentation->identity = wrong.candidateTarget.identity;
  EXPECT_FALSE(wrong.IsValid()) << "alpha requirements cannot be changed by geometry alone";
  wrong = authority;
  wrong.reservation.correlation = KODI::VIDEO::OutputTransitionCorrelation{{1}, 2};
  wrong.reservation.coordinator = {1, 2, 3, std::nullopt, std::nullopt,
                                   KODI::VIDEO::OutputActiveOwnerIdentity{4}, 0};
  wrong.reservation.ownerBindings.correlation = wrong.reservation.correlation;
  wrong.reservation.ownerBindings.activation = wrong.reservation.coordinator;
  wrong.reservation.ownerBindings.bindingRevision = 1;
  EXPECT_FALSE(wrong.IsValid()) << "geometry-only authority cannot carry a transition reservation";
  wrong = authority;
  wrong.videoOutputActivationAuthority.emplace();
  EXPECT_FALSE(wrong.IsValid());
  wrong = authority;
  wrong.feedbackProvenanceIdentity = 0;
  EXPECT_FALSE(wrong.IsValid());
}

TEST_F(VulkanNativeRuntimeBuilderTest, GuiOnlySdrAndPqExposeAcceptedRuntimeExecution)
{
  for (const bool pq : {false, true})
  {
    SCOPED_TRACE(pq ? "PQ" : "SDR");
    TEST::NativeGraphState state;
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
    auto result = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                     : TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());
    ASSERT_EQ(bundle.PresentationGraph() != nullptr, !pq);
    ASSERT_EQ(bundle.PqPresentationGraph() != nullptr, pq);
    EXPECT_TRUE(bundle.CanReconcileOwnerFramePresentation());
    state.autoComplete = false;
    ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
    const auto gui = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(gui);
    EXPECT_EQ(gui->Token().timelineValue, state.lastTimelineSignalValue);
    EXPECT_EQ(bundle.GuiGraph()->Frame().State(), VulkanGuiFrameExecutorState::FRAME_PENDING);
    CompleteTimeline(state);
    ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
    EXPECT_FALSE(bundle.ObservePendingExecutionCompletion());

    auto input = GuiOnlyFrameInput(bundle);
    if (pq)
    {
      input.outputTransform = bundle.OutputTransform();
      input.outputTransformGeneration = bundle.OutputTransformGeneration();
      input.ordinaryGuiDemandTarget = bundle.WaylandTarget()->Target().Identity();
    }
    ASSERT_EQ(bundle.FrameCoordinator()->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    const auto pending = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(pending);
    EXPECT_GT(pending->Token().timelineValue, gui->Token().timelineValue);
    EXPECT_EQ(state.presents, 0U);
    // The common observation alone cannot progress execution or present a frame.
    EXPECT_EQ(bundle.ObservePendingExecutionCompletion(), pending);
    EXPECT_TRUE(bundle.CanReconcileOwnerFramePresentation());
    EXPECT_EQ(bundle.FrameCoordinator()->ObservePendingFrameExecutionCompletion(),
              std::optional{pending->Token()});
    EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(pending->Token()),
              VulkanOwnerFrameProgress::REJECTED);
    EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(gui->Token()),
              VulkanOwnerFrameProgress::REJECTED);
    EXPECT_EQ(state.presents, 0U);
    // The qualified route fuses composition and encoding into one accepted GPU transaction.
    // Its exact token is the output completion; there is no physical composition-stage token.
    const auto outputToken = pq ? bundle.PqOutputGraph()->FusedExecutor()->CompletionToken()
                                : bundle.OutputGraph()->FusedExecutor().CompletionToken();
    ASSERT_TRUE(outputToken.IsValid());
    EXPECT_EQ(pending->Token(), outputToken);
    ASSERT_EQ(outputToken.timelineValue, state.lastTimelineSignalValue);
    ASSERT_LT(state.completedValue, outputToken.timelineValue);
    EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
    const auto submitted = state.submissions.size();
    auto foreign = outputToken;
    ++foreign.presentationGeneration;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(foreign));
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(outputToken));
    EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(outputToken),
              VulkanOwnerFrameProgress::REJECTED)
        << "an incomplete fused operation cannot be reconciled";
    EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    const auto output = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(output);
    EXPECT_EQ(output->Token(), outputToken);
    EXPECT_EQ(state.submissions.size(), submitted);
    EXPECT_FALSE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                    : bundle.OutputGraph()->Publication().Current().has_value());
    EXPECT_EQ(state.presents, 0U);

    state.completedValue = outputToken.timelineValue;
    // Reconcile the accepted fused transaction, not the broad renderer entry point, which may
    // admit new GUI work. This test owns admission through Advance above.
    ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(outputToken),
              VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
    EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(bundle.ObservePendingExecutionCompletion());
    EXPECT_TRUE(bundle.CanReconcileOwnerFramePresentation());
    EXPECT_EQ(state.submissions.size(), submitted);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_EQ(state.fusedOutputDrawCalls, 1U);
    if (pq)
    {
      const auto& publication = bundle.PqOutputGraph()->Publication().Current();
      ASSERT_TRUE(publication);
      EXPECT_EQ(publication->completion, outputToken);
    }
    else
    {
      const auto& publication = bundle.OutputGraph()->Publication().Current();
      ASSERT_TRUE(publication);
      EXPECT_EQ(publication->completion, outputToken);
    }
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(outputToken));
    EXPECT_FALSE(bundle.FrameCoordinator()->ObservePendingFrameExecutionCompletion());
    EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(bundle.ObservePendingExecutionCompletion());
    EXPECT_EQ(state.submissions.size(), submitted);
    EXPECT_EQ(state.presents, 0U);
  }
}


class VulkanOwnerPresentationCopyTest : public VulkanNativeRuntimeBuilderTest
{
};

TEST_F(VulkanOwnerPresentationCopyTest, ExactAcceptedCopySettlesWithoutNativeIssue)
{
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  for (const bool pq : {false, true})
  {
    SCOPED_TRACE(pq ? "PQ" : "SDR");
    TEST::NativeGraphState state;
    state.enableSwapchainMaintenance1 = true;
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
    auto built = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                    : TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(built.Succeeded());
    auto& bundle = *built.bundle;
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    if (pq)
    {
      input.outputTransform = bundle.OutputTransform();
      input.outputTransformGeneration = bundle.OutputTransformGeneration();
    }
    state.autoComplete = false;
    ASSERT_EQ(bundle.FrameCoordinator()->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    CompleteTimeline(state);
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
    ASSERT_TRUE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                   : bundle.OutputGraph()->Publication().Current().has_value());
    const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
        {bundle.OutputPresentationTargetGeneration()}, bundle.OutputPresentationTargetIdentity(),
        701, {}, {}, 0);
    ASSERT_EQ(receipt.presentation, NativeDisposition::SUBMITTED);
    EXPECT_FALSE(receipt.submittedVideoWorkTicket); // GUI-only output is not video evidence.
    ASSERT_EQ(state.presents, 1U);
    // The common command observation exposes the earliest outstanding slot,
    // which may precede this WSI copy even after the output is published.
    // Identify the exact submitted copy from its transaction owner instead.
    std::optional<VulkanCompletionToken> copy;
    if (pq)
    {
      ASSERT_TRUE(bundle.PqPresentationGraph()->SubmittedOutput());
      const auto* submitted = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
      ASSERT_NE(submitted, nullptr);
      copy = *submitted;
    }
    else
      copy = bundle.PresentationGraph()->Coordinator().ObserveSubmittedCopyCompletion();
    ASSERT_TRUE(copy);
    const auto token = *copy;
    ASSERT_TRUE(token.IsValid());
    ASSERT_EQ(token.timelineValue, state.lastTimelineSignalValue);
    ASSERT_LT(state.completedValue, token.timelineValue);
    const auto pending = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(pending);
    ASSERT_LE(pending->Token().timelineValue, token.timelineValue);
    const auto isPending = [&]() {
      return pq ? bundle.PqPresentationGraph()->IsPending()
                : bundle.PresentationGraph()->Coordinator().IsPending();
    };
    ASSERT_TRUE(isPending());
    EXPECT_FALSE(bundle.CanReconcileOwnerFramePresentation());
    const auto acquires = state.acquisitions;
    const auto copies = state.copyImageCalls;
    const auto submissions = state.submissions.size();
    const auto released = state.releasedSwapchainImages;
    EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(token));
    EXPECT_TRUE(isPending());
    CompleteTimeline(state);
    if (pending->Token() != token)
    {
      EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(pending->Token()));
      EXPECT_TRUE(isPending());
    }
    auto foreign = token;
    ++foreign.presentationGeneration;
    EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(foreign));
    EXPECT_TRUE(isPending());
    ASSERT_TRUE(bundle.ReconcileCompletedNativePresentationCopy(token));
    EXPECT_FALSE(isPending());
    EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(token));
    if (!pq)
    {
      EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
    }
    EXPECT_EQ(state.acquisitions, acquires);
    EXPECT_EQ(state.copyImageCalls, copies);
    EXPECT_EQ(state.submissions.size(), submissions);
    EXPECT_EQ(state.presents, 1U);
    EXPECT_EQ(state.releasedSwapchainImages, released);
  }
}

TEST_F(VulkanOwnerPresentationCopyTest, IsolatedPqCopyProjectsAcceptedMarkerWithoutCompletingIt)
{
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto built = BuildGuiOnlyPqRuntime(state, system, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto& bundle = *built.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.ordinaryGuiDemandTarget = bundle.WaylandTarget()->Target().Identity();
  state.autoComplete = false;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto execution = bundle.ObservePendingExecutionCompletion();
  ASSERT_TRUE(execution);
  const auto* const fused = bundle.PqOutputGraph()->FusedExecutor();
  ASSERT_NE(fused, nullptr);
  const auto output = fused->CompletionToken();
  ASSERT_TRUE(output.IsValid());
  ASSERT_EQ(execution->Token(), output);
  ASSERT_EQ(bundle.ObserveRuntimeCommands().runtimeOutstanding, 1U);
  ASSERT_LT(state.completedValue, output.timelineValue);
  state.completedValue = output.timelineValue;
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(output),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  ASSERT_FALSE(bundle.ObservePendingExecutionCompletion());
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().HasCurrent());
  const auto receipt = bundle.PresentCompletedOutputForPresentationTarget(
      {bundle.OutputPresentationTargetGeneration()}, bundle.OutputPresentationTargetIdentity(),
      701, {}, {}, 0);
  ASSERT_EQ(receipt.presentation, NativeDisposition::SUBMITTED);
  const auto copy = bundle.ObserveSubmittedNativePresentationCopyCompletion();
  ASSERT_TRUE(copy);
  const auto pending = bundle.ObservePendingExecutionCompletion();
  ASSERT_TRUE(pending);
  const auto marker = pending->Token();
  auto projected = *copy;
  projected.presentationGeneration = 0;
  ASSERT_EQ(marker, projected);
  ASSERT_NE(copy->presentationGeneration, 0U);
  ASSERT_EQ(bundle.ObserveRuntimeCommands().runtimeOutstanding, 1U);
  ASSERT_EQ(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker, true), copy)
      << "ISOLATED_PQ_COPY_MUST_PROJECT_EXACT_ACCEPTED_MARKER";
  EXPECT_EQ(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker), copy);
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(*copy, true));
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(output, true));
  auto foreign = marker;
  ++foreign.timelineValue;
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(foreign, true));
  foreign = marker;
  ++foreign.queue.index;
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(foreign, true));
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  EXPECT_EQ(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker, true), copy);
  // A later accepted GUI command must retain independent observation authority.
  auto& gui = bundle.GuiGraph()->Frame();
  ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(gui.RecordClear(0xff204060), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_GT(bundle.ObserveRuntimeCommands().runtimeOutstanding, 1U);
  EXPECT_EQ(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker), copy);
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker, true));
  const auto submits = state.submissions.size();
  const auto releases = state.releasedSwapchainImages;
  CompleteTimeline(state);
  ASSERT_TRUE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  ASSERT_EQ(gui.Poll(), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_FALSE(bundle.ObserveSubmittedPqCopyForExecutionCompletion(marker, true));
  EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(*copy));
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(state.releasedSwapchainImages, releases);
}

TEST_F(VulkanOwnerPresentationCopyTest, NoImageDoesNotGrantAnotherAcquire)
{
  using NativeDisposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition;
  for (const bool pq : {false, true})
  {
    SCOPED_TRACE(pq ? "PQ" : "SDR");
    TEST::NativeGraphState state;
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
    auto built = pq ? BuildGuiOnlyPqRuntime(state, system, nullptr, 2)
                    : TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(built.Succeeded());
    auto& bundle = *built.bundle;
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    auto input = GuiOnlyFrameInput(bundle);
    if (pq)
    {
      input.outputTransform = bundle.OutputTransform();
      input.outputTransformGeneration = bundle.OutputTransformGeneration();
    }
    state.autoComplete = false;
    ASSERT_EQ(bundle.FrameCoordinator()->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    const auto completedOutput = pq ? bundle.PqOutputGraph()->FusedExecutor()->CompletionToken()
                                    : bundle.OutputGraph()->FusedExecutor().CompletionToken();
    ASSERT_TRUE(completedOutput.IsValid());
    CompleteTimeline(state);
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
    ASSERT_TRUE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                   : bundle.OutputGraph()->Publication().Current().has_value());
    state.acquireResult = VK_NOT_READY;
    const auto receipt = bundle.PresentCompletedNativeFrame();
    ASSERT_EQ(receipt.presentation, NativeDisposition::WAITING_FOR_FRAME_CALLBACK);
    ASSERT_EQ(state.acquisitions, 1U);
    state.acquireResult = VK_SUCCESS;
    const auto submissions = state.submissions.size();
    EXPECT_FALSE(bundle.ReconcileCompletedNativePresentationCopy(completedOutput));
    EXPECT_EQ(state.acquisitions, 1U);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_EQ(state.copyImageCalls, 0U);
    EXPECT_EQ(state.submissions.size(), submissions);
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest, SelectionWaitRetainsOnlyQualifiedCompletedProducerInput)
{
  using Facts = VulkanRuntimeVideoGraph::ProducerStateFacts;
  Facts facts;
  EXPECT_TRUE(facts.HasOnlySelectionInputs(false));
  facts.preparedCandidateTicket.emplace();
  EXPECT_FALSE(facts.HasOnlySelectionInputs(false));
  EXPECT_TRUE(facts.HasOnlySelectionInputs(true));
  // An exact candidate is not permission to ignore independent producer work.
  for (const auto member : {&Facts::producerTransactionActive, &Facts::pendingSubmission,
                            &Facts::pendingBobOperation, &Facts::preparedRead,
                            &Facts::outstandingReadOwnership, &Facts::outstandingPreparationResource})
  {
    facts.*member = true;
    EXPECT_FALSE(facts.HasOnlySelectionInputs(true));
    facts.*member = false;
  }
  facts.pendingWorkTicket.emplace();
  EXPECT_FALSE(facts.HasOnlySelectionInputs(true));
  facts.preparedCandidateTicket.reset();
  EXPECT_FALSE(facts.HasOnlySelectionInputs(false));
}


TEST_F(VulkanNativeRuntimeBuilderTest, NativeExecutionRejectsAbsentOrMismatchedFusedAuthority)
{
  using KODI::VIDEO::OutputSurfaceEncoding;
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(bundle.Activate());
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto& gui = bundle.GuiGraph()->Frame();
  auto& composition = *bundle.CompositionGraph();
  auto& fused = bundle.OutputGraph()->FusedExecutor();
  auto* const coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);
  auto input = GuiOnlyFrameInput(bundle);
  ASSERT_TRUE(input.outputTransform.IsValid());
  ASSERT_NE(input.realizationGeneration, 0U);
  ASSERT_TRUE(gui.HasUnconsumedCompletedLease());
  const auto content = gui.ObserveCurrentContent();
  ASSERT_TRUE(content);
  const auto nativeSubmissions = state.submissions.size();
  const auto legacySubmissions = composition.LegacySubmissionCount();
  const auto fusedSubmissions = fused.SubmissionCount();
  const auto fusedDraws = state.fusedOutputDrawCalls;

  // A core without output authority cannot acquire an input or issue a split command.
  VulkanRuntimeFrameCoordinator unrealized(*bundle.GuiGraph(), composition);
  auto waiting = input;
  waiting.realizationGeneration = 0;
  EXPECT_EQ(unrealized.Advance(waiting),
            VulkanRuntimeFrameCoordinatorStatus::WAITING_FOR_REALIZATION);
  EXPECT_EQ(unrealized.Advance(input), VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT);
  EXPECT_EQ(unrealized.State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);

  // Neither a mismatched surface encoding nor an unsupported encoding can select a
  // different physical execution strategy, even though a valid SDR executor exists.
  for (const auto encoding : {OutputSurfaceEncoding::PQ, OutputSurfaceEncoding::HLG})
  {
    SCOPED_TRACE(static_cast<int>(encoding));
    auto mismatched = input;
    mismatched.outputTransform.surfaceEncoding = encoding;
    EXPECT_EQ(coordinator->Advance(mismatched),
              VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT);
    EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_TRUE(gui.HasUnconsumedCompletedLease());
    EXPECT_EQ(gui.ObserveCurrentContent(), content);
    EXPECT_EQ(state.submissions.size(), nativeSubmissions);
    EXPECT_EQ(composition.LegacySubmissionCount(), legacySubmissions);
    EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions);
    EXPECT_EQ(state.fusedOutputDrawCalls, fusedDraws);
    EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  }

  // Rejection preserves the same content for the next legitimate owner opportunity.
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions + 1);
  EXPECT_EQ(state.fusedOutputDrawCalls, fusedDraws + 1);
  EXPECT_EQ(composition.LegacySubmissionCount(), legacySubmissions);
  EXPECT_FALSE(composition.LegacyHasPendingCompletionToken());
  ASSERT_TRUE(fused.CompletionToken().IsValid());
  const auto completion = fused.CompletionToken();
  const auto handle = fused.OutputHandle();
  ASSERT_TRUE(handle.IsValid());
  const auto acceptedSubmissions = state.submissions.size();
  EXPECT_EQ(coordinator->ReconcileRevokedCandidate(0),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(fused.CompletionToken(), completion);
  EXPECT_EQ(fused.OutputHandle(), handle);
  EXPECT_EQ(state.submissions.size(), acceptedSubmissions);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  CompleteTimeline(state);
  EXPECT_EQ(coordinator->ReconcileRevokedCandidate(0),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.submissions.size(), acceptedSubmissions);
  EXPECT_EQ(bundle.CompositionGraph()->LegacyExecutor(), nullptr);
  EXPECT_FALSE(bundle.CompositionGraph()->HasOutstandingOwnership());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, handle);
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->completion, completion);
  EXPECT_EQ(fused.SubmissionCount(), fusedSubmissions + 1);
  EXPECT_EQ(state.presents, 0U);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
}

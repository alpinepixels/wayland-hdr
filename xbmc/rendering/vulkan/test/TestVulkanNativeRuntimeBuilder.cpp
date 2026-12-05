#include "VulkanNativeRuntimeTestSupport.h"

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
  EXPECT_EQ(result.bundle->CompositionGraph()->Targets().Mode(),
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
  EXPECT_EQ(candidate.bundle->CompositionGraph()->Targets().Mode(),
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(candidate.bundle->CompositionGraph()->WorkingDomain().policy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{pqPolicy.snapshot.authorityIdentity,
                                                         pqPolicy.snapshot.generation}));
  EXPECT_EQ(*candidate.bundle->OutputPolicy(), pqPolicy.snapshot);
  EXPECT_EQ(candidate.bundle->OutputGraph(), nullptr);

  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(OutputSurfaceEncoding::SDR,
                                                   OutputColorPrimaries::BT709)
                  .Succeeded());
  EXPECT_EQ(candidate.bundle->CompositionGraph()->Targets().Mode(),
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
  EXPECT_EQ(candidate.bundle->CompositionGraph()->Targets().Mode(),
            VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);

  candidate.bundle.reset();
  EXPECT_EQ(state.draw.imageDestroy, state.draw.imageCreate);
  EXPECT_EQ(state.draw.viewDestroy, state.draw.viewCreate);
  EXPECT_EQ(state.draw.memoryFree, state.draw.memoryAllocate);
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
  auto* executor = &bundle.CompositionGraph()->Executor();
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(executor->State(), VulkanCompositionFrameStatus::PENDING);
  const auto submissionCount = executor->SubmissionCount();
  const auto recordCount = executor->CompositionRecordCount();
  const auto markerCount = executor->MarkerAttachmentCount();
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
  VulkanVideoRenderer pendingRenderer(*bundle.VideoGraph(),
                                     bundle.VideoGraph()->RuntimeValidityToken());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);

  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(&bundle.CompositionGraph()->Executor(), executor);
  EXPECT_EQ(executor->State(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(executor->SubmissionCount(), submissionCount);
  EXPECT_EQ(executor->CompositionRecordCount(), recordCount);
  EXPECT_EQ(executor->MarkerAttachmentCount(), markerCount);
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
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(executor->State(), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_FALSE(bundle.GuiGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.GuiGraph()->Targets().State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(bundle.CompositionGraph()->Targets().State(0),
            VulkanCompositionTargetSlotState::FREE);

  const auto completedState = coordinator->State();
  EXPECT_EQ(coordinator->Reconcile(), completedState);
  EXPECT_EQ(executor->SubmissionCount(), submissionCount);
  EXPECT_EQ(executor->CompositionRecordCount(), recordCount);
  EXPECT_EQ(executor->MarkerAttachmentCount(), markerCount);

  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  auto videoInput = GuiOnlyFrameInput(bundle);
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  videoInput.videoExpected = true;
  const VideoPictureIdentity source{1, 2, 3};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 1, 0));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(executor->State(), VulkanCompositionFrameStatus::PENDING);

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

// The SDR output executor owns A's source lease and immutable output transaction while
// composition admission moves ahead to B. A cannot pick up B's source/ticket identity.
TEST_F(VulkanNativeRuntimeBuilderTest,
     VideoGuiSdrOutputFlightPermitsNextCompositionBeforePreviousOutputCompletes)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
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

  const VideoPictureIdentity sourceA{9, 100, 9};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceA, 9, 0));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto frameA = GuiOnlyFrameInput(bundle);
  frameA.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameA.videoExpected = true;
  frameA.videoFrame = MakeCanonicalVideoFrame(bundle, sourceA);
  // Model the actual runtime-selected source, not just a synthetic coordinator input.
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frameA.videoFrame));
  ASSERT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceA});
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait({}));
  ASSERT_EQ(coordinator->Advance(frameA), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto compositionA = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(compositionA);

  // Prepare B before submitting SDR output A. On the fixture's single timeline,
  // B's GUI completion must precede A's output command if B is to be ready
  // while A is still pending; completedValue must never move backwards.
  const uint64_t compositionACompletion = bundle.CompositionGraph()->Executor().PendingCompletionValue();
  ASSERT_NE(compositionACompletion, 0u);
  const VideoPictureIdentity sourceB{9, 101, 9};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceB, 10, 1));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto frameB = GuiOnlyFrameInput(bundle);
  frameB.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameB.videoExpected = true;
  frameB.videoFrame = MakeCanonicalVideoFrame(bundle, sourceB);
  // Replace CURRENT before A's GPU output has completed. A's already-admitted
  // output must retain A's immutable identity; B must not retarget it.
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, frameB.videoFrame));
  ASSERT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});
  ASSERT_GE(state.completedValue, compositionACompletion);
  state.autoComplete = false; // Keep subsequent SDR output A genuinely pending.
  EXPECT_FALSE(coordinator->CanReconcileAcceptedSdrVideo(bundle.Generation() + 1));
  auto foreignCompletion = *compositionA;
  ++foreignCompletion.presentationGeneration;
  const auto beforeA = state.lastTimelineSignalValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(foreignCompletion));
  // A is not the selected B: do not defer application progression on A's behalf.
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*compositionA, sourceA),
            VulkanOwnerFrameProgress::REJECTED);
  EXPECT_EQ(state.lastTimelineSignalValue, beforeA);
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*compositionA),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*compositionA));
  ASSERT_TRUE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  const auto outputA = bundle.OutputGraph()->Executor().OutputLeaseHandle();
  ASSERT_TRUE(outputA.IsValid());
  const uint64_t outputACompletion = state.lastTimelineSignalValue;
  ASSERT_GT(outputACompletion, state.completedValue);

  // No replacement output may appear until A has actually completed.
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});
  ASSERT_EQ(coordinator->Advance(frameB), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_TRUE(coordinator->HasPendingSdrOutputFlight());
  EXPECT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->Executor().OutputLeaseHandle(), outputA);
  const auto earliestCompletion = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(earliestCompletion);
  EXPECT_EQ(*earliestCompletion, bundle.OutputGraph()->Executor().CompletionToken());
  EXPECT_LT(earliestCompletion->timelineValue,
            bundle.CompositionGraph()->Executor().PendingCompletionValue());

  // The pending token cannot authorize progress before actual completion, and a later
  // token cannot bypass A's earlier outstanding marker.
  const auto compositionB = bundle.CompositionGraph()->Executor().PendingCompletionToken();
  ASSERT_TRUE(compositionB);
  const auto beforeWait = state.lastTimelineSignalValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*earliestCompletion));
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*compositionB));
  EXPECT_EQ(state.lastTimelineSignalValue, beforeWait);
  EXPECT_EQ(bundle.OutputGraph()->Executor().OutputLeaseHandle(), outputA);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  // Output A must retain its own exact source despite B now being coordinator current.
  state.completedValue = outputACompletion;
  ASSERT_EQ(bundle.ReconcileCompletedSdrVideoForOwnerWait(*earliestCompletion),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*earliestCompletion));
  EXPECT_EQ(state.lastTimelineSignalValue, beforeWait);
  ASSERT_FALSE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{sourceA});
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});

  // Composition B completes while A's published image is still held by a
  // native-style reader. B may submit its own SDR work, but must NOT replace
  // A's mailbox or drop B's exact result when the output becomes complete.
  VulkanCompletedSdrOutputReadLease readerA;
  ASSERT_TRUE(bundle.OutputGraph()->Publication().AcquireRead(readerA));
  ASSERT_TRUE(readerA.IsValid());
  const auto publishedA = bundle.OutputGraph()->Publication().Current()->view.handle;
  ASSERT_TRUE(bundle.OutputGraph()->Targets().HasFreeTarget())
      << "Output B requires an independent target while A is held";
  CompleteTimeline(state);
  // A is ready/held for native presentation. Do not wait behind B's output.
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*compositionB),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  const uint64_t outputBCompletion = state.lastTimelineSignalValue;
  ASSERT_GT(outputBCompletion, outputACompletion);
  const auto outputBHandle = bundle.OutputGraph()->Executor().OutputLeaseHandle();
  ASSERT_TRUE(outputBHandle.IsValid());
  EXPECT_NE(outputBHandle, publishedA);

  const auto outputB = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(outputB);
  state.completedValue = outputBCompletion;
  ASSERT_EQ(bundle.ReconcileCompletedSdrVideoForOwnerWait(*outputB),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*outputB));
  EXPECT_EQ(state.lastTimelineSignalValue, outputBCompletion);
  EXPECT_TRUE(coordinator->HasPendingSdrOutputFlight());
  EXPECT_TRUE(bundle.OutputGraph()->Executor().HasCompletedResult());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{sourceA});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, publishedA);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Retire());
  // Repeated owner opportunities must not convert the occupied mailbox into
  // OUTPUT_FAILED, publish B prematurely, or duplicate the completed result.
  for (int i = 0; i < 3; ++i)
  {
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_TRUE(coordinator->HasPendingSdrOutputFlight());
    EXPECT_TRUE(bundle.OutputGraph()->Executor().HasCompletedResult());
  }

  readerA.Release();
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{sourceB});
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{sourceB});
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, outputBHandle);
  EXPECT_FALSE(bundle.OutputGraph()->Executor().HasCompletedResult());
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  EXPECT_EQ(state.presents, 0U);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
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
  ticket.executionContextGeneration = bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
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
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, VideoPictureIdentity{15, 203, 15},
                                                     true, true));
  EXPECT_EQ(state.submissions.size(), before);
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  const auto accepted = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  EXPECT_EQ(state.submissions.size(), accepted);
  const auto producer = bundle.CompositionGraph()->Executor().PendingCompletionToken();
  ASSERT_TRUE(producer);
  auto& executor = bundle.OutputGraph()->Executor();
  ASSERT_EQ(executor.State(), VulkanSdrOutputExecutorStatus::PENDING);
  const auto consumer = executor.CompletionToken();
  ASSERT_GT(consumer.timelineValue, producer->timelineValue);
  ASSERT_LT(state.completedValue, producer->timelineValue);
  ASSERT_TRUE(executor.HasPendingSourceRead());
  const auto& submission = state.submissions.back();
  EXPECT_GT(state.submissions.size(), before);
  EXPECT_EQ(submission.waitValues, std::vector<uint64_t>{producer->timelineValue});
  EXPECT_EQ(submission.waitSemaphores, std::vector<VkSemaphore>{producer->semaphore});
  EXPECT_EQ(submission.waitStages, std::vector<VkPipelineStageFlags>{VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT});
  EXPECT_EQ(submission.signalValues, std::vector<uint64_t>{consumer.timelineValue});
  const auto observed = bundle.ObservePendingExecutionCompletion();
  ASSERT_TRUE(observed);
  EXPECT_EQ(observed->Token(), consumer);
  EXPECT_EQ(bundle.ObservePendingSdrFrameCompletion(), std::optional{consumer});
  EXPECT_EQ(bundle.ObserveOwnerPendingSdrOutput(ticket), std::optional{consumer});
  EXPECT_FALSE(bundle.ObserveOwnerPendingSdrOutput(stale));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(consumer));
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer), VulkanOwnerFrameProgress::REJECTED);
  state.completedValue = producer->timelineValue;
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_TRUE(executor.HasPendingSourceRead());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  auto foreign = consumer;
  ++foreign.executionContext.contextGeneration;
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(foreign), VulkanOwnerFrameProgress::REJECTED);
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->workTicket, std::optional{ticket});
  EXPECT_FALSE(executor.HasPendingSourceRead());
  const auto exact = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->completion, consumer);
  EXPECT_EQ(exact->source, source);
  EXPECT_FALSE(bundle.ObserveOwnerPendingSdrOutput(ticket));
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
  ticket.executionContextGeneration = bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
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
  ASSERT_TRUE(bundle.CompositionGraph()->Executor().PendingCompletionToken());
  ASSERT_TRUE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
  const auto consumer = bundle.OutputGraph()->Executor().CompletionToken();
  EXPECT_EQ(bundle.ObserveOwnerPendingSdrOutput(ticket), std::optional{consumer});
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ObserveOwnerPendingSdrOutput(ticket));
  CompleteTimeline(state);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(consumer), VulkanOwnerFrameProgress::REJECTED);
  EXPECT_TRUE(DrainBundle(bundle, state));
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
  ticket.executionContextGeneration = bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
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
  ASSERT_TRUE(bundle.CompositionGraph()->Executor().PendingCompletionToken());
  ASSERT_TRUE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
  const auto consumer = bundle.OutputGraph()->Executor().CompletionToken();
  ASSERT_EQ(bundle.ObserveOwnerPendingSdrOutput(ticket), std::optional{consumer});
  const auto producer = *bundle.CompositionGraph()->Executor().PendingCompletionToken();
  state.completedValue = producer.timelineValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(consumer));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_TRUE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
  EXPECT_EQ(state.presents, 0U);
  auto foreign = consumer;
  ++foreign.executionContext.contextGeneration;
  CompleteTimeline(state);
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(foreign));
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(bundle.ReconcileCompletedSdrVideoForOwnerWait(consumer),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  const auto completed = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->completion, consumer);
  EXPECT_FALSE(bundle.ObserveOwnerPendingSdrOutput(ticket));
  EXPECT_FALSE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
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
  ticket.executionContextGeneration = bundle.CompositionGraph()->ExecutionContext().contextGeneration;
  ticket.presentationTargetGeneration = bundle.OutputPresentationTargetGeneration();
  ticket.presentationTargetIdentity = bundle.OutputPresentationTargetIdentity();
  ASSERT_TRUE(bundle.OutputPolicy());
  ticket.outputPolicyAuthorityIdentity = bundle.OutputPolicy()->authorityIdentity;
  ticket.outputPolicyGeneration = bundle.OutputPolicy()->generation;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0,
                                 {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                                  KODI::VIDEO::GuiColorTransfer::LINEAR,
                                  KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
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
  for (const auto wrong : {VideoPictureIdentity{16, 202, 15},
                           VideoPictureIdentity{15, 203, 15},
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
  for (const auto wrong : {VideoPictureIdentity{16, 202, 15},
                           VideoPictureIdentity{15, 203, 15},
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
            VulkanOwnerFrameProgress::DOWNSTREAM_PENDING);
  const auto output = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(output);
  EXPECT_EQ(*output, bundle.OutputGraph()->Executor().CompletionToken());
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(*output));
  EXPECT_GT(output->timelineValue, pending->timelineValue);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.ObserveOwnerSdrVideoOutput(ticket));
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*pending), VulkanOwnerFrameProgress::REJECTED);
  CompleteTimeline(state);
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*output),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_EQ(bundle.ProgressCompletedFrameForOwner(*output), VulkanOwnerFrameProgress::REJECTED);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{source});
  const auto exact = bundle.ObserveOwnerSdrVideoOutput(ticket);
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->source, source);
  EXPECT_EQ(exact->target, bundle.OutputGraph()->Publication().Current()->view.handle);
  EXPECT_EQ(exact->completion, *output);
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
  {
    ++static_cast<PermitProbe*>(context)->cancelled;
  };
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
  ASSERT_EQ(receipt.presentation, VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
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
  EXPECT_NE(duplicate.presentation, VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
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
  EXPECT_FALSE(bundle.CanDeferSubmittedSdrCopyCompletion(*output));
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
  const auto firstCompositionCount = bundle.CompositionGraph()->Executor().SubmissionCount();
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), firstCompositionCount);
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  EXPECT_FALSE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(staleAdmission));
  // The selected-source continuation cannot consume GUI-only refresh demand.
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket, source, true, true));
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), firstCompositionCount);
  ASSERT_TRUE(bundle.ProgressOwnerVideoComposition(ticket));
  EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
  const auto refreshComposition = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(refreshComposition);
  CompleteTimeline(state);
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*refreshComposition, source),
            VulkanOwnerFrameProgress::DOWNSTREAM_PENDING);
  const auto refreshOutput = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(refreshOutput);
  EXPECT_NE(*refreshOutput, *refreshComposition);
  CompleteTimeline(state);
  ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(*refreshOutput),
            VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
  EXPECT_TRUE(bundle.HasCurrentOwnerVideoComposition());
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), firstCompositionCount + 1);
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
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 22, 0));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, input.videoFrame));
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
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

// Two independent owners must drain by their exact GPU/lease obligations when
// shutdown revokes native presentation. No synthetic feedback or force-release.
TEST_F(VulkanNativeRuntimeBuilderTest,
     VideoGuiSdrOutputFlightAndNextCompositionDrainDuringQuiesce)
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
  const VideoPictureIdentity sourceA{15, 200, 15};
  const VideoPictureIdentity sourceB{15, 201, 15};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceA, 20, 0));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto frameA = GuiOnlyFrameInput(bundle);
  frameA.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameA.videoExpected = true;
  frameA.videoFrame = MakeCanonicalVideoFrame(bundle, sourceA);
  ASSERT_EQ(coordinator->Advance(frameA), VulkanRuntimeFrameCoordinatorStatus::PENDING);

  // The fake timeline must progress monotonically: prepare B before output A
  // is submitted, then leave output A and composition B both in flight.
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), sourceB, 21, 1));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto frameB = GuiOnlyFrameInput(bundle);
  frameB.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  frameB.videoExpected = true;
  frameB.videoFrame = MakeCanonicalVideoFrame(bundle, sourceB);
  state.autoComplete = false;
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_EQ(coordinator->Advance(frameB), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(state.presents, 0U);
  // A video graph with source leases held by two exact transactions cannot
  // detach merely because composition A has rearmed.
  EXPECT_FALSE(bundle.DetachVideoGraph());
  EXPECT_NE(bundle.VideoGraph(), nullptr);

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.IsQuiescent());
  EXPECT_TRUE(DrainBundle(bundle, state))
      << "quiescence must reconcile both admitted transactions without native submission";
  EXPECT_FALSE(coordinator->HasPendingSdrOutputFlight());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.presents, 0U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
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

  // B completes on its own output target, but A still owns the mailbox.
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
  EXPECT_TRUE(coordinator->HasPendingGuiOnlySdr());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, a);
  EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 0U);

  // Only explicit exact A retirement opens publication capacity for B.
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  const auto b = bundle.OutputGraph()->Publication().Current()->view.handle;
  EXPECT_NE(b, a);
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
  const auto composition = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(composition);
  EXPECT_EQ(composition->timelineValue,
            bundle.CompositionGraph()->Executor().PendingCompletionValue());
  EXPECT_EQ(bundle.ObservePendingSdrFrameCompletion(), composition);

  state.completedValue = composition->timelineValue;
  // Exact completion is not sufficient for the source-bearing continuation route.
  const auto before = state.lastTimelineSignalValue;
  EXPECT_FALSE(bundle.ReconcileCompletedSdrVideoForOwnerWait(*composition));
  EXPECT_EQ(state.lastTimelineSignalValue, before);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  const auto output = bundle.ObservePendingSdrFrameCompletion();
  ASSERT_TRUE(output);
  EXPECT_EQ(*output, bundle.OutputGraph()->Executor().CompletionToken());
  EXPECT_GT(output->timelineValue, composition->timelineValue);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.ObservePendingSdrFrameCompletion());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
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
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto* compositionExecutor = &bundle.CompositionGraph()->Executor();
  const auto compositionSubmissions = compositionExecutor->SubmissionCount();
  const auto compositionMarkers = compositionExecutor->MarkerAttachmentCount();
  const auto producerToken = compositionExecutor->PendingCompletionValue();
  ASSERT_NE(producerToken, 0U);

  // Finish composition, but leave its normal downstream output transaction pending.
  state.completedValue = producerToken;
  // GUI_ONLY SDR uses the special pending-composition dependent-read path,
  // not the independent VIDEO_GUI SdrOutputFlight handoff.
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_FALSE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_EQ(compositionExecutor->State(), VulkanCompositionFrameStatus::COMPLETE);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
  const auto outputHandle = bundle.OutputGraph()->Executor().OutputLeaseHandle();
  const auto outputDraws = state.outputDrawCalls;

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_FALSE(coordinator->HasPendingSdrOutputFlight());
  EXPECT_EQ(compositionExecutor->State(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->Executor().OutputLeaseHandle(), outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);
  EXPECT_EQ(compositionExecutor->SubmissionCount(), compositionSubmissions);
  EXPECT_EQ(compositionExecutor->MarkerAttachmentCount(), compositionMarkers);

  VulkanVideoRenderer pendingRenderer(*bundle.VideoGraph(),
                                     bundle.VideoGraph()->RuntimeValidityToken());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(coordinator->HasPendingSdrOutputFlight());
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);
  EXPECT_FALSE(bundle.OutputGraph()->Executor().HasOutputLease());
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
  EXPECT_EQ(compositionExecutor->SubmissionCount(), compositionSubmissions);
  EXPECT_EQ(compositionExecutor->MarkerAttachmentCount(), compositionMarkers);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);

  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  const VideoPictureIdentity source{9, 23, 9};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 9, 0));
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  auto videoInput = GuiOnlyFrameInput(bundle);
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  videoInput.videoExpected = true;
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(compositionExecutor->State(), VulkanCompositionFrameStatus::PENDING);
  // COMPLETE now means composition was rearmed; the independently owned
  // VIDEO_GUI SDR output can still be pending. Wait for its exact publication.
  for (unsigned int i = 0;
       i < 16 && (coordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING ||
                  coordinator->HasPendingSdrOutputFlight());
       ++i)
  {
    CompleteTimeline(state);
    static_cast<void>(coordinator->Reconcile());
  }
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_FALSE(coordinator->HasPendingSdrOutputFlight());
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
  EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->videoSourceIdentity,
            std::optional{source});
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
  auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 1);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();
  ASSERT_NE(coordinator, nullptr);

  std::vector<VulkanOutputTargetLease> occupiedTargets;
  for (;;)
  {
    VulkanOutputTargetLease lease;
    const auto acquired = bundle.OutputGraph()->Targets().Acquire(lease);
    if (acquired == VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE)
      break;
    ASSERT_EQ(acquired, VulkanOutputTargetPoolStatus::ACQUIRED);
    occupiedTargets.emplace_back(std::move(lease));
  }
  ASSERT_FALSE(occupiedTargets.empty());
  ASSERT_FALSE(bundle.OutputGraph()->Targets().HasFreeTarget());

  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto producerToken = bundle.CompositionGraph()->Executor().PendingCompletionValue();
  ASSERT_NE(producerToken, 0U);
  state.completedValue = producerToken;
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::COMPLETE);
  ASSERT_TRUE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  ASSERT_FALSE(bundle.OutputGraph()->Targets().HasFreeTarget());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);

  state.autoComplete = false;
  ASSERT_EQ(occupiedTargets.front().ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  occupiedTargets.erase(occupiedTargets.begin());
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  ASSERT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);

  CompleteTimeline(state);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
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

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  ASSERT_TRUE(bundle.AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);

  // Model Stop arriving while a runtime-owned GUI/composition transaction is still in flight.
  // Detachment must close new video admission, retain the exact graph while it owns frame state,
  // and succeed only after that existing transaction reaches its normal completion boundary.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(gui->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_FALSE(bundle.DetachVideoGraph());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  auto inFlightStatus = VulkanRuntimeFrameCoordinatorStatus::PENDING;
  for (unsigned int attempt = 0;
       attempt < 8 && inFlightStatus != VulkanRuntimeFrameCoordinatorStatus::COMPLETE; ++attempt)
  {
    CompleteTimeline(state);
    inFlightStatus = coordinator->Reconcile();
  }
  ASSERT_EQ(inFlightStatus, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.DetachVideoGraph());
  EXPECT_EQ(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.GuiGraph(), gui);
  EXPECT_EQ(bundle.CompositionGraph(), composition);
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::ACTIVE);

  // The retained GUI/composition authorities remain able to accept GUI-only work.
  ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));

  // A later player gets a fresh graph in the same still-active GUI runtime.
  ASSERT_TRUE(bundle.AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  ASSERT_NE(bundle.VideoGraph(), nullptr);
  EXPECT_EQ(bundle.FrameCoordinator(), coordinator);
  EXPECT_EQ(attachState.imports, 2U);
  ASSERT_TRUE(bundle.DetachVideoGraph());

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
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto producerToken = bundle.CompositionGraph()->Executor().PendingCompletionValue();
  ASSERT_NE(producerToken, 0U);
  state.completedValue = producerToken;
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  auto* const video = bundle.VideoGraph();
  const auto oldGeneration = bundle.Generation();
  ASSERT_TRUE(bundle.Reset(800, 600));
  ASSERT_NE(bundle.Generation(), oldGeneration);

  CompleteTimeline(state);
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(video->AttachmentState(), VulkanVideoGraphAttachmentState::CANCELLED);
  EXPECT_FALSE(video->RuntimeValidityToken()->load(std::memory_order_acquire));
  EXPECT_NE(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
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
  // Exercise the ordinary renderer-owner route, not just the coordinator API: this is the
  // production edge used by BeginRender to admit GUI_ONLY composition and its dependent SDR
  // output command.
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::RENDERER_BEGIN, 804));
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::GUI_ONLY);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_TRUE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
  ASSERT_GE(state.submissions.size(), firstSubmission + 2);
  const auto producerToken = bundle.CompositionGraph()->Executor().PendingCompletionValue();
  const auto consumerToken = bundle.OutputGraph()->Executor().CompletionToken().timelineValue;
  ASSERT_NE(producerToken, 0U);
  ASSERT_GT(consumerToken, producerToken);
  const auto dependentSubmission =
      std::find_if(state.submissions.begin() + firstSubmission, state.submissions.end(),
                   [producerToken](const TEST::NativeGraphSubmission& submission) {
                     return std::find(submission.waitValues.begin(), submission.waitValues.end(),
                                      producerToken) != submission.waitValues.end();
                   });
  ASSERT_NE(dependentSubmission, state.submissions.end());
  ASSERT_EQ(std::count(dependentSubmission->waitValues.begin(),
                       dependentSubmission->waitValues.end(), producerToken), 1);
  const auto dependencyIndex = static_cast<size_t>(
      std::find(dependentSubmission->waitValues.begin(), dependentSubmission->waitValues.end(),
                producerToken) - dependentSubmission->waitValues.begin());
  ASSERT_LT(dependencyIndex, dependentSubmission->waitStages.size());
  EXPECT_EQ(dependentSubmission->waitStages[dependencyIndex],
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_LT(state.completedValue, producerToken);

  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_TRUE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());

  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);
  EXPECT_FALSE(bundle.OutputGraph()->Executor().HasPendingSourceRead());
  EXPECT_FALSE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  EXPECT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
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
  ASSERT_LT(state.completedValue, state.lastTimelineSignalValue);

  const auto queriesBefore = state.counterQueries;
  const auto submissionsBefore = state.submissions.size();
  const auto observation = bundle.ReconcilePendingGuiOnlySdrForPresentRender(1202);

  ASSERT_TRUE(observation);
  EXPECT_EQ(*observation, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.counterQueries, queriesBefore + 4)
      << "one pending reconciliation performs the exact command and target completion queries; "
         "it must not resubmit or advance the transaction";
  EXPECT_EQ(state.submissions.size(), submissionsBefore)
      << "a still-pending dependency must not re-submit or retry work";
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U)
      << "completion observation alone has no native presentation authority";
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
  ASSERT_TRUE(bundle.FrameCoordinator()->PendingSdrSubmittedForDiagnostics());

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
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1242),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.counterQueries, pendingPolls + 1)
      << "a pending composition completion blocks before the dependent SDR output is polled";
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_FALSE(bundle.FrameCoordinator()->HasHeldFirstCandidateGuiOnlySdr());

  // The exact already-issued timeline becomes available; observation must hold, not publish.
  state.completedValue = state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1243),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.FrameCoordinator()->HasHeldFirstCandidateGuiOnlySdr());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(state.submissions.size(), submits);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.presents, 0U);

  const auto heldPolls = state.counterQueries;
  EXPECT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 12431),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.counterQueries, heldPolls)
      << "a held completed result is retained, not polled or materialized again";
  auto mismatchedBinding = binding;
  ++mismatchedBinding.feedbackProvenance;
  EXPECT_FALSE(bundle.FrameCoordinator()->FinalizeFirstCandidateGuiOnlySdr(
      mismatchedBinding, 12432));
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  ASSERT_TRUE(bundle.FrameCoordinator()->FinalizeFirstCandidateGuiOnlySdr(binding, 1244));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasHeldFirstCandidateGuiOnlySdr());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current())
      << "candidate output must never become visible in the generic SDR publication mailbox";
  auto* const candidatePublication =
      bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding);
  ASSERT_NE(candidatePublication, nullptr);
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

// Regression for startup DISCARD: ordinary GUI_ONLY work can advance after the candidate's
// first native submission, occupying the second SDR output slot. A fresh first-present attempt
// must select the exact already-published candidate output, not wait for another ordinary
// output transaction whose target capacity may be exhausted.
TEST_F(VulkanNativeRuntimeBuilderTest,
     PublishedFirstCandidateSdrRemainsReadyDuringIndependentPendingGuiOutput)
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
  ASSERT_TRUE(bundle.FrameCoordinator()->FinalizeFirstCandidateGuiOnlySdr(binding, 12493));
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
  state.completedValue = state.lastTimelineSignalValue;
  ASSERT_EQ(bundle.FrameCoordinator()->ObserveFirstCandidateGuiOnlySdr(binding, 1252),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  const auto outputHandle =
      bundle.FrameCoordinator()->HeldFirstCandidateSdrOutputHandleForDiagnostics();
  ASSERT_TRUE(outputHandle.IsValid());
  ASSERT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::COMPLETE);
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  ASSERT_TRUE(bundle.BeginQuiesce());
  static_cast<void>(TEST::VulkanRuntimeBundleTestAccess::ProgressShutdownDrain(bundle, 1253));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasHeldFirstCandidateGuiOnlySdr());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(bundle.OutputGraph()->Targets().State(outputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_FALSE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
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
  const auto handle = bundle.FrameCoordinator()->HeldFirstCandidateSdrOutputHandleForDiagnostics();
  ASSERT_TRUE(handle.IsValid());
  ASSERT_TRUE(bundle.FrameCoordinator()->FinalizeFirstCandidateGuiOnlySdr(binding, 1263));
  ASSERT_TRUE(bundle.FrameCoordinator()->FirstCandidateSdrPublication(binding));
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
  const auto submittedCommands = state.submissions.size();
  state.completedValue = state.lastTimelineSignalValue;

  const auto queriesBefore = state.counterQueries;
  const auto observation = bundle.ReconcilePendingGuiOnlySdrForPresentRender(1212);

  ASSERT_TRUE(observation);
  EXPECT_EQ(*observation, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.counterQueries, queriesBefore + 6)
      << "the one coordinator call performs its two executor polls plus the exact pool/read-lease "
         "completion validations required before ownership release";
  EXPECT_EQ(state.submissions.size(), submittedCommands)
      << "reconciliation may publish the accepted output but cannot duplicate its GPU work";
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current()->IsValid());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);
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

  // The pre-callback opportunity sees the exact transaction still pending.
  const auto preCallbackQueries = state.counterQueries;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1232),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::PENDING});
  EXPECT_EQ(state.counterQueries, preCallbackQueries + 4)
      << "the pre-callback owner opportunity observes the exact pending command/target "
         "completion obligations";
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());

  // Model the completion provider reporting the submitted token after the callback interval;
  // no production wait or additional completion authority is involved.
  state.completedValue = state.lastTimelineSignalValue;
  const auto postCallbackQueries = state.counterQueries;
  ASSERT_EQ(bundle.ReconcilePendingGuiOnlySdrForPresentRender(1233),
            std::optional{VulkanRuntimeFrameCoordinatorStatus::COMPLETE});
  EXPECT_EQ(state.counterQueries, postCallbackQueries + 6);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Current());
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
  const auto submissions = bundle.CompositionGraph()->Executor().SubmissionCount();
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
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissions);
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
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissions);
  ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
  EXPECT_FALSE(bundle.IsCurrentOrdinaryGuiDemandSettled());
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN, 0));
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissions + 1);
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
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());

    // Produce and publish A through the real GUI/composition/SDR transaction.
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    static_cast<void>(bundle.ProgressNativeFrameWork(
        VulkanNativeProgressOrigin::RENDERER_BEGIN, 810 + targetCount));
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    state.completedValue = state.lastTimelineSignalValue;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    const auto* const publicationA = bundle.OutputGraph()->Publication().Current()
                                        ? &*bundle.OutputGraph()->Publication().Current()
                                        : nullptr;
    ASSERT_NE(publicationA, nullptr);
    const auto handleA = publicationA->view.handle;
    ASSERT_EQ(bundle.OutputGraph()->Targets().TargetCount(), targetCount);
    ASSERT_EQ(handleA.slot, 0U);

    // Materialize genuinely new B before A's copy is submitted so the independent GUI
    // completion cannot accidentally signal A's presentation copy.
    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));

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
    EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, handleA);

    // B arrives at the next genuine renderer owner opportunity while A's WSI consumer owns
    // target 0. The newly completed GUI content B, not capacity, authorizes composition.
    const auto compositionSubmissionsBeforeB =
        bundle.CompositionGraph()->Executor().SubmissionCount();
    const auto outputDrawsBeforeB = state.outputDrawCalls;
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     820 + targetCount));
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_TRUE(coordinator->HasPendingCompositionTargetForDiagnostics());
    const auto pendingB = coordinator->PendingCompositionTargetIdentityForDiagnostics();
    ASSERT_TRUE(pendingB);
    ASSERT_TRUE(pendingB->IsValid());
    const auto producerB =
        bundle.CompositionGraph()->Executor().PendingCompletionValue();
    ASSERT_NE(producerB, 0U);
    EXPECT_EQ(coordinator->PendingSdrSubmittedForDiagnostics(), targetCount == 2);
    EXPECT_EQ(bundle.OutputGraph()->Publication().Current()->view.handle, handleA);
    EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 1U);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(),
              compositionSubmissionsBeforeB + 1);

    VulkanOutputTargetHandle handleB;
    if (targetCount == 1)
    {
      EXPECT_EQ(state.outputDrawCalls, outputDrawsBeforeB)
          << "one target is still presentation-owned by A, so B's dependent output cannot start";
      EXPECT_FALSE(bundle.OutputGraph()->Executor().HasOutputLease());
      EXPECT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 1U);
      EXPECT_TRUE(coordinator->HasPendingCompositionTargetForDiagnostics())
          << "B's exact completed-or-pending composition remains coordinator-owned";
    }
    else
    {
      EXPECT_EQ(state.outputDrawCalls, outputDrawsBeforeB + 1);
      ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
      handleB = bundle.OutputGraph()->Executor().OutputLeaseHandle();
      ASSERT_TRUE(handleB.IsValid());
      EXPECT_EQ(handleB.slot, 1U);
      EXPECT_NE(handleB.targetGeneration, handleA.targetGeneration);
      EXPECT_EQ(bundle.OutputGraph()->Targets().TargetCount(), 2U);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
                VulkanOutputTargetState::COMPLETE);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::PENDING);
      const auto consumerB =
          bundle.OutputGraph()->Executor().CompletionToken().timelineValue;
      ASSERT_GT(consumerB, producerB);
      const auto dependent = std::find_if(
          state.submissions.begin(), state.submissions.end(),
          [producerB](const TEST::NativeGraphSubmission& submission) {
            return std::find(submission.waitValues.begin(), submission.waitValues.end(),
                             producerB) != submission.waitValues.end();
          });
      ASSERT_NE(dependent, state.submissions.end());
      EXPECT_EQ(std::count(dependent->waitValues.begin(), dependent->waitValues.end(), producerB),
                1);
      const auto waitIndex = static_cast<std::size_t>(
          std::find(dependent->waitValues.begin(), dependent->waitValues.end(), producerB) -
          dependent->waitValues.begin());
      ASSERT_LT(waitIndex, dependent->waitStages.size());
      EXPECT_EQ(dependent->waitStages[waitIndex], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }

    // Complete only A's exact presentation-copy operation. The ordinary owner route consumes
    // that completion, releases A's reader, and retires A; it does not fabricate feedback or
    // release B's later GPU consumer.
    ASSERT_GT(aPresentationCompletion, state.completedValue);
    state.completedValue = aPresentationCompletion;
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     830 + targetCount));
    EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
    EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(bundle.OutputGraph()->Publication().ReaderCount(), 0U);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
              targetCount == 1 ? VulkanOutputTargetState::PENDING
                               : VulkanOutputTargetState::FREE);
    if (targetCount == 1)
    {
      ASSERT_TRUE(coordinator->PendingSdrSubmittedForDiagnostics());
      ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
      handleB = bundle.OutputGraph()->Executor().OutputLeaseHandle();
      ASSERT_TRUE(handleB.IsValid());
      EXPECT_EQ(handleB.slot, 0U);
      EXPECT_NE(handleB.targetGeneration, handleA.targetGeneration);
      EXPECT_GT(bundle.OutputGraph()->Executor().CompletionToken().timelineValue, producerB);
    }
    else
    {
      EXPECT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
      EXPECT_EQ(bundle.OutputGraph()->Executor().OutputLeaseHandle(), handleB);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::PENDING);
    }
    EXPECT_TRUE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership())
        << "B's producer read is not released just because A retired";
    EXPECT_EQ(state.outputDrawCalls, outputDrawsBeforeB + 1);

    const auto consumerB = bundle.OutputGraph()->Executor().CompletionToken().timelineValue;
    ASSERT_GT(consumerB, aPresentationCompletion);
    state.completedValue = consumerB;
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    const auto* const publicationB = bundle.OutputGraph()->Publication().Current()
                                        ? &*bundle.OutputGraph()->Publication().Current()
                                        : nullptr;
    ASSERT_NE(publicationB, nullptr);
    EXPECT_EQ(publicationB->view.handle, handleB);
    EXPECT_EQ(publicationB->source, *pendingB);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_FALSE(bundle.OutputGraph()->Executor().HasOutputLease());
    EXPECT_EQ(state.outputDrawCalls, outputDrawsBeforeB + 1)
        << "B is submitted exactly once and remains valid after A's retirement";
  };

  qualifyTargetCount(1);
  qualifyTargetCount(2);
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     CompletedGuiOnlySdrOutputWaitsForExactPresentationReaderThenPublishesOrCancels)
{
  for (const int scenario : {0, 1, 2})
  {
    const bool cancelB = scenario != 0;
    SCOPED_TRACE(scenario == 0 ? "publish completed B"
                               : scenario == 1 ? "cancel exact completed B"
                                               : "replace runtime while B is retained");
    TEST::NativeGraphState state;
    auto result = TEST::BuildGuiOnlyRuntime(state, 1, std::nullopt, {64, 36}, nullptr, 2);
    ASSERT_TRUE(result.Succeeded());
    auto& bundle = *result.bundle;
    auto* const coordinator = bundle.FrameCoordinator();
    ASSERT_NE(coordinator, nullptr);
    ASSERT_TRUE(bundle.CommitPresentation(nullptr).Succeeded());
    ASSERT_TRUE(bundle.Activate());

    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18801));
    state.completedValue = state.lastTimelineSignalValue;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    auto& publication = bundle.OutputGraph()->Publication();
    ASSERT_TRUE(publication.Current());
    const auto handleA = publication.Current()->view.handle;
    const auto tokenA = publication.Current()->completion.timelineValue;

    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff204060));
    // Start B while A remains published. B's independent output command is issued before
    // A's native copy, so B can complete while A's exact presentation read is still pending.
    state.autoComplete = false;
    const auto submissionsBeforeB = bundle.CompositionGraph()->Executor().SubmissionCount();
    static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN,
                                                     18802));
    ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_TRUE(coordinator->PendingSdrSubmittedForDiagnostics());
    ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
    const auto handleB = bundle.OutputGraph()->Executor().OutputLeaseHandle();
    const auto tokenB = bundle.OutputGraph()->Executor().CompletionToken().timelineValue;
    ASSERT_NE(handleA, handleB);
    ASSERT_GT(tokenB, tokenA);
    ASSERT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissionsBeforeB + 1);

    const auto receiptA = PresentCurrentOutput(bundle);
    ASSERT_EQ(receiptA.result, VulkanSdrWaylandPresentationResult::PRESENTED);
    const auto copyA = receiptA.applicationCompletion.timelineValue;
    ASSERT_GT(copyA, tokenB);
    ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
    ASSERT_EQ(publication.ReaderCount(), 1U);

    state.completedValue = tokenB;
    ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_EQ(coordinator->RetainedGuiOnlySdrHandleForDiagnostics(), std::optional{handleB});
    ASSERT_TRUE(publication.Current());
    EXPECT_EQ(publication.Current()->view.handle, handleA);
    EXPECT_EQ(publication.ReaderCount(), 1U);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_EQ(coordinator->RetainedGuiOnlySdrHandleForDiagnostics(), std::optional{handleB});
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissionsBeforeB + 1);

    if (cancelB)
    {
      if (scenario == 2)
      {
        ASSERT_TRUE(bundle.BeginQuiesce());
        static_cast<void>(bundle.ProgressQuiesce());
      }
      else
        ASSERT_TRUE(coordinator->CancelRetainedGuiOnlySdr());
      EXPECT_FALSE(coordinator->RetainedGuiOnlySdrHandleForDiagnostics());
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::FREE);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
                VulkanOutputTargetState::COMPLETE);
      EXPECT_EQ(publication.ReaderCount(), 1U);
      EXPECT_FALSE(coordinator->CancelRetainedGuiOnlySdr());
    }

    state.completedValue = copyA;
    if (cancelB)
    {
      if (scenario == 2)
        static_cast<void>(bundle.ProgressQuiesce());
      else
        ASSERT_EQ(bundle.PresentationGraph()->Coordinator().Reconcile().result,
                  VulkanSdrWaylandPresentationResult::PRESENTED);
      ASSERT_EQ(publication.ReaderCount(), 0U);
      if (scenario != 2)
      {
        ASSERT_TRUE(publication.Retire());
      }
      EXPECT_FALSE(publication.Current());
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleA.slot),
                VulkanOutputTargetState::FREE);
      EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
                VulkanOutputTargetState::FREE);
      continue;
    }

    // A distinct GUI materialization C is required before the next producer is admitted.
    ASSERT_NO_FATAL_FAILURE(PublishChangedGuiContent(bundle, state, 0xff604020));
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
    // A distinct, exact target-qualified owner opportunity must present the published B.
    const auto bReceipt = bundle.PresentCompletedOutputForPresentationTarget(
        KODI::VIDEO::PresentationTargetGeneration{bundle.OutputPresentationTargetGeneration()},
        bundle.OutputPresentationTargetIdentity(), 18804, {}, {}, 18804);
    ASSERT_EQ(bReceipt.presentation,
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
    ASSERT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());
    EXPECT_EQ(publication.Current()->view.handle, handleB);
    EXPECT_FALSE(coordinator->RetainedGuiOnlySdrHandleForDiagnostics());
    EXPECT_EQ(publication.ReaderCount(), 1U);
    ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
    const auto handleC = bundle.OutputGraph()->Executor().OutputLeaseHandle();
    EXPECT_EQ(handleC.slot, handleA.slot);
    EXPECT_NE(handleC.slotGeneration, handleA.slotGeneration)
        << "A's retired storage may be reused only with a fresh generation";
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleC.slot),
              VulkanOutputTargetState::PENDING);
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(handleB.slot),
              VulkanOutputTargetState::COMPLETE);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissionsBeforeB + 2)
        << "the owner pass starts the next GUI frame after publishing B";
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
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  const auto producerToken = bundle.CompositionGraph()->Executor().PendingCompletionValue();
  ASSERT_NE(producerToken, 0U);
  ASSERT_EQ(bundle.CompositionGraph()->Executor().State(),
            VulkanCompositionFrameStatus::PENDING);
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::PENDING);
  EXPECT_TRUE(bundle.PqOutputGraph()->Executor().HasPendingSourceRead());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_LT(state.completedValue, producerToken);
  ASSERT_GE(state.submissions.size(), firstSubmission + 2);
  const auto dependentSubmission =
      std::find_if(state.submissions.begin() + firstSubmission, state.submissions.end(),
                   [producerToken](const TEST::NativeGraphSubmission& submission) {
                     return std::find(submission.waitValues.begin(), submission.waitValues.end(),
                                      producerToken) != submission.waitValues.end();
                   });
  ASSERT_NE(dependentSubmission, state.submissions.end());
  ASSERT_EQ(std::count(dependentSubmission->waitValues.begin(),
                       dependentSubmission->waitValues.end(), producerToken), 1);
  const auto dependencyIndex = static_cast<size_t>(
      std::find(dependentSubmission->waitValues.begin(), dependentSubmission->waitValues.end(),
                producerToken) - dependentSubmission->waitValues.begin());
  ASSERT_LT(dependencyIndex, dependentSubmission->waitStages.size());
  EXPECT_EQ(dependentSubmission->waitStages[dependencyIndex],
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_TRUE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_TRUE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  EXPECT_TRUE(bundle.PqOutputGraph()->Executor().HasPendingSourceRead());
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  CompleteTimeline(state);
  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_FALSE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  EXPECT_FALSE(bundle.PqOutputGraph()->Executor().HasPendingSourceRead());
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  const auto* published = &*bundle.PqOutputGraph()->Publication().Current();
  EXPECT_TRUE(published->IsValid());
  EXPECT_TRUE(published->source.IsValid());
  EXPECT_FALSE(published->videoSourceIdentity);
  EXPECT_FALSE(published->workTicket);
  EXPECT_EQ(published->candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(published->runtimeGeneration, bundle.Generation());
  EXPECT_LE(published->completion.timelineValue, state.completedValue);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
  EXPECT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_FALSE(bundle.PqOutputGraph()->Executor().HasPendingSourceRead());
  EXPECT_FALSE(bundle.CompositionGraph()->Targets().HasOutstandingOwnership());
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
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
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::PENDING);
  const auto outputToken = bundle.PqOutputGraph()->Executor().CompletionToken().timelineValue;
  ASSERT_NE(outputToken, 0U);
  ASSERT_LT(state.completedValue, outputToken);
  ASSERT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());

  // This is the single owner opportunity after the existing Wayland callback pacing interval.
  // While the exact GPU dependency is unresolved it must remain pending and submit nothing new.
  const auto submissionsBeforePendingOpportunity = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ, 9011));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(state.submissions.size(), submissionsBeforePendingOpportunity);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);

  // Completion becomes visible through the existing completion authority. A single subsequent
  // owner opportunity reconciles and publishes; it does not replay composition/PQ work.
  state.completedValue = outputToken;
  const auto submissionsBeforeCompletionOpportunity = state.submissions.size();
  // The method's boolean reports whether a new transaction was started, not whether this call
  // reconciled an already-submitted transaction. Assert the authoritative state transition below.
  static_cast<void>(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ, 9012));
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().Current());
  const auto& publication = *bundle.PqOutputGraph()->Publication().Current();
  EXPECT_TRUE(publication.IsValid());
  EXPECT_FALSE(publication.videoSourceIdentity);
  EXPECT_EQ(publication.candidate, bundle.OwnerInstanceIdentity());
  EXPECT_EQ(publication.runtimeGeneration, bundle.Generation());
  EXPECT_EQ(publication.completion.timelineValue, outputToken);
  EXPECT_EQ(state.submissions.size(), submissionsBeforeCompletionOpportunity);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);

  // Repeated owner entry after the terminal transition cannot duplicate the transaction.
  const auto terminalSubmissions = state.submissions.size();
  EXPECT_FALSE(bundle.ProgressNativeFrameWork(
      VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ, 9013));
  EXPECT_EQ(state.submissions.size(), terminalSubmissions);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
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
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::PENDING);
  const auto outputToken = bundle.PqOutputGraph()->Executor().CompletionToken().timelineValue;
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
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);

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
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);

  // Repeated owner entry after the terminal transition cannot duplicate the transaction.
  const auto terminalSubmissions = state.submissions.size();
  EXPECT_FALSE(bundle.FrameCoordinator()->HasPendingGuiOnlyPq());
  EXPECT_FALSE(bundle.ReconcilePendingGuiOnlyPqForPresentRender(9013));
  EXPECT_EQ(state.submissions.size(), terminalSubmissions);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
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
    }
  }
}

TEST_F(VulkanNativeRuntimeBuilderTest,
     GuiOnlyPqPublicationFromRendererOwnerUsesExactTargetPresenterWithoutPresentOpportunity)
{
  TEST::NativeGraphState state;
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
  const auto outputToken = bundle.PqOutputGraph()->Executor().CompletionToken().timelineValue;
  ASSERT_NE(outputToken, 0U);
  ASSERT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::PENDING);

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
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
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
  // source-less output, however, frees publication capacity without creating demand.
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration + 1,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 702),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  const auto unchangedSubmissions = bundle.CompositionGraph()->Executor().SubmissionCount();
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 702),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), unchangedSubmissions);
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
  ASSERT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::PENDING);
  const auto nextCompositionToken =
      bundle.CompositionGraph()->Executor().PendingCompletionValue();
  ASSERT_NE(nextCompositionToken, 0U);
  const auto nextCompositionSubmits = state.lastTimelineSignalValue;
  EXPECT_EQ(TEST::VulkanRuntimeBundleTestAccess::ProgressGuiOnlyCompositionAfterPqTake(
                bundle, outputHandle, publicationGeneration,
                bundle.OutputPresentationTargetGeneration(),
                bundle.OutputPresentationTargetIdentity(), 704),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().PendingCompletionValue(), nextCompositionToken);
  EXPECT_EQ(state.lastTimelineSignalValue, nextCompositionSubmits);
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
  mismatchedGraph.reset();

  auto [videoGraphStatus, videoGraph] = VulkanRuntimeVideoGraph::Create(
      {*bundle.Foundation(), VideoGraphAttachRequest(), bundle.Generation()});
  ASSERT_EQ(videoGraphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(videoGraph, nullptr);
  ASSERT_EQ(attachState.imports, 2U);
  const auto attach = coordinator.AttachVideoGraph(*videoGraph, bundle.Generation());
  ASSERT_TRUE(attach) << attach.reason;

  const VideoPictureIdentity sourceN{1, 101, 1};
  const VideoPictureIdentity sourceNext{1, 102, 1};
  // This legacy SDR fixture previously published ticket-less targets. G2's
  // current-video refresh predicate intentionally rejects those. Give only
  // this fixture structurally valid, exact source-matched work provenance;
  // the test does not manufacture a live RenderManager presentation permit.
  auto fixtureWorkTicket = [&](const VideoPictureIdentity& source,
                               uint64_t workGeneration,
                               std::size_t slotIndex)
  {
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    ticket.identity = {1, workGeneration};
    ticket.source = source;
    ticket.handle = RenderFrameHandle{static_cast<int>(slotIndex), workGeneration};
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
    return ticket;
  };
  const auto ticketN = fixtureWorkTicket(sourceN, 1, 0);
  const auto ticketNext = fixtureWorkTicket(sourceNext, 2, 1);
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
                                    VulkanCompositionTargetIdentity& compositionIdentity,
                                    uint64_t& compositionCompletionValue,
                                    bool sameSourceGuiRefresh = false)
  {
    ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
    ASSERT_TRUE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());

    auto input = GuiOnlyFrameInput(bundle);
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoExpected = true;
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source, videoGraph.get());
    EXPECT_EQ(coordinator.HasEligibleCurrentGuiRefresh(input), sameSourceGuiRefresh);
    ASSERT_EQ(sameSourceGuiRefresh ? coordinator.ProgressCurrentGuiRefresh(input)
                                   : coordinator.Advance(input),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(input))
        << "pending composition must block another refresh";
    EXPECT_FALSE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
    EXPECT_EQ(coordinator.LastAcceptedCompositionMode(),
              VulkanCompositionMode::VIDEO_GUI);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), expectedDrawCount);
    compositionCompletionValue =
        bundle.CompositionGraph()->Executor().PendingCompletionValue();
    ASSERT_NE(compositionCompletionValue, 0U);

    CompleteTimeline(state);
    // Composition has handed its lease to the independently owned SDR output
    // flight. A reusable coordinator must not be confused with a retired output.
    ASSERT_EQ(coordinator.Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_TRUE(coordinator.HasPendingSdrOutputFlight());
    EXPECT_EQ(state.outputDrawCalls, expectedDrawCount);
    EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().State(),
              VulkanCompositionFrameStatus::SUCCESS);
    ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
    const auto outputState = bundle.OutputGraph()->Executor().State();
    EXPECT_EQ(outputState, VulkanSdrOutputExecutorStatus::PENDING);

    CompleteTimeline(state);
    EXPECT_EQ(coordinator.Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(coordinator.HasPendingSdrOutputFlight());
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), expectedDrawCount);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().State(),
              VulkanCompositionFrameStatus::SUCCESS);
    EXPECT_EQ(state.outputDrawCalls, expectedDrawCount);
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(0), VulkanOutputTargetState::COMPLETE);
    compositionIdentity = bundle.OutputGraph()->Publication().Current()->source;
    outputHandle = bundle.OutputGraph()->Publication().Current()->view.handle;
    EXPECT_FALSE(bundle.OutputGraph()->Executor().HasOutputLease());
    EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Retire());
    EXPECT_EQ(bundle.OutputGraph()->Targets().State(0), VulkanOutputTargetState::FREE);
    EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(input));
    EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(input))
        << "unchanged GUI content must not generate a duplicate refresh";
  };

  VulkanOutputTargetHandle firstOutputHandle;
  VulkanCompositionTargetIdentity firstCompositionIdentity;
  uint64_t firstCompositionCompletionValue{};
  runVideoGuiTransaction(sourceN, 1, firstOutputHandle, firstCompositionIdentity,
                         firstCompositionCompletionValue);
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
  const auto submittedBeforeRefresh = bundle.CompositionGraph()->Executor().SubmissionCount();
  EXPECT_EQ(coordinator.ProgressCurrentGuiRefresh(unchangedVideo),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submittedBeforeRefresh)
      << "a repeated content identity must not borrow or submit a duplicate";
  auto wrongMode = unchangedVideo;
  wrongMode.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(wrongMode));
  auto noTicket = unchangedVideo;
  noTicket.videoFrame->workTicket.reset();
  EXPECT_FALSE(coordinator.HasEligibleCurrentGuiRefresh(noTicket));
  VulkanOutputTargetHandle refreshedOutputHandle;
  VulkanCompositionTargetIdentity refreshedCompositionIdentity;
  uint64_t refreshedCompletionValue{};
  runVideoGuiTransaction(sourceN, 2, refreshedOutputHandle, refreshedCompositionIdentity,
                         refreshedCompletionValue, true);
  EXPECT_NE(refreshedOutputHandle.targetGeneration, firstOutputHandle.targetGeneration);
  EXPECT_NE(refreshedCompletionValue, firstCompositionCompletionValue);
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
  VulkanCompositionTargetIdentity secondCompositionIdentity;
  uint64_t secondCompositionCompletionValue{};
  runVideoGuiTransaction(sourceNext, 3, secondOutputHandle, secondCompositionIdentity,
                         secondCompositionCompletionValue);
  EXPECT_TRUE(secondOutputHandle.IsValid());
  EXPECT_NE(secondOutputHandle.targetGeneration, firstOutputHandle.targetGeneration);
  EXPECT_NE(secondOutputHandle.slotGeneration, firstOutputHandle.slotGeneration);
  EXPECT_TRUE(firstCompositionIdentity.IsValid());
  EXPECT_TRUE(secondCompositionIdentity.IsValid());
  // The one-slot composition pool reuses the same physical target identity. The exact
  // command-completion token, rather than the backing resource generation, distinguishes
  // these two serialized composition transactions.
  EXPECT_EQ(secondCompositionIdentity.targetGeneration, firstCompositionIdentity.targetGeneration);
  EXPECT_EQ(secondCompositionIdentity.slotGeneration, firstCompositionIdentity.slotGeneration);
  EXPECT_NE(secondCompositionCompletionValue, firstCompositionCompletionValue);
  EXPECT_EQ(state.outputDrawCalls, 3U);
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
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Targets().Extent());
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  auto modeChangedInput = geometryOnlyInput;
  modeChangedInput.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(modeChangedInput))
      << "changing between source-bearing composition contracts is a new transaction";
  EXPECT_EQ(geometryOnlyInput.videoFrame->runtimeGeneration, acceptedRuntimeGeneration);
  geometryOnlyInput.videoFrame->geometry->destination.x1 = 4.0;
  geometryOnlyInput.videoFrame->geometry->destination.x2 = 61.0;
  geometryOnlyInput.videoFrame->placement = *MakeVulkanCompositionVideoPlacement(
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Targets().Extent());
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
  ASSERT_FALSE(coordinator->OwnsSubmittedVideoPqOutput());
  const KODI::VIDEO::GuiCompositionColorDomain hdrDomain{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT2020,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  const VideoPictureIdentity first{8, 71, 4};
  const VideoPictureIdentity second{8, 72, 4};
  uint64_t firstGeneration{};
  for (const auto& source : {first, second})
  {
    SCOPED_TRACE(source.sequence);
    const std::size_t slot = source == first ? 0 : 1;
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
    ASSERT_TRUE(coordinator->OwnsSubmittedVideoPqOutput());
    const auto composition = coordinator->ObservePendingFrameExecutionCompletion();
    ASSERT_TRUE(composition);
    const auto output = pq->Executor().CompletionToken();
    ASSERT_TRUE(output.IsValid());
    ASSERT_LT(composition->timelineValue, output.timelineValue);
    const auto submissions = state.submissions.size();
    const auto draws = state.pqOutputDrawCalls;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(*composition));
    auto foreign = *composition;
    ++foreign.presentationGeneration;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(foreign));
    state.completedValue = composition->timelineValue;
    EXPECT_EQ(bundle.ReconcileCompletedFrameExecution(*composition),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_EQ(coordinator->ObservePendingFrameExecutionCompletion(), std::optional{output});
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(*composition));
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(output));
    state.completedValue = output.timelineValue;
    const auto terminal = bundle.ReconcileCompletedFrameExecution(output);
    if (source == first)
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
      firstGeneration = pq->Publication().Current()->publicationGeneration;
    }
    else
    {
      ASSERT_EQ(terminal, VulkanRuntimeFrameCoordinatorStatus::PENDING);
      ASSERT_TRUE(pq->Executor().HasCompletedResult());
      ASSERT_TRUE(coordinator->OwnsSubmittedVideoPqOutput());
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
    EXPECT_FALSE(coordinator->OwnsSubmittedVideoPqOutput());
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(output));
    EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_EQ(state.submissions.size(), submissions);
    EXPECT_EQ(state.pqOutputDrawCalls, draws);
    EXPECT_EQ(state.presents, 0U);
    state.autoComplete = true;
  }
  auto last = pq->Publication().Take();
  ASSERT_TRUE(last);
  ASSERT_EQ(last->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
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
  ASSERT_FALSE(coordinator->OwnsSubmittedVideoPqOutput());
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
    const bool admitted = bundle.ProgressOwnerVideoComposition(ticket);
    if (bad)
    {
      const auto rejectedSubmissions = state.submissions.size();
      EXPECT_GT(rejectedSubmissions, submissionsBefore);
      ASSERT_EQ(pq->LastPendingExecutorStatus(), std::optional{
          unknownEnvelope ? VulkanPqOutputExecutorStatus::UNKNOWN_INPUT_ENVELOPE
                          : VulkanPqOutputExecutorStatus::INPUT_OUT_OF_SIGNAL_DOMAIN});
      EXPECT_EQ(state.pqOutputDrawCalls, drawsBefore);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      EXPECT_EQ(pq->Publication().Current()->videoSourceIdentity, std::optional{first});
      // Keep baseline-red teardown safe: complete and drain the exact issued producer.
      if (!admitted || coordinator->State() != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      {
        ADD_FAILURE() << "REJECTED_PQ_PRODUCER_MUST_RETIRE";
        state.completedValue = state.lastTimelineSignalValue;
        static_cast<void>(coordinator->ReconcileRevokedCandidate(0));
        state.autoComplete = true;
        auto prior = pq->Publication().Take();
        if (prior)
          static_cast<void>(prior->lease.RetireComplete());
        return;
      }
      ASSERT_TRUE(coordinator->HasPendingCompositionTargetForDiagnostics());
      const auto producer = coordinator->ObservePendingFrameExecutionCompletion();
      ASSERT_TRUE(producer);
      const auto target = coordinator->PendingCompositionTargetIdentityForDiagnostics();
      ASSERT_TRUE(target);
      EXPECT_FALSE(coordinator->HasAcceptedVideoCompositionSource(source));
      EXPECT_FALSE(coordinator->OwnsSubmittedVideoPqOutput());
      EXPECT_EQ(bundle.CompositionGraph()->Targets().DependentReadCount(*target),
                std::optional<uint8_t>{0});
      EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
      EXPECT_TRUE(coordinator->HasPendingCompositionTargetForDiagnostics());
      EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(*producer));
      EXPECT_EQ(state.submissions.size(), rejectedSubmissions);
      state.completedValue = producer->timelineValue;
      ASSERT_EQ(bundle.ReconcileCompletedFrameExecution(*producer),
                VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      EXPECT_FALSE(coordinator->HasPendingCompositionTargetForDiagnostics());
      EXPECT_EQ(bundle.CompositionGraph()->Executor().State(),
                VulkanCompositionFrameStatus::SUCCESS);
      EXPECT_FALSE(coordinator->HasAcceptedVideoCompositionSource(source));
      EXPECT_FALSE(coordinator->HasUnconsumedAcceptedVideoInput(input));
      EXPECT_FALSE(coordinator->HasCurrentVideoGuiComposition(input));
      EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
      EXPECT_EQ(state.submissions.size(), rejectedSubmissions);
      state.autoComplete = true;
      ASSERT_TRUE(SubmitAndPollEmptyGuiFrame(bundle, state));
      const auto afterGui = state.submissions.size();
      EXPECT_FALSE(bundle.ProgressOwnerVideoComposition(ticket));
      EXPECT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
      EXPECT_EQ(state.submissions.size(), afterGui);
      ASSERT_TRUE(pq->Publication().Current());
      EXPECT_EQ(pq->Publication().Current()->publicationGeneration, firstGeneration);
      continue;
    }

    ASSERT_TRUE(admitted);
    ASSERT_TRUE(coordinator->OwnsSubmittedVideoPqOutput());
    const auto producer = coordinator->ObservePendingFrameExecutionCompletion();
    ASSERT_TRUE(producer);
    const auto output = pq->Executor().CompletionToken();
    ASSERT_TRUE(output.IsValid());
    ASSERT_LT(producer->timelineValue, output.timelineValue);
    state.completedValue = producer->timelineValue;
    ASSERT_EQ(bundle.ReconcileCompletedFrameExecution(*producer),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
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
  const auto firstCompositionCount = bundle.CompositionGraph()->Executor().SubmissionCount();
  EXPECT_EQ(bundle.PresentedVideoSourceIdentity(), std::optional{source});

  // No new immutable GUI content: the renderer cannot create duplicate PQ work.
  static_cast<void>(bundle.ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN));
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), firstCompositionCount);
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
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(),
            firstCompositionCount + 1);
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
  authority.initialCompositionTarget = VulkanCompositionTargetIdentity{1, 0, 1, 1, 1, context};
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
  authority.initialCompositionTarget = VulkanCompositionTargetIdentity{1, 0, 1, 1, 1, context};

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
  ASSERT_TRUE(authority.initialCompositionTarget);
  EXPECT_EQ(authority.initialRealization->physicalDevice,
            authority.initialNativeTarget->executionContext.physicalDevice);
  EXPECT_EQ(authority.initialCompositionTarget->executionContext,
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
  wrong.initialCompositionTarget->executionContext.contextGeneration++;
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
  authority.initialCompositionTarget = VulkanCompositionTargetIdentity{1, 0, 1, 1, 1, context};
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
    // Both GUI-only paths can submit output with a GPU-side dependency on composition.
    // Complete only the earlier marker: CompleteTimeline would complete both stages.
    const auto outputToken = pq ? bundle.PqOutputGraph()->Executor().CompletionToken()
                                : bundle.OutputGraph()->Executor().CompletionToken();
    ASSERT_TRUE(outputToken.IsValid());
    ASSERT_EQ(pending->Token().timelineValue,
              bundle.CompositionGraph()->Executor().PendingCompletionValue());
    ASSERT_GT(outputToken.timelineValue, pending->Token().timelineValue);
    ASSERT_EQ(outputToken.timelineValue, state.lastTimelineSignalValue);
    ASSERT_LT(state.completedValue, pending->Token().timelineValue);
    const auto submitted = state.submissions.size();
    state.completedValue = pending->Token().timelineValue;
    auto foreign = pending->Token();
    ++foreign.presentationGeneration;
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(foreign));
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(outputToken));
    ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(pending->Token()),
              VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
    EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_FALSE(bundle.ReconcileCompletedFrameExecution(pending->Token()));
    const auto output = bundle.ObservePendingExecutionCompletion();
    ASSERT_TRUE(output);
    EXPECT_EQ(output->Token(), outputToken);
    EXPECT_EQ(state.submissions.size(), submitted);
    EXPECT_FALSE(pq ? bundle.PqOutputGraph()->Publication().HasCurrent()
                    : bundle.OutputGraph()->Publication().Current().has_value());
    EXPECT_EQ(state.presents, 0U);

    state.completedValue = outputToken.timelineValue;
    // Reconcile the accepted transaction, not the broad renderer entry point, which
    // may admit new GUI work. This test owns admission through Advance above.
    ASSERT_EQ(bundle.ProgressCompletedFrameForOwner(outputToken),
              VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED);
    EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    EXPECT_FALSE(bundle.ObservePendingExecutionCompletion());
    EXPECT_TRUE(bundle.CanReconcileOwnerFramePresentation());
    EXPECT_EQ(state.submissions.size(), submitted);
    EXPECT_EQ(state.presents, 0U);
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
      EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
    EXPECT_EQ(state.acquisitions, acquires);
    EXPECT_EQ(state.copyImageCalls, copies);
    EXPECT_EQ(state.submissions.size(), submissions);
    EXPECT_EQ(state.presents, 1U);
    EXPECT_EQ(state.releasedSwapchainImages, released);
  }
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
    const auto completedOutput = pq ? bundle.PqOutputGraph()->Executor().CompletionToken()
                                    : bundle.OutputGraph()->Executor().CompletionToken();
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

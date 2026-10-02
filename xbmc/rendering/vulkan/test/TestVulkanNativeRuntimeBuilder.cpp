#include "../VulkanLibplaceboRenderTargetProvider.h"
#include "../VulkanNativeRuntimeBuilder.h"
#include "../VulkanPqSurfaceActivation.h"
#include "../VulkanVideoRenderer.h"
#include "application/ApplicationPresentationPolicy.h"
#include "VulkanNativeGraphTestFixture.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererWork.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <algorithm>
#include <vector>

#include <gtest/gtest.h>
#include <libplacebo/shaders.h>

using namespace KODI::RENDERING::VULKAN;

class CTestVulkanNativeTransportAccess final
{
public:
  static bool BindRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, true);
  }

  static void ConfigurePresentationPool(CRenderManager& manager, int size)
  {
    std::unique_lock lock(manager.m_presentlock);
    manager.m_acceptingPresentations = true;
    manager.m_admissionClosurePendingRevocation = false;
    manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RUNNING);
    manager.m_QueueSize = size;
    manager.m_current = RenderFrameHandle::ReservedPresentation();
    manager.m_past = {};
    manager.m_queued.clear();
    for (auto& slot : manager.m_slots)
      slot = {};
    for (auto& handle : manager.m_backendHandles)
      handle = {};
    for (int index = 1; index < size; ++index)
      manager.m_slots[index].state = CRenderManager::RenderSlotState::FREE;
  }

  static KODI::VIDEO::VideoColorPolicySnapshots PublishPolicySnapshots(
      CRenderManager& manager, KODI::VIDEO::VideoColorPolicySnapshots snapshots)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    std::unique_lock lock(manager.m_presentlock);
    return manager.PublishColorPolicySnapshotsLocked(std::move(snapshots), revocation);
  }

  static bool ClearCompletedFrameAndDetach(CRenderManager& manager)
  {
    {
      std::unique_lock lock(manager.m_presentlock);
      manager.m_acceptingPresentations = false;
      manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
      manager.m_QueueSize = 0;
      manager.m_current = {};
      manager.m_past = {};
      manager.m_queued.clear();
      manager.m_presentstep = CRenderManager::PRESENT_IDLE;
      for (auto& slot : manager.m_slots)
        slot = {};
      for (auto& handle : manager.m_backendHandles)
        handle = {};
    }
    return manager.SetRendererForLifecycleTest(nullptr, true);
  }

  static uint64_t RendererExecutionGeneration(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_statelock);
    return manager.m_rendererExecutionGeneration;
  }
};

class CTestVulkanNativeRenderMsg final : public IRenderMsg
{
protected:
  void VideoParamsChange() override {}
  void GetDebugInfo(std::string&, std::string&, std::string&) override {}
  void UpdateClockSync(bool) override {}
  void UpdateRenderInfo(CRenderInfo&) override {}
  void UpdateRenderBuffers(int, int, int) override {}
  void UpdateGuiRender(bool) override {}
  void UpdateVideoRender(bool) override {}
  CVideoSettings GetVideoSettings() const override { return {}; }
};

class CTestVulkanNativeRenderManagerCleanup final
{
public:
  explicit CTestVulkanNativeRenderManagerCleanup(CRenderManager& manager) : m_manager(manager) {}
  ~CTestVulkanNativeRenderManagerCleanup()
  {
    if (m_armed)
      static_cast<void>(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(m_manager));
  }
  void Dismiss() noexcept { m_armed = false; }

private:
  CRenderManager& m_manager;
  bool m_armed{true};
};

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanRuntimeVideoGraphTestAccess final
{
public:
  static void SetSoftwareImporter(
      VulkanRuntimeVideoGraph& graph,
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> importer)
  {
    graph.m_softwareImporter = std::move(importer);
  }
};

class VulkanRuntimeBundleTestAccess final
{
public:
  static void SetCandidateImageDescription(
      VulkanRuntimeBundle& bundle,
      std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> owner)
  {
    bundle.m_candidateImageDescription = std::move(owner);
  }

  static void ProgressDrain(VulkanRuntimeBundle& bundle) noexcept
  {
    static_cast<void>(
        bundle.ProgressNativeFrame(VulkanRuntimeBundle::NativeFrameProgressMode::DRAIN));
  }

  static bool SimulateActiveWithInjectedPqTarget(VulkanRuntimeBundle& bundle) noexcept
  {
    if (!bundle.m_nativeReady || bundle.m_state != VulkanRuntimeState::PREPARING ||
        !bundle.m_outputPrepared || !bundle.m_pqOutputContract || !bundle.m_native.pqOutput ||
        !bundle.m_native.pqPresentation || !bundle.m_native.wayland ||
        !bundle.m_native.wayland->Target().IsReady() || bundle.m_native.output ||
        bundle.m_native.presentation ||
        bundle.m_native.pqOutput->CandidateIdentity() != bundle.m_ownerInstanceIdentity ||
        bundle.m_native.pqOutput->RuntimeGeneration() != bundle.m_generation)
      return false;

    // This test-only transition models publication of a fully prepared candidate. Production
    // activation remains owned by the generation controller and is deliberately not bypassed.
    bundle.m_state = VulkanRuntimeState::ACTIVE;
    return true;
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST

namespace
{
KODI::VIDEO::OutputImageDescriptionContract MakePqDescriptionContract(
    KODI::VIDEO::OutputColorRange range = KODI::VIDEO::OutputColorRange::FULL)
{
  return {KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020,
          KODI::VIDEO::OutputColorTransfer::PQ, range, {}};
}

VulkanPqSurfaceActivationIdentity MakePqSurfaceActivationIdentity(
    uint64_t candidate = 1, uint64_t runtimeGeneration = 2, uint64_t surfaceGeneration = 3,
    uint64_t drawableGeneration = 4, uint64_t presentationGeneration = 5,
    uint64_t swapchainGeneration = 6)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  const PresentationSurfaceIdentity surface{surfaceGeneration};
  const PresentationDrawableGeneration drawable{drawableGeneration};
  const KODI::VIDEO::OutputOwnerInstanceIdentity candidateIdentity{candidate};
  const OutputPolicyGenerationIdentity policy{7, 8};
  const WaylandCandidateImageDescriptionIdentity description{
      candidateIdentity, runtimeGeneration, policy, 9, 10, 11, 12, surface, drawable};
  const KODI::RENDERING::GraphicsExecutionContextIdentity execution{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{13}, 14};
  const VulkanWaylandPresentationTargetIdentity target{
      surface, drawable, presentationGeneration, swapchainGeneration, execution};
  return {description, target};
}

VKAPI_ATTR VkResult VKAPI_CALL PackedTenBitPqSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 1;
  return VK_SUCCESS;
}

struct VideoGraphAttachState
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  pl_fmt_t targetFormats[2]{};
  pl_tex_t targetTextures[2]{};
  uintptr_t rendererToken{0x990};
  VkSemaphore renderSemaphore{reinterpret_cast<VkSemaphore>(0x991)};
  unsigned int wrappedTargets{};
  unsigned int imports{};
  unsigned int destroys{};
  unsigned int renderCalls{};
  unsigned int rgbContainmentCalls{};
  unsigned int outputContainmentCalls{};
};

VideoGraphAttachState* g_videoGraphAttachState{};

pl_log AttachCreateLog(int, const pl_log_params*)
{
  return &g_videoGraphAttachState->log;
}

void AttachDestroyLog(pl_log*) {}

pl_vulkan AttachImportVulkan(pl_log, const pl_vulkan_import_params*)
{
  ++g_videoGraphAttachState->imports;
  g_videoGraphAttachState->vulkan.gpu = &g_videoGraphAttachState->gpu;
  return &g_videoGraphAttachState->vulkan;
}

void AttachDestroyVulkan(pl_vulkan*) { ++g_videoGraphAttachState->destroys; }

pl_tex AttachWrapTarget(pl_gpu, const pl_vulkan_wrap_params* params)
{
  if (!g_videoGraphAttachState || !params || g_videoGraphAttachState->wrappedTargets >= 2)
    return nullptr;
  const auto index = g_videoGraphAttachState->wrappedTargets++;
  auto& format = g_videoGraphAttachState->targetFormats[index];
  format.num_components = 4;
  format.component_depth[0] = 16;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  auto& texture = g_videoGraphAttachState->targetTextures[index];
  texture.params.w = params->width;
  texture.params.h = params->height;
  texture.params.format = &format;
  texture.params.renderable = true;
  texture.params.sampleable = true;
  return &texture;
}

void AttachDestroyTargetTexture(pl_gpu, pl_tex* texture)
{
  if (texture)
    *texture = nullptr;
}

void AttachReleaseTarget(pl_gpu, const pl_vulkan_release_params*) {}

bool AttachHoldTarget(pl_gpu, const pl_vulkan_hold_params* params)
{
  if (!params || !params->out_layout)
    return false;
  *params->out_layout = VK_IMAGE_LAYOUT_GENERAL;
  return true;
}

pl_renderer AttachCreateRenderer(pl_log, pl_gpu)
{
  return reinterpret_cast<pl_renderer>(&g_videoGraphAttachState->rendererToken);
}

void AttachDestroyRenderer(pl_renderer* renderer)
{
  if (renderer)
    *renderer = nullptr;
}

bool AttachRender(pl_renderer, const pl_frame*, const pl_frame*, const pl_render_params* params)
{
  ++g_videoGraphAttachState->renderCalls;
  if (!params || !params->hooks)
    return params && params->num_hooks == 0;

  pl_shader_params shaderParameters{};
  shaderParameters.glsl.version = 450;
  pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
  if (!shader)
    return false;

  bool success = true;
  for (int index = 0; index < params->num_hooks; ++index)
  {
    const pl_hook* hook = params->hooks[index];
    if (!hook || !hook->hook)
    {
      success = false;
      break;
    }
    if (hook->reset)
      hook->reset(hook->priv);
    for (const int stage : {PL_HOOK_RGB, PL_HOOK_OUTPUT})
    {
      if (!(hook->stages & stage))
        continue;
      pl_hook_params hookParams{};
      hookParams.stage = static_cast<pl_hook_stage>(stage);
      hookParams.sh = shader;
      const auto result = hook->hook(hook->priv, &hookParams);
      if (result.failed)
        success = false;
      else if (stage == PL_HOOK_RGB)
        ++g_videoGraphAttachState->rgbContainmentCalls;
      else
        ++g_videoGraphAttachState->outputContainmentCalls;
    }
  }
  pl_shader_free(&shader);
  return success;
}

void AttachFlush(pl_gpu)
{
}

VkSemaphore AttachCreateSemaphore(pl_gpu, const pl_vulkan_sem_params*)
{
  return g_videoGraphAttachState->renderSemaphore;
}

void AttachDestroySemaphore(pl_gpu, VkSemaphore* semaphore)
{
  if (semaphore)
    *semaphore = VK_NULL_HANDLE;
}

class Hdr10TestSourceImporter final : public KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter
{
public:
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind Kind() const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission CanImport(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest& request) const override
  {
    return request.IsStructurallyValid()
               ? KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED
               : KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult Import(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest& request) override
  {
    using namespace KODI::VIDEO;
    using namespace KODI::VIDEO::LIBPLACEBO;
    const auto decoded = DescribeDecodedImage(request.picture->sourceColorState.layout);
    const auto layout = decoded ? DescribeLibplaceboImportedResourceLayout(*decoded) : std::nullopt;
    if (!layout)
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};

    std::vector<LibplaceboImportedImageDescriptor> images;
    for (const auto& plane : layout->planes)
      images.push_back({plane.planeIndex, plane.width, plane.height});
    LibplaceboImportedResourceBundle imported{
        request.resource,
        request.expectedExecutionContext,
        Kind(),
        std::move(images),
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        *layout};
    for (std::size_t index = 0; index < imported.images.size(); ++index)
    {
      auto& plane = imported.planes.emplace_back();
      plane.descriptor = imported.images[index];
      plane.texture = reinterpret_cast<pl_tex>(0xA00 + index);
      plane.plane.texture = plane.texture;
      const auto& planeLayout = layout->planes[index];
      plane.plane.components = planeLayout.componentCount;
      for (uint8_t component = 0; component < planeLayout.componentCount; ++component)
        plane.plane.component_mapping[component] = planeLayout.componentMapping[component];
    }
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus Retire(
      KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceBundle& imported,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot&) override
  {
    imported.planes.clear();
    imported.images.clear();
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
  }
};

VulkanLibplaceboProducerBundleRequest VideoGraphAttachRequest()
{
  VulkanLibplaceboProducerBundleRequest request;
  request.backendApi = {AttachCreateLog, AttachDestroyLog, AttachImportVulkan,
                        AttachDestroyVulkan};
  request.targetApi = {TEST::ImageApi(), AttachWrapTarget, AttachDestroyTargetTexture,
                       AttachReleaseTarget, AttachHoldTarget};
  request.rendererApi = {AttachCreateRenderer, AttachDestroyRenderer, AttachRender, nullptr};
  request.completionProviderApi = {AttachFlush};
  request.executionApi = {AttachFlush, AttachCreateSemaphore, AttachDestroySemaphore};
  return request;
}

bool PublishVideoTarget(VulkanRuntimeVideoGraph& graph,
                        VulkanRuntimeFoundation& foundation,
                        const VideoPictureIdentity& source,
                        uint64_t workGeneration,
                        std::size_t slotIndex)
{
  auto& producer = graph.Producer();
  const auto context = graph.ExecutionContext();
  const KODI::VIDEO::LIBPLACEBO::RendererSlotHandle slot{slotIndex, workGeneration};
  const KODI::VIDEO::LIBPLACEBO::PresentationResourceLease resource =
      KODI::VIDEO::LIBPLACEBO::PresentationResourceLease::Primary(
          RenderFrameHandle{static_cast<int>(slotIndex), workGeneration});
  const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work{slot, resource, workGeneration, {}};
  const auto backend = producer.Backend().Snapshot();
  auto reservation = producer.TargetPool().Reserve(
      slot, source, {}, [&]() {
        auto target = producer.TargetRealizer().Create(backend, {context, 64, 36});
        return target.status == KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS
                   ? std::move(target.target)
                   : nullptr;
      });
  if (!reservation.IsAccepted() || !producer.TargetPool().Commit(reservation, work) ||
      !reservation.target)
    return false;

  auto& target = *reservation.target;
  const KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity content{
      target.Descriptor().identity, work, workGeneration};
  using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus;
  if (target.ReserveContent(content, source, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.CommitContent(content, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.RegisterWork(work, content, source, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.MarkContentSubmission(content, true, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.ReconcileWork({context, work,
                            KODI::VIDEO::LIBPLACEBO::RendererCompletionState::COMPLETE}) !=
          LibplaceboRenderTargetStatus::SUCCESS)
    return false;

  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical ||
      !physical->ReleaseToLibplacebo(context, target.Descriptor().identity.targetGeneration,
                                     physical->ImageGeneration()))
    return false;
  VkImageLayout layout{};
  if (!physical->HoldFromLibplacebo(context, target.Descriptor().identity.targetGeneration,
                                    physical->ImageGeneration(),
                                    reinterpret_cast<VkSemaphore>(0x777), workGeneration, layout))
    return false;
  physical->MarkCompletion();

  VulkanCompletionToken producerCompletion;
  if (foundation.Completion().IssueMarker(producerCompletion) !=
      VulkanCompletionIssueStatus::SUCCESS)
    return false;
  auto& nativeState = *TEST::g_nativeGraphState;
  nativeState.completedValue = std::max(nativeState.completedValue,
                                        nativeState.lastTimelineSignalValue);
  const KODI::VIDEO::GuiCompositionColorDomain color{
      KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  constexpr float maximumLinearComponent = 1.0F;
  const auto targetGeneration = target.Descriptor().identity.targetGeneration;
  const VulkanCompletedVideoTargetCandidate candidate{
      source,
      work,
      content,
      context,
      targetGeneration,
      physical->ImageGeneration(),
      producerCompletion,
      color,
      true,
      true,
      KODI::VIDEO::LinearSignalEnvelope::Proven(
          color, 0.0F, maximumLinearComponent, 203.0F,
          KODI::VIDEO::LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT,
          targetGeneration),
      {KODI::VIDEO::LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE, workGeneration,
       workGeneration}};
  return producer.Publication().Publish(
             producer.TargetPool(), target, candidate,
             VideoSourceLifetimeIdentity::FromPicture(source)) ==
         VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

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

std::optional<VulkanRuntimeBundle::OutputRealizationInput> MakeTestPqOutputInput(
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::PresentationTargetInstance& target,
    const VulkanNativeRuntimeApis& apis)
{
  const auto& policy = candidate.OutputPolicy();
  const auto intent = policy ? policy->MakeRealizationIntent() : std::nullopt;
  if (!intent || !target.IsStructurallyValid())
    return std::nullopt;

  VulkanRuntimeBundle::OutputRealizationInput output;
  output.intent = *intent;
  output.presentationGeneration = target.generation.value;
  output.presentationTargetIdentity = target.identity;
  output.outputPipelineApi = TEST::PipelineApi();
  output.outputImageApi = TEST::ImageApi();
  output.outputOffscreenApi = TEST::OffscreenApi();
  output.pqOutputApi = TEST::PqOutputApi();
  output.descriptorApi = TEST::DescriptorApi();
  output.presentationApi = apis.presentation;
  return output;
}

std::optional<KODI::VIDEO::PresentationTargetInstance> NominatePqPresentationTarget(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeRecipe& recipe,
    const VulkanNativeRuntimeSnapshot& snapshot)
{
  using namespace KODI::VIDEO;
  if (!recipe.outputEnvironment.range ||
      system.PublishGuiPresentationTarget(snapshot.surfaceIdentity,
                                          snapshot.drawableGeneration) !=
          PresentationTargetCoordinatorResult::ACCEPTED)
    return std::nullopt;
  return system.GetPresentationTargetAuthority().Snapshot().preparing;
}

bool PublishOutputEnvironment(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeRecipe& recipe)
{
  using namespace KODI::VIDEO;
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = recipe.outputEnvironment.range;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits =
      recipe.outputEnvironment.guiReferenceWhiteNits;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      recipe.outputEnvironment.guiReferenceWhiteProvenance;
  return system.GetVideoColorPolicyAuthority().Publish(std::move(snapshots)).HasValidGenerations();
}

bool EstablishActiveSdrPresentationTarget(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeSnapshot& snapshot)
{
  using namespace KODI::VIDEO;
  const auto nominated = system.PublishGuiPresentationTarget(snapshot.surfaceIdentity,
                                                            snapshot.drawableGeneration);
  if (nominated != PresentationTargetCoordinatorResult::ACCEPTED)
    return false;
  const auto state = system.GetPresentationTargetAuthority().Snapshot();
  if (!state.preparing || state.active ||
      state.preparing->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR)
    return false;
  const PresentationTargetActivationEvidence evidence{
      state.preparing->generation, state.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = system.GetPresentationTargetAuthority().PrepareActivation(evidence,
                                                                                std::nullopt);
  return ticket && system.GetPresentationTargetAuthority().CommitActivation(*ticket) ==
                       PresentationTargetCoordinatorResult::ACCEPTED;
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
      input.outputTransform.videoProvenance->renderTargetAdapterGeneration;
  input.realizationGeneration = bundle.SwapchainGeneration();
  return input;
}

VulkanNativeRuntimeBuilderResult BuildGuiOnlyPqRuntime(
    TEST::NativeGraphState& state,
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    VideoGraphAttachState* videoAttachState = nullptr)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  if (!system.RequestSystemNeutralOutputPolicy(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                OutputColorPrimaries::BT709))
    return {};
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  if (!PublishOutputEnvironment(system, recipe))
    return {};
  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  if (!EstablishActiveSdrPresentationTarget(system, snapshot) ||
      !system.RequestSystemNeutralOutputPolicy(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                               OutputColorPrimaries::BT2020))
    return {};
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  const auto pqTarget = NominatePqPresentationTarget(system, recipe, snapshot);
  if (!pqTarget)
    return {};
  if (videoAttachState)
  {
    g_videoGraphAttachState = videoAttachState;
    recipe.videoRequest = VideoGraphAttachRequest();
    recipe.videoOutputPreparationIntent.emplace();
    auto& intent = *recipe.videoOutputPreparationIntent;
    intent.sourceIdentity = {9, 41, 3};
    intent.intentGeneration = 7;
    intent.rendererLifecycleGeneration = 11;
    intent.rendererExecutionGeneration = 12;
    intent.rendererPolicyGeneration = 13;
    intent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
    intent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
    intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
    intent.outputPolicyGeneration = recipe.outputPolicy.generation;
    intent.presentationTargetGeneration = pqTarget->generation;
    intent.presentationTargetIdentity = pqTarget->identity;
    intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
    intent.outputImageDescription = MakePqDescriptionContract(pqTarget->identity.output.range);
    if (!intent.IsValid())
      return {};
  }
  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
  auto apis = TEST::NativeApis();
  apis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormats;
  auto resolver = [&system, &apis, &pqTarget, videoAttachState](
                      VulkanRuntimeBundle& candidate,
                      const VulkanNativeRuntimeSnapshot& fresh)
      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    if (videoAttachState)
      return MakeTestPqOutputInput(candidate, *pqTarget, apis);

    const WaylandNativeSurfaceSnapshot native{fresh.display, fresh.surface,
                                              fresh.surfaceIdentity, fresh.geometry,
                                              std::nullopt, 0};
    auto output = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
        system, candidate, native);
    if (!output)
      return std::nullopt;
    output->outputPipelineApi = TEST::PipelineApi();
    output->outputImageApi = TEST::ImageApi();
    output->outputOffscreenApi = TEST::OffscreenApi();
    output->pqOutputApi = TEST::PqOutputApi();
    output->descriptorApi = TEST::DescriptorApi();
    output->presentationApi = apis.presentation;
    return output;
  };
  return VulkanNativeRuntimeBuilder::CreateFromRecipe(recipe, snapshot, resolver, apis);
}

bool ProgressPqUntilPublished(VulkanRuntimeBundle& bundle)
{
  for (unsigned int i = 0; i < 16 && !bundle.PqOutputGraph()->Publication().HasCurrent(); ++i)
    bundle.ProgressNativeFrameWork();
  return bundle.PqOutputGraph()->Publication().HasCurrent();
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

struct CandidateDescriptionFacts
{
  uint32_t setImageDescriptionCalls{};
  uint32_t surfaceCommitCalls{};
  uint32_t restoreCalls{};
  uint32_t destroyCalls{};
};

class CCandidateDescriptionExecutor final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionOwnerExecutor
{
public:
  using Task = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTask;

  KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      Task task) override
  {
    if (!task.execute || !task.reconcile)
      return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
    m_tasks.emplace_back(std::move(task));
    return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  }

  void Drain()
  {
    while (!m_tasks.empty())
    {
      auto task = std::move(m_tasks.front());
      m_tasks.erase(m_tasks.begin());
      m_executing = true;
      try
      {
        task.execute();
      }
      catch (...)
      {
        task.reconcile();
      }
      m_executing = false;
    }
  }

  [[nodiscard]] bool IsExecuting() const noexcept { return m_executing; }
  void SetExecuting(bool executing) noexcept { m_executing = executing; }

private:
  std::vector<Task> m_tasks;
  bool m_executing{};
};

class CCandidateDescriptionResource final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource
{
public:
  CCandidateDescriptionResource(std::shared_ptr<CandidateDescriptionFacts> facts,
                                CCandidateDescriptionExecutor& executor)
    : m_facts(std::move(facts)), m_executor(executor)
  {
  }

  void ArmCallbacks() override {}
  bool AttachOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    return m_executor.IsExecuting();
  }
  bool RestoreOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    ++m_facts->restoreCalls;
    return m_executor.IsExecuting();
  }
  void DestroyOnOwnerThread() override
  {
    EXPECT_TRUE(m_executor.IsExecuting());
    ++m_facts->destroyCalls;
  }
  bool ReleaseAfterTerminalFailure() override { return false; }

private:
  std::shared_ptr<CandidateDescriptionFacts> m_facts;
  CCandidateDescriptionExecutor& m_executor;
};

class CCandidateDescriptionBackend final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationBackend
{
public:
  using Callback = KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationCallback;
  using Snapshot = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationSnapshot;

  explicit CCandidateDescriptionBackend(CCandidateDescriptionExecutor& executor)
    : m_executor(executor)
  {
  }

  std::shared_ptr<KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource> Create(
      const Snapshot&, const Callback& callback) override
  {
    callbacks.emplace_back(callback);
    facts.emplace_back(std::make_shared<CandidateDescriptionFacts>());
    return std::make_shared<CCandidateDescriptionResource>(facts.back(), m_executor);
  }

  CCandidateDescriptionExecutor& m_executor;
  std::vector<Callback> callbacks;
  std::vector<std::shared_ptr<CandidateDescriptionFacts>> facts;
};

struct CJoinedCandidateDescriptionHarness
{
  std::shared_ptr<CCandidateDescriptionExecutor> executor{
      std::make_shared<CCandidateDescriptionExecutor>()};
  CCandidateDescriptionBackend backend{*executor};
  KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory factory{backend,
                                                                                 executor};

  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> Prepare(
      KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity policy,
      KODI::VIDEO::OutputImageDescriptionContract parameters,
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable,
      const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionAuthoritySnapshot& authority)
  {
    const auto& publication = authority.publication;
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity identity{
        candidate, runtimeGeneration, policy, authority.colorManagerOwnerIdentity,
        publication.activeGlobalName, publication.activeBindingGeneration,
        publication.snapshot.generation, surface, drawable};
    auto owner = KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner::Prepare(
        identity, parameters, factory);
    if (!owner || backend.callbacks.empty())
      return {};
    executor->Drain();
    if (backend.callbacks.back().Ready() !=
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
      return {};
    executor->Drain();
    return owner;
  }
};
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
  EXPECT_EQ(result.bundle->GuiGraph()->Targets().SlotCount(), 2U);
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

TEST(VulkanNativeRuntimeBuilderTest, CandidateCapturesReferenceWhiteWithoutChangingWorkingDomain)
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

TEST(VulkanNativeRuntimeBuilderTest,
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

  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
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

TEST(VulkanNativeRuntimeBuilderTest,
     AttachVideoGraphPreservesPendingGuiCompositionTransaction)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());

  auto& bundle = *result.bundle;
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);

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
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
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
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  videoInput.videoFrame = VulkanRuntimeFrameInput::VideoFrame{
      source, {0, 0, 64, 36}, 7, bundle.Generation()};
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(executor->State(), VulkanCompositionFrameStatus::PENDING);

  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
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

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  auto* compositionExecutor = &bundle.CompositionGraph()->Executor();
  const auto compositionSubmissions = compositionExecutor->SubmissionCount();
  const auto compositionMarkers = compositionExecutor->MarkerAttachmentCount();

  // Finish composition, but leave its normal downstream output transaction pending.
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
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
  EXPECT_EQ(compositionExecutor->State(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->Executor().OutputLeaseHandle(), outputHandle);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_EQ(state.outputDrawCalls, outputDraws);
  EXPECT_EQ(compositionExecutor->SubmissionCount(), compositionSubmissions);
  EXPECT_EQ(compositionExecutor->MarkerAttachmentCount(), compositionMarkers);

  VulkanVideoRenderer pendingRenderer(*bundle.VideoGraph(),
                                     bundle.VideoGraph()->RuntimeValidityToken());
  EXPECT_EQ(pendingRenderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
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
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto videoInput = GuiOnlyFrameInput(bundle);
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  videoInput.videoExpected = true;
  videoInput.videoFrame = VulkanRuntimeFrameInput::VideoFrame{
      source, {0, 0, 64, 36}, 7, bundle.Generation()};
  EXPECT_EQ(coordinator->Advance(videoInput), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(compositionExecutor->State(), VulkanCompositionFrameStatus::PENDING);
  for (unsigned int i = 0; i < 8 && coordinator->State() ==
                                      VulkanRuntimeFrameCoordinatorStatus::PENDING;
       ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(coordinator->Reconcile());
  }
  EXPECT_EQ(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(bundle.OutputGraph()->Publication().Retire());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
     DeferredVideoAttachmentSurvivesCompositionCompleteOutputTargetBackpressure)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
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

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.CompositionGraph()->Executor().State(), VulkanCompositionFrameStatus::COMPLETE);
  ASSERT_TRUE(coordinator->HasRetainedComposition());
  ASSERT_FALSE(bundle.OutputGraph()->Targets().HasFreeTarget());

  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;
  const auto attachResult = bundle.AttachVideoGraph(VideoGraphAttachRequest());
  ASSERT_EQ(attachResult.disposition,
            VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION);
  ASSERT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);

  ASSERT_EQ(occupiedTargets.front().ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
  occupiedTargets.erase(occupiedTargets.begin());
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);
  ASSERT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::PENDING);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.VideoGraph()->AttachmentState(), VulkanVideoGraphAttachmentState::ACTIVE);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest, RuntimeQuiesceCancelsPendingVideoAttachmentExactlyOnce)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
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
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(bundle.ProgressQuiesce());
  }
  EXPECT_EQ(video->AttachmentState(), VulkanVideoGraphAttachmentState::CANCELLED);
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_FALSE(coordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
  EXPECT_EQ(attachState.imports, 1U);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
     PendingVideoAttachmentIsCancelledWhenRuntimeGenerationChanges)
{
  TEST::NativeGraphState state;
  auto result = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(result.Succeeded());
  ASSERT_TRUE(result.bundle->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(result.bundle->Activate());
  auto& bundle = *result.bundle;
  auto* coordinator = bundle.FrameCoordinator();

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(coordinator->Advance(GuiOnlyFrameInput(bundle)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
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

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(coordinator->HasPendingVideoGraphAttachment());
  EXPECT_EQ(video->AttachmentState(), VulkanVideoGraphAttachmentState::CANCELLED);
  EXPECT_FALSE(video->RuntimeValidityToken()->load(std::memory_order_acquire));
  EXPECT_NE(coordinator->State(), VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED);
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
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
  auto [videoGraphStatus, videoGraph] =
      VulkanRuntimeVideoGraph::Create({*bundle.Foundation(), VideoGraphAttachRequest()});
  ASSERT_EQ(videoGraphStatus, VulkanRuntimeVideoGraphStatus::SUCCESS);
  ASSERT_NE(videoGraph, nullptr);
  ASSERT_EQ(attachState.imports, 1U);
  VulkanRuntimeFrameCoordinator coordinator(*bundle.GuiGraph(), *bundle.CompositionGraph(),
                                             *bundle.OutputGraph());
  ASSERT_TRUE(coordinator.AttachVideoGraph(*videoGraph, bundle.Generation()));

  const VideoPictureIdentity sourceN{1, 101, 1};
  const VideoPictureIdentity sourceNext{1, 102, 1};
  ASSERT_TRUE(PublishVideoTarget(*videoGraph, *bundle.Foundation(), sourceN, 1, 0));

  auto runVideoGuiTransaction = [&](const VideoPictureIdentity& source,
                                    uint64_t expectedDrawCount,
                                    VulkanOutputTargetHandle& outputHandle,
                                    VulkanCompositionTargetIdentity& compositionIdentity,
                                    uint64_t& compositionCompletionValue)
  {
    ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
    ASSERT_TRUE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());

    auto input = GuiOnlyFrameInput(bundle);
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    input.videoExpected = true;
    input.videoFrame = VulkanRuntimeFrameInput::VideoFrame{
        source, {0, 0, 64, 36}, 7, bundle.Generation()};
    ASSERT_EQ(coordinator.Advance(input),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_FALSE(bundle.GuiGraph()->Frame().HasUnconsumedCompletedLease());
    EXPECT_EQ(coordinator.LastAcceptedCompositionMode(),
              VulkanCompositionMode::VIDEO_GUI);
    EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), expectedDrawCount);
    compositionCompletionValue =
        bundle.CompositionGraph()->Executor().PendingCompletionValue();
    ASSERT_NE(compositionCompletionValue, 0U);

    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(coordinator.Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    EXPECT_EQ(state.outputDrawCalls, expectedDrawCount);
    EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
    ASSERT_TRUE(bundle.OutputGraph()->Executor().HasOutputLease());
    const auto outputState = bundle.OutputGraph()->Executor().State();
    EXPECT_EQ(outputState, VulkanSdrOutputExecutorStatus::PENDING);

    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    EXPECT_EQ(coordinator.Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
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
  };

  VulkanOutputTargetHandle firstOutputHandle;
  VulkanCompositionTargetIdentity firstCompositionIdentity;
  uint64_t firstCompositionCompletionValue{};
  runVideoGuiTransaction(sourceN, 1, firstOutputHandle, firstCompositionIdentity,
                         firstCompositionCompletionValue);
  ASSERT_TRUE(firstOutputHandle.IsValid());

  ASSERT_TRUE(PublishVideoTarget(*videoGraph, *bundle.Foundation(), sourceNext, 2, 1));
  auto nextInput = GuiOnlyFrameInput(bundle);
  nextInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  nextInput.videoExpected = true;
  nextInput.videoFrame = VulkanRuntimeFrameInput::VideoFrame{
      sourceNext, {0, 0, 64, 36}, 7, bundle.Generation()};
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(nextInput));
  VulkanOutputTargetHandle secondOutputHandle;
  VulkanCompositionTargetIdentity secondCompositionIdentity;
  uint64_t secondCompositionCompletionValue{};
  runVideoGuiTransaction(sourceNext, 2, secondOutputHandle, secondCompositionIdentity,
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
  EXPECT_EQ(state.outputDrawCalls, 2U);
  EXPECT_EQ(coordinator.State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  auto geometryOnlyInput = GuiOnlyFrameInput(bundle);
  geometryOnlyInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  geometryOnlyInput.videoExpected = true;
  geometryOnlyInput.videoFrame =
      VulkanRuntimeFrameInput::VideoFrame{sourceNext, {0, 0, 64, 36}, 7, bundle.Generation()};
  EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  const auto acceptedRuntimeGeneration = geometryOnlyInput.videoFrame->runtimeGeneration;
  geometryOnlyInput.videoFrame->placement.source = {4.0F, 0.0F, 60.0F, 36.0F};
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  EXPECT_EQ(geometryOnlyInput.videoFrame->runtimeGeneration, acceptedRuntimeGeneration);
  geometryOnlyInput.videoFrame->placement.source = {0.0F, 0.0F, 64.0F, 36.0F};
  geometryOnlyInput.videoFrame->placement.destination.x = 3.0F;
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  ASSERT_TRUE(videoGraph->Producer().Publication().Current());
  const auto publishedVideoSource = videoGraph->Producer().Publication().Current()->source;
  EXPECT_EQ(publishedVideoSource.epoch, sourceNext.epoch);
  EXPECT_EQ(publishedVideoSource.sequence, sourceNext.sequence);
  EXPECT_EQ(publishedVideoSource.timelineGeneration, sourceNext.timelineGeneration);

  videoGraph.reset();
  g_videoGraphAttachState = nullptr;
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

TEST(VulkanNativeRuntimeBuilderTest,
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

  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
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
  EXPECT_EQ(result.bundle->OutputTransform().inputTarget,
            result.bundle->PqOutputContract()->input.target);
  EXPECT_EQ(result.bundle->OutputTransform().inputExecutionContext,
            result.bundle->PqOutputContract()->input.executionContext);
  EXPECT_EQ(result.bundle->OutputTransform().inputExtent.width,
            result.bundle->PqOutputContract()->input.extent.width);
  EXPECT_EQ(result.bundle->OutputTransform().inputExtent.height,
            result.bundle->PqOutputContract()->input.extent.height);
  EXPECT_EQ(result.bundle->OutputTransform().inputFormat,
            result.bundle->PqOutputContract()->input.format);
  EXPECT_EQ(result.bundle->OutputTransform().inputLayout,
            result.bundle->PqOutputContract()->input.producedLayout);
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

TEST(VulkanNativeRuntimeBuilderTest,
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

TEST(VulkanNativeRuntimeBuilderTest,
     ActivatedPqRuntimePublishesTwoFramesAndRetainsEachSourceThroughCopyCompletion)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  TEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.State(), VulkanRuntimeState::PREPARING);
  ASSERT_NE(bundle.PqOutputGraph(), nullptr);
  ASSERT_NE(bundle.PqPresentationGraph(), nullptr);
  EXPECT_EQ(bundle.OutputGraph(), nullptr);
  EXPECT_EQ(bundle.PresentationGraph(), nullptr);
  ASSERT_EQ(bundle.PqOutputGraph()->CandidateIdentity(), bundle.OwnerInstanceIdentity());
  ASSERT_EQ(bundle.PqOutputGraph()->RuntimeGeneration(), bundle.Generation());
  EXPECT_EQ(bundle.PqOutputGraph()->Format(), VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_FALSE(bundle.PqPresentationGraph()->UsesSdrRoute());

  // A fully prepared but staged candidate may not progress or consume a presentation target.
  bundle.ProgressNativeFrameWork();
  EXPECT_EQ(bundle.PresentCompletedNativeFrame().presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
  EXPECT_EQ(state.pqOutputDrawCalls, 0U);
  EXPECT_EQ(state.outputDrawCalls, 0U);
  EXPECT_EQ(state.acquisitions, 0U);
  EXPECT_EQ(state.copyImageCalls, 0U);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(state.swapchainCreates, 0U);

  // This is a fake Vulkan target created by the fixture APIs; it does not commit or mutate a
  // live Wayland surface. The test adapter only models publication of this prepared candidate.
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));
  ASSERT_TRUE(bundle.IsActive());

  const auto renderPqFrame = [&]() {
    if (!SubmitEmptyGuiFrame(bundle))
      return false;
    return ProgressPqUntilPublished(bundle);
  };

  ASSERT_TRUE(renderPqFrame());
  ASSERT_EQ(state.pqOutputDrawCalls, 1U);
  ASSERT_EQ(state.outputDrawCalls, 0U);
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::COMPLETE);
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
  EXPECT_EQ(waitingForAcquire.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE);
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

  // A second GUI frame can be submitted, but the single packed-10 target is not reusable until
  // the first copy's exact timeline completion. No duplicate output or presentation is issued.
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  const auto secondGuiSignal = state.lastTimelineSignalValue;
  ASSERT_GT(secondGuiSignal, firstCopyToken.timelineValue);
  bundle.ProgressNativeFrameWork();
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot),
            VulkanOutputTargetState::PENDING);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
  EXPECT_EQ(state.copyImageCalls, 1U);
  EXPECT_EQ(state.acquisitions, 2U);
  EXPECT_EQ(state.presents, 1U);

  // The timeline value is cumulative: observing the later GUI submission also proves the exact
  // preceding copy token complete. The bundle releases P1 and accepts the already-submitted P2.
  state.completedValue = secondGuiSignal;
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(firstOutputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_TRUE(bundle.PqOutputGraph()->CanAcceptComposition());

  state.autoComplete = true;
  state.completedValue = state.lastTimelineSignalValue;
  for (unsigned int i = 0; i < 16 && !bundle.PqOutputGraph()->Publication().HasCurrent(); ++i)
    bundle.ProgressNativeFrameWork();
  ASSERT_TRUE(bundle.PqOutputGraph()->Publication().HasCurrent());
  ASSERT_EQ(state.pqOutputDrawCalls, 2U);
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
  EXPECT_EQ(state.copyImageCalls, 2U);
  EXPECT_EQ(state.acquisitions, 3U);
  EXPECT_EQ(state.presents, 2U);
  const auto* secondPendingCopy = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
  ASSERT_NE(secondPendingCopy, nullptr);
  const auto secondCopyToken = *secondPendingCopy;
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCING);
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_FALSE(bundle.PqOutputGraph()->Targets().HasFreeTarget());
  EXPECT_FALSE(bundle.BeginRetire());
  EXPECT_LT(state.completedValue, secondCopyToken.timelineValue);

  state.completedValue = secondCopyToken.timelineValue;
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_FALSE(bundle.PqPresentationGraph()->HasOutstandingOwnership());
  EXPECT_EQ(bundle.PqOutputGraph()->Targets().State(secondOutputHandle.slot),
            VulkanOutputTargetState::FREE);
  EXPECT_FALSE(bundle.PqOutputGraph()->HasOutstandingOwnership());
  EXPECT_TRUE(bundle.Foundation()->Commands().IsQuiescent());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_EQ(state.pqOutputDrawCalls, 2U);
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

TEST(VulkanNativeRuntimeBuilderTest,
     Hdr10VideoGuiEnvelopeReachesPreparedPqPresentationBoundary)
{
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner;
  using KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory;
  using KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity;

  TEST::NativeGraphState state;
  VideoGraphAttachState videoAttachState;
  CWinSystemWaylandVulkan system;
  auto result = BuildGuiOnlyPqRuntime(state, system, &videoAttachState);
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
  EXPECT_FALSE(rendererCapabilities.pqToneMapping);
  EXPECT_FALSE(rendererCapabilities.peakDetection);

  ASSERT_TRUE(bundle.OutputEnvironment());
  KODI::VIDEO::DisplayColorCapabilities displayCapabilities;
  displayCapabilities.generation = bundle.OutputEnvironment()->displayGeneration;
  displayCapabilities.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  displayCapabilities.hdrEnabled = true;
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
  CTestVulkanNativeTransportAccess::ConfigurePresentationPool(renderManager,
                                                               renderInfo.max_buffer_size);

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
  EXPECT_FALSE(bundle.VideoGraph()->Producer().Publication().Current());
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
      << " graphTargetMode=" << static_cast<int>(bundle.VideoGraph()->Producer().ColorMode())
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
      << bundle.VideoGraph()->Producer().HasActiveTransaction();
  EXPECT_EQ(videoAttachState.renderCalls, 1U);
  EXPECT_EQ(videoAttachState.rgbContainmentCalls, 1U);
  EXPECT_EQ(videoAttachState.outputContainmentCalls, 1U);
  EXPECT_FALSE(bundle.PqPresentationGraph()->CanPresent());
  EXPECT_TRUE(bundle.VideoGraph()->Producer().HasActiveTransaction());
  EXPECT_FALSE(bundle.VideoGraph()->Producer().Publication().Current());

  const auto currentExecutionGeneration =
      CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager);
  ASSERT_NE(currentExecutionGeneration, 0U);
  ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput,
                                             &*outputImageDescription),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
  auto staleRendererRequest = colorRequest;
  ++staleRendererRequest.rendererExecutionGeneration;
  EXPECT_EQ(renderer.AdmitQualifiedExecution(staleRendererRequest).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_TRUE(renderer.AdmitQualifiedExecution(colorRequest).IsAccepted());

  auto unsupportedOutput = colorPolicy.desiredOutput;
  unsupportedOutput.encoding = KODI::VIDEO::OutputEncoding::HLG_BT2020;
  unsupportedOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_HLG;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(unsupportedOutput));
  EXPECT_EQ(renderer.SubmitColorOutputSignal(unsupportedOutput),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(colorRequest).IsAccepted());
  EXPECT_EQ(renderer.SubmitColorOutputSignal({}),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED);
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(colorRequest).IsAccepted());
  EXPECT_EQ(videoAttachState.renderCalls, 1U);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_TRUE(bundle.VideoGraph()->HasPendingSubmission());
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(bundle.VideoGraph()->HasPendingSubmission());
  EXPECT_FALSE(bundle.VideoGraph()->Producer().HasActiveTransaction());
  EXPECT_EQ(videoAttachState.renderCalls, 1U);
  EXPECT_EQ(videoAttachState.rgbContainmentCalls, 1U);
  EXPECT_EQ(videoAttachState.outputContainmentCalls, 1U);
  ASSERT_TRUE(bundle.VideoGraph()->Producer().Publication().Current());

  const auto& producerPublication = bundle.VideoGraph()->Producer().Publication().Current();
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

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto input = GuiOnlyFrameInput(bundle);
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.videoExpected = true;
  input.videoFrame = VulkanRuntimeFrameInput::VideoFrame{
      source, {0, 0, 64, 36}, 7, bundle.Generation()};
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_TRUE(bundle.OutputEnvironment());
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::VIDEO_GUI);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(bundle.FrameCoordinator()->State(),
            VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE);
  EXPECT_EQ(state.pqOutputDrawCalls, 0U);

  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(state.pqOutputDrawCalls, 1U);
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::PENDING);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  bundle.ProgressNativeFrameWork();
  ASSERT_EQ(bundle.PqOutputGraph()->Executor().State(), VulkanPqOutputExecutorStatus::COMPLETE);
  const auto* const pqOutput = bundle.PqOutputGraph()->Publication().Current()
                                   ? &*bundle.PqOutputGraph()->Publication().Current()
                                   : nullptr;
  ASSERT_NE(pqOutput, nullptr);
  ASSERT_TRUE(pqOutput->IsValid());
  EXPECT_EQ(pqOutput->transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(pqOutput->primaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(pqOutput->view.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_TRUE(bundle.PqPresentationGraph()->CanPresent());
  ASSERT_NE(bundle.PqPresentationGraph()->ReadyOutput(), nullptr);

  const auto presentation = bundle.PresentCompletedNativeFrame();
  EXPECT_EQ(presentation.presentation,
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(state.copyImageCalls, 1U);
  EXPECT_TRUE(bundle.PqPresentationGraph()->IsPending());

  const auto* pendingCopy = bundle.PqPresentationGraph()->PendingCopyCompletionToken();
  ASSERT_NE(pendingCopy, nullptr);
  state.completedValue = pendingCopy->timelineValue;
  bundle.ProgressNativeFrameWork();
  EXPECT_FALSE(bundle.PqPresentationGraph()->IsPending());
  EXPECT_FALSE(bundle.PqOutputGraph()->HasOutstandingOwnership());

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
  executionAuthority->ClearCandidate({});
  bundleOwner.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
     WaylandHostStagesEnvironmentOnlySdrVideoSuccessorBesideActiveRuntime)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::NativeGraphState state;
  VideoGraphAttachState attachState;
  g_videoGraphAttachState = &attachState;

  auto build = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(build.Succeeded());

  auto activeOwner =
      std::shared_ptr<VulkanRuntimeBundle>{std::move(build.bundle)};
  ASSERT_NE(activeOwner, nullptr);

  auto& active = *activeOwner;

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

  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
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
  auto noVideoSnapshot = TEST::GuiOnlySnapshot(noVideoRequest, 1);

  EXPECT_TRUE(
      WaylandVulkanOutputRealizationTestAccess::
          CanPrepareSuccessorWhileActive(
              system, active, noVideoRequest, noVideoSnapshot));

  ASSERT_TRUE(active.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(active, state));
  ASSERT_TRUE(active.DetachVideoGraph());
  ASSERT_TRUE(active.BeginRetire());
  ASSERT_TRUE(active.FinishRetire());

  activeOwner.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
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
  // shadow the active SDR predecessor.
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

TEST(VulkanNativeRuntimeBuilderTest,
     ActiveSdrExecutionPresentsAndReleasesTwoConsecutiveFrames)
{
  TEST::NativeGraphState state;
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
  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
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
  VulkanVideoRenderer renderer(*bundle.VideoGraph(),
                               bundle.VideoGraph()->RuntimeValidityToken(), executionAuthority);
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
                                                               renderInfo.max_buffer_size);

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

  auto submitAndPresent = [&](const VideoPictureIdentity& source,
                              const VideoPicture& picture,
                              uint32_t expectedPresentCount,
                              RenderFrameHandle& presentedHandle) {
    ASSERT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::UNKNOWN);
    const auto reservation = renderManager.ReservePresentation(source);
    ASSERT_TRUE(reservation);
    presentedHandle = reservation->handle;

    ASSERT_EQ(renderer.SubmitColorOutputSignal(colorPolicy.desiredOutput),
              KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED);
    volatile std::atomic_bool stop{false};
    const auto submission = renderManager.AddVideoPicture(
        picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *reservation, colorPolicy);
    ASSERT_EQ(submission.result, CRenderManager::PictureSubmissionResult::ACCEPTED);
    EXPECT_TRUE(bundle.VideoGraph()->Producer().HasActiveTransaction());
    EXPECT_EQ(attachState.renderCalls, expectedPresentCount + 1);

    const VulkanRuntimeFrameInput::VideoFrame videoFrame{
        source, {0, 0, 64, 36},
        CTestVulkanNativeTransportAccess::RendererExecutionGeneration(renderManager),
        bundle.Generation()};
    ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));
    ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));

    VulkanRuntimeBundle::VulkanNativeFrameProgressResult presentation;
    for (unsigned int attempt = 0; attempt < 32 && state.presents == expectedPresentCount;
         ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      bundle.ProgressNativeFrameWork();
      presentation = bundle.PresentCompletedNativeFrame();
    }
    if (state.presents != expectedPresentCount + 1)
    {
      ADD_FAILURE() << "native presentation did not submit: coordinator="
                    << static_cast<int>(bundle.FrameCoordinator()->State())
                    << " videoPending=" << bundle.VideoGraph()->HasPendingSubmission()
                    << " producerActive="
                    << bundle.VideoGraph()->Producer().HasActiveTransaction()
                    << " producerPublication="
                    << bundle.VideoGraph()->Producer().Publication().Current().has_value()
                    << " composition="
                    << static_cast<int>(bundle.CompositionGraph()->Executor().State())
                    << " output=" << static_cast<int>(bundle.OutputGraph()->Executor().State())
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
    EXPECT_FALSE(bundle.VideoGraph()->HasPendingSubmission());
    ASSERT_TRUE(bundle.VideoGraph()->Producer().Publication().FindExact(source));
    EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
    EXPECT_TRUE(bundle.PresentationGraph()->Coordinator().IsPending());

    for (unsigned int attempt = 0;
         attempt < 16 && bundle.PresentationGraph()->Coordinator().IsPending(); ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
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
  EXPECT_EQ(attachState.renderCalls, 2U);

  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_TRUE(DrainBundle(bundle, state));
  EXPECT_FALSE(bundle.PresentationGraph()->Coordinator().IsPending());
  EXPECT_FALSE(bundle.OutputGraph()->Publication().Current());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);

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

TEST(VulkanNativeRuntimeBuilderTest, PqCompositionCompleteAtQuiesceDrainsWithoutRestart)
{
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  TEST::NativeGraphState state;
  auto result = BuildGuiOnlyPqRuntime(state, system);
  ASSERT_TRUE(result.Succeeded());
  auto& bundle = *result.bundle;
  ASSERT_EQ(bundle.WaylandTarget()->CommitPresentation(1),
            VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(TEST::VulkanRuntimeBundleTestAccess::SimulateActiveWithInjectedPqTarget(bundle));

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto input = GuiOnlyFrameInput(bundle);
  input.outputTransform = bundle.OutputTransform();
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_TRUE(bundle.OutputEnvironment());
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  ASSERT_EQ(bundle.FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE);
  ASSERT_TRUE(bundle.FrameCoordinator()->HasRetainedComposition());
  EXPECT_EQ(state.pqOutputDrawCalls, 0U);

  ASSERT_TRUE(bundle.BeginQuiesce());
  ASSERT_TRUE(DrainBundle(bundle, state));
  EXPECT_FALSE(bundle.FrameCoordinator()->HasRetainedComposition());
  EXPECT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(state.pqOutputDrawCalls, 1U);
  EXPECT_EQ(state.copyImageCalls, 1U);
  EXPECT_EQ(state.acquisitions, 1U);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
  EXPECT_TRUE(bundle.Foundation()->Commands().IsQuiescent());
}

TEST(VulkanNativeRuntimeBuilderTest,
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

  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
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
  // Exercise the actual production post-commit callback: it commits PTA ACTIVE first, then
  // resolves that exact committed runtime and adopts the no-video baseline into the service.
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallCommittedRuntime(
      system, std::move(runtime2.bundle)));
  auto* runtime2Bundle = system.RuntimeBundle();
  ASSERT_NE(runtime2Bundle, nullptr);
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
  const auto& startupCoordinator = transitionService.Observer().Coordinator();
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
  const auto startupBindings = transitionService.Observer().OwnerBindingsFor(startupOwner);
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

  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity, startupOwner);
  EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());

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
  const auto preparation2 = runtime2Bundle->CompositionGraph()->ObserveTargetPreparation();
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
  TEST::g_nativeGraphState = &state;
  TEST::g_state = &state.draw;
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
  ASSERT_EQ(pqAdmission.classification, VideoOutputShadowClassification::NEW_AUTHORIZATION);
  ASSERT_TRUE(pqAdmission.correlation);
  const auto& pqPending = transitionService.Observer().Coordinator().GetPending();
  ASSERT_TRUE(pqPending);
  EXPECT_EQ(pqPending->state, PendingOutputState::READY);
  ASSERT_TRUE(pqPending->authorization.targetUse);
  EXPECT_EQ(pqPending->authorization.targetUse->targetGeneration,
            pqScope.presentationGeneration);
  EXPECT_EQ(pqPending->authorization.targetUse->targetIdentity, *pqIdentity);
  EXPECT_EQ(pqPending->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity, startupOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->targetUse->targetIdentity,
            identity2);
  const auto finalPresentation = presentationAuthority.Snapshot();
  ASSERT_TRUE(finalPresentation.active);
  ASSERT_TRUE(finalPresentation.preparing);
  EXPECT_EQ(finalPresentation.active->identity, identity2);
  EXPECT_EQ(finalPresentation.preparing->identity, *pqIdentity);
}

TEST(VulkanNativeRuntimeBuilderTest,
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

void RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(int shutdownRace)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  VTEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::SDR,
                                                       OutputColorPrimaries::BT709));
  auto recipe = VTEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);

  DisplayCapabilityQuery displayQuery{DisplayCapabilityQueryStatus::AVAILABLE};
  displayQuery.capabilities.SetHDR10();
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system,
                                                                                displayQuery);
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery = displayQuery;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  const auto colorPublication =
      system.GetVideoColorPolicyAuthority().Publish(std::move(snapshots));
  ASSERT_TRUE(colorPublication.HasValidGenerations());
  recipe.outputEnvironment = colorPublication.outputEnvironment;

  const auto nativeSnapshot = VTEST::GuiOnlySnapshot(recipe, 1);
  auto nativeApis = VTEST::NativeApis();
  nativeApis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormats;
  WaylandColorCapabilityPublication descriptionCapability;
  descriptionCapability.snapshot.status = WaylandColorCapabilityStatus::AVAILABLE;
  descriptionCapability.snapshot.supportsParametricImageDescription = true;
  descriptionCapability.snapshot.supportsPqTransfer = true;
  descriptionCapability.snapshot.supportsBt2020Primaries = true;
  descriptionCapability.snapshot.supportsPerceptualRenderingIntent = true;
  descriptionCapability.snapshot.generation = 84;
  descriptionCapability.activeGlobalName = 81;
  descriptionCapability.activeBindingGeneration = 82;
  WaylandCandidateImageDescriptionAuthoritySnapshot descriptionAuthority{
      descriptionCapability, 83};
  auto descriptionHarness = std::make_shared<CJoinedCandidateDescriptionHarness>();
  WaylandVulkanOutputRealizationTestAccess::ConfigureJoinedOutputRequestTest(
      system, nativeSnapshot, nativeApis,
      [descriptionHarness, descriptionAuthority](OutputOwnerInstanceIdentity candidate,
                          uint64_t runtimeGeneration,
                          OutputPolicyGenerationIdentity policy,
                          OutputImageDescriptionContract parameters,
                          PresentationSurfaceIdentity surface,
                          PresentationDrawableGeneration drawable) {
        return descriptionHarness->Prepare(candidate, runtimeGeneration, policy,
                                           std::move(parameters), surface, drawable,
                                           descriptionAuthority);
      },
      [](VulkanRuntimeBundle::OutputRealizationInput& output) {
        output.outputPipelineApi = VTEST::PipelineApi();
        output.outputImageApi = VTEST::ImageApi();
        output.outputOffscreenApi = VTEST::OffscreenApi();
        output.pqOutputApi = VTEST::PqOutputApi();
        output.descriptorApi = VTEST::DescriptorApi();
        output.presentationApi = VTEST::NativeApis().presentation;
      });
  WaylandVulkanOutputRealizationTestAccess::SetCandidateImageDescriptionAuthorityForTesting(
      system, descriptionAuthority);

  // Install the real committed SDR startup runtime and let the production post-commit callback
  // establish both ACTIVE authorities before the application output request is sent.
  ASSERT_EQ(system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity,
                                                nativeSnapshot.drawableGeneration),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto startup = VTEST::BuildGuiOnlyRuntime(state, 1, recipe);
  ASSERT_TRUE(startup.Succeeded())
      << "startup builder status=" << static_cast<int>(startup.status);
  ASSERT_EQ(startup.bundle->OutputPresentationTargetIdentity(),
            system.GetPresentationTargetAuthority().Snapshot().preparing->identity);
  const auto hostTicket = system.PrepareHostActivation(*startup.bundle);
  ASSERT_TRUE(hostTicket);
  ASSERT_TRUE(startup.bundle->CommitPresentation(nullptr).Succeeded());
  system.CommitHostActivation(*hostTicket);
  ASSERT_TRUE(startup.bundle->IsActive());
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallCommittedRuntime(
      system, std::move(startup.bundle)));
  auto* const activeRuntime = system.RuntimeBundle();
  ASSERT_NE(activeRuntime, nullptr);
  system.OutputActivationCommitted(nullptr, *activeRuntime, {}, *hostTicket);

  const auto startupPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(startupPta.active);
  ASSERT_FALSE(startupPta.preparing);
  EXPECT_EQ(activeRuntime->OutputPresentationTargetIdentity(), startupPta.active->identity);
  auto& transitionService = system.GetVideoOutputTransitionService();
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->targetUse->targetIdentity,
            startupPta.active->identity);
  const auto startupCoordinatorOwner =
      transitionService.Observer().Coordinator().GetActive()->ownerIdentity;

  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SetRuntimeRecipe(system, recipe));
  CApplicationPresentationPolicy applicationPolicy;
  const auto update = applicationPolicy.SetGuiOutputMode(
      GuiOutputMode::HDR, system.SupportsHDRGuiOutput());
  ASSERT_TRUE(update.changed);
  ASSERT_TRUE(update.request.IsValid());
  EXPECT_EQ(update.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(update.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  system.OnRuntimeOutputRequestChanged(update.request);

  ASSERT_TRUE(system.BeginRender());
  const auto staged = WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(
      system);
  ASSERT_TRUE(staged);
  const auto* const candidate =
      WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
  ASSERT_NE(candidate, nullptr);
  const auto description = candidate->CandidateImageDescription()
                               ? candidate->CandidateImageDescription()->GetSnapshot()
                               : WaylandCandidateImageDescriptionSnapshot{};
  const auto earlyGuiPreparation = candidate->CompositionGraph()
                                       ? candidate->CompositionGraph()->ObserveTargetPreparation()
                                       : std::nullopt;
  ASSERT_TRUE(staged->sigtQualification)
      << "request=" << staged->request.IsValid() << "/"
      << static_cast<int>(staged->request.domain) << "/"
      << static_cast<int>(staged->request.participants)
      << " runtime=" << candidate->OwnerInstanceIdentity().value << "/"
      << candidate->Generation() << " policy=" << candidate->OutputPolicy().has_value()
      << " env=" << static_cast<bool>(candidate->OutputEnvironment())
      << " pqContract=" << static_cast<bool>(candidate->PqOutputContract())
      << " wayland=" << (candidate->WaylandTarget() != nullptr)
      << " preparedPq=" << (candidate->WaylandTarget() &&
                              candidate->WaylandTarget()->PreparedPqPresentationRepresentation())
      << " realization=" << (candidate->WaylandTarget()
                                  ? static_cast<int>(candidate->WaylandTarget()->Realization().surfaceEncoding)
                                  : -1)
      << " targetIdentity=" << candidate->OutputPresentationTargetIdentity().IsValid()
      << " targetGeneration=" << candidate->OutputPresentationTargetGeneration()
      << " descriptionState=" << static_cast<int>(description.state)
      << " descriptionResource=" << description.preparedResourceGeneration
      << " guiPreparation=" << static_cast<bool>(earlyGuiPreparation)
      << " guiMode=" << (earlyGuiPreparation ? static_cast<int>(earlyGuiPreparation->mode) : -1);
  EXPECT_EQ(staged->request, update.request);
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::ARMED);
  ASSERT_TRUE(staged->presentationCorrelation);
  ASSERT_TRUE(staged->candidateScope);
  EXPECT_TRUE(staged->sigtQualification->surfaceQualified);
  EXPECT_TRUE(staged->sigtQualification->imageDescriptionQualified);
  EXPECT_TRUE(staged->sigtQualification->guiQualified);
  EXPECT_EQ(staged->sigtQualification->videoRenderTarget,
            VulkanRuntimeStagedOutputRequestObservation::SigtQualification::
                VideoRenderTargetRequirement::NOT_REQUIRED);

  ASSERT_NE(candidate->WaylandTarget(), nullptr);
  ASSERT_FALSE(candidate->WaylandTarget()->Target().IsReady());
  ASSERT_NE(candidate->WaylandTarget()->SurfaceOwner(), nullptr);
  ASSERT_TRUE(candidate->CandidateImageDescription());
  EXPECT_EQ(candidate->CandidateImageDescription()->GetSnapshot().state,
            WaylandCandidateImageDescriptionState::READY);
  ASSERT_NE(candidate->CompositionGraph(), nullptr);
  const auto guiPreparation = candidate->CompositionGraph()->ObserveTargetPreparation();
  ASSERT_TRUE(guiPreparation);
  EXPECT_EQ(guiPreparation->mode, VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);

  const auto heldPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(heldPta.active);
  ASSERT_TRUE(heldPta.preparing);
  EXPECT_EQ(heldPta.active->identity, startupPta.active->identity);
  EXPECT_EQ(heldPta.preparing->identity, staged->sigtQualification->presentationIdentity);
  EXPECT_EQ(heldPta.preparing->generation,
            staged->sigtQualification->presentationGeneration);
  EXPECT_EQ(candidate->OutputPresentationTargetIdentity(), heldPta.preparing->identity);
  EXPECT_EQ(candidate->OutputPresentationTargetGeneration(),
            heldPta.preparing->generation.value);
  EXPECT_EQ(staged->request.generation, staged->sigtQualification->requestGeneration);

  const auto* const pending = transitionService.Observer().Coordinator().GetPending()
                                  ? &*transitionService.Observer().Coordinator().GetPending()
                                  : nullptr;
  ASSERT_NE(pending, nullptr)
      << "real application request reached staged S/I/G but production candidate admission did "
         "not create the coordinator PENDING transaction";
  EXPECT_EQ(pending->state, PendingOutputState::READY);
  ASSERT_TRUE(pending->authorization.targetUse);
  EXPECT_EQ(pending->authorization.targetUse->targetGeneration,
            heldPta.preparing->generation);
  EXPECT_EQ(pending->authorization.targetUse->targetIdentity,
            heldPta.preparing->identity);
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->targetUse->targetIdentity,
            startupPta.active->identity);
  EXPECT_EQ(pending->preparedResources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  const auto& admittedCommand = transitionService.Observer().CurrentCommand();
  ASSERT_TRUE(admittedCommand);
  ASSERT_TRUE(admittedCommand->runtimeOutputCandidateScope);
  const auto& admittedScope = *admittedCommand->runtimeOutputCandidateScope;
  ASSERT_NE(candidate->WaylandTarget()->SurfaceOwner(), nullptr);
  EXPECT_EQ(admittedScope.request, update.request);
  EXPECT_EQ(admittedScope.presentationGeneration, heldPta.preparing->generation);
  EXPECT_EQ(admittedScope.presentationIdentity, heldPta.preparing->identity);
  EXPECT_EQ(admittedScope.runtimeCandidateOwner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(admittedScope.runtimeGeneration, candidate->Generation());
  EXPECT_EQ(admittedScope.surfaceResourceGeneration,
            candidate->WaylandTarget()->SurfaceOwner()->SurfaceGeneration());
  EXPECT_EQ(admittedScope.imageDescriptionResourceGeneration,
            staged->sigtQualification->imageDescriptionResourceGeneration);
  EXPECT_EQ(admittedScope.guiResourceGeneration,
            staged->sigtQualification->guiTargetPoolGeneration);
  EXPECT_EQ(admittedScope.executionContextGeneration,
            staged->sigtQualification->executionContextGeneration);
  EXPECT_EQ(admittedScope.outputEnvironment, candidate->OutputEnvironment()->Identity());
  EXPECT_EQ(admittedScope.outputPolicy,
            (OutputPolicyGenerationIdentity{candidate->OutputPolicy()->authorityIdentity,
                                            candidate->OutputPolicy()->generation}));

  EXPECT_EQ(staged->candidateScope, std::optional{admittedScope});
  const auto admittedCorrelation =
      transitionService.Observer().Coordinator().Correlate(pending->transitionGeneration);
  ASSERT_TRUE(admittedCorrelation);
  EXPECT_EQ(staged->presentationCorrelation, admittedCorrelation);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, admittedScope, *admittedCorrelation))
      << "repeating the exact ARM must be idempotent";

  auto rejectedScope = admittedScope;
  ++rejectedScope.request.generation;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.presentationGeneration.value;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.runtimeGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.outputPolicy.generation;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.imageDescriptionResourceGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.guiResourceGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  rejectedScope = admittedScope;
  ++rejectedScope.executionContextGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, rejectedScope, *admittedCorrelation));
  auto wrongCorrelation = *admittedCorrelation;
  ++wrongCorrelation.transitionGeneration;
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ArmStagedRuntimeOutputCandidate(
      system, admittedScope, wrongCorrelation));

  // Prove the Slice 2A endpoint before allowing the controller's next normal progress call.
  const auto finalPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(finalPta.active);
  ASSERT_TRUE(finalPta.preparing);
  EXPECT_EQ(finalPta.active->identity, startupPta.active->identity);
  EXPECT_EQ(finalPta.preparing->identity, heldPta.preparing->identity);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->targetUse->targetIdentity,
            startupPta.active->identity);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            startupCoordinatorOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
            PendingOutputState::READY);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->transitionGeneration,
            pending->transitionGeneration);

  // Before Slice 2B progression, the predecessor is still the execution route.
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
            activeRuntime);
  EXPECT_EQ(system.RuntimeBundle(), activeRuntime);
  EXPECT_FALSE(candidate->IsActive());
  EXPECT_FALSE(candidate->PresentationCommitEntered());
  EXPECT_EQ(candidate->PresentationGraph(), nullptr);
  EXPECT_EQ(state.presents, 0U);
  const auto candidateBindings =
      transitionService.Observer().OwnerBindingsFor(*admittedCorrelation);
  EXPECT_FALSE(std::any_of(candidateBindings.begin(), candidateBindings.end(), [](const auto& binding) {
    return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  }));

  const auto handoffRejected = [&](
      RuntimeOutputCandidateScope wrongScope,
      KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult expected =
          KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult::
              REJECTED_CANDIDATE_SCOPE,
      OutputTransitionCorrelation wrongCorrelation = {}) {
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::HandoffArmedRuntimeOutputCandidate(
                  system, wrongScope,
                  wrongCorrelation.IsValid() ? wrongCorrelation : *admittedCorrelation),
              expected);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              activeRuntime);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system), candidate);
  };
  auto wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.request.generation;
  handoffRejected(wrongHandoffScope,
                  KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult::
                      REJECTED_CANDIDATE_REQUEST);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.runtimeGeneration;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.presentationGeneration.value;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.presentationIdentity.surface.generation;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.surfaceResourceGeneration;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.outputPolicy.generation;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.outputEnvironment.settingsGeneration;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.imageDescriptionResourceGeneration;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.guiResourceGeneration;
  handoffRejected(wrongHandoffScope);
  wrongHandoffScope = admittedScope;
  ++wrongHandoffScope.executionContextGeneration;
  handoffRejected(wrongHandoffScope);
  auto wrongHandoffCorrelation = *admittedCorrelation;
  ++wrongHandoffCorrelation.transitionGeneration;
  handoffRejected(admittedScope,
                  KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult::
                      REJECTED_CANDIDATE_ARM,
                  wrongHandoffCorrelation);
  EXPECT_TRUE(system.IsRuntimeOutputCandidateArmCurrent(admittedScope, *admittedCorrelation))
      << "the exact staged request/coordinator/PTA arm must still be current before controller "
         "progression";

  // The production controller Progress() entry point performs the exact execution handoff and
  // continues the same candidate into the existing physical-activation transaction.
  const auto handoffProgress =
      WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
  EXPECT_NE(handoffProgress,
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::UNAVAILABLE);
  // Once the exact candidate enters ActivationTransaction, staged-successor observation is
  // intentionally empty; the first-presentation authority below proves transaction lineage.
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);

  auto* const exactPhysicalOwner =
      WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
          system, startupPta.active->generation, startupPta.active->identity);
  EXPECT_EQ(exactPhysicalOwner, activeRuntime);
  const auto postHandoffPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(postHandoffPta.active);
  ASSERT_TRUE(postHandoffPta.preparing);
  EXPECT_EQ(postHandoffPta.active->generation, startupPta.active->generation);
  EXPECT_EQ(postHandoffPta.active->identity, startupPta.active->identity);
  EXPECT_EQ(postHandoffPta.preparing->generation, heldPta.preparing->generation);
  EXPECT_EQ(postHandoffPta.preparing->identity, heldPta.preparing->identity);
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            startupCoordinatorOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
            PendingOutputState::READY);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->transitionGeneration,
            pending->transitionGeneration);
  const auto afterHandoffBindings =
      transitionService.Observer().OwnerBindingsFor(*admittedCorrelation);
  EXPECT_FALSE(std::any_of(afterHandoffBindings.begin(), afterHandoffBindings.end(),
                           [](const auto& binding) {
                             return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
                           }));

  std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority>
      firstPresentation;
  auto lastRuntimeProgress = KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int attempt = 0; attempt < 96 && !firstPresentation; ++attempt)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    lastRuntimeProgress =
        WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
    firstPresentation =
        WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
  }
  const auto progressionFacts =
      WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system);
  ASSERT_TRUE(firstPresentation)
      << "the armed GUI-only PQ candidate did not traverse the exact activation transaction; "
      << "controllerState="
      << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
              ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                     RuntimeControllerState(system))
              : -1)
      << " activationPhase="
      << (WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system)
              ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                     ActivationPhase(system))
              : -1)
      << " executionCurrent="
      << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system) == candidate)
      << " candidateState=" << static_cast<int>(candidate->State())
      << " candidateReady=" << candidate->PresentationCommitEntered()
      << " lastProgress=" << static_cast<int>(lastRuntimeProgress)
      << " staged=" << progressionFacts.staged << " stale=" << progressionFacts.stale
      << " request=" << progressionFacts.request << " scope=" << progressionFacts.scope
      << " correlation=" << progressionFacts.correlation
      << " guiOnly=" << progressionFacts.guiOnly << " armed=" << progressionFacts.armed
      << " preparationIntent=" << progressionFacts.preparationIntent
      << " handedOff=" << progressionFacts.executionHandedOff
      << " presents=" << state.presents;
  ASSERT_TRUE(firstPresentation->IsValid());
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));
  EXPECT_EQ(firstPresentation->candidateRuntime.owner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(firstPresentation->candidateRuntime.runtimeGeneration, candidate->Generation());
  EXPECT_EQ(firstPresentation->candidateTarget.identity, heldPta.preparing->identity);
  EXPECT_EQ(firstPresentation->candidateTarget.generation, heldPta.preparing->generation);
  ASSERT_TRUE(firstPresentation->predecessorTarget);
  EXPECT_EQ(firstPresentation->predecessorTarget->identity, startupPta.active->identity);
  EXPECT_EQ(firstPresentation->predecessorTarget->generation, startupPta.active->generation);
  EXPECT_EQ(firstPresentation->predecessorTarget->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(firstPresentation->predecessorTarget->useAdmission,
            PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(firstPresentation->predecessorBacking,
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED);
  ASSERT_TRUE(firstPresentation->predecessorRetiredTarget);
  EXPECT_TRUE(firstPresentation->predecessorRetiredTarget->IsValid());
  EXPECT_EQ(firstPresentation->predecessorRetiredTarget->surface,
            startupPta.active->identity.surface);
  EXPECT_EQ(firstPresentation->predecessorRetiredTarget->drawable,
            startupPta.active->identity.drawable);
  EXPECT_EQ(firstPresentation->predecessorRetiredTarget->presentationGeneration,
            startupPta.active->generation.value);
  EXPECT_EQ(firstPresentation->plan.candidateRuntimeIdentity,
            std::optional{firstPresentation->candidateRuntime});
  const std::optional<PhysicalActivationRuntimeIdentity> expectedPredecessorRuntime{
      PhysicalActivationRuntimeIdentity{activeRuntime->OwnerInstanceIdentity(),
                                         activeRuntime->Generation()}};
  EXPECT_EQ(firstPresentation->plan.predecessorRuntimeIdentity,
            expectedPredecessorRuntime);
  EXPECT_EQ(firstPresentation->reservation.physicalPlan, firstPresentation->plan);
  EXPECT_EQ(firstPresentation->reservation.correlation, *admittedCorrelation);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
  EXPECT_EQ(system.RuntimeBundle(), candidate);
  EXPECT_TRUE(candidate->IsActive());
  EXPECT_TRUE(candidate->PresentationCommitEntered());
  EXPECT_EQ(state.presents, 0U);

  const auto heldFinalPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(heldFinalPta.active);
  ASSERT_TRUE(heldFinalPta.preparing);
  EXPECT_FALSE(heldFinalPta.retiring);
  EXPECT_EQ(heldFinalPta.active->identity, startupPta.active->identity);
  EXPECT_EQ(heldFinalPta.active->generation, startupPta.active->generation);
  EXPECT_EQ(heldFinalPta.preparing->identity, heldPta.preparing->identity);
  EXPECT_EQ(heldFinalPta.preparing->generation, heldPta.preparing->generation);
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            startupCoordinatorOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->transitionGeneration,
            pending->transitionGeneration);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
            PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsExactRetiredPredecessorProvenanceCurrent(
      system, *firstPresentation));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));
  const auto rejectsAlteredAuthority = [&](auto alter)
  {
    auto altered = *firstPresentation;
    alter(altered);
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, altered));
  };
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.predecessorTarget->identity.drawable.value;
  });
  rejectsAlteredAuthority([](auto& authority) { ++authority.predecessorTarget->generation.value; });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.plan.predecessorRuntimeIdentity->runtimeGeneration;
  });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.predecessorRetiredTarget->swapchainGeneration;
  });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.plan.correlation.transitionGeneration;
  });
  rejectsAlteredAuthority([](auto& authority) { ++authority.plan.generation; });
  rejectsAlteredAuthority([](auto& authority) { ++authority.plan.requestGeneration; });
  rejectsAlteredAuthority([](auto& authority) { ++authority.reservation.coordinator.value; });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.reservation.coordinator.outputGeneration;
  });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.reservation.ownerBindings.bindingRevision;
  });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.reservation.ownerBindings.successorOwnerInstanceIdentity->value;
  });
  rejectsAlteredAuthority([](auto& authority) {
    if (authority.reservation.ownerBindings.activate.empty())
      authority.reservation.ownerBindings.activate.push_back(0);
    else
      ++authority.reservation.ownerBindings.activate.front();
  });
  rejectsAlteredAuthority([](auto& authority) {
    authority.predecessorBacking =
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
            PredecessorBackingDisposition::LIVE;
  });
  rejectsAlteredAuthority([](auto& authority) { authority.predecessorRetiredTarget.reset(); });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.candidateRuntime.runtimeGeneration;
  });
  rejectsAlteredAuthority([](auto& authority) {
    ++authority.candidateTarget.identity.drawable.value;
  });
  rejectsAlteredAuthority([](auto& authority) { ++authority.candidateTarget.generation.value; });
  rejectsAlteredAuthority([](auto& authority) {
    authority.candidateTarget.lifecycle = PresentationTargetLifecycle::ACTIVE;
  });
  rejectsAlteredAuthority([](auto& authority) { ++authority.feedbackProvenanceIdentity; });
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
                system, startupPta.active->generation, startupPta.active->identity),
            nullptr);

  // Exercise the production first-present entry point with only the Wayland protocol boundary
  // replaced. The exact feedback id is created before the candidate native submission and is
  // associated with this FPA before the owner thread can process protocol events.
  constexpr uint64_t firstFeedbackId = 7001;
  uint32_t feedbackRequests{};
  uint64_t associatedFeedbackId{};
  uint64_t associatedAuthority{};
  uint32_t feedbackAssociations{};
  uint64_t cancelledFeedbackId{};
  uint64_t cancelledAuthority{};
  bool cancelFeedbackSucceeds{true};
  std::optional<WaylandCandidateImageDescriptionIdentity> attachedDescription;
  std::optional<WaylandCandidateImageDescriptionIdentity> clearedDescription;
  WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
      system,
      [&feedbackRequests, firstFeedbackId](bool requestFeedback, bool) {
        return requestFeedback ? firstFeedbackId + feedbackRequests++ : 0;
      },
      [&associatedFeedbackId, &associatedAuthority, &feedbackAssociations,
       &state](uint64_t id, uint64_t authority) {
        EXPECT_EQ(state.presents, feedbackAssociations == 0 ? 0U : feedbackAssociations - 1)
            << "each exact attempt must be associated before its native presentation";
        ++feedbackAssociations;
        associatedFeedbackId = id;
        associatedAuthority = authority;
        return id != 0 && authority != 0;
      },
      [&cancelledFeedbackId, &cancelledAuthority,
       &cancelFeedbackSucceeds](uint64_t id, uint64_t authority) {
        cancelledFeedbackId = id;
        cancelledAuthority = authority;
        return id != 0 && authority != 0 && cancelFeedbackSucceeds;
      },
      [&attachedDescription](const auto& identity) {
        attachedDescription = identity;
        return true;
      },
      [&clearedDescription](const auto& identity) {
        clearedDescription = identity;
        return true;
      });

  auto* const firstPresentCandidate =
      WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
  ASSERT_EQ(firstPresentCandidate, candidate);
  ASSERT_TRUE(SubmitEmptyGuiFrame(*firstPresentCandidate));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto firstGuiPoll = firstPresentCandidate->GuiGraph()->Frame().Poll();
  ASSERT_EQ(firstGuiPoll, VulkanGuiConsumerStatus::RECORDED)
      << "GUI executor state="
      << static_cast<int>(firstPresentCandidate->GuiGraph()->Frame().State());
  auto firstGuiInput = GuiOnlyFrameInput(*firstPresentCandidate);
  ASSERT_TRUE(firstPresentCandidate->OutputEnvironment());
  firstGuiInput.guiReferenceWhiteNits =
      firstPresentCandidate->OutputEnvironment()->guiReferenceWhiteNits;
  const auto firstCompositionStart =
      firstPresentCandidate->FrameCoordinator()->Advance(firstGuiInput);
  ASSERT_EQ(firstCompositionStart, VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "coordinator state="
      << static_cast<int>(firstPresentCandidate->FrameCoordinator()->State());
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto firstCompositionCompletion = firstPresentCandidate->FrameCoordinator()->Reconcile();
  ASSERT_EQ(firstCompositionCompletion, VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
      << "composition coordinator state="
      << static_cast<int>(firstPresentCandidate->FrameCoordinator()->State());
  ASSERT_TRUE(ProgressPqUntilPublished(*firstPresentCandidate));
  ASSERT_TRUE(firstPresentCandidate->PqPresentationGraph()->CanPresent());
  ASSERT_NE(firstPresentCandidate->PqPresentationGraph()->ReadyOutput(), nullptr);
  ASSERT_TRUE(firstPresentCandidate->WaylandTarget()->Target().IsReady())
      << "the exact candidate target must have live backing before the one-shot present lane";
  const auto firstPresentSurface =
      WaylandVulkanOutputRealizationTestAccess::NativeSurfaceSnapshotForRuntime(system);
  ASSERT_TRUE(firstPresentSurface);
  EXPECT_EQ(firstPresentSurface->surfaceIdentity,
            candidate->WaylandTarget()->Target().Identity().surface);
  EXPECT_EQ(firstPresentSurface->geometry.drawableGeneration.value_or(PresentationDrawableGeneration{}),
            candidate->WaylandTarget()->Target().Identity().drawable);
  ASSERT_TRUE(candidate->PqPresentationGraph());
  EXPECT_TRUE(candidate->PqPresentationGraph()->CanPresent());
  EXPECT_NE(candidate->PqPresentationGraph()->ReadyOutput(), nullptr);
  const auto candidateDescription = firstPresentCandidate->CandidateImageDescription()->GetSnapshot();
  EXPECT_TRUE(firstPresentCandidate->CandidateImageDescription()->IsCurrent(
      firstPresentCandidate->OwnerInstanceIdentity(), firstPresentCandidate->Generation(),
      {firstPresentCandidate->OutputPolicy()->authorityIdentity,
       firstPresentCandidate->OutputPolicy()->generation},
      firstPresentCandidate->WaylandTarget()->Target().Identity().surface,
      firstPresentCandidate->WaylandTarget()->Target().Identity().drawable,
      WaylandVulkanOutputRealizationTestAccess::CandidateImageDescriptionAuthority(system)))
      << "description state=" << static_cast<int>(candidateDescription.state)
      << " attachment=" << static_cast<int>(candidateDescription.attachmentState);
  system.PresentRender(true, false);
  ASSERT_TRUE(attachedDescription)
      << "claimedFpa="
      << WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(system)
      << " pqPhase="
      << (WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(system)
              ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(
                    system))
              : -1)
      << " feedbackRequests=" << feedbackRequests;
  EXPECT_EQ(attachedDescription->runtimeCandidate, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(state.presents, 0U)
      << "candidate presentation waits until the exact description attach is marshalled";

  descriptionHarness->executor->Drain();
  // A non-submitted acquire leaves the output available for retry. Its already-bound feedback
  // identity must be canceled before a later surface commit can associate it with another frame.
  state.acquireResult = VK_NOT_READY;
  system.PresentRender(true, false);
  EXPECT_EQ(state.presents, 0U);
  EXPECT_EQ(cancelledFeedbackId, firstFeedbackId);
  EXPECT_EQ(cancelledAuthority, firstPresentation->feedbackProvenanceIdentity);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));

  state.acquireResult = VK_SUCCESS;
  system.PresentRender(true, false);
  ASSERT_EQ(state.presents, 1U)
      << "the exact FPA may submit one first candidate presentation";
  EXPECT_EQ(feedbackRequests, 2U);
  EXPECT_EQ(associatedFeedbackId, firstFeedbackId + 1);
  EXPECT_EQ(associatedAuthority, firstPresentation->feedbackProvenanceIdentity);
  EXPECT_EQ(clearedDescription, attachedDescription);
  EXPECT_TRUE(firstPresentCandidate->PqPresentationGraph()->IsPending());
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));

  const auto pendingAfterSubmit = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(pendingAfterSubmit.active);
  ASSERT_TRUE(pendingAfterSubmit.preparing);
  EXPECT_FALSE(pendingAfterSubmit.retiring);
  EXPECT_EQ(pendingAfterSubmit.active->identity, startupPta.active->identity);
  EXPECT_EQ(pendingAfterSubmit.preparing->identity, firstPresentation->candidateTarget.identity);
  EXPECT_EQ(pendingAfterSubmit.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(pendingAfterSubmit.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            startupCoordinatorOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->transitionGeneration,
            pending->transitionGeneration);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
            PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
                system, startupPta.active->generation, startupPta.active->identity),
            nullptr);

  // A newer desired request is kept outside the immutable in-flight activation. It is queued
  // before both normal resolution and shutdown variants so the test proves it cannot retarget
  // the sealed PQ candidate or start another transition during shutdown.
  const auto newerDesired = applicationPolicy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  ASSERT_TRUE(newerDesired.changed);
  EXPECT_EQ(newerDesired.request.domain, RuntimeOutputDomain::SDR);
  system.OnRuntimeOutputRequestChanged(newerDesired.request);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
            std::optional{newerDesired.request});
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));

  uint64_t submittedFeedbackId = firstFeedbackId + 1;
  if (shutdownRace >= 4)
  {
    // Exercise shutdown after two exact retryable attempt failures. The authority, candidate,
    // reservation and predecessor lineage must remain the same; only feedback identity changes.
    for (uint64_t discardedAttempt = firstFeedbackId + 1;
         discardedAttempt <= firstFeedbackId + 2; ++discardedAttempt)
    {
      WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
          system, {discardedAttempt, firstPresentation->feedbackProvenanceIdentity,
                   CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
      ASSERT_TRUE(system.BeginRender());
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                    FirstPresentationAttemptState::DISCARDED);
      EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
          system, *firstPresentation));
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
                std::optional{newerDesired.request});
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      ASSERT_TRUE(ProgressPqUntilPublished(*firstPresentCandidate));
      ASSERT_TRUE(firstPresentCandidate->PqPresentationGraph()->CanPresent());
      system.PresentRender(true, false);
    }
    submittedFeedbackId = firstFeedbackId + 3;
    ASSERT_EQ(state.presents, 3U);
    EXPECT_EQ(associatedFeedbackId, submittedFeedbackId);
    EXPECT_EQ(associatedAuthority, firstPresentation->feedbackProvenanceIdentity);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
              std::optional{newerDesired.request});
  }

  if (shutdownRace != 0)
  {
    const bool discardWins = shutdownRace == 2 || shutdownRace == 5;
    const bool presentedWins = shutdownRace == 3 || shutdownRace == 6 || shutdownRace == 7;
    if ((discardWins || presentedWins) && shutdownRace != 7 && shutdownRace != 8)
    {
      const auto outcome = discardWins
                               ? CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED
                               : CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED;
      WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
          system, {submittedFeedbackId, firstPresentation->feedbackProvenanceIdentity, outcome,
                   {}, 16666667, 1});
      WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
    }
    if (shutdownRace == 7 || shutdownRace == 8)
      cancelFeedbackSucceeds = false;
    WaylandVulkanOutputRealizationTestAccess::RequestRuntimeShutdown(system);
    const auto shutdownProgress =
        WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);

    if (shutdownRace == 7 || shutdownRace == 8)
    {
      // Native terminal ownership has beaten cancellation, but its immutable callback record
      // has not arrived yet. The controller must remain pending rather than infer an outcome.
      EXPECT_EQ(shutdownProgress,
                KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING);
      EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
          system));
      EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
      const auto beforeEvidence = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(beforeEvidence.active);
      ASSERT_TRUE(beforeEvidence.preparing);
      EXPECT_EQ(beforeEvidence.active->generation, startupPta.active->generation);
      EXPECT_EQ(beforeEvidence.preparing->generation,
                firstPresentation->candidateTarget.generation);

      const auto outcome = shutdownRace == 7
                               ? CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED
                               : CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED;
      WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
          system, {submittedFeedbackId, firstPresentation->feedbackProvenanceIdentity, outcome,
                   {}, 16666667, 1});
      WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
      EXPECT_NE(WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system),
                KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::UNAVAILABLE);
    }

    const auto authorityAfterShutdownProgress =
        system.GetPresentationTargetAuthority().Snapshot();
    if (presentedWins)
    {
      // A terminal PRESENTED callback already owns the exact attempt and outranks cancellation.
      // First consume the normal Slice-3 promotion, then let a later progression advance shutdown.
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
                (std::optional{KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                                   FirstPresentationOutcome::PRESENTED}));
      ASSERT_TRUE(authorityAfterShutdownProgress.active);
      EXPECT_EQ(authorityAfterShutdownProgress.active->generation,
                firstPresentation->candidateTarget.generation);
      EXPECT_FALSE(authorityAfterShutdownProgress.preparing);
      ASSERT_TRUE(authorityAfterShutdownProgress.retiring);
      EXPECT_EQ(authorityAfterShutdownProgress.retiring->generation,
                firstPresentation->predecessorTarget->generation);
      EXPECT_EQ(authorityAfterShutdownProgress.retiring->identity,
                firstPresentation->predecessorTarget->identity);
      EXPECT_EQ(authorityAfterShutdownProgress.active->useAdmission,
                PresentationTargetUseAdmission::OPEN);
      EXPECT_EQ(authorityAfterShutdownProgress.retiring->useAdmission,
                PresentationTargetUseAdmission::CLOSED);
      EXPECT_FALSE(authorityAfterShutdownProgress.terminal);
      ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
      EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
                firstPresentation->reservation.coordinator.successorOwnerIdentity);
      EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());
      EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(
          system));
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
          system));
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
          system));
      auto* const retainedPredecessor =
          WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system);
      ASSERT_EQ(retainedPredecessor, activeRuntime);
      ASSERT_NE(retainedPredecessor->WaylandTarget(), nullptr);
      EXPECT_FALSE(retainedPredecessor->WaylandTarget()->Target().IsReady());
      EXPECT_NE(WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system),
                KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::UNAVAILABLE);
    }
    else
    {
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
          system));
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
          system));
      ASSERT_TRUE(authorityAfterShutdownProgress.active);
      EXPECT_EQ(authorityAfterShutdownProgress.active->generation, startupPta.active->generation);
      EXPECT_EQ(authorityAfterShutdownProgress.active->identity, startupPta.active->identity);
      EXPECT_FALSE(authorityAfterShutdownProgress.preparing);
      ASSERT_TRUE(authorityAfterShutdownProgress.terminal);
      EXPECT_EQ(authorityAfterShutdownProgress.terminal->generation,
                firstPresentation->candidateTarget.generation);
      EXPECT_EQ(authorityAfterShutdownProgress.terminal->identity,
                firstPresentation->candidateTarget.identity);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                    FirstPresentationAttemptState::ABANDONED);
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));
      ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
      EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
                startupCoordinatorOwner);
      ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
      EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
                PendingOutputState::PREVIOUS_SURFACE_DESTROYED)
          << "abandonment consumes candidate promotion authority but retains exact destroyed-"
             "predecessor transition history";
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
                std::optional{newerDesired.request})
          << "shutdown must not consume the queued desire by starting another transition";
      const auto abandonedBindings =
          transitionService.Observer().OwnerBindingsFor(*admittedCorrelation);
      EXPECT_FALSE(std::any_of(abandonedBindings.begin(), abandonedBindings.end(),
                               [](const auto& binding) {
                                 return binding.lifecycle == OutputOwnerBindingLifecycle::PREPARED;
                               }));
      const auto candidateTargetBinding = std::find_if(
          abandonedBindings.begin(), abandonedBindings.end(), [&](const auto& binding) {
            return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
                   binding.ownerInstanceIdentity ==
                       std::optional{candidate->OwnerInstanceIdentity()};
          });
      ASSERT_NE(candidateTargetBinding, abandonedBindings.end());
      EXPECT_EQ(candidateTargetBinding->lifecycle, OutputOwnerBindingLifecycle::TERMINAL);
      if (shutdownRace == 1 || shutdownRace == 4)
      {
        EXPECT_EQ(cancelledFeedbackId, submittedFeedbackId);
        EXPECT_EQ(cancelledAuthority, firstPresentation->feedbackProvenanceIdentity);
      }
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
                std::optional{newerDesired.request});
      EXPECT_FALSE(transitionService.Mailbox().ActivationDeferred());
      EXPECT_FALSE(transitionService.IsOutputActivationCurrent(firstPresentation->reservation));
      if (shutdownRace == 1 || shutdownRace == 2 || shutdownRace == 4 || shutdownRace == 5 ||
          shutdownRace == 8)
      {
        // Successful cancellation and exact DISCARDED both close attempt identity. Later
        // terminal results for that identity must be harmless and cannot reopen the FPA.
        WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
            system, {submittedFeedbackId, firstPresentation->feedbackProvenanceIdentity,
                     CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                     16666667, 1});
        WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
            system, {submittedFeedbackId, firstPresentation->feedbackProvenanceIdentity,
                     CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
        WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
        EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
            system));
        const auto afterLateCancelledFeedback =
            system.GetPresentationTargetAuthority().Snapshot();
        ASSERT_TRUE(afterLateCancelledFeedback.active);
        EXPECT_EQ(afterLateCancelledFeedback.active->generation, startupPta.active->generation);
        ASSERT_TRUE(afterLateCancelledFeedback.terminal);
        EXPECT_EQ(afterLateCancelledFeedback.terminal->generation,
                  firstPresentation->candidateTarget.generation);
      }
    }
    EXPECT_NE(shutdownProgress, KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::UNAVAILABLE);
    return;
  }

  // Repeated render/progression while feedback is outstanding must not consume the same
  // one-shot authority twice or submit another physical first-present attempt.
  system.PresentRender(true, false);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(feedbackRequests, 2U);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));

  // A compositor discard terminates only attempt A. It must preserve the exact sealed
  // activation authority, predecessor physical truth, and candidate PREPARING/PENDING state.
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 1, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  ASSERT_TRUE(system.BeginRender());
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                FirstPresentationAttemptState::DISCARDED);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
            std::optional{newerDesired.request});
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
  const auto afterDiscardA = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(afterDiscardA.active);
  ASSERT_TRUE(afterDiscardA.preparing);
  EXPECT_FALSE(afterDiscardA.retiring);
  EXPECT_EQ(afterDiscardA.active->identity, startupPta.active->identity);
  EXPECT_EQ(afterDiscardA.preparing->identity, firstPresentation->candidateTarget.identity);
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            startupCoordinatorOwner);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->transitionGeneration,
            pending->transitionGeneration);

  // The already-completed one-time PQ surface protocol transition is not repeated. A fresh
  // feedback identity is associated with retry B on the steady-state PQ candidate path.
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_TRUE(ProgressPqUntilPublished(*firstPresentCandidate));
  ASSERT_TRUE(firstPresentCandidate->PqPresentationGraph()->CanPresent());
  system.PresentRender(true, false);
  ASSERT_EQ(state.presents, 2U)
      << "feedbackRequests=" << feedbackRequests << " pqPhase="
      << (WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(system)
              ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(
                    system))
              : -1)
      << " attempt="
      << static_cast<int>(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(
             system))
      << " fpaCurrent="
      << WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
             system, *firstPresentation)
      << " runtimeActive=" << candidate->IsActive();
  EXPECT_EQ(feedbackRequests, 3U);
  EXPECT_EQ(associatedFeedbackId, firstFeedbackId + 2);
  EXPECT_EQ(associatedAuthority, firstPresentation->feedbackProvenanceIdentity);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));

  // Late duplicate evidence for A cannot affect retry B. The exact discard for B is consumed
  // independently, making a further fresh attempt eligible.
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 1, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 1, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 2, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  ASSERT_TRUE(system.BeginRender());
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                FirstPresentationAttemptState::DISCARDED);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);

  // Retry C receives another fresh identity. Stale A/B evidence, a wrong authority, and the exact
  // success for C may coexist in one owner-thread batch; only the exact current pair promotes.
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_TRUE(ProgressPqUntilPublished(*firstPresentCandidate));
  ASSERT_TRUE(firstPresentCandidate->PqPresentationGraph()->CanPresent());
  system.PresentRender(true, false);
  ASSERT_EQ(state.presents, 3U);
  EXPECT_EQ(feedbackRequests, 4U);
  EXPECT_EQ(associatedFeedbackId, firstFeedbackId + 3);
  EXPECT_EQ(associatedAuthority, firstPresentation->feedbackProvenanceIdentity);
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 1, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 2, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 4, firstPresentation->feedbackProvenanceIdentity + 1,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 3, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 16666667,
               1});
  // Stale/wrong evidence cannot block exact evidence from reaching Slice 3's existing sealed
  // promotion transaction.
  ASSERT_TRUE(system.BeginRender());
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
            (std::optional{KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                               FirstPresentationOutcome::PRESENTED}));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(
      system));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
            std::optional{newerDesired.request})
      << "the superseding SDR desire remains available after the sealed PQ transaction resolves";

  const auto promotedPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(promotedPta.active);
  ASSERT_TRUE(promotedPta.retiring);
  EXPECT_FALSE(promotedPta.preparing);
  EXPECT_EQ(promotedPta.active->identity, firstPresentation->candidateTarget.identity);
  EXPECT_EQ(promotedPta.active->generation, firstPresentation->candidateTarget.generation);
  EXPECT_EQ(promotedPta.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(promotedPta.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_EQ(promotedPta.retiring->identity, startupPta.active->identity);
  EXPECT_EQ(promotedPta.retiring->generation, startupPta.active->generation);
  EXPECT_EQ(promotedPta.retiring->lifecycle, PresentationTargetLifecycle::RETIRING);
  EXPECT_EQ(promotedPta.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
  EXPECT_FALSE(promotedPta.terminal);

  const auto& promotedCoordinator = transitionService.Observer().Coordinator();
  ASSERT_TRUE(promotedCoordinator.GetActive());
  EXPECT_FALSE(promotedCoordinator.GetPending());
  EXPECT_EQ(promotedCoordinator.GetActive()->transitionGeneration,
            pending->transitionGeneration);
  EXPECT_EQ(promotedCoordinator.GetActive()->ownerIdentity,
            firstPresentation->reservation.coordinator.successorOwnerIdentity);
  EXPECT_EQ(candidate->ActiveOutputOwnerIdentity(),
            firstPresentation->reservation.coordinator.successorOwnerIdentity);
  const auto promotedBindings =
      transitionService.Observer().OwnerBindingsFor(*admittedCorrelation);
  EXPECT_TRUE(std::any_of(promotedBindings.begin(), promotedBindings.end(), [&](const auto& binding) {
    return binding.ownerInstanceIdentity ==
               std::optional{candidate->OwnerInstanceIdentity()} &&
           binding.currentOwner ==
               firstPresentation->reservation.coordinator.successorOwnerIdentity &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  }));

  auto* const retainedPredecessor =
      WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system);
  ASSERT_EQ(retainedPredecessor, activeRuntime);
  ASSERT_NE(retainedPredecessor->WaylandTarget(), nullptr);
  EXPECT_FALSE(retainedPredecessor->WaylandTarget()->Target().IsReady());
  const auto predecessorRuntimeOwner = retainedPredecessor->OwnerInstanceIdentity();
  const auto predecessorOutputOwner = retainedPredecessor->ActiveOutputOwnerIdentity();
  const bool predecessorPublishedBindings = retainedPredecessor->HasOutputOwnerBindingsPublished();
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
                system, promotedPta.active->generation, promotedPta.active->identity),
            candidate);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
            (std::optional{KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                               FirstPresentationOutcome::PRESENTED}));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(
      system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
                   system));
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(
      system));

  // Duplicate and stale terminal callbacks for the consumed attempt are drained without
  // repeating promotion or retiring the predecessor beyond the Slice-3 boundary.
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 3, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 16666667,
               1});
  WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 3, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
  const auto afterDuplicateFeedback = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(afterDuplicateFeedback.active);
  ASSERT_TRUE(afterDuplicateFeedback.retiring);
  EXPECT_EQ(afterDuplicateFeedback.active->generation, firstPresentation->candidateTarget.generation);
  EXPECT_EQ(afterDuplicateFeedback.retiring->generation, startupPta.active->generation);
  EXPECT_FALSE(afterDuplicateFeedback.terminal);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(
      system));

  // Slice 5: the application-lifetime Wayland owner completes the exact predecessor retirement
  // without a video RenderManager, then the controller consumes PTA terminality and reaps only
  // after its normal resource/lease checks pass.
  ASSERT_FALSE(WaylandVulkanOutputRealizationTestAccess::RenderManagerAttached(system));
  ASSERT_TRUE(afterDuplicateFeedback.retiring);
  const auto retiringGeneration = afterDuplicateFeedback.retiring->generation;
  const auto retiringIdentity = afterDuplicateFeedback.retiring->identity;
  WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);

  const auto afterRetirement = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(afterRetirement.active);
  EXPECT_EQ(afterRetirement.active->generation, firstPresentation->candidateTarget.generation);
  EXPECT_EQ(afterRetirement.active->identity, firstPresentation->candidateTarget.identity);
  EXPECT_EQ(afterRetirement.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_FALSE(afterRetirement.retiring);
  ASSERT_TRUE(afterRetirement.terminal);
  EXPECT_EQ(afterRetirement.terminal->generation, retiringGeneration);
  EXPECT_EQ(afterRetirement.terminal->identity, retiringIdentity);
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
            firstPresentation->reservation.coordinator.successorOwnerIdentity);
  EXPECT_EQ(candidate->ActiveOutputOwnerIdentity(),
            firstPresentation->reservation.coordinator.successorOwnerIdentity);

  auto reap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
  for (unsigned int attempt = 0;
       attempt < 8 && reap !=
                           KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
       ++attempt)
    reap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
  EXPECT_EQ(reap, KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system), nullptr);
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate);
  const auto predecessorBindings = transitionService.OwnerBindingsFor(startupCoordinatorOwner);
  for (const auto& binding : predecessorBindings)
    EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::TERMINAL)
        << "kind=" << static_cast<int>(binding.kind)
        << " lifecycle=" << static_cast<int>(binding.lifecycle)
        << " ownerInstance="
        << (binding.ownerInstanceIdentity ? binding.ownerInstanceIdentity->value : 0)
        << " runtimeOwner=" << predecessorRuntimeOwner.value
        << " outputOwner=" << predecessorOutputOwner.value
        << " publishedBindings=" << predecessorPublishedBindings
        << " coordinatorOwner=" << startupCoordinatorOwner.value
        << " currentOwner=" << binding.currentOwner.value
        << " hasCorrelation=" << binding.correlation.has_value();
  const auto afterReap = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(afterReap.active);
  EXPECT_EQ(afterReap.active->generation, firstPresentation->candidateTarget.generation);
  EXPECT_FALSE(afterReap.retiring);
  ASSERT_TRUE(afterReap.terminal);
  EXPECT_EQ(afterReap.terminal->generation, retiringGeneration);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownCancelsExactOutstandingGuiOnlyPqActivation)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(1);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownConsumesDiscardedFeedbackBeforeAbandoningGuiOnlyPqActivation)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(2);
}

TEST(VulkanNativeRuntimeBuilderTest,
     PresentedFeedbackWinsShutdownRaceForGuiOnlyPqActivation)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(3);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownAfterPresentationRetriesCancelsOnlyCurrentAttempt)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(4);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownAfterPresentationRetriesConsumesCurrentDiscard)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(5);
}

TEST(VulkanNativeRuntimeBuilderTest,
     PresentedFeedbackWinsShutdownAfterPresentationRetries)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(6);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownWaitsForWonPresentedEvidenceThatHasNotReachedOwnerQueue)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(7);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ShutdownWaitsForWonDiscardEvidenceThatHasNotReachedOwnerQueue)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(8);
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

  const auto successorTicket = authority.PrepareActivation(
      {successorGeneration, identity3, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      stateBeforeThird.active->generation);
  ASSERT_TRUE(successorTicket);
  ASSERT_EQ(authority.CommitActivation(*successorTicket),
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
  EXPECT_TRUE(replacementFrame.ConsumeFullReconstructionRequest());
  ASSERT_GE(state.draw.attachmentLoadOps.size(), 2u);
  EXPECT_EQ(state.draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_CLEAR);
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
  const auto fourthTicket = authority.PrepareActivation(
      {fourthGeneration, identity4, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      afterSecondRetirement.active->generation);
  ASSERT_TRUE(fourthTicket);
  ASSERT_EQ(authority.CommitActivation(*fourthTicket),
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

TEST(VulkanNativeRuntimeBuilderTest,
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

  state.completedValue = token.timelineValue;
  EXPECT_EQ(commands.Poll(recording, executionContext), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(commands.IsQuiescent());
  EXPECT_TRUE(bundle.ProgressQuiesce());
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(bundle.IsQuiescent());
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
}

TEST(VulkanNativeRuntimeBuilderTest, AcceptedVideoFrameDrainsExactlyOnceAfterQuiesce)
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
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), source, 41, 0));
  const VulkanRuntimeFrameInput::VideoFrame videoFrame{
      source, {0, 0, 64, 36}, 7, bundle.Generation()};
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  const auto submissionsBeforeDrain = bundle.CompositionGraph()->Executor().SubmissionCount();

  ASSERT_TRUE(bundle.BeginQuiesce());
  ASSERT_TRUE(DrainBundle(bundle, state));
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::VIDEO_GUI);
  EXPECT_EQ(bundle.CompositionGraph()->Executor().SubmissionCount(), submissionsBeforeDrain + 1);
  EXPECT_EQ(state.outputDrawCalls, 1U);
  EXPECT_EQ(state.presents, 1U);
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

TEST(VulkanPqSurfaceActivationTest,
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

TEST(VulkanPqSurfaceActivationTest, StaleCandidateBeforeMarshalCanBeCanceledAndReplaced)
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

TEST(VulkanPqSurfaceActivationTest,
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

TEST(VulkanPqSurfaceActivationTest, UncertainAttachmentMutationFailsClosedForExactSurface)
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

TEST(VulkanPqSurfaceActivationTest, SubmittedButUnreconciledTransitionFailsClosed)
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

TEST(VulkanPqSurfaceActivationTest, StaleDrawableAfterMarshalBlocksThatSurface)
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

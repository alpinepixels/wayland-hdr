#include "../VulkanLibplaceboRenderTargetProvider.h"
#include "../VulkanNativeRuntimeBuilder.h"
#include "../VulkanPqSurfaceActivation.h"
#include "../VulkanVideoRenderTargetPreparation.h"
#include "../VulkanVideoRenderer.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationComponents.h"
#include "ServiceBroker.h"
#include "VulkanNativeGraphTestFixture.h"
#include "messaging/ApplicationMessenger.h"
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
#include "windowing/GraphicContext.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <algorithm>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <libplacebo/shaders.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrameFromPublishedResource(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& frameSource,
    const VideoPictureIdentity& publishedSource,
    VulkanRuntimeVideoGraph* exactVideoGraph);

VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrame(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& source,
    VulkanRuntimeVideoGraph* exactVideoGraph = nullptr)
{
  return MakeCanonicalVideoFrameFromPublishedResource(bundle, source, source, exactVideoGraph);
}

VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrameFromPublishedResource(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& frameSource,
    const VideoPictureIdentity& publishedSource,
    VulkanRuntimeVideoGraph* exactVideoGraph = nullptr)
{
  VulkanRuntimeFrameInput::VideoFrame frame;
  auto* videoGraph = exactVideoGraph ? exactVideoGraph : bundle.VideoGraph();
  const auto* published = videoGraph ? videoGraph->Producer().Publication().FindExact(publishedSource)
                                     : nullptr;
  const auto* composition = bundle.CompositionGraph();
  if (!published || !composition || !published->IsStructurallyValid())
    return frame;

  const auto outputExtent = composition->Targets().Extent();
  const auto& resourceExtent = published->extent;
  const auto& targetIdentity = bundle.OutputPresentationTargetIdentity();
  const auto targetGeneration = bundle.OutputPresentationTargetGeneration();
  if (!targetIdentity.IsValid() || targetGeneration == 0)
    return frame;

  frame.source = frameSource;
  frame.rendererExecutionGeneration = 7;
  frame.runtimeGeneration = bundle.Generation();
  frame.geometry = KODI::VIDEO::ResolvedPresentationGeometry{
      frameSource,
      {1},
      targetIdentity,
      {targetGeneration},
      {published->targetGeneration, published->imageGeneration},
      {resourceExtent.width, resourceExtent.height},
      {outputExtent.width, outputExtent.height},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(outputExtent.width),
       static_cast<double>(outputExtent.height)},
      KODI::VIDEO::VideoQuarterTurn::DEG_0,
      KODI::VIDEO::VideoSpatialWarp::LINEAR,
      {0, 0, outputExtent.width, outputExtent.height},
      true};
  const auto placement = MakeVulkanCompositionVideoPlacement(*frame.geometry, outputExtent);
  if (placement)
    frame.placement = *placement;
  return frame;
}
} // namespace

class CScopedVulkanTestProcessThread final
{
public:
  CScopedVulkanTestProcessThread()
    : m_previous(CServiceBroker::GetAppMessenger()),
      m_messenger(std::make_shared<KODI::MESSAGING::CApplicationMessenger>())
  {
    m_messenger->SetProcessThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  ~CScopedVulkanTestProcessThread()
  {
    if (m_previous)
      CServiceBroker::RegisterAppMessenger(m_previous);
    else
      CServiceBroker::UnregisterAppMessenger();
  }

private:
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previous;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

class CScopedApplicationPresentationPolicy final
{
public:
  explicit CScopedApplicationPresentationPolicy(bool hdrGuiOutputSupported)
    : m_policy(CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>()),
      m_previousGuiMode(m_policy->GetGuiOutputMode()),
      m_previousContent(m_policy->GetContentRequirement()),
      m_hdrGuiOutputSupported(hdrGuiOutputSupported)
  {
    static_cast<void>(m_policy->SetContentRequirement(KODI::WINDOWING::RuntimeContentRequirement::NONE));
    static_cast<void>(m_policy->SetGuiOutputMode(GuiOutputMode::SDR, m_hdrGuiOutputSupported));
  }

  ~CScopedApplicationPresentationPolicy()
  {
    static_cast<void>(m_policy->SetGuiOutputMode(m_previousGuiMode, m_hdrGuiOutputSupported));
    static_cast<void>(m_policy->SetContentRequirement(m_previousContent));
  }

  CApplicationPresentationPolicy& Get() const { return *m_policy; }

private:
  std::shared_ptr<CApplicationPresentationPolicy> m_policy;
  GuiOutputMode m_previousGuiMode;
  KODI::WINDOWING::RuntimeContentRequirement m_previousContent;
  bool m_hdrGuiOutputSupported;
};

class CTestVulkanNativeTransportAccess final
{
public:
  static bool ReplaceCurrentPreparationRequestForTesting(
      CRenderManager& manager,
      const KODI::VIDEO::VideoOutputPreparationRequest& request)
  {
    if (!request.IsValid())
      return false;
    std::lock_guard lock(manager.m_rendererLifecycleMutex);
    if (!manager.m_lastVideoOutputPreparationRequest)
      return false;
    manager.m_lastVideoOutputPreparationRequest = request;
    return true;
  }

  static std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>
  CandidateFrameAuthorizationForTesting(const CRenderManager& manager,
                                        const RenderFrameHandle& handle)
  {
    std::lock_guard lock(manager.m_presentlock);
    if (!handle.QueueIndexValid(manager.m_QueueSize) ||
        static_cast<size_t>(handle.index) >= manager.m_slots.size())
      return std::nullopt;
    const auto frame = manager.GetSlotPresentation(handle, manager.m_slots[handle.index].state);
    return frame ? frame->candidateFrameExecutionAuthorization : std::nullopt;
  }

  static std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot>
  SemanticGeometryForTesting(const CRenderManager& manager)
  {
    return manager.GetAuthoritativeSemanticGeometry();
  }

  static void PublishPictureBoundContentRequirementForTesting(
      CRenderManager& manager,
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication)
  {
    std::scoped_lock lock(manager.m_rendererLifecycleMutex, manager.m_statelock,
                          manager.m_presentlock);
    manager.m_lastRuntimeContentRequirementPublication = publication;
    manager.m_runtimeContentRequirementPublicationGeneration =
        std::max(manager.m_runtimeContentRequirementPublicationGeneration,
                 publication.publicationGeneration);
  }

  struct VideoOutputPreparationTrace
  {
    bool frameRecord{};
    bool executionLease{};
    bool frameGraphMatches{};
    bool exactTarget{};
    bool targetStructurallyValid{};
    bool targetFactsValid{};
    uint64_t contextGeneration{};
    uint64_t targetContextGeneration{};
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
    int format{-1};
    int colorModel{-1};
    int colorPrimaries{-1};
    int colorTransfer{-1};
    int qualification{-1};
    bool referenceWhiteIsSdr{};
    bool alphaOpaque{};
  };

  static VideoOutputPreparationTrace InspectVideoOutputPreparation(
      const VulkanVideoRenderer& renderer, const RenderFrameHandle& handle)
  {
    VideoOutputPreparationTrace trace;
    const auto key = std::pair{handle.index, handle.generation};
    const auto record = renderer.m_frameOutputPreparation.find(key);
    trace.frameRecord = record != renderer.m_frameOutputPreparation.end();
    const auto lease = renderer.m_frameExecutionLeases.find(key);
    trace.executionLease = lease != renderer.m_frameExecutionLeases.end();
    if (!trace.frameRecord)
      return trace;

    auto* graph = record->second.graph;
    trace.frameGraphMatches = graph && renderer.FrameGraphForOutputPreparation(handle) == graph;
    if (!graph)
      return trace;

    trace.contextGeneration = graph->ExecutionContext().contextGeneration;
    const auto* target = graph->Producer().Publication().FindExact(record->second.source);
    trace.exactTarget = target != nullptr;
    if (!target)
      return trace;

    trace.targetStructurallyValid = target->IsStructurallyValid();
    trace.targetContextGeneration = target->executionContext.contextGeneration;
    trace.targetGeneration = target->targetGeneration;
    trace.imageGeneration = target->imageGeneration;
    trace.format = static_cast<int>(target->format);
    trace.colorModel = static_cast<int>(target->color.model);
    trace.colorPrimaries = static_cast<int>(target->color.primaries);
    trace.colorTransfer = static_cast<int>(target->color.transfer);
    trace.qualification = static_cast<int>(target->color.qualification);
    trace.referenceWhiteIsSdr = target->referenceWhiteIsSdr;
    trace.alphaOpaque = target->alphaOpaque;
    trace.targetFactsValid = KODI::RENDERING::VULKAN::ResolveVulkanVideoRenderTargetPreparationFacts(
                                 target, record->second.source, graph->ExecutionContext(),
                                 record->second.encoding, record->second.outputRange)
                                 .has_value();
    return trace;
  }

  static KODI::VIDEO::PresentationTargetUseQualification InspectCurrentTargetUse(
      const CRenderManager& manager)
  {
    const auto frame = manager.GetCurrentPresentation();
    const auto participant = manager.GetPresentationTargetRealizationObservation();
    const auto target = manager.m_presentationTargetAuthority.Snapshot();
    return KODI::VIDEO::QualifyPresentationTargetUse(
        target, frame.targetUse, participant,
        manager.m_rendererExecutionGeneration);
  }

  struct RenderDispatchTrace
  {
    bool rendererMatches{};
    bool rendererConfigured{};
    bool rendererGuiLayer{};
    bool currentHandleMatches{};
    bool snapshotHandleMatches{};
    bool currentHandleValid{};
    int queueSize{};
    int renderState{};
    int presentStep{};
  };

  static RenderDispatchTrace InspectRenderDispatch(const CRenderManager& manager,
                                                   const VulkanVideoRenderer& renderer,
                                                   const RenderFrameHandle& handle)
  {
    const auto snapshot = manager.GetPresentationSnapshot();
    return {manager.m_pRenderer == &renderer,
            manager.m_renderState == CRenderManager::STATE_CONFIGURED,
            manager.m_pRenderer ? manager.m_pRenderer->IsGuiLayer() : true,
            manager.m_current == handle,
            snapshot.current.handle == handle,
            handle.QueueIndexValid(manager.m_QueueSize),
            manager.m_QueueSize,
            static_cast<int>(manager.m_renderState),
            static_cast<int>(manager.m_presentstep)};
  }

  struct CandidatePreparationTrace
  {
    bool requestPresent{};
    bool requestCurrent{};
    bool requestIntentMatches{};
    bool candidateRecordPresent{};
    uint8_t candidateComponents{};
    bool candidatePrepared{};
    bool candidateCorrelation{};
    bool activationDeferred{};
    bool shadowCommandPresent{};
    bool shadowCommandCandidate{};
    bool shadowCommandPrepared{};
    bool shadowCommandGui{};
    bool mailboxEventPresent{};
    bool mailboxEventCandidate{};
    bool mailboxCommandTransportValid{};
    bool mailboxCommandAuthorizationValid{};
    bool mailboxCommandCandidateScopeMatchesFrame{};
    bool mailboxCommandFrameIdentityMatchesAuthorization{};
    bool mailboxCommandTargetUseMatchesCandidate{};
    bool mailboxEventRequiresPlatformHandoff{};
    size_t mailboxPendingCount{};
  };

  static CandidatePreparationTrace InspectCandidatePreparation(
      const CRenderManager& manager,
      const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope)
  {
    using namespace KODI::VIDEO;
    CandidatePreparationTrace trace;
    {
      std::lock_guard lock(manager.m_rendererLifecycleMutex);
      trace.requestPresent = manager.m_lastVideoOutputPreparationRequest.has_value();
      if (manager.m_lastVideoOutputPreparationRequest)
      {
        const auto& request = *manager.m_lastVideoOutputPreparationRequest;
        trace.requestCurrent = request.IsValid();
        trace.requestIntentMatches =
            request.intentGeneration == scope.intentGeneration &&
            request.sourceIdentity.epoch == scope.sourceIdentity.epoch &&
            request.sourceIdentity.sequence == scope.sourceIdentity.sequence &&
            request.sourceIdentity.timelineGeneration == scope.sourceIdentity.timelineGeneration;
      }
    }
    auto& authority = manager.m_outputPreparationAuthority;
    {
      std::lock_guard lock(authority.m_mutex);
      if (authority.m_candidate)
      {
        trace.candidateRecordPresent = authority.m_candidate->scope == scope;
        if (trace.candidateRecordPresent)
        {
          trace.candidateComponents = static_cast<uint8_t>(
              authority.m_candidate->collector.StoredComponentMask());
          trace.candidatePrepared = authority.m_candidate->prepared.has_value();
          trace.candidateCorrelation = authority.m_candidate->correlation.has_value();
        }
      }
    }
    {
      std::lock_guard lock(manager.m_outputShadowMutex);
      trace.activationDeferred = manager.m_outputAuthorizationMailbox.ActivationDeferred();
      trace.mailboxPendingCount = manager.m_outputAuthorizationMailbox.PendingCount();
      const auto& command = manager.m_outputShadowObserver.CurrentCommand();
      trace.shadowCommandPresent = command.has_value();
      if (command)
      {
        trace.shadowCommandCandidate = command->candidatePreparationScope.has_value();
        trace.shadowCommandPrepared = command->preparation.has_value();
        trace.shadowCommandGui = command->guiPreparation.has_value();
      }
      const auto event = manager.m_outputAuthorizationMailbox.Peek();
      trace.mailboxEventPresent = event.has_value();
      trace.mailboxEventCandidate = event && event->command &&
                                    event->command->candidatePreparationScope.has_value();
      trace.mailboxEventRequiresPlatformHandoff = event && event->requiresPlatformHandoff;
      if (event && event->command)
      {
        const auto& command = *event->command;
        trace.mailboxCommandTransportValid = command.IsTransportValid();
        trace.mailboxCommandAuthorizationValid = command.authorization.IsValid();
        trace.mailboxCommandCandidateScopeMatchesFrame =
            command.candidatePreparationScope && command.candidateFrameAuthorization &&
            HasSameCandidateOutputEnvironment(
                command.candidateFrameAuthorization->candidateScope,
                *command.candidatePreparationScope) &&
            command.candidateFrameAuthorization->frameIdentity.epoch ==
                command.candidatePreparationScope->sourceIdentity.epoch &&
            command.candidateFrameAuthorization->frameIdentity.timelineGeneration ==
                command.candidatePreparationScope->sourceIdentity.timelineGeneration &&
            command.candidateFrameAuthorization->frameIdentity.sequence <=
                command.candidatePreparationScope->sourceIdentity.sequence;
        trace.mailboxCommandFrameIdentityMatchesAuthorization =
            command.candidateFrameAuthorization &&
            command.candidateFrameAuthorization->frameIdentity == command.authorization.identity &&
            command.candidateFrameAuthorization->frameHandle == command.authorization.handle;
        trace.mailboxCommandTargetUseMatchesCandidate =
            command.candidatePreparationScope && command.authorization.targetUse &&
            command.authorization.targetUse->targetGeneration ==
                command.candidatePreparationScope->presentationGeneration &&
            command.authorization.targetUse->targetIdentity ==
                command.candidatePreparationScope->presentationIdentity;
      }
    }
    return trace;
  }

  static bool BindRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    if (!manager.SetRendererForLifecycleTest(renderer, true))
      return false;
    if (renderer)
    {
      renderer->SetSemanticGeometryChangedCallback(
          [&manager](std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> facts)
          { manager.ObserveSemanticGeometryFacts(facts); });
      manager.ObserveSemanticGeometryFacts(renderer->GetSemanticGeometryFacts());
    }
    return true;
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

  static void ConfigureFrameSchedulerForTest(CRenderManager& manager,
                                             const VideoPicture& picture,
                                             float fps)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    manager.m_picture.SetParams(picture);
    manager.m_fps = fps;
    manager.m_orientation = 0;
    manager.m_NumberBuffers = manager.m_QueueSize;
    manager.m_renderState = CRenderManager::STATE_CONFIGURED;
    manager.m_bRenderGUI = true;
    KODI::VIDEO::RendererPresentationCapabilities capabilities;
    capabilities.rendererExecutionGeneration = manager.m_rendererExecutionGeneration;
    manager.m_publishedRendererCapabilities = std::move(capabilities);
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
  static bool ObsoleteCompletionDrained(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteCompletionDrainedLogged;
  }

  static bool ObsoleteCompositionSuppressed(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteCompositionSuppressedLogged;
  }

  static bool ObsoleteGuiContentReleased(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteGuiContentReleased;
  }

  static bool UnsubmittedPresentationRevoked(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_unsubmittedPresentationRevoked;
  }

  static const std::optional<VulkanRuntimeFrameInput::VideoFrame>& PresentedVideoFrame(
      const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_presentedVideoFrame;
  }

  static std::optional<VideoPictureIdentity> PresentedVideoFrameSource(
      const VulkanRuntimeBundle& bundle)
  {
    if (!bundle.m_presentedVideoFrame)
      return std::nullopt;
    return bundle.m_presentedVideoFrame->source;
  }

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

KODI::VIDEO::VideoOutputColorState MakePqOutputState()
{
  KODI::VIDEO::VideoOutputColorState state;
  state.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  state.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  state.renderTarget.peakLuminanceNits = 1000.0F;
  state.renderTarget.luminanceSource = KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  state.outputSignal.decision = KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
  return state;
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

VKAPI_ATTR VkResult VKAPI_CALL PqAndSdrPassThroughSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 2;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_COLOR_SPACE_PASS_THROUGH_EXT};
  formats[1] = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 2;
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
    intent.desiredOutputState = MakePqOutputState();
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
  bool deferNextReady{};
  size_t preparationCount{};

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
    ++preparationCount;
    executor->Drain();
    if (std::exchange(deferNextReady, false))
      return owner;
    if (backend.callbacks.back().Ready() !=
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
      return {};
    executor->Drain();
    return owner;
  }

  bool CompletePending()
  {
    if (backend.callbacks.empty())
      return false;
    executor->Drain();
    if (backend.callbacks.back().Ready() !=
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
      return false;
    executor->Drain();
    return true;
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

TEST(VulkanNativeRuntimeBuilderTest, PreservedPredecessorBackingEvidenceIsExact)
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

TEST(VulkanNativeRuntimeBuilderTest,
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
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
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
  videoInput.videoFrame = MakeCanonicalVideoFrame(bundle, source);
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
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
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
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);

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
     SdrOutputWaitsForCommittedRealizationAndRetriesSameGuiInput)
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
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  input.realizationGeneration = bundle.SwapchainGeneration();
  ASSERT_NE(input.realizationGeneration, 0U);

  EXPECT_EQ(coordinator->Advance(input), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(coordinator->LastAcceptedCompositionMode(), VulkanCompositionMode::GUI_ONLY);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::PENDING);

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  EXPECT_EQ(coordinator->Reconcile(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  EXPECT_EQ(bundle.OutputGraph()->Executor().State(), VulkanSdrOutputExecutorStatus::COMPLETE);
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current().has_value());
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
    input.videoFrame = MakeCanonicalVideoFrame(bundle, source, videoGraph.get());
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
  nextInput.videoFrame = MakeCanonicalVideoFrame(bundle, sourceNext, videoGraph.get());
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
      MakeCanonicalVideoFrame(bundle, sourceNext, videoGraph.get());
  EXPECT_FALSE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  const auto acceptedRuntimeGeneration = geometryOnlyInput.videoFrame->runtimeGeneration;
  geometryOnlyInput.videoFrame->geometry->destination.x1 = 3.0;
  geometryOnlyInput.videoFrame->geometry->destination.x2 = 60.0;
  geometryOnlyInput.videoFrame->placement = *MakeVulkanCompositionVideoPlacement(
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Targets().Extent());
  EXPECT_TRUE(coordinator.HasUnconsumedAcceptedVideoInput(geometryOnlyInput));
  EXPECT_EQ(geometryOnlyInput.videoFrame->runtimeGeneration, acceptedRuntimeGeneration);
  geometryOnlyInput.videoFrame->geometry->destination.x1 = 4.0;
  geometryOnlyInput.videoFrame->geometry->destination.x2 = 61.0;
  geometryOnlyInput.videoFrame->placement = *MakeVulkanCompositionVideoPlacement(
      *geometryOnlyInput.videoFrame->geometry, bundle.CompositionGraph()->Targets().Extent());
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
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    // Reconcile the producer submission in isolation. Advancing the whole
    // runtime here while no video frame is published legitimately schedules
    // GUI_ONLY PQ work, which owns the composition target and is unrelated to
    // the VIDEO_GUI composition being qualified below.
    static_cast<void>(bundle.VideoGraph()->ReconcilePendingSubmission());
  }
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

  const VulkanRuntimeFrameInput::VideoFrame videoFrame = MakeCanonicalVideoFrame(bundle, source);
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, videoFrame));

  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(bundle.GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(bundle.FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_EQ(bundle.CompositionGraph()->Targets().State(0),
            VulkanCompositionTargetSlotState::FREE);
  EXPECT_FALSE(bundle.PqOutputGraph()->Publication().HasCurrent());
  EXPECT_EQ(state.pqOutputDrawCalls, 0U);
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
  const auto* exactVideoTarget = bundle.VideoGraph()->Producer().Publication().FindExact(source);
  ASSERT_TRUE(exactVideoTarget);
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
  EXPECT_EQ(pqOutput->videoSourceIdentity, source);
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
    ASSERT_FALSE(bundle.VideoGraph()->Producer().HasActiveTransaction());
    ASSERT_NE(bundle.VideoGraph()->Producer().Publication().FindExact(source), nullptr);
    const VulkanRuntimeFrameInput::VideoFrame videoFrame =
        MakeCanonicalVideoFrame(bundle, source);
    ASSERT_TRUE(videoFrame.geometry);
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

TEST(VulkanNativeRuntimeBuilderTest,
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
  snapshots.display.hdrEnabled = true;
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

TEST(VulkanNativeRuntimeBuilderTest, InitialForcedHdrRequestFailsWhenCapabilityIsUnsupported)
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

TEST(VulkanNativeRuntimeBuilderTest, InitialForcedHdrRequestFailsWhenCapabilityRemainsUnknown)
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

void RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(
    int shutdownRace, bool qualifyNativeVideoAdmission = false, bool initialPqStartup = false,
    bool initialTargetGenerationAhead = false,
    bool refreshVideoIntentBeforeFirstCurrent = false,
    bool omitProcessingIntentForLivenessTest = false,
    bool sameIntentGenerationRefresh = false,
    bool continueAfterIntentRefresh = false,
    bool changeTargetContractForRefresh = false,
    bool stopAfterVideoCandidateArm = false,
    bool deferCandidateDescriptionReady = false,
    bool advanceIntentAfterFrameAdmission = false)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  VTEST::NativeGraphState state;
  VTEST::g_nativeGraphState = &state;
  VTEST::g_state = &state.draw;
  VideoGraphAttachState admissionState;
  struct AdmissionStateReset
  {
    bool armed{};
    ~AdmissionStateReset()
    {
      if (armed)
        g_videoGraphAttachState = nullptr;
    }
  } admissionStateReset;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  CScopedApplicationPresentationPolicy applicationPolicyScope(system.SupportsHDRGuiOutput());
  auto& applicationPolicy = applicationPolicyScope.Get();
  const auto startupRequest = initialPqStartup
                                  ? applicationPolicy
                                        .SetGuiOutputMode(GuiOutputMode::HDR,
                                                          HDRGuiOutputCapability::UNKNOWN)
                                        .request
                                  : applicationPolicy
                                        .SetGuiOutputMode(GuiOutputMode::SDR,
                                                          system.SupportsHDRGuiOutput())
                                        .request;
  ASSERT_TRUE(startupRequest.IsValid());
  ASSERT_EQ(startupRequest.domain,
            initialPqStartup ? RuntimeOutputDomain::HDR : RuntimeOutputDomain::SDR);
  ASSERT_EQ(startupRequest.participants, RuntimeOutputParticipants::GUI_ONLY);
  system.OnRuntimeOutputRequestChanged(startupRequest);
  auto recipe = VTEST::GuiOnlyRecipe();
  // Keep the runtime-owned composition pool generation distinct from the first runtime
  // generation so the joined retirement assertions can detect accidental identity-domain reuse.
  recipe.compositionPoolGeneration = 47;

  DisplayCapabilityQuery displayQuery{DisplayCapabilityQueryStatus::AVAILABLE};
  displayQuery.capabilities.SetHDR10();
  WaylandVulkanOutputRealizationTestAccess::SetDisplayCapabilityQueryForTesting(system,
                                                                                displayQuery);
  WaylandVulkanOutputRealizationTestAccess::SetImageDescriptionPlatformAvailableForTesting(
      system, true);
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.display.hdrEnabled = true;
  snapshots.display.pqBt2020 = true;
  snapshots.display.peakLuminanceNits = 1000.0F;
  snapshots.display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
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
  if (initialPqStartup)
  {
    ASSERT_EQ(system.GetHDRGuiOutputCapability(), HDRGuiOutputCapability::SUPPORTED);
    EXPECT_EQ(applicationPolicy.SetGuiOutputMode(GuiOutputMode::HDR,
                                                  system.GetHDRGuiOutputCapability())
                   .request,
              startupRequest);
  }

  auto nativeSnapshot = VTEST::GuiOnlySnapshot(recipe, 1);
  if (initialTargetGenerationAhead)
    nativeSnapshot.geometry.generation = PresentationGeneration{2};
  auto nativeApis = VTEST::NativeApis();
  nativeApis.surfaceFacts.getFormats = PqAndSdrPassThroughSurfaceFormats;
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

  // Enter startup through the production generation controller. The initial no-predecessor
  // route must acquire a one-shot FPA, but neither runtime commitment nor FPA creation is
  // physical-current evidence.
  const WaylandNativeSurfaceSnapshot initialSurface{
      nativeSnapshot.display, nativeSnapshot.surface, nativeSnapshot.surfaceIdentity,
      nativeSnapshot.geometry, std::nullopt, 0};
  if (initialTargetGenerationAhead)
  {
    ASSERT_TRUE(initialPqStartup);
    // Advance only PTA's independent target-generation clock with two cancelled observations;
    // keep output policy and candidate construction on the real initial-PQ path.
    const PresentationTargetOutputProjection sdrOutput{
        OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
        OutputColorRange::FULL, OutputEncoding::SDR_BT709};
    const auto alpha = BuildPresentationTargetFormatAlphaRequirements(sdrOutput);
    ASSERT_TRUE(alpha);
    for (std::uint64_t drawable = 50; drawable < 52; ++drawable)
    {
      const auto identity = BuildPresentationTargetIdentity(
          nativeSnapshot.surfaceIdentity, PresentationDrawableGeneration{drawable}, sdrOutput,
          *alpha);
      ASSERT_TRUE(identity);
      const auto generation = system.GetPresentationTargetAuthority().BeginPreparing(*identity);
      ASSERT_TRUE(generation);
      ASSERT_EQ(system.GetPresentationTargetAuthority().CancelPreparing(*generation, *identity),
                PresentationTargetCoordinatorResult::ACCEPTED);
    }
    ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::PQ,
                                                       OutputColorPrimaries::BT2020));
    ASSERT_EQ(system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity,
                                                  nativeSnapshot.drawableGeneration),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto pqTarget = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(pqTarget.preparing);
    ASSERT_EQ(pqTarget.preparing->generation.value, 3U);
    EXPECT_EQ(pqTarget.preparing->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
    ASSERT_TRUE(nativeSnapshot.geometry.generation);
    EXPECT_EQ(nativeSnapshot.geometry.generation->value, 2U);
    EXPECT_NE(pqTarget.preparing->generation.value,
              nativeSnapshot.geometry.generation->value)
        << "PTA target and native geometry use independent generation authorities";
  }
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::PrepareInitialRuntimeOutputRequest(
      system, initialSurface, recipe));
  EXPECT_EQ(recipe.runtimeOutputRequest, startupRequest);
  EXPECT_EQ(recipe.outputPolicy.encoding,
            initialPqStartup ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR);
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallRuntimeControllerWithRecipe(
      system, recipe));
  std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> startupFpa;
  VulkanRuntimeGenerationProgress startupProgress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int attempt = 0; attempt < 96 && !startupFpa; ++attempt)
  {
    startupProgress =
        WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
    startupFpa =
        WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
    ASSERT_NE(startupProgress, VulkanRuntimeGenerationProgress::UNAVAILABLE)
        << "initial runtime progression failed before FPA publication: "
        << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                : "no output-resolver reason")
        << " detail="
        << WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureDetail(system);
  }
  ASSERT_TRUE(startupFpa) << "initial candidate did not receive exact no-predecessor FPA";
  ASSERT_TRUE(startupFpa->IsValid());
  EXPECT_EQ(startupFpa->provenance,
            VulkanRuntimeGenerationController::FirstPresentationProvenance::
                INITIAL_NO_PREDECESSOR);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *startupFpa));
  auto* const activeRuntime =
      WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
  ASSERT_NE(activeRuntime, nullptr);
  EXPECT_TRUE(activeRuntime->IsActive());
  const auto beforePresentedBaseline = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(beforePresentedBaseline.active);
  ASSERT_TRUE(beforePresentedBaseline.preparing);
  EXPECT_EQ(beforePresentedBaseline.preparing->identity,
            activeRuntime->OutputPresentationTargetIdentity());

  if (initialPqStartup)
  {
    ASSERT_TRUE(activeRuntime->PqOutputGraph());
    EXPECT_FALSE(activeRuntime->HasCompletedPqOutputForPresentation());
    ASSERT_TRUE(activeRuntime->GuiGraph());
    EXPECT_FALSE(activeRuntime->GuiGraph()->Frame().HasDefinedContent())
        << "cold initial PQ topology must begin with an unmaterialized GUI pool";
    EXPECT_EQ(activeRuntime->OutputPolicy()->encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(activeRuntime->OutputPresentationTargetIdentity(),
              startupFpa->candidateTarget.identity);
    EXPECT_EQ(activeRuntime->OutputPresentationTargetGeneration(),
              startupFpa->candidateTarget.generation.value);
    ASSERT_TRUE(activeRuntime->RealizationKey());
    EXPECT_EQ(activeRuntime->RealizationKey()->presentation,
              *nativeSnapshot.geometry.generation);
    EXPECT_EQ(activeRuntime->RealizationKey()->surface,
              startupFpa->candidateTarget.identity.surface);
    EXPECT_EQ(activeRuntime->RealizationKey()->drawable,
              startupFpa->candidateTarget.identity.drawable);
    EXPECT_NE(activeRuntime->RealizationKey()->presentation.value,
              startupFpa->candidateTarget.generation.value)
        << "geometry presentation generation must not be equated with PTA target generation";
    ASSERT_TRUE(activeRuntime->WaylandTarget());
    EXPECT_EQ(activeRuntime->WaylandTarget()->Target().Identity().presentationGeneration,
              startupFpa->candidateTarget.generation.value);
    EXPECT_FALSE(beforePresentedBaseline.active);
    EXPECT_FALSE(beforePresentedBaseline.retiring);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
              VulkanRuntimeGenerationController::FirstPresentationAttemptState::READY);
    EXPECT_EQ(state.presents, 0U);
    const auto swapchainsBeforeGuiPq = state.swapchainCreates;
    WaylandVulkanOutputRealizationTestAccess::UseProductionBaseRenderForTesting(system);

    if (shutdownRace == 13 || shutdownRace == 14 || shutdownRace == 15)
    {
      // Hold the initial GUI materialization completion, then supersede its exact drawable while
      // the submitted pool transaction is still pending.
      state.autoComplete = false;
      auto* const obsoleteRuntime = activeRuntime;
      const auto obsoleteOwner = obsoleteRuntime->OwnerInstanceIdentity();
      const auto obsoleteGeneration = obsoleteRuntime->Generation();
      const auto obsoletePoolGeneration =
          obsoleteRuntime->GuiGraph()->Targets().PoolGeneration();
      const uint64_t signalBeforeMaterialization = state.lastTimelineSignalValue;
      ASSERT_TRUE(system.BeginRender())
          << "production BeginRender should submit the cold GUI materialization";
      ASSERT_TRUE(system.EndRender());
      ASSERT_GT(state.lastTimelineSignalValue, signalBeforeMaterialization);
      const auto materializationSignal = state.lastTimelineSignalValue;
      EXPECT_LT(state.completedValue, materializationSignal);
      EXPECT_FALSE(obsoleteRuntime->GuiGraph()->Frame().HasDefinedContent());
      EXPECT_FALSE(obsoleteRuntime->HasCompletedPqOutputForPresentation());

      uint64_t obsoleteCompositionSignal{};
      if (shutdownRace == 14 || shutdownRace == 15)
      {
        state.completedValue = materializationSignal;
        ASSERT_EQ(obsoleteRuntime->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
        ASSERT_TRUE(obsoleteRuntime->GuiGraph()->Frame().HasDefinedContent());
        ASSERT_TRUE(obsoleteRuntime->GuiGraph()->Frame().HasUnconsumedCompletedLease());
        if (shutdownRace == 15)
        {
          auto obsoleteGuiInput = GuiOnlyFrameInput(*obsoleteRuntime);
          ASSERT_TRUE(obsoleteRuntime->OutputEnvironment());
          obsoleteGuiInput.guiReferenceWhiteNits =
              obsoleteRuntime->OutputEnvironment()->guiReferenceWhiteNits;
          ASSERT_EQ(obsoleteRuntime->FrameCoordinator()->Advance(obsoleteGuiInput),
                    VulkanRuntimeFrameCoordinatorStatus::PENDING);
          obsoleteCompositionSignal = state.lastTimelineSignalValue;
          ASSERT_GT(obsoleteCompositionSignal, materializationSignal)
              << "obsolete composition must have a distinct submitted completion token";
        }
      }

      const auto obsoleteTarget = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(obsoleteTarget.preparing);
      const PresentationDrawableGeneration drawableD2{
          obsoleteTarget.preparing->identity.drawable.value + 1};
      const PresentationGeometry geometryD2{
          nativeSnapshot.geometry.logicalSurfaceExtent, nativeSnapshot.geometry.logicalSurfaceExtent,
          nativeSnapshot.geometry.configuredExtent, nativeSnapshot.geometry.scale + 0.25,
          PresentationGeneration{nativeSnapshot.geometry.generation->value + 1}, drawableD2};
      WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
          system, nativeSnapshot.surfaceIdentity, geometryD2);
      auto nativeSnapshotD2 = nativeSnapshot;
      nativeSnapshotD2.geometry = geometryD2;
      nativeSnapshotD2.drawableGeneration = drawableD2;
      nativeSnapshotD2.guiExtent = {
          static_cast<uint32_t>(geometryD2.drawableExtent.Width()),
          static_cast<uint32_t>(geometryD2.drawableExtent.Height())};
      WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
          system, nativeSnapshotD2);
      ASSERT_EQ(system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity, drawableD2),
                PresentationTargetCoordinatorResult::ACCEPTED);
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
                       system));
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                VulkanRuntimeGenerationController::FirstPresentationAttemptState::ABANDONED);
      EXPECT_EQ(state.presents, 0U);

      // The next ordinary owner-thread progression revokes execution and enters QUIESCING while
      // the old materialization is still pending.
      if (shutdownRace == 15)
        state.completedValue = obsoleteCompositionSignal;
      else
        state.completedValue = materializationSignal;
      if (system.BeginRender())
      {
        ASSERT_TRUE(system.EndRender());
      }
      ASSERT_EQ(obsoleteRuntime->State(), VulkanRuntimeState::QUIESCING);
      ASSERT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
                nullptr);
      ASSERT_EQ(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system),
                VulkanRuntimeGenerationState::State::QUIESCING);

      // The fake timeline is monotonic: when A already submitted composition, completing that
      // later token also completes the earlier materialization token. Its result must still be
      // drained for retirement, never used for PQ output or presentation.
      std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> d2Fpa;
      VulkanRuntimeBundle* obsoleteStillOwned{};
      for (unsigned int attempt = 0; attempt < 96 && !d2Fpa; ++attempt)
      {
        const bool began = system.BeginRender();
        if (began)
        {
          ASSERT_TRUE(system.EndRender());
        }
        auto* currentBundle =
            WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system);
        auto* retainedBundle = WaylandVulkanOutputRealizationTestAccess::RetainedRuntime(system);
        obsoleteStillOwned = currentBundle &&
                                     currentBundle->OwnerInstanceIdentity() == obsoleteOwner &&
                                     currentBundle->Generation() == obsoleteGeneration
                                 ? currentBundle
                             : retainedBundle && retainedBundle->OwnerInstanceIdentity() == obsoleteOwner &&
                                     retainedBundle->Generation() == obsoleteGeneration
                                 ? retainedBundle
                                 : nullptr;
        d2Fpa = WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
        const auto controllerState =
            WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
        ASSERT_TRUE(controllerState);
        ASSERT_NE(*controllerState, VulkanRuntimeGenerationState::State::UNAVAILABLE)
            << "latest drawable successor progression failed";
        if (obsoleteStillOwned)
        {
          EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeBundleTestAccess::ObsoleteCompletionDrained(
              *obsoleteStillOwned));
          EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeBundleTestAccess::ObsoleteCompositionSuppressed(
              *obsoleteStillOwned));
          EXPECT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeBundleTestAccess::ObsoleteGuiContentReleased(
              *obsoleteStillOwned));
          EXPECT_FALSE(obsoleteStillOwned->HasCompletedPqOutputForPresentation());
          EXPECT_FALSE(obsoleteStillOwned->PqOutputGraph()->Publication().Current());
        }
      }

      auto* const d2Runtime =
          WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
      ASSERT_TRUE(d2Fpa)
          << "latest drawable did not reach an exact FPA; controllerState="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                  ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                         RuntimeControllerState(system))
                  : -1)
          << " admitted="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerAdmittedGeneration(system)
          << " retained="
          << (WaylandVulkanOutputRealizationTestAccess::RetainedRuntime(system)
                  ? WaylandVulkanOutputRealizationTestAccess::RetainedRuntime(system)->Generation()
                  : 0)
          << " lastFailure="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
                 system)
          << ':'
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureCode(
                 system)
          << " currentRuntimeState="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                         RuntimeControllerBundle(system)->State())
                  : -1)
          << " supersessionRevoked="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
              KODI::RENDERING::VULKAN::TEST::VulkanRuntimeBundleTestAccess::
                  UnsubmittedPresentationRevoked(*WaylandVulkanOutputRealizationTestAccess::
                                                      RuntimeControllerBundle(system)))
          << " currentLocalQuiescent="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
              WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ->IsLocallyQuiescent())
          << " currentOwnershipEmpty="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
              WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ->ObserveOutstandingOwnership()
                  .Empty())
          << " ownership(gui/composition/output/presentation/video)="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ->ObserveOutstandingOwnership()
                  .gui)
          << '/'
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                 ->ObserveOutstandingOwnership()
                 .composition
          << '/'
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                 ->ObserveOutstandingOwnership()
                 .output
          << '/'
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                 ->ObserveOutstandingOwnership()
                 .presentation
          << '/'
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                 ->ObserveOutstandingOwnership()
                 .video
          << " guiFrameState="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
                      WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                          ->GuiGraph()
                  ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                         RuntimeControllerBundle(system)
                                             ->GuiGraph()
                                             ->Frame()
                                             .State())
                  : -1)
          << " guiSlotCount="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
                      WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                          ->GuiGraph()
                  ? WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                        ->GuiGraph()
                        ->Targets()
                        .SlotCount()
                  : 0)
          << " guiSlot0State="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
                      WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                          ->GuiGraph()
                  ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                         RuntimeControllerBundle(system)
                                             ->GuiGraph()
                                             ->Targets()
                                             .State(0))
                  : -1)
          << " pqPublication="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system) &&
              WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ->PqOutputGraph() &&
              WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system)
                  ->PqOutputGraph()
                  ->Publication()
                  .Current());
      ASSERT_NE(d2Runtime, nullptr);
      EXPECT_NE(d2Runtime->OwnerInstanceIdentity(), obsoleteOwner);
      EXPECT_NE(std::make_pair(d2Runtime->OwnerInstanceIdentity(), d2Runtime->Generation()),
                std::make_pair(obsoleteOwner, obsoleteGeneration))
          << "runtime generation numbers are owner-scoped, not globally monotonic";
      ASSERT_TRUE(d2Runtime->RealizationKey());
      EXPECT_EQ(d2Runtime->RealizationKey()->drawable, drawableD2);
      EXPECT_EQ(d2Runtime->OutputPresentationTargetIdentity(), d2Fpa->candidateTarget.identity);
      EXPECT_EQ(d2Runtime->OutputPresentationTargetGeneration(),
                d2Fpa->candidateTarget.generation.value);
      ASSERT_TRUE(d2Runtime->GuiGraph());
      EXPECT_NE(std::make_pair(d2Runtime->OwnerInstanceIdentity(),
                               d2Runtime->GuiGraph()->Targets().PoolGeneration()),
                std::make_pair(obsoleteOwner, obsoletePoolGeneration))
          << "GUI pool generation numbers are owner-scoped";
      EXPECT_FALSE(d2Runtime->GuiGraph()->Frame().HasDefinedContent())
          << "D2 must materialize into its own fresh GUI pool";
      EXPECT_EQ(state.presents, 0U);

      state.autoComplete = true;
      for (unsigned int attempt = 0;
           attempt < 96 && !d2Runtime->HasCompletedPqOutputForPresentation(); ++attempt)
      {
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
        const bool began = system.BeginRender();
        if (began)
        {
          ASSERT_TRUE(system.EndRender());
        }
      }
      EXPECT_TRUE(d2Runtime->GuiGraph()->Frame().HasDefinedContent());
      EXPECT_TRUE(d2Runtime->HasCompletedPqOutputForPresentation());
      EXPECT_EQ(d2Runtime->FrameCoordinator()->LastAcceptedCompositionMode(),
                VulkanCompositionMode::GUI_ONLY);
      EXPECT_EQ(state.swapchainCreates, swapchainsBeforeGuiPq + 1)
          << "only the exact D2 successor may create the replacement drawable swapchain";

      constexpr uint64_t d2FeedbackId = 7132;
      uint64_t associatedFeedbackId{};
      uint64_t associatedAuthority{};
      ASSERT_NE(d2Runtime->CandidateImageDescription(), nullptr);
      const auto d2DescriptionIdentity =
          d2Runtime->CandidateImageDescription()->GetSnapshot().identity;
      std::optional<WaylandCandidateImageDescriptionIdentity> d2DescriptionAttached;
      std::optional<WaylandCandidateImageDescriptionIdentity> d2DescriptionCleared;
      WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
          system,
          [](bool requestFeedback, bool) { return requestFeedback ? d2FeedbackId : 0; },
          [&associatedFeedbackId, &associatedAuthority](uint64_t id, uint64_t authority) {
            associatedFeedbackId = id;
            associatedAuthority = authority;
            return id == d2FeedbackId && authority != 0;
          },
          [](uint64_t id, uint64_t authority) { return id != 0 && authority != 0; },
          [&d2DescriptionAttached, &d2DescriptionIdentity](const auto& identity) {
            d2DescriptionAttached = identity;
            return identity == d2DescriptionIdentity;
          },
          [&d2DescriptionCleared](const auto& identity) {
            d2DescriptionCleared = identity;
            return true;
          });
      WaylandVulkanOutputRealizationTestAccess::SetMainSurfaceCommitForTesting(system, [] {});
      const auto presentCountBeforeD2 = state.presents;
      for (unsigned int attempt = 0; attempt < 3 &&
                                  state.presents == presentCountBeforeD2;
           ++attempt)
      {
        system.PresentRender(true, false);
        descriptionHarness->executor->Drain();
      }
      EXPECT_EQ(state.presents, presentCountBeforeD2 + 1);
      EXPECT_EQ(associatedFeedbackId, d2FeedbackId);
      EXPECT_EQ(associatedAuthority, d2Fpa->feedbackProvenanceIdentity);
      EXPECT_EQ(d2DescriptionAttached, d2DescriptionIdentity);
      EXPECT_EQ(d2DescriptionCleared, d2DescriptionIdentity);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                VulkanRuntimeGenerationController::FirstPresentationAttemptState::SUBMITTED);
      const auto beforeD2Presented = system.GetPresentationTargetAuthority().Snapshot();
      EXPECT_FALSE(beforeD2Presented.active);
      ASSERT_TRUE(beforeD2Presented.preparing);
      EXPECT_EQ(beforeD2Presented.preparing->identity, d2Fpa->candidateTarget.identity);

      WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
          system, {d2FeedbackId, d2Fpa->feedbackProvenanceIdentity,
                   CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                   16666667, 1});
      const bool beganAfterD2Feedback = system.BeginRender();
      if (beganAfterD2Feedback)
      {
        ASSERT_TRUE(system.EndRender());
      }
      const auto afterD2Presented = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(afterD2Presented.active)
          << "exact D2 PRESENTED was not promoted: attempt="
          << static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                  FirstPresentationAttemptStatus(system))
          << " outcome="
          << (WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system)
                  ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                         FirstPresentationOutcome(system))
                  : -1)
          << " consumed="
          << WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(system)
          << " rejection="
          << WaylandVulkanOutputRealizationTestAccess::PhysicalPromotionRejection(system)
          << " pending=" << afterD2Presented.preparing.has_value()
          << " authorityCurrent="
          << WaylandVulkanOutputRealizationTestAccess::
                 IsPendingFirstPresentationAuthorityCurrent(system, *d2Fpa)
          << " claimed="
          << WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(system)
          << " currentRuntimeMatches="
          << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system) ==
              d2Runtime)
          << " controllerState="
          << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                  ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                         RuntimeControllerState(system))
                  : -1);
      EXPECT_FALSE(afterD2Presented.preparing);
      EXPECT_EQ(afterD2Presented.active->identity, d2Fpa->candidateTarget.identity);
      EXPECT_EQ(afterD2Presented.active->generation, d2Fpa->candidateTarget.generation);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
                d2Runtime);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                VulkanRuntimeGenerationController::FirstPresentationAttemptState::PRESENTED);
      EXPECT_TRUE(
          WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(system));
      return;
    }

    for (unsigned int attempt = 0;
         attempt < 96 && !activeRuntime->HasCompletedPqOutputForPresentation(); ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      ASSERT_TRUE(system.BeginRender())
          << "production-facing BeginRender must admit the INITIAL_HELD execution runtime";
      ASSERT_TRUE(system.EndRender());
    }
    EXPECT_TRUE(activeRuntime->GuiGraph()->Frame().HasDefinedContent());
    EXPECT_TRUE(activeRuntime->HasCompletedPqOutputForPresentation())
        << "first-class GUI-only PQ must materialize GUI, compose and complete PQ output";
    ASSERT_TRUE(activeRuntime->PqOutputGraph()->Publication().Current());
    EXPECT_EQ(activeRuntime->PqOutputGraph()->Publication().Current()->candidate,
              activeRuntime->OwnerInstanceIdentity());
    EXPECT_EQ(activeRuntime->PqOutputGraph()->Publication().Current()->runtimeGeneration,
              activeRuntime->Generation());
    EXPECT_EQ(activeRuntime->FrameCoordinator()->LastAcceptedCompositionMode(),
              VulkanCompositionMode::GUI_ONLY);
    const auto afterGuiPq = system.GetPresentationTargetAuthority().Snapshot();
    EXPECT_FALSE(afterGuiPq.active);
    ASSERT_TRUE(afterGuiPq.preparing);
    EXPECT_EQ(afterGuiPq.preparing->generation, beforePresentedBaseline.preparing->generation);
    EXPECT_EQ(afterGuiPq.preparing->identity, beforePresentedBaseline.preparing->identity);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_EQ(state.swapchainCreates, swapchainsBeforeGuiPq);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *startupFpa));
    if (shutdownRace == 11 || shutdownRace == 12)
    {
      // PQ uses its dedicated presentation graph; the first target can therefore be superseded
      // after the FPA was claimed. Only the no-feedback/no-submit case is revocable.
      ASSERT_TRUE(activeRuntime->PqOutputGraph()->Publication().Current());
      const bool submitted = shutdownRace == 12;
      WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
          system, [](bool, bool) { return uint64_t{0}; },
          [](uint64_t, uint64_t) { return false; },
          [](uint64_t, uint64_t) { return true; }, {}, {});
      system.PresentRender(true, false);
      EXPECT_EQ(state.presents, 0U);
      EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
          system));
      if (submitted)
      {
        ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::MarkFirstPresentationSubmitted(
            system, 71, startupFpa->feedbackProvenanceIdentity));
      }
      EXPECT_EQ(
          WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
          submitted ? VulkanRuntimeGenerationController::FirstPresentationAttemptState::SUBMITTED
                    : VulkanRuntimeGenerationController::FirstPresentationAttemptState::READY);

      const PresentationDrawableGeneration drawableD2{
          startupFpa->candidateTarget.identity.drawable.value + 1};
      const PresentationGeometry geometryD2{
          nativeSnapshot.geometry.logicalSurfaceExtent,
          nativeSnapshot.geometry.logicalSurfaceExtent,
          nativeSnapshot.geometry.configuredExtent, nativeSnapshot.geometry.scale + 0.25,
          PresentationGeneration{startupFpa->candidateTarget.generation.value + 1}, drawableD2};
      WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
          system, nativeSnapshot.surfaceIdentity, geometryD2);
      auto nativeSnapshotD2 = nativeSnapshot;
      nativeSnapshotD2.geometry = geometryD2;
      nativeSnapshotD2.drawableGeneration = drawableD2;
      nativeSnapshotD2.guiExtent = {
          static_cast<uint32_t>(geometryD2.drawableExtent.Width()),
          static_cast<uint32_t>(geometryD2.drawableExtent.Height())};
      WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
          system, nativeSnapshotD2);
      const auto supersession =
          system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity, drawableD2);
      if (submitted)
      {
        EXPECT_EQ(supersession, PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
        EXPECT_TRUE(activeRuntime->PqOutputGraph()->Publication().Current());
        EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
            system, *startupFpa));
        const auto stillPending =
            WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
        ASSERT_TRUE(stillPending);
        EXPECT_EQ(stillPending->feedbackProvenanceIdentity,
                  startupFpa->feedbackProvenanceIdentity);
        EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                  VulkanRuntimeGenerationController::FirstPresentationAttemptState::SUBMITTED);
        return;
      }
      ASSERT_EQ(supersession, PresentationTargetCoordinatorResult::ACCEPTED);
      EXPECT_FALSE(activeRuntime->PqOutputGraph()->Publication().Current())
          << "the exact completed PQ output for the superseded, unsubmitted target must release "
             "its target lease before runtime quiescence";
      const auto superseded = system.GetPresentationTargetAuthority().Snapshot();
      EXPECT_FALSE(superseded.active);
      ASSERT_TRUE(superseded.preparing);
      EXPECT_EQ(superseded.preparing->identity.drawable, drawableD2);
      EXPECT_NE(superseded.preparing->generation, startupFpa->candidateTarget.generation);
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
          system, *startupFpa));
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system),
                std::nullopt);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
                VulkanRuntimeGenerationController::FirstPresentationAttemptState::ABANDONED);
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
          system));

      std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> d2Fpa;
      VulkanRuntimeGenerationProgress d2Progress = VulkanRuntimeGenerationProgress::WAITING;
      for (unsigned int attempt = 0; attempt < 96 && !d2Fpa; ++attempt)
      {
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
        const bool began = system.BeginRender();
        if (began)
        {
          ASSERT_TRUE(system.EndRender());
        }
        d2Progress = WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
        ASSERT_NE(d2Progress, VulkanRuntimeGenerationProgress::UNAVAILABLE)
            << "fresh PQ drawable candidate failed before obtaining exact first-present authority";
        d2Fpa =
            WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      }
      const auto* const latestRuntime =
          WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
      auto* const controllerRuntime =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerBundle(system);
      const auto latestSnapshot = system.AcquireSnapshot();
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      const auto stagedProgression =
          WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system);
      const auto quiescingOwnership = controllerRuntime
                                          ? controllerRuntime->ObserveOutstandingOwnership()
                                          : VulkanRuntimeOutstandingOwnership{};
      ASSERT_TRUE(d2Fpa)
          << "fresh PQ drawable did not obtain an exact initial FPA; progress="
          << static_cast<int>(d2Progress) << " runtime="
          << (latestRuntime ? latestRuntime->Generation() : 0) << " runtimeState="
          << (latestRuntime ? static_cast<int>(latestRuntime->State()) : -1) << " runtimeDrawable="
          << (latestRuntime && latestRuntime->RealizationKey()
                  ? latestRuntime->RealizationKey()->drawable.value
                  : 0)
          << " snapshotDrawable="
          << (latestSnapshot ? latestSnapshot->drawableGeneration.value : 0)
          << " state=" << (controllerState ? static_cast<int>(*controllerState) : -1)
          << " admitted="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerAdmittedGeneration(system)
          << " latest="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLatestRequestedGeneration(
                 system)
          << " lastFailure="
          << (WaylandVulkanOutputRealizationTestAccess::LastRuntimeProgressFailureReason(system)
                  ? WaylandVulkanOutputRealizationTestAccess::LastRuntimeProgressFailureReason(system)
                  : "none")
          << " retainedRuntime="
          << (WaylandVulkanOutputRealizationTestAccess::RetainedRuntime(system)
                  ? WaylandVulkanOutputRealizationTestAccess::RetainedRuntime(system)->Generation()
                  : 0)
          << " outputRequestMatchesRecipe="
          << WaylandVulkanOutputRealizationTestAccess::CurrentRuntimeOutputRequestMatchesRecipe(
                 system)
          << " controllerRuntime="
          << (controllerRuntime ? controllerRuntime->Generation() : 0)
          << " controllerRuntimeState="
          << (controllerRuntime ? static_cast<int>(controllerRuntime->State()) : -1)
          << " controllerRuntimeQuiescent="
          << (controllerRuntime ? controllerRuntime->IsLocallyQuiescent() : false)
          << " outstanding(gui/composition/output/presentation/video)="
          << quiescingOwnership.gui << '/' << quiescingOwnership.composition << '/'
          << quiescingOwnership.output << '/' << quiescingOwnership.presentation << '/'
          << quiescingOwnership.video
          << " foundationQuiescent="
          << (controllerRuntime ? controllerRuntime->IsSharedFoundationQuiescent() : false)
          << " pqGraphOwnership(targets/executorLease/executorResult/publication)="
          << (controllerRuntime && controllerRuntime->PqOutputGraph()
                  ? controllerRuntime->PqOutputGraph()->Targets().HasOutstandingOwnership()
                  : false)
          << '/'
          << (controllerRuntime && controllerRuntime->PqOutputGraph()
                  ? controllerRuntime->PqOutputGraph()->Executor().HasOutputLease()
                  : false)
          << '/'
          << (controllerRuntime && controllerRuntime->PqOutputGraph()
                  ? controllerRuntime->PqOutputGraph()->Executor().HasCompletedResult()
                  : false)
          << '/'
          << (controllerRuntime && controllerRuntime->PqOutputGraph()
                  ? controllerRuntime->PqOutputGraph()->Publication().HasCurrent()
                  : false)
          << " pendingFpa="
          << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
                 .has_value()
          << " activationPhase="
          << (WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system)
                  ? static_cast<int>(
                        *WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system))
                  : -1)
          << " staged="
          << (WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system)
                  ? WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system)->Generation()
                  : 0)
          << " stagedExists=" << stagedProgression.staged
          << " stagedStale=" << stagedProgression.stale
          << " resolveFailure="
          << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  : "none");
      EXPECT_NE(d2Fpa->feedbackProvenanceIdentity, startupFpa->feedbackProvenanceIdentity);
      EXPECT_NE(d2Fpa->candidateRuntime, startupFpa->candidateRuntime);
      EXPECT_EQ(d2Fpa->candidateTarget.identity.drawable, drawableD2);
      EXPECT_EQ(d2Fpa->candidateTarget.generation, superseded.preparing->generation);
      EXPECT_EQ(state.presents, 0U);
      return;
    }
    return;
  }

  ASSERT_TRUE(SubmitEmptyGuiFrame(*activeRuntime));
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(activeRuntime->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(activeRuntime->FrameCoordinator()->Advance(GuiOnlyFrameInput(*activeRuntime)),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  for (unsigned int attempt = 0;
       attempt < 32 && !activeRuntime->OutputGraph()->Publication().Current(); ++attempt)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    activeRuntime->ProgressNativeFrameWork();
    static_cast<void>(activeRuntime->FrameCoordinator()->Reconcile());
  }
  ASSERT_TRUE(activeRuntime->OutputGraph()->Publication().Current())
      << "initial GUI-only candidate must produce an output before first present";

  if (shutdownRace == 9 || shutdownRace == 10)
  {
    // PresentRender claims the real no-predecessor FPA before it can allocate a Wayland feedback
    // ID. A zero ID means no native presentation was submitted, so an authoritative drawable
    // advance must still be able to revoke this claimed-but-unsubmitted authority.
    WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
        system, [](bool, bool) { return uint64_t{0}; },
        [](uint64_t, uint64_t) { return false; },
        [](uint64_t, uint64_t) { return true; }, {}, {});
    system.PresentRender(true, false);
    EXPECT_EQ(state.presents, 0U);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
        system));
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
              VulkanRuntimeGenerationController::FirstPresentationAttemptState::READY);

    const auto d1 = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(d1.preparing);
    ASSERT_EQ(d1.preparing->identity, startupFpa->candidateTarget.identity);
    const PresentationDrawableGeneration drawableD2{
        d1.preparing->identity.drawable.value + 1};
    const PresentationGeometry geometryD2{nativeSnapshot.geometry.logicalSurfaceExtent,
        nativeSnapshot.geometry.logicalSurfaceExtent, nativeSnapshot.geometry.configuredExtent,
        nativeSnapshot.geometry.scale + 0.25,
        PresentationGeneration{d1.preparing->generation.value + 1}, drawableD2};
    WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
        system, nativeSnapshot.surfaceIdentity, geometryD2);
    auto nativeSnapshotD2 = nativeSnapshot;
    nativeSnapshotD2.geometry = geometryD2;
    nativeSnapshotD2.drawableGeneration = drawableD2;
    nativeSnapshotD2.guiExtent = {
        static_cast<uint32_t>(geometryD2.drawableExtent.Width()),
        static_cast<uint32_t>(geometryD2.drawableExtent.Height())};
    WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
        system, nativeSnapshotD2);
    ASSERT_EQ(system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity, drawableD2),
              PresentationTargetCoordinatorResult::ACCEPTED);

    const auto d2 = system.GetPresentationTargetAuthority().Snapshot();
    EXPECT_FALSE(d2.active);
    EXPECT_FALSE(d2.retiring);
    ASSERT_TRUE(d2.preparing);
    EXPECT_EQ(d2.preparing->identity.drawable, drawableD2);
    EXPECT_NE(d2.preparing->generation, startupFpa->candidateTarget.generation);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system),
              std::nullopt);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
              VulkanRuntimeGenerationController::FirstPresentationAttemptState::ABANDONED);
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(
        system));
    EXPECT_EQ(state.presents, 0U);
    if (shutdownRace == 9)
      return;

    // Continue the real controller after the authoritative D1→D2 supersession. The stale D1
    // authority is gone; only a freshly realized D2 runtime may receive a replacement INITIAL
    // FPA, and this still must not activate the physical target before PRESENTED.
    std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> d2Fpa;
    VulkanRuntimeGenerationProgress d2Progress = VulkanRuntimeGenerationProgress::WAITING;
    unsigned int d2ProgressAttempts{};
    unsigned int presentsAfterD2Progress{};
    for (unsigned int attempt = 0; attempt < 96 && !d2Fpa; ++attempt)
    {
      const bool began = system.BeginRender();
      if (began)
        static_cast<void>(system.EndRender());
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      d2Fpa = WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      d2Progress = d2Fpa ? VulkanRuntimeGenerationProgress::CURRENT
                         : controllerState == VulkanRuntimeGenerationState::State::UNAVAILABLE
                               ? VulkanRuntimeGenerationProgress::UNAVAILABLE
                               : VulkanRuntimeGenerationProgress::WAITING;
      ++d2ProgressAttempts;
      presentsAfterD2Progress = state.presents;
      ASSERT_NE(d2Progress, VulkanRuntimeGenerationProgress::UNAVAILABLE)
          << "D2 initial authority progression failed: "
          << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  : "no output-resolver reason");
    }
    const auto* const d2ExecutionRuntime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_TRUE(d2Fpa)
        << "the fresh D2 runtime did not receive initial no-predecessor authority; progress="
        << static_cast<int>(d2Progress) << " currentRuntime="
        << (d2ExecutionRuntime ? d2ExecutionRuntime->Generation() : 0) << " currentDrawable="
        << (d2ExecutionRuntime && d2ExecutionRuntime->RealizationKey()
                ? d2ExecutionRuntime->RealizationKey()->drawable.value
                : 0)
        << " lastResolveFailure="
        << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                : "none");
    EXPECT_EQ(d2Fpa->provenance,
              VulkanRuntimeGenerationController::FirstPresentationProvenance::
                  INITIAL_NO_PREDECESSOR);
    EXPECT_NE(d2Fpa->candidateTarget.generation, startupFpa->candidateTarget.generation);
    EXPECT_EQ(d2Fpa->candidateTarget.identity.drawable, drawableD2);
    EXPECT_NE(d2Fpa->candidateRuntime, startupFpa->candidateRuntime);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *d2Fpa));
    const auto* const d2Runtime = d2ExecutionRuntime;
    ASSERT_NE(d2Runtime, nullptr);
    ASSERT_TRUE(d2Runtime->RealizationKey());
    EXPECT_EQ(d2Runtime->RealizationKey()->drawable, drawableD2);
    EXPECT_EQ(d2Runtime->OutputPresentationTargetIdentity(), d2Fpa->candidateTarget.identity);
    EXPECT_EQ(d2Runtime->OutputPresentationTargetGeneration(),
              d2Fpa->candidateTarget.generation.value);
    const auto d2Physical = system.GetPresentationTargetAuthority().Snapshot();
    EXPECT_FALSE(d2Physical.active);
    EXPECT_FALSE(d2Physical.retiring);
    ASSERT_TRUE(d2Physical.preparing);
    EXPECT_EQ(d2Physical.preparing->identity, d2Fpa->candidateTarget.identity);
    EXPECT_EQ(d2Physical.preparing->generation, d2Fpa->candidateTarget.generation);
    EXPECT_EQ(state.presents, 0U)
        << "fresh D2 authority alone must not trigger native present or physical promotion; "
        << "controllerProgressCalls=" << d2ProgressAttempts
        << " controllerProgress=" << static_cast<int>(d2Progress)
        << " presentsObserved=" << presentsAfterD2Progress;

    // A second authoritative drawable change must revoke D2 just as exactly, without reusing
    // its runtime or first-present provenance. Only the fresh D3 realization may obtain INITIAL
    // authority; no older generation may submit while its runtime drains.
    const auto d2Authority = *d2Fpa;
    const PresentationDrawableGeneration drawableD3{drawableD2.value + 1};
    const PresentationGeometry geometryD3{
        nativeSnapshot.geometry.logicalSurfaceExtent, nativeSnapshot.geometry.logicalSurfaceExtent,
        nativeSnapshot.geometry.configuredExtent, geometryD2.scale + 0.25,
        PresentationGeneration{d2Fpa->candidateTarget.generation.value + 1}, drawableD3};
    WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
        system, nativeSnapshot.surfaceIdentity, geometryD3);
    auto nativeSnapshotD3 = nativeSnapshotD2;
    nativeSnapshotD3.geometry = geometryD3;
    nativeSnapshotD3.drawableGeneration = drawableD3;
    nativeSnapshotD3.guiExtent = {
        static_cast<uint32_t>(geometryD3.drawableExtent.Width()),
        static_cast<uint32_t>(geometryD3.drawableExtent.Height())};
    WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
        system, nativeSnapshotD3);
    ASSERT_EQ(system.PublishGuiPresentationTarget(nativeSnapshot.surfaceIdentity, drawableD3),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto d3 = system.GetPresentationTargetAuthority().Snapshot();
    EXPECT_FALSE(d3.active);
    EXPECT_FALSE(d3.retiring);
    ASSERT_TRUE(d3.preparing);
    EXPECT_EQ(d3.preparing->identity.drawable, drawableD3);
    EXPECT_NE(d3.preparing->generation, d2Authority.candidateTarget.generation);
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, d2Authority));
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system),
              std::nullopt);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
              VulkanRuntimeGenerationController::FirstPresentationAttemptState::ABANDONED);
    EXPECT_EQ(state.presents, 0U);

    std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> d3Fpa;
    VulkanRuntimeGenerationProgress d3Progress = VulkanRuntimeGenerationProgress::WAITING;
    for (unsigned int attempt = 0; attempt < 96 && !d3Fpa; ++attempt)
    {
      const bool began = system.BeginRender();
      if (began)
        static_cast<void>(system.EndRender());
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      d3Fpa = WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      d3Progress = d3Fpa ? VulkanRuntimeGenerationProgress::CURRENT
                         : controllerState == VulkanRuntimeGenerationState::State::UNAVAILABLE
                               ? VulkanRuntimeGenerationProgress::UNAVAILABLE
                               : VulkanRuntimeGenerationProgress::WAITING;
      ASSERT_NE(d3Progress, VulkanRuntimeGenerationProgress::UNAVAILABLE)
          << "D3 initial authority progression failed: "
          << (WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  ? WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system)
                  : "no output-resolver reason");
    }
    const auto* const d3Runtime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_TRUE(d3Fpa)
        << "the fresh D3 runtime did not obtain exact initial authority; progress="
        << static_cast<int>(d3Progress);
    EXPECT_EQ(d3Fpa->provenance,
              VulkanRuntimeGenerationController::FirstPresentationProvenance::
                  INITIAL_NO_PREDECESSOR);
    EXPECT_NE(d3Fpa->candidateRuntime, d2Authority.candidateRuntime);
    EXPECT_EQ(d3Fpa->candidateTarget.identity.drawable, drawableD3);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *d3Fpa));
    ASSERT_NE(d3Runtime, nullptr);
    ASSERT_TRUE(d3Runtime->RealizationKey());
    EXPECT_EQ(d3Runtime->RealizationKey()->drawable, drawableD3);
    EXPECT_EQ(d3Runtime->OutputPresentationTargetIdentity(), d3Fpa->candidateTarget.identity);
    EXPECT_EQ(d3Runtime->OutputPresentationTargetGeneration(),
              d3Fpa->candidateTarget.generation.value);
    EXPECT_EQ(state.presents, 0U)
        << "only exact feedback-backed PresentRender may submit the fresh initial target";
    return;
  }

  constexpr uint64_t startupFeedbackId = 6999;
  uint64_t startupAssociatedFeedbackId{};
  uint64_t startupAssociatedAuthority{};
  WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
      system,
      [](bool requestFeedback, bool) { return requestFeedback ? startupFeedbackId : 0; },
      [&startupAssociatedFeedbackId, &startupAssociatedAuthority](uint64_t id,
                                                                  uint64_t authority) {
        startupAssociatedFeedbackId = id;
        startupAssociatedAuthority = authority;
        return id == startupFeedbackId && authority != 0;
      },
      [](uint64_t id, uint64_t authority) { return id != 0 && authority != 0; }, {}, {});
  WaylandVulkanOutputRealizationTestAccess::SetMainSurfaceCommitForTesting(system, [] {});
  system.PresentRender(true, false);
  EXPECT_EQ(state.presents, 1U);
  EXPECT_EQ(startupAssociatedFeedbackId, startupFeedbackId);
  EXPECT_EQ(startupAssociatedAuthority, startupFpa->feedbackProvenanceIdentity);
  const auto beforeStartupPresented = system.GetPresentationTargetAuthority().Snapshot();
  EXPECT_FALSE(beforeStartupPresented.active)
      << "native submission is not physical presentation proof";
  ASSERT_TRUE(beforeStartupPresented.preparing);
  EXPECT_EQ(beforeStartupPresented.preparing->identity, startupFpa->candidateTarget.identity);

  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {startupFeedbackId, startupFpa->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
               16666667, 1});
  ASSERT_TRUE(system.BeginRender())
      << "owner-thread render progression must consume exact initial PRESENTED feedback";
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
            VulkanRuntimeGenerationController::FirstPresentationAttemptState::PRESENTED)
      << "outcome="
      << (WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system)
              ? static_cast<int>(
                    *WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(
                        system))
              : -1)
      << " promotionConsumed="
      << WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(system);

  const auto startupPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(startupPta.active);
  ASSERT_FALSE(startupPta.preparing);
  EXPECT_EQ(activeRuntime->OutputPresentationTargetIdentity(), startupPta.active->identity);
  EXPECT_EQ(startupPta.active->identity, startupFpa->candidateTarget.identity);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(system))
      << "successful initial promotion must retire its cached one-shot FPA claim";
  const uint32_t startupPresentCount = state.presents;
  ASSERT_EQ(startupPresentCount, 1U);
  // The startup present's WSI release fence is independent of wp_presentation PRESENTED.
  // Signal that exact predecessor image release before the later PQ successor attempts
  // destructive surface activation.
  state.presentFenceStatus = VK_SUCCESS;
  auto& transitionService = system.GetVideoOutputTransitionService();
  ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
  EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->targetUse->targetIdentity,
            startupPta.active->identity);
  const auto startupCoordinatorOwner =
      transitionService.Observer().Coordinator().GetActive()->ownerIdentity;

  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::SetRuntimeRecipe(system, recipe));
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
  EXPECT_EQ(state.presents, startupPresentCount);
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
  const auto activationDiagnostics =
      WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system);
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
      << " presents=" << state.presents
      << " failure="
      << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
             system)
      << ":"
      << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureCode(
             system)
      << " presentationEligibility="
      << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
              ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(
                                     system)->PresentationEligibility())
              : -1)
      << " pendingFpa="
      << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
             system))
      << " ptaActive=" << system.GetPresentationTargetAuthority().Snapshot().active.has_value()
      << " ptaPreparing="
      << system.GetPresentationTargetAuthority().Snapshot().preparing.has_value()
      << " ptaRetiring="
      << system.GetPresentationTargetAuthority().Snapshot().retiring.has_value()
      << " controllerCurrentIsCandidate="
      << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system) == candidate)
      << " controllerCurrentIsPredecessor="
      << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system) ==
          activeRuntime)
      << " activationTransactionPresent="
      << WaylandVulkanOutputRealizationTestAccess::HasActivationTransaction(system)
      << " candidateProvenance="
      << candidate->OutputTransitionProvenance().has_value()
      << " candidateTargetReady="
      << (candidate->WaylandTarget() && candidate->WaylandTarget()->Target().IsReady())
      << " candidatePresentationCommit=" << candidate->PresentationCommitEntered()
      << " txPresent=" << activationDiagnostics.present << " txPhase="
      << activationDiagnostics.phase << " txInitial=" << activationDiagnostics.initial
      << " txPublicationAttempted=" << activationDiagnostics.candidatePublicationAttempted
      << " txPublicationReady=" << activationDiagnostics.candidatePublicationReady
      << " txReservation=" << activationDiagnostics.outputReservationValid
      << " txHostTicket=" << activationDiagnostics.hostTicketPresent
      << " txRuntimeTicket=" << activationDiagnostics.runtimeTicketPresent
      << " txPresentationCommitted=" << activationDiagnostics.presentationCommitted
      << " txDeferral=" << activationDiagnostics.outputDeferralBegun
      << " txPredecessorDestroyed="
      << activationDiagnostics.predecessorSurfaceDestroyed;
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
  EXPECT_EQ(state.presents, startupPresentCount);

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
            PredecessorBackingDisposition::NO_PREDECESSOR;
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
       startupPresentCount,
       &state](uint64_t id, uint64_t authority) {
        EXPECT_EQ(state.presents, startupPresentCount +
                                      (feedbackAssociations == 0 ? 0U : feedbackAssociations - 1))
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
  WaylandVulkanOutputRealizationTestAccess::SetMainSurfaceCommitForTesting(
      system, [] {});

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
  const auto pqAuthorityBeforePresent = system.GetPresentationTargetAuthority().Snapshot();
  const auto pqNativeSurfaceBeforePresent =
      WaylandVulkanOutputRealizationTestAccess::NativeSurfaceSnapshotForRuntime(system);
  const auto* const pqReadyOutputBeforePresent =
      firstPresentCandidate->PqPresentationGraph()->ReadyOutput();
  ASSERT_TRUE(pqNativeSurfaceBeforePresent);
  EXPECT_EQ(pqNativeSurfaceBeforePresent->surfaceIdentity,
            firstPresentCandidate->WaylandTarget()->Target().Identity().surface);
  EXPECT_EQ(pqNativeSurfaceBeforePresent->geometry.drawableGeneration.value_or(
                PresentationDrawableGeneration{}),
            firstPresentCandidate->WaylandTarget()->Target().Identity().drawable);
  EXPECT_EQ(candidateDescription.state, WaylandCandidateImageDescriptionState::READY);
  EXPECT_TRUE(firstPresentCandidate->WaylandTarget()->Target().Identity().IsValid());
  EXPECT_NE(firstPresentCandidate->PqOutputGraph(), nullptr);
  EXPECT_NE(firstPresentCandidate->PqPresentationGraph(), nullptr);
  EXPECT_TRUE(firstPresentCandidate->PqPresentationGraph()->CanPresent());
  EXPECT_NE(pqReadyOutputBeforePresent->view.handle.targetGeneration, 0U);
  EXPECT_NE(pqReadyOutputBeforePresent->signalEnvelope.targetGeneration, 0U);
  EXPECT_TRUE(firstPresentCandidate->IsActive()) << "candidate runtime is not execution-active";
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
      system, *firstPresentation));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
            firstPresentCandidate);
  EXPECT_EQ(firstPresentation->candidateRuntime,
            (KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                firstPresentCandidate->OwnerInstanceIdentity(),
                firstPresentCandidate->Generation()}));
  ASSERT_TRUE(firstPresentation->predecessorTarget);
  ASSERT_TRUE(firstPresentation->plan.predecessorTargetUse);
  EXPECT_EQ(firstPresentation->predecessorTarget->identity,
            firstPresentation->plan.predecessorTargetUse->targetIdentity);
  EXPECT_EQ(firstPresentation->predecessorTarget->generation,
            firstPresentation->plan.predecessorTargetUse->targetGeneration);
  EXPECT_EQ(firstPresentation->predecessorTarget.has_value(),
            firstPresentation->plan.predecessorRuntimeIdentity.has_value());
  EXPECT_TRUE(pqAuthorityBeforePresent.preparing);
  EXPECT_EQ(pqAuthorityBeforePresent.preparing->identity, firstPresentation->candidateTarget.identity);
  EXPECT_EQ(pqAuthorityBeforePresent.preparing->generation,
            firstPresentation->candidateTarget.generation);
  EXPECT_EQ(pqAuthorityBeforePresent.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
  EXPECT_EQ(pqAuthorityBeforePresent.preparing->useAdmission,
            PresentationTargetUseAdmission::CLOSED);
  EXPECT_TRUE(pqAuthorityBeforePresent.active);
  EXPECT_EQ(pqAuthorityBeforePresent.active->identity, firstPresentation->predecessorTarget->identity);
  EXPECT_EQ(pqAuthorityBeforePresent.active->generation,
            firstPresentation->predecessorTarget->generation);
  EXPECT_EQ(pqAuthorityBeforePresent.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(pqAuthorityBeforePresent.active->useAdmission,
            PresentationTargetUseAdmission::CLOSED);
  EXPECT_EQ(pqNativeSurfaceBeforePresent->surfaceIdentity,
            firstPresentCandidate->WaylandTarget()->Target().Identity().surface);
  EXPECT_EQ(pqNativeSurfaceBeforePresent->geometry.drawableGeneration.value_or(
                PresentationDrawableGeneration{}),
            firstPresentCandidate->WaylandTarget()->Target().Identity().drawable);
  EXPECT_EQ(firstPresentCandidate->WaylandTarget()->Target().Identity().presentationGeneration,
            firstPresentation->candidateTarget.generation.value);
  EXPECT_EQ(firstPresentCandidate->WaylandTarget()->Target().Identity().surface,
            firstPresentation->candidateTarget.identity.surface);
  EXPECT_EQ(firstPresentCandidate->WaylandTarget()->Target().Identity().drawable,
            firstPresentation->candidateTarget.identity.drawable);
  ASSERT_NE(pqReadyOutputBeforePresent, nullptr);
  EXPECT_EQ(pqReadyOutputBeforePresent->candidate, firstPresentCandidate->OwnerInstanceIdentity());
  EXPECT_EQ(pqReadyOutputBeforePresent->runtimeGeneration, firstPresentCandidate->Generation());
  EXPECT_EQ(pqReadyOutputBeforePresent->executionContext,
            firstPresentCandidate->PqPresentationGraph()->ExecutionContext());
  EXPECT_EQ(pqReadyOutputBeforePresent->view.handle.targetGeneration,
            pqReadyOutputBeforePresent->signalEnvelope.targetGeneration);
  const KODI::RENDERING::VULKAN::VulkanPqSurfaceActivationIdentity expectedPqActivation{
      candidateDescription.identity, firstPresentCandidate->WaylandTarget()->Target().Identity()};
  const bool exactPqDestinationReady =
      firstPresentCandidate->PqOutputGraph() &&
      firstPresentCandidate->PqPresentationGraph()->CanPresent() &&
      pqReadyOutputBeforePresent &&
      pqReadyOutputBeforePresent->candidate == firstPresentCandidate->OwnerInstanceIdentity() &&
      pqReadyOutputBeforePresent->runtimeGeneration == firstPresentCandidate->Generation() &&
      pqReadyOutputBeforePresent->executionContext ==
          firstPresentCandidate->PqPresentationGraph()->ExecutionContext() &&
      pqReadyOutputBeforePresent->view.handle.targetGeneration ==
          pqReadyOutputBeforePresent->signalEnvelope.targetGeneration &&
      firstPresentCandidate->WaylandTarget()->Target().Identity().IsValid();
  const auto& pqActivation =
      WaylandVulkanOutputRealizationTestAccess::PqSurfaceActivation(system);
  EXPECT_TRUE(expectedPqActivation.IsValid());
  EXPECT_FALSE(pqActivation.HasTransition());
  EXPECT_FALSE(pqActivation.IsPoisonedSurface(expectedPqActivation.target.surface));
  EXPECT_FALSE(pqActivation.HasFirstPresentation(expectedPqActivation));
  EXPECT_TRUE(pqActivation.CanArm(expectedPqActivation,
                                  candidateDescription.state ==
                                      WaylandCandidateImageDescriptionState::READY,
                                  exactPqDestinationReady));
  const auto presentIdentityFor = [](const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
      -> std::optional<KODI::RENDERING::VULKAN::VulkanWaylandPresentOperationIdentity> {
    const auto* const target = runtime.WaylandTarget();
    if (!target || !target->Target().IsReady())
      return std::nullopt;
    const auto* const swapchain = target->Target().Swapchain();
    const auto* const lifecycle = target->Target().Lifecycle();
    if (!swapchain || !lifecycle)
      return std::nullopt;
    for (uint32_t index = 0; index < swapchain->ImageCount(); ++index)
    {
      const auto* const record = lifecycle->Record(index);
      if (record && record->presentOperation && record->presentOperation->identity.IsValid())
        return record->presentOperation->identity;
    }
    return std::nullopt;
  };
  const auto qualifyExactWsiRelease = [&state](
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentOperationIdentity& identity) {
    using Release = KODI::RENDERING::VULKAN::VulkanWaylandPresentReleaseStatus;
    auto* const wayland = runtime.WaylandTarget();
    auto* const target = wayland ? &wayland->Target() : nullptr;
    auto* const swapchain = target && target->IsReady() ? target->Swapchain() : nullptr;
    if (!swapchain || !identity.IsValid() ||
        identity.executionContext != target->Identity().executionContext ||
        identity.surfaceGeneration != target->Identity().surface.generation ||
        identity.swapchainGeneration != target->Identity().swapchainGeneration)
      return Release::STALE_OPERATION;
    auto result = swapchain->PollPresentRelease(identity);
    if (result == Release::PENDING)
    {
      // This deterministic WSI fixture exposes the exact fence through the operation identity;
      // signal the mocked fence, then re-query that same operation rather than treating
      // compositor feedback or a different swapchain's release as evidence.
      state.presentFenceStatus = VK_SUCCESS;
      result = swapchain->PollPresentRelease(identity);
    }
    return result;
  };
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
  EXPECT_EQ(state.presents, startupPresentCount)
      << "candidate presentation waits until the exact description attach is marshalled";

  descriptionHarness->executor->Drain();
  // A non-submitted acquire leaves the output available for retry. Its already-bound feedback
  // identity must be canceled before a later surface commit can associate it with another frame.
  state.acquireResult = VK_NOT_READY;
  system.PresentRender(true, false);
  EXPECT_EQ(state.presents, startupPresentCount);
  EXPECT_EQ(cancelledFeedbackId, firstFeedbackId);
  EXPECT_EQ(cancelledAuthority, firstPresentation->feedbackProvenanceIdentity);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system));

  state.acquireResult = VK_SUCCESS;
  system.PresentRender(true, false);
  ASSERT_EQ(state.presents, startupPresentCount + 1)
      << "the exact FPA may submit one first candidate presentation";
  const auto firstPqPresentRelease = presentIdentityFor(*firstPresentCandidate);
  ASSERT_TRUE(firstPqPresentRelease)
      << "the first PQ presentation must expose its exact WSI release identity";
  const auto firstPqFeedbackId = associatedFeedbackId;
  ASSERT_NE(firstPqFeedbackId, 0U);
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
      // Each retry uses a new exact attempt; its earlier WSI image may independently be released
      // so the test can reach the next attempt without turning compositor feedback into release
      // evidence.
      state.presentFenceStatus = VK_SUCCESS;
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
    ASSERT_EQ(state.presents, startupPresentCount + 3);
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
  EXPECT_EQ(state.presents, startupPresentCount + 1);
  EXPECT_EQ(feedbackRequests, 2U);
  EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));

  // A compositor discard terminates only attempt A. It must preserve the exact sealed
  // activation authority, predecessor physical truth, and candidate PREPARING/PENDING state.
  WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
      system, {firstFeedbackId + 1, firstPresentation->feedbackProvenanceIdentity,
               CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED, {}, 0, 0});
  // This test exercises attempt correlation/retry, not the present-release wait. The exact
  // WSI fence may signal independently of PRESENTED/DISCARDED feedback; let released images be
  // reacquired for the subsequent retry attempts.
  state.presentFenceStatus = VK_SUCCESS;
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
  ASSERT_EQ(state.presents, startupPresentCount + 2)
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
  state.presentFenceStatus = VK_SUCCESS;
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
  ASSERT_EQ(state.presents, startupPresentCount + 3);
  // Keep the final successful candidate image's WSI release pending; the later SDR successor
  // assertions verify this exact independent retirement evidence remains required.
  state.presentFenceStatus = VK_NOT_READY;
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
  static_cast<void>(system.BeginRender());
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
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system),
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationState::State::ACTIVE)
      << "controller must remain active immediately after exact PRESENTED promotion";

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
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system),
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationState::State::ACTIVE)
      << "controller must remain active after physical predecessor retirement";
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
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system),
            KODI::RENDERING::VULKAN::VulkanRuntimeGenerationState::State::ACTIVE)
      << "controller must remain active after retained runtime reaping";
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

  if (shutdownRace == 0)
  {
    // The superseding application preference was deliberately queued while the exact PQ
    // first-present transaction was unresolved. Once that transaction and predecessor
    // retirement are complete, drive the same request through the production GUI-only
    // candidate path in the reverse direction. This qualifies SDR S/I/G admission and ARM;
    // physical activation of the reverse transition remains outside this test slice.
    std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeStagedOutputRequestObservation>
        sdrObservation;
    std::string reverseProgressTrace;
    for (unsigned int attempt = 0; attempt < 96 && !sdrObservation; ++attempt)
    {
      // A pending runtime replacement makes BeginRender() return false until the controller
      // reaches its normal CURRENT admission point; each call still advances that production
      // progression and may expose the staged candidate.
      const bool began = system.BeginRender();
      const auto observation =
          WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
      if (observation && observation->request == newerDesired.request)
        sdrObservation = observation;
      if (attempt < 4)
      {
        const auto progression =
            WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system);
        const auto pta = system.GetPresentationTargetAuthority().Snapshot();
        const auto* const execution =
            WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
        const bool hostCanStage = WaylandVulkanOutputRealizationTestAccess::
            CanPrepareDesiredRecipeBesideCurrentRuntime(system);
        const auto& desiredRecipe =
            WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
        const auto preparingTarget = pta.preparing;
        reverseProgressTrace +=
            " [" + std::to_string(attempt) + ":begin=" + std::to_string(began) +
            ",hostCanStage=" + std::to_string(hostCanStage) +
            ",gateReason=" +
            WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system) +
            ",desiredReq=" +
            std::to_string(desiredRecipe.runtimeOutputRequest.has_value()) +
            ",desiredDomain=" +
            std::to_string(desiredRecipe.runtimeOutputRequest
                               ? static_cast<int>(desiredRecipe.runtimeOutputRequest->domain)
                               : -1) +
            ",desiredParticipants=" +
            std::to_string(desiredRecipe.runtimeOutputRequest
                               ? static_cast<int>(desiredRecipe.runtimeOutputRequest->participants)
                               : -1) +
            ",requestValid=" +
            std::to_string(desiredRecipe.runtimeOutputRequest &&
                           desiredRecipe.runtimeOutputRequest->IsValid()) +
            ",desiredVideo=" + std::to_string(desiredRecipe.videoRequest.has_value()) +
            ",desiredIntent=" +
            std::to_string(desiredRecipe.videoOutputPreparationIntent.has_value()) +
            ",desiredCorrelation=" +
            std::to_string(desiredRecipe.outputTransitionCorrelation.has_value()) +
            ",desiredPolicy=" +
            std::to_string(static_cast<int>(desiredRecipe.outputPolicy.encoding)) + "/" +
            std::to_string(static_cast<int>(desiredRecipe.outputPolicy.outputPrimaries)) + "/" +
            std::to_string(desiredRecipe.outputPolicy.IsValid()) + "/" +
            std::to_string(desiredRecipe.outputPolicy.generation) + "/" +
            std::to_string(desiredRecipe.runtimeOutputRequest
                               ? desiredRecipe.runtimeOutputRequest->generation
                               : 0) +
            ",preparingOutput=" +
            std::to_string(preparingTarget
                               ? static_cast<int>(preparingTarget->identity.output.surfaceEncoding)
                               : -1) + "/" +
            std::to_string(preparingTarget
                               ? static_cast<int>(preparingTarget->identity.output.primaries)
                               : -1) + "/" +
            std::to_string(preparingTarget
                               ? static_cast<int>(preparingTarget->identity.output.transfer)
                               : -1) + "/" +
            std::to_string(preparingTarget
                               ? static_cast<int>(preparingTarget->identity.output.targetEncoding)
                               : -1) +
            ",preparingTarget=" +
            std::to_string(preparingTarget
                               ? preparingTarget->identity.surface.generation
                               : uint64_t{0}) + "/" +
            std::to_string(preparingTarget ? preparingTarget->identity.drawable.value : 0) +
            ",surfaceExact=" +
            std::to_string(preparingTarget &&
                           preparingTarget->identity.surface == nativeSnapshot.surfaceIdentity) +
            ",drawableExact=" +
            std::to_string(preparingTarget &&
                           preparingTarget->identity.drawable == nativeSnapshot.drawableGeneration) +
            ",desiredSurface=" +
            std::to_string(desiredRecipe.surfaceIdentity.generation) + "/" +
            std::to_string(nativeSnapshot.drawableGeneration.value) + ",snapshotSurface=" +
            std::to_string(nativeSnapshot.surfaceIdentity.generation) + "/" +
            std::to_string(nativeSnapshot.drawableGeneration.value) +
            ",staged=" + std::to_string(progression.staged) +
            ",request=" + std::to_string(progression.request) +
            ",scope=" + std::to_string(progression.scope) +
            ",correlation=" + std::to_string(progression.correlation) +
            ",armed=" + std::to_string(progression.armed) +
            ",handedOff=" + std::to_string(progression.executionHandedOff) +
            ",active=" + std::to_string(pta.active ? pta.active->generation.value : 0) +
            ",preparing=" + std::to_string(pta.preparing ? pta.preparing->generation.value : 0) +
            ",retained=" + std::to_string(
                                WaylandVulkanOutputRealizationTestAccess::
                                    RetainedPredecessorRuntime(system) != nullptr) +
            ",executionOwner=" +
            std::to_string(execution ? execution->OwnerInstanceIdentity().value : 0) + "]";
      }
      if (auto* const retained =
              WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system))
      {
        ADD_FAILURE() << "reverse SDR progression began retaining a predecessor before the exact "
                         "SDR request reached candidate admission; iteration="
                      << attempt << " retainedOwner="
                      << retained->OwnerInstanceIdentity().value << " retainedGeneration="
                      << retained->Generation() << " retainedTargetGeneration="
                      << retained->OutputPresentationTargetGeneration() << " retainedEncoding="
                      << static_cast<int>(retained->OutputTransform().surfaceEncoding)
                      << " ptaActive="
                      << (system.GetPresentationTargetAuthority().Snapshot().active
                              ? system.GetPresentationTargetAuthority()
                                    .Snapshot()
                                    .active->generation.value
                              : 0)
                      << " ptaPreparing="
                      << (system.GetPresentationTargetAuthority().Snapshot().preparing
                              ? system.GetPresentationTargetAuthority()
                                    .Snapshot()
                                    .preparing->generation.value
                              : 0)
                      << " currentOwner="
                      << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                              ? WaylandVulkanOutputRealizationTestAccess::
                                    CurrentExecutionRuntime(system)
                                    ->OwnerInstanceIdentity()
                                    .value
                              : 0)
                      << " currentEncoding="
                      << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                              ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                                     CurrentExecutionRuntime(system)
                                                     ->OutputTransform()
                                                     .surfaceEncoding)
                              : -1)
                      << " staged="
                      << WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system)
                      << " progress=" << reverseProgressTrace;
        break;
      }
    }
    ASSERT_TRUE(sdrObservation)
        << "the queued GUI-only SDR preference did not reach runtime candidate admission"
        << " progress=" << reverseProgressTrace
        << " pendingRequest="
        << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::
                                 PendingRuntimeOutputRequest(system))
        << " recipeRequest="
        << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                                 .runtimeOutputRequest)
        << " recipeCorrelation="
        << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                                 .outputTransitionCorrelation)
        << " recipeVideo="
        << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                                 .videoRequest)
        << " recipeIntent="
        << static_cast<bool>(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                                 .videoOutputPreparationIntent)
        << " runtimeState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                       RuntimeControllerState(system))
                : -1)
        << " stagedCandidate="
        << (WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system) != nullptr)
        << " lastProgressFailure="
        << WaylandVulkanOutputRealizationTestAccess::
               RuntimeControllerLastProgressFailureReason(system)
        << " lastProgressFailureCode="
        << WaylandVulkanOutputRealizationTestAccess::
               RuntimeControllerLastProgressFailureCode(system)
        << " lastOutputResolveFailure="
        << WaylandVulkanOutputRealizationTestAccess::
               LastOutputResolveFailureReason(system)
        << " lastOutputResolveFailureDetail="
        << WaylandVulkanOutputRealizationTestAccess::
               LastOutputResolveFailureDetail(system)
        << " currentOutputPolicy="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system) &&
                    WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                        ->OutputPolicy()
                ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                       CurrentExecutionRuntime(system)
                                           ->OutputPolicy()
                                           ->encoding)
                : -1)
        << " desiredOutputPolicy="
        << static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                DesiredRecipe(system)
                                .outputPolicy.encoding)
        << " currentTransform="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                      CurrentExecutionRuntime(system)
                                      ->OutputTransform()
                                      .encoding)
                : -1)
        << " fpaPending="
        << WaylandVulkanOutputRealizationTestAccess::
               PendingFirstPresentationAuthority(system).has_value()
        << " ptaActiveEncoding="
        << (system.GetPresentationTargetAuthority().Snapshot().active
                ? static_cast<int>(system.GetPresentationTargetAuthority()
                                      .Snapshot()
                                      .active->identity.output.surfaceEncoding)
                : -1)
        << " ptaPreparingEncoding="
        << (system.GetPresentationTargetAuthority().Snapshot().preparing
                ? static_cast<int>(system.GetPresentationTargetAuthority()
                                      .Snapshot()
                                      .preparing->identity.output.surfaceEncoding)
                : -1)
        << " ptaActiveGeneration="
        << (system.GetPresentationTargetAuthority().Snapshot().active
                ? system.GetPresentationTargetAuthority()
                      .Snapshot()
                      .active->generation.value
                : 0)
        << " ptaActiveDrawableGeneration="
        << (system.GetPresentationTargetAuthority().Snapshot().active
                ? system.GetPresentationTargetAuthority()
                      .Snapshot()
                      .active->identity.drawable.value
                : 0)
        << " ptaActiveSurfaceIdentity="
        << (system.GetPresentationTargetAuthority().Snapshot().active
                ? system.GetPresentationTargetAuthority()
                      .Snapshot()
                      .active->identity.surface.generation
                : 0)
        << " currentRuntimeGeneration="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->Generation()
                : 0)
        << " currentOutputTargetGeneration="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->OutputPresentationTargetGeneration()
                : 0)
        << " currentOutputTargetEncoding="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                       CurrentExecutionRuntime(system)
                                       ->OutputTransform()
                                       .surfaceEncoding)
                : -1)
        << " currentRuntimeOwner="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->OwnerInstanceIdentity()
                      .value
                : 0)
        << " coordinatorActiveOwner="
        << (transitionService.Observer().Coordinator().GetActive()
                ? transitionService.Observer().Coordinator().GetActive()->ownerIdentity.value
                : 0)
        << " coordinatorPending="
        << static_cast<bool>(transitionService.Observer().Coordinator().GetPending())
        << " coordinatorActiveTransition="
        << (transitionService.Observer().Coordinator().GetActive()
                ? transitionService.Observer().Coordinator().GetActive()->transitionGeneration
                : 0)
        << " coordinatorActiveRequest="
        << (transitionService.Observer().Coordinator().GetActive() &&
                    transitionService.Observer().Coordinator().GetActive()->authorization
                        .runtimeOutputRequest
                ? transitionService.Observer().Coordinator().GetActive()->authorization
                      .runtimeOutputRequest->generation
                : 0)
        << " currentActiveOutputOwner="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->ActiveOutputOwnerIdentity()
                      .value
                : 0)
        << " hostCanStageBesideActive="
        << WaylandVulkanOutputRealizationTestAccess::
               CanPrepareDesiredRecipeBesideCurrentRuntime(system)
        << " retainedPredecessor="
        << WaylandVulkanOutputRealizationTestAccess::HasRetainedPredecessor(system)
        << " presentCalls=" << state.presents
        << " firstAttemptState="
        << static_cast<int>(WaylandVulkanOutputRealizationTestAccess::
                                FirstPresentationAttemptStatus(system))
        << " firstOutcome="
        << (WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                       FirstPresentationOutcome(system))
                : -1);
    const auto presentsBeforeSdrFirstPresentation = state.presents;
    EXPECT_EQ(sdrObservation->request.domain, RuntimeOutputDomain::SDR);
    EXPECT_EQ(sdrObservation->request.participants, RuntimeOutputParticipants::GUI_ONLY);
    ASSERT_TRUE(sdrObservation->sigtQualification);
    EXPECT_EQ(sdrObservation->armState, VulkanRuntimePresentationArmState::ARMED);
    EXPECT_TRUE(sdrObservation->sigtQualification->surfaceQualified);
    EXPECT_TRUE(sdrObservation->sigtQualification->imageDescriptionQualified);
    EXPECT_TRUE(sdrObservation->sigtQualification->guiQualified);
    EXPECT_EQ(sdrObservation->sigtQualification->imageDescriptionResourceGeneration, 0U);
    EXPECT_EQ(sdrObservation->sigtQualification->videoRenderTarget,
              VulkanRuntimeStagedOutputRequestObservation::SigtQualification::
                  VideoRenderTargetRequirement::NOT_REQUIRED);

    const auto sdrPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(sdrPta.active);
    ASSERT_TRUE(sdrPta.preparing);
    EXPECT_EQ(sdrPta.active->identity, promotedPta.active->identity);
    EXPECT_EQ(sdrPta.active->generation, promotedPta.active->generation);
    EXPECT_EQ(sdrPta.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(sdrPta.preparing->identity, sdrObservation->sigtQualification->presentationIdentity);
    EXPECT_EQ(sdrPta.preparing->generation,
              sdrObservation->sigtQualification->presentationGeneration);

    const auto* const sdrCandidate =
        WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
    ASSERT_NE(sdrCandidate, nullptr);
    EXPECT_NE(sdrCandidate, candidate);
    EXPECT_EQ(sdrCandidate->OutputPresentationTargetIdentity(), sdrPta.preparing->identity);
    EXPECT_EQ(sdrCandidate->OutputPresentationTargetGeneration(),
              sdrPta.preparing->generation.value);
    EXPECT_EQ(sdrCandidate->OutputTransform().surfaceEncoding, OutputSurfaceEncoding::SDR);
    EXPECT_EQ(sdrCandidate->OutputTransform().primaries, OutputColorPrimaries::BT709);
    EXPECT_EQ(sdrCandidate->OutputTransform().transfer, OutputColorTransfer::SDR);
    EXPECT_EQ(sdrCandidate->OutputTransform().inputMode,
              VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
    EXPECT_FALSE(sdrCandidate->CandidateImageDescription());
    EXPECT_FALSE(sdrCandidate->PqOutputContract());

    const auto& coordinator = transitionService.Observer().Coordinator();
    ASSERT_TRUE(coordinator.GetActive());
    ASSERT_TRUE(coordinator.GetPending());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity,
              firstPresentation->reservation.coordinator.successorOwnerIdentity);
    EXPECT_EQ(coordinator.GetPending()->state, PendingOutputState::READY);
    EXPECT_EQ(coordinator.GetPending()->authorization.runtimeOutputRequest,
              newerDesired.request);
    EXPECT_EQ(coordinator.GetPending()->preparedResources.metadata.state,
              OutputResourceRequirementState::NOT_REQUIRED);
    EXPECT_EQ(coordinator.GetPending()->preparedResources.target.state,
              OutputResourceRequirementState::NOT_REQUIRED);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), candidate)
        << "candidate qualification/ARM must not itself transfer execution authority";

    EXPECT_EQ(sdrCandidate->OutputTransform().runtimeOutputRequest,
              std::optional{newerDesired.request});
    EXPECT_EQ(sdrCandidate->OutputPresentationTargetIdentity(), sdrPta.preparing->identity);
    EXPECT_EQ(sdrCandidate->OutputPresentationTargetGeneration(),
              sdrPta.preparing->generation.value);

    // Continue the same reverse-SDR production candidate through execution handoff and the
    // already-qualified activation transaction. Physical currentness remains PQ until this
    // candidate's own exact Wayland PRESENTED feedback is consumed.
    std::optional<
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority>
        sdrFirstPresentation;
    KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress lastSdrProgress{
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::UNAVAILABLE};
    for (unsigned int attempt = 0; attempt < 96 && !sdrFirstPresentation; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      lastSdrProgress =
          WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
      sdrFirstPresentation =
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
    }
    const auto blockedOnPresentReleaseActivation =
        WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system);
    if (!sdrFirstPresentation)
    {
      // The request/admission bridge is proven through execution handoff. Exact Wayland
      // PRESENTED promoted the PQ predecessor, but does not release WSI references. Keep the
      // present fence NOT_READY to prove destructive activation waits for its separate evidence.
      const auto activePta = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(activePta.active);
      auto* const pqRuntime =
          WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
              system, activePta.active->generation, activePta.active->identity);
      ASSERT_NE(pqRuntime, nullptr)
          << "lastProgress=" << static_cast<int>(lastSdrProgress)
          << " currentRuntime="
          << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                  ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                        ->Generation()
                  : 0)
          << " controllerStatePresent="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system).has_value();
      auto* const pqWayland = pqRuntime->WaylandTarget();
      ASSERT_NE(pqWayland, nullptr);
      ASSERT_TRUE(pqWayland->Target().IsReady());
      const auto* const pqLifecycle = pqWayland->Target().Lifecycle();
      const auto* const pqSwapchain = pqWayland->Target().Swapchain();
      ASSERT_NE(pqLifecycle, nullptr);
      ASSERT_NE(pqSwapchain, nullptr);
      std::size_t presentedPqImages{};
      for (uint32_t index = 0; index < pqSwapchain->ImageCount(); ++index)
      {
        if (pqLifecycle->State(index) ==
            KODI::RENDERING::VULKAN::VulkanWaylandImageState::PRESENT_QUEUED)
          ++presentedPqImages;
      }
      ASSERT_TRUE(blockedOnPresentReleaseActivation.present);
      EXPECT_TRUE(blockedOnPresentReleaseActivation.candidatePublicationReady);
      EXPECT_TRUE(blockedOnPresentReleaseActivation.outputDeferralBegun);
      EXPECT_TRUE(blockedOnPresentReleaseActivation.physicalActivationPlanValid);
      EXPECT_TRUE(blockedOnPresentReleaseActivation.destructiveActivationRequired);
      EXPECT_FALSE(blockedOnPresentReleaseActivation.predecessorSurfaceDestructionPerformed);
      EXPECT_FALSE(pqWayland->Target().CanDestroy());
      EXPECT_FALSE(pqWayland->Target().CanDestroyForDestructiveActivation())
          << "the present fence is not release evidence until its exact fence signals";
      EXPECT_TRUE(pqRuntime->IsLocallyQuiescent())
          << "application/runtime quiescence is independently established";
      EXPECT_GT(presentedPqImages, 0U);
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
          system));
      const auto blockedPta = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(blockedPta.active);
      ASSERT_TRUE(blockedPta.preparing);
      EXPECT_EQ(blockedPta.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ);
      EXPECT_EQ(blockedPta.preparing->identity.output.surfaceEncoding, OutputSurfaceEncoding::SDR);
      ASSERT_TRUE(coordinator.GetActive());
      ASSERT_TRUE(coordinator.GetPending());
      EXPECT_EQ(coordinator.GetPending()->authorization.runtimeOutputRequest,
                newerDesired.request);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
                sdrCandidate);
      state.presentFenceStatus = VK_SUCCESS;
      EXPECT_TRUE(pqWayland->Target().CanDestroyForDestructiveActivation());
      std::size_t stillQueuedImages{};
      for (uint32_t index = 0; index < pqSwapchain->ImageCount(); ++index)
      {
        if (pqLifecycle->State(index) ==
            KODI::RENDERING::VULKAN::VulkanWaylandImageState::PRESENT_QUEUED)
          ++stillQueuedImages;
      }
      EXPECT_GT(stillQueuedImages, 0U);
      const auto stillPhysicalPq = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(stillPhysicalPq.active);
      ASSERT_TRUE(stillPhysicalPq.preparing);
      EXPECT_EQ(stillPhysicalPq.active->identity.output.surfaceEncoding, OutputSurfaceEncoding::PQ)
          << "WSI release evidence alone must not promote the SDR successor";
      EXPECT_EQ(stillPhysicalPq.preparing->identity.output.surfaceEncoding,
                OutputSurfaceEncoding::SDR);
      for (unsigned int attempt = 0; attempt < 96 && !sdrFirstPresentation; ++attempt)
      {
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
        static_cast<void>(WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system));
        sdrFirstPresentation =
            WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      }
    }

    const auto postPresentReleaseActivation =
        WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system);
    const auto outputActivationDiagnostics =
        WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system);
    EXPECT_EQ(outputActivationDiagnostics.stage,
              KODI::WINDOWING::WAYLAND::OutputActivationDiagnosticStage::READY);
    EXPECT_TRUE(outputActivationDiagnostics.reservationValid);
    EXPECT_TRUE(outputActivationDiagnostics.reservationCorrelationMatches);
    EXPECT_TRUE(outputActivationDiagnostics.reservationPhysicalPlanMatches);
    EXPECT_GT(outputActivationDiagnostics.coordinatorPhysicalActivationPlanGeneration, 0U);
    EXPECT_GT(outputActivationDiagnostics.candidateSurfaceTokenGeneration, 0U);
    EXPECT_GT(outputActivationDiagnostics.activationAttemptGeneration, 0U);

    ASSERT_TRUE(sdrFirstPresentation)
        << "the exact SDR candidate never reached its first-presentation authority"
        << " controllerState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                       RuntimeControllerState(system))
                : -1)
        << " activationPhase="
        << (WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::
                                       ActivationPhase(system))
                : -1)
        << " blockedOnPresentRelease=" << blockedOnPresentReleaseActivation.present << "/"
        << blockedOnPresentReleaseActivation.predecessorSurfaceDestructionPerformed
        << " postPresentReleaseActivationTx=" << postPresentReleaseActivation.present << "/"
        << postPresentReleaseActivation.phase << "/"
        << postPresentReleaseActivation.candidatePublicationAttempted << "/"
        << postPresentReleaseActivation.candidatePublicationReady << "/"
        << postPresentReleaseActivation.outputReservationValid << "/"
        << postPresentReleaseActivation.physicalActivationPlanValid << "/"
        << postPresentReleaseActivation.destructiveActivationRequired << "/"
        << postPresentReleaseActivation.hostTicketPresent << "/"
        << postPresentReleaseActivation.runtimeTicketPresent << "/"
        << postPresentReleaseActivation.presentationCommitted << "/"
        << postPresentReleaseActivation.outputDeferralBegun << "/"
        << postPresentReleaseActivation.predecessorSurfaceDestructionPerformed << "/"
        << postPresentReleaseActivation.predecessorSurfaceDestroyed
        << " outputActivationDiagnosticStage="
        << static_cast<int>(outputActivationDiagnostics.stage)
        << " coordinatorResult=" << outputActivationDiagnostics.coordinatorResult
        << " ownerBindingStatus=" << outputActivationDiagnostics.ownerBindingStatus
        << " ownerBindingFailure=" << outputActivationDiagnostics.ownerBindingFailure
        << " ownerBindingKind=" << outputActivationDiagnostics.ownerBindingResourceKind
        << " ownerBindingMatches=" << outputActivationDiagnostics.ownerBindingMatchCount
        << " reservation=" << outputActivationDiagnostics.reservationValid << "/"
        << outputActivationDiagnostics.reservationCorrelationMatches << "/"
        << outputActivationDiagnostics.reservationPhysicalPlanMatches
        << " coordinatorPlanGeneration="
        << outputActivationDiagnostics.coordinatorPhysicalActivationPlanGeneration
        << " candidateSurfaceToken="
        << outputActivationDiagnostics.candidateSurfaceTokenGeneration
        << " activationAttempt=" << outputActivationDiagnostics.activationAttemptGeneration
        << " candidateActive=" << sdrCandidate->IsActive()
        << " presentationCommitted=" << sdrCandidate->PresentationCommitEntered()
        << " executionCurrent="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system) ==
            sdrCandidate)
        << " outputProgression="
        << WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system).request << "/"
        << WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system).scope << "/"
        << WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system).correlation
        << "/" << WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system).armed
        << " lastFailure="
        << WaylandVulkanOutputRealizationTestAccess::
               RuntimeControllerLastProgressFailureReason(system)
        << " retained="
        << (WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system) != nullptr)
        << " ptaActive="
        << (system.GetPresentationTargetAuthority().Snapshot().active
                ? system.GetPresentationTargetAuthority().Snapshot().active->generation.value
                : 0)
        << " ptaPreparing="
        << (system.GetPresentationTargetAuthority().Snapshot().preparing
                ? system.GetPresentationTargetAuthority().Snapshot().preparing->generation.value
                : 0)
        << " ptaRetiring="
        << (system.GetPresentationTargetAuthority().Snapshot().retiring
                ? system.GetPresentationTargetAuthority().Snapshot().retiring->generation.value
                : 0)
        << " presents=" << state.presents;
    ASSERT_TRUE(sdrFirstPresentation->IsValid());
    EXPECT_EQ(sdrFirstPresentation->candidateRuntime.owner,
              sdrCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(sdrFirstPresentation->candidateRuntime.runtimeGeneration,
              sdrCandidate->Generation());
    EXPECT_EQ(sdrFirstPresentation->candidateTarget.identity, sdrPta.preparing->identity);
    EXPECT_EQ(sdrFirstPresentation->candidateTarget.generation, sdrPta.preparing->generation);
    ASSERT_TRUE(sdrFirstPresentation->predecessorTarget);
    EXPECT_EQ(sdrFirstPresentation->predecessorTarget->identity, sdrPta.active->identity);
    EXPECT_EQ(sdrFirstPresentation->predecessorTarget->generation, sdrPta.active->generation);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              sdrCandidate);
    const auto sdrHeldPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(sdrHeldPta.active);
    ASSERT_TRUE(sdrHeldPta.preparing);
    EXPECT_EQ(sdrHeldPta.active->identity, promotedPta.active->identity);
    EXPECT_EQ(sdrHeldPta.preparing->identity, sdrFirstPresentation->candidateTarget.identity);
    EXPECT_EQ(sdrHeldPta.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
    ASSERT_TRUE(coordinator.GetActive());
    ASSERT_TRUE(coordinator.GetPending());
    EXPECT_EQ(coordinator.GetPending()->authorization.runtimeOutputRequest,
              newerDesired.request);
    // The joined test must provide the real GUI-only output that production presents. Reaching
    // FPA proves activation authority only; it does not fabricate a completed output publication.
    auto* const sdrExecutionRuntime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_EQ(sdrExecutionRuntime, sdrCandidate);
    ASSERT_TRUE(SubmitEmptyGuiFrame(*sdrExecutionRuntime));
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(sdrExecutionRuntime->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
    ASSERT_EQ(sdrExecutionRuntime->FrameCoordinator()->Advance(
                  GuiOnlyFrameInput(*sdrExecutionRuntime)),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    for (unsigned int attempt = 0;
         attempt < 32 && !sdrExecutionRuntime->OutputGraph()->Publication().Current(); ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      sdrExecutionRuntime->ProgressNativeFrameWork();
      static_cast<void>(sdrExecutionRuntime->FrameCoordinator()->Reconcile());
    }
    ASSERT_TRUE(sdrExecutionRuntime->OutputGraph()->Publication().Current())
        << "GUI-only SDR composition completed but its output realization was not published";
    EXPECT_EQ(state.presents, presentsBeforeSdrFirstPresentation)
        << "candidate staging/ARM/activation must not be treated as compositor presentation";

    const auto reversePresentationCount = state.presents;
    const auto reverseFeedbackRequestCount = feedbackRequests;
    system.PresentRender(true, false);
    ASSERT_EQ(state.presents, reversePresentationCount + 1);
    ASSERT_EQ(feedbackRequests, reverseFeedbackRequestCount + 1);
    const auto sdrFeedbackId = associatedFeedbackId;
    ASSERT_NE(sdrFeedbackId, 0U);
    EXPECT_EQ(associatedAuthority, sdrFirstPresentation->feedbackProvenanceIdentity);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system));

    // Submit success is not physical promotion. Only the feedback ID and authority paired with
    // this exact SDR first-present attempt are delivered as PRESENTED.
    const auto beforeSdrPresented = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(beforeSdrPresented.active);
    ASSERT_TRUE(beforeSdrPresented.preparing);
    EXPECT_EQ(beforeSdrPresented.active->identity, promotedPta.active->identity);
    EXPECT_EQ(beforeSdrPresented.preparing->identity, sdrFirstPresentation->candidateTarget.identity);
    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {sdrFeedbackId, sdrFirstPresentation->feedbackProvenanceIdentity,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                 16666667, 1});
    static_cast<void>(system.BeginRender());

    const auto sdrPromotedPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(sdrPromotedPta.active);
    ASSERT_TRUE(sdrPromotedPta.retiring);
    EXPECT_FALSE(sdrPromotedPta.preparing);
    EXPECT_EQ(sdrPromotedPta.active->identity, sdrFirstPresentation->candidateTarget.identity);
    EXPECT_EQ(sdrPromotedPta.active->generation, sdrFirstPresentation->candidateTarget.generation);
    EXPECT_EQ(sdrPromotedPta.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
    EXPECT_EQ(sdrPromotedPta.active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_EQ(sdrPromotedPta.retiring->identity, sdrFirstPresentation->predecessorTarget->identity);
    EXPECT_EQ(sdrPromotedPta.retiring->generation,
              sdrFirstPresentation->predecessorTarget->generation);
    EXPECT_EQ(sdrPromotedPta.retiring->lifecycle, PresentationTargetLifecycle::RETIRING);
    EXPECT_EQ(sdrPromotedPta.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
    EXPECT_FALSE(sdrPromotedPta.terminal &&
                 sdrPromotedPta.terminal->generation ==
                     sdrFirstPresentation->predecessorTarget->generation)
        << "the just-promoted predecessor must remain RETIRING; an older terminal-history entry "
           "may coexist in the authority snapshot";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
              (std::optional{KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                                 FirstPresentationOutcome::PRESENTED}));
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(
        system));
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              sdrCandidate);
    ASSERT_TRUE(coordinator.GetActive());
    EXPECT_EQ(coordinator.GetActive()->ownerIdentity,
              sdrFirstPresentation->reservation.coordinator.successorOwnerIdentity);
    EXPECT_FALSE(coordinator.GetPending());

    auto* const retainedPqPredecessor =
        WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system);
    ASSERT_EQ(retainedPqPredecessor, candidate);
    EXPECT_EQ(retainedPqPredecessor->OutputPresentationTargetIdentity(),
              sdrFirstPresentation->predecessorTarget->identity);
    EXPECT_EQ(retainedPqPredecessor->OutputPresentationTargetGeneration(),
              sdrFirstPresentation->predecessorTarget->generation.value);
    ASSERT_TRUE(retainedPqPredecessor->IsLocallyQuiescent());
    ASSERT_TRUE(retainedPqPredecessor->CompositionGraph());
    EXPECT_FALSE(retainedPqPredecessor->CompositionGraph()->Targets().HasOutstandingOwnership());
    const auto pqComposition =
        retainedPqPredecessor->CompositionGraph()->ObserveTargetPreparation();
    ASSERT_TRUE(pqComposition);
    EXPECT_EQ(pqComposition->poolGeneration, 47U);
    EXPECT_NE(pqComposition->poolGeneration, retainedPqPredecessor->Generation())
        << "the composition pool generation and candidate runtime generation are independent "
           "identity domains";
    const auto pqOwnerBindings = transitionService.OwnerBindingsFor(
        retainedPqPredecessor->ActiveOutputOwnerIdentity());
    const auto pqGuiBinding =
        std::find_if(pqOwnerBindings.begin(), pqOwnerBindings.end(), [](const auto& binding)
                     { return binding.kind == OutputResourceKind::GUI_COMPOSITE; });
    ASSERT_NE(pqGuiBinding, pqOwnerBindings.end());
    ASSERT_TRUE(pqGuiBinding->ownerResourceGeneration);
    EXPECT_EQ(*pqGuiBinding->ownerResourceGeneration, retainedPqPredecessor->Generation())
        << "the retirement resource identity must name this runtime-owned GUI composition, not "
           "reuse its pool generation as an owner identity";
    EXPECT_NE(*pqGuiBinding->ownerResourceGeneration, pqComposition->poolGeneration);

    // Exercise the existing Slice-5 retirement/reap boundary for the reverse transition too.
    const auto reverseRetiringGeneration = sdrPromotedPta.retiring->generation;
    const auto reverseRetiringIdentity = sdrPromotedPta.retiring->identity;
    WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
    const auto afterSdrRetirement = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(afterSdrRetirement.active);
    EXPECT_EQ(afterSdrRetirement.active->generation, sdrFirstPresentation->candidateTarget.generation);
    EXPECT_FALSE(afterSdrRetirement.retiring);
    ASSERT_TRUE(afterSdrRetirement.terminal);
    EXPECT_EQ(afterSdrRetirement.terminal->generation, reverseRetiringGeneration);
    EXPECT_EQ(afterSdrRetirement.terminal->identity, reverseRetiringIdentity);
    auto reverseReap =
        KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING;
    // Hold an exact acquired composition target with no GPU work submitted. This is the precise
    // outstanding ownership that must prevent GUI_COMPOSITE terminalization and predecessor reap.
    VulkanCompositionTargetLease heldCompositionTarget;
    ASSERT_EQ(retainedPqPredecessor->CompositionGraph()->Targets().Acquire(heldCompositionTarget),
              VulkanCompositionTargetPoolStatus::ACQUIRED);
    reverseReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    EXPECT_EQ(reverseReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING);
    EXPECT_TRUE(retainedPqPredecessor->CompositionGraph()->Targets().HasOutstandingOwnership());
    const auto guiBindingWhileHeld = transitionService.OwnerBindingsFor(
        retainedPqPredecessor->ActiveOutputOwnerIdentity());
    const auto pendingGuiBinding =
        std::find_if(guiBindingWhileHeld.begin(), guiBindingWhileHeld.end(), [](const auto& binding)
                     { return binding.kind == OutputResourceKind::GUI_COMPOSITE; });
    ASSERT_NE(pendingGuiBinding, guiBindingWhileHeld.end());
    EXPECT_EQ(pendingGuiBinding->lifecycle, OutputOwnerBindingLifecycle::RETIRING);
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::GuiCompositeParticipant(system))
        << "this joined runtime owns GUI composition directly; absence of an independently "
           "registered GUI participant is not missing completion evidence";
    ASSERT_EQ(heldCompositionTarget.ReleaseUnconsumed(),
              VulkanCompositionTargetPoolStatus::ACQUIRED);
    reverseReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    // Runtime-owned PQ image-description retirement is an accepted owner-thread task. The fake
    // Wayland executor must run that exact task before the controller can reap its runtime.
    descriptionHarness->executor->Drain();
    for (unsigned int attempt = 0;
         attempt < 8 && reverseReap !=
                            KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
         ++attempt)
      reverseReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    const auto reverseRetirementBindings = transitionService.OwnerBindingsFor(
        retainedPqPredecessor->ActiveOutputOwnerIdentity());
    const auto unresolvedReverseBinding =
        std::find_if(reverseRetirementBindings.begin(), reverseRetirementBindings.end(),
                     [](const auto& binding)
                     { return binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL; });
    const auto guiParticipant =
        WaylandVulkanOutputRealizationTestAccess::GuiCompositeParticipant(system);
    EXPECT_EQ(reverseReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        << "candidateDescriptionTerminal="
        << retainedPqPredecessor->IsCandidateImageDescriptionRetirementTerminal()
        << " locallyQuiescent=" << retainedPqPredecessor->IsLocallyQuiescent()
        << " resourcesTerminal=" << system.RetiredRuntimeResourcesTerminal(*retainedPqPredecessor)
        << " unresolvedBinding=" << (unresolvedReverseBinding != reverseRetirementBindings.end())
        << " kind=" << (unresolvedReverseBinding != reverseRetirementBindings.end()
                              ? static_cast<int>(unresolvedReverseBinding->kind)
                              : -1)
        << " lifecycle=" << (unresolvedReverseBinding != reverseRetirementBindings.end()
                                  ? static_cast<int>(unresolvedReverseBinding->lifecycle)
                                  : -1)
        << " ownerResourceGeneration="
        << (unresolvedReverseBinding != reverseRetirementBindings.end() &&
                    unresolvedReverseBinding->ownerResourceGeneration
                ? *unresolvedReverseBinding->ownerResourceGeneration
                : 0)
        << " ownerInstance="
        << (unresolvedReverseBinding != reverseRetirementBindings.end() &&
                    unresolvedReverseBinding->ownerInstanceIdentity
                ? unresolvedReverseBinding->ownerInstanceIdentity->value
                : 0)
        << " runtimeOwner=" << retainedPqPredecessor->OwnerInstanceIdentity().value
        << " runtimeGeneration=" << retainedPqPredecessor->Generation()
        << " compositionGraph=" << (retainedPqPredecessor->CompositionGraph() != nullptr)
        << " compositionTargetsOutstanding="
        << (retainedPqPredecessor->CompositionGraph()
                ? retainedPqPredecessor->CompositionGraph()->Targets().HasOutstandingOwnership()
                : true)
        << " guiState=" << (guiParticipant ? static_cast<int>(guiParticipant->state) : -1)
        << " guiActiveGeneration="
        << (guiParticipant && guiParticipant->active ? guiParticipant->active->resource.generation : 0)
        << " guiRetiringCount="
        << (guiParticipant ? guiParticipant->retiring.size() : 0);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system), nullptr);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              sdrCandidate);

    // Continue the same application-policy/production-controller route once more: SDR -> PQ.
    // This is not a direct PTA or coordinator mutation; the persistent GUI preference creates
    // the exact request and the ordinary staged-candidate/ARM/activation path consumes it.
    const auto previousSdrTarget = sdrPromotedPta.active.value();
    const auto previousSdrCoordinatorOwner =
        transitionService.Observer().Coordinator().GetActive()->ownerIdentity;
    const auto previousSdrDrawable = previousSdrTarget.identity.drawable;
    const auto previousSdrFeedbackId = sdrFeedbackId;
    const auto previousSdrFeedbackAuthority = sdrFirstPresentation->feedbackProvenanceIdentity;

    const auto previousSdrPresentRelease = presentIdentityFor(*sdrCandidate);
    ASSERT_TRUE(previousSdrPresentRelease)
        << "the SDR predecessor must retain its exact native present-release identity";
    EXPECT_EQ(previousSdrPresentRelease->swapchainGeneration,
              sdrCandidate->WaylandTarget()->Target().Swapchain()->Generation());

    const auto repeatedPqRequest = applicationPolicy.SetGuiOutputMode(
        GuiOutputMode::HDR, system.SupportsHDRGuiOutput());
    ASSERT_TRUE(repeatedPqRequest.changed);
    ASSERT_TRUE(repeatedPqRequest.request.IsValid());
    EXPECT_GT(repeatedPqRequest.request.generation, newerDesired.request.generation);
    EXPECT_EQ(repeatedPqRequest.request.domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(repeatedPqRequest.request.participants, RuntimeOutputParticipants::GUI_ONLY);
    system.OnRuntimeOutputRequestChanged(repeatedPqRequest.request);
    ASSERT_TRUE(system.BeginRender());

    const auto repeatedPqObservation =
        WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
    ASSERT_TRUE(repeatedPqObservation);
    ASSERT_EQ(repeatedPqObservation->request, repeatedPqRequest.request);
    ASSERT_TRUE(repeatedPqObservation->sigtQualification);
    EXPECT_TRUE(repeatedPqObservation->sigtQualification->surfaceQualified);
    EXPECT_TRUE(repeatedPqObservation->sigtQualification->imageDescriptionQualified);
    EXPECT_TRUE(repeatedPqObservation->sigtQualification->guiQualified);
    EXPECT_EQ(repeatedPqObservation->sigtQualification->videoRenderTarget,
              VulkanRuntimeStagedOutputRequestObservation::SigtQualification::
                  VideoRenderTargetRequirement::NOT_REQUIRED);
    ASSERT_TRUE(repeatedPqObservation->presentationCorrelation);
    ASSERT_TRUE(repeatedPqObservation->candidateScope);
    EXPECT_EQ(repeatedPqObservation->armState, VulkanRuntimePresentationArmState::ARMED);

    auto* const repeatedPqCandidate =
        WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
    ASSERT_NE(repeatedPqCandidate, nullptr);
    EXPECT_NE(repeatedPqCandidate->OwnerInstanceIdentity(),
              sdrCandidate->OwnerInstanceIdentity());
    EXPECT_NE(repeatedPqCandidate->OwnerInstanceIdentity(),
              firstPresentation->candidateRuntime.owner);
    ASSERT_TRUE(repeatedPqCandidate->CandidateImageDescription());
    EXPECT_EQ(repeatedPqCandidate->CandidateImageDescription()->GetSnapshot().state,
              WaylandCandidateImageDescriptionState::READY);
    ASSERT_NE(repeatedPqCandidate->WaylandTarget()->SurfaceOwner(), nullptr);
    EXPECT_EQ(repeatedPqCandidate->WaylandTarget()->SurfaceOwner()->SurfaceGeneration(),
              repeatedPqObservation->candidateScope->surfaceResourceGeneration);

    const auto repeatedPqPreparing = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(repeatedPqPreparing.active);
    ASSERT_TRUE(repeatedPqPreparing.preparing);
    EXPECT_EQ(repeatedPqPreparing.active->identity, previousSdrTarget.identity);
    EXPECT_EQ(repeatedPqPreparing.active->generation, previousSdrTarget.generation);
    EXPECT_NE(repeatedPqPreparing.preparing->generation, previousSdrTarget.generation);
    EXPECT_NE(repeatedPqPreparing.preparing->generation,
              firstPresentation->candidateTarget.generation);
    EXPECT_EQ(repeatedPqPreparing.preparing->identity,
              repeatedPqObservation->sigtQualification->presentationIdentity);
    EXPECT_EQ(repeatedPqPreparing.preparing->generation,
              repeatedPqObservation->sigtQualification->presentationGeneration);
    EXPECT_EQ(repeatedPqPreparing.preparing->identity.drawable, previousSdrDrawable)
        << "the unchanged drawable remains an exact current identity component";
    EXPECT_EQ(repeatedPqCandidate->OutputPresentationTargetIdentity(),
              repeatedPqPreparing.preparing->identity);
    EXPECT_EQ(repeatedPqCandidate->OutputPresentationTargetGeneration(),
              repeatedPqPreparing.preparing->generation.value);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              previousSdrCoordinatorOwner);
    EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->authorization
                  .runtimeOutputRequest,
              repeatedPqRequest.request);

    ASSERT_NE(pqGuiBinding, pqOwnerBindings.end());
    ASSERT_TRUE(pqGuiBinding->requirement.token);
    const auto stalePqOwnerCompletion = transitionService.CompleteOwnerResourceRetirement(
        firstPresentation->reservation.coordinator.successorOwnerIdentity,
        OutputResourceKind::GUI_COMPOSITE, *pqGuiBinding->requirement.token,
        OutputResourceCompletion::TERMINAL_SUCCESS);
    EXPECT_EQ(stalePqOwnerCompletion.status, OutputOwnerRetirementStatus::STALE)
        << "terminal GUI retirement evidence from the first PQ owner cannot complete resources "
           "for a later SDR/PQ generation";
    const auto afterStaleOwnerCompletion = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(afterStaleOwnerCompletion.active);
    ASSERT_TRUE(afterStaleOwnerCompletion.preparing);
    EXPECT_EQ(afterStaleOwnerCompletion.active->generation, previousSdrTarget.generation);
    EXPECT_EQ(afterStaleOwnerCompletion.preparing->generation,
              repeatedPqObservation->sigtQualification->presentationGeneration);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              sdrCandidate)
        << "old owner completion must not alter the new candidate's execution authority";

    std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                      FirstPresentationAuthority>
        repeatedPqFirstPresentation;
    for (unsigned int attempt = 0; attempt < 96 && !repeatedPqFirstPresentation; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      static_cast<void>(WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system));
      repeatedPqFirstPresentation =
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
    }
    ASSERT_TRUE(repeatedPqFirstPresentation);
    EXPECT_TRUE(repeatedPqFirstPresentation->IsValid());
    EXPECT_NE(repeatedPqFirstPresentation->feedbackProvenanceIdentity,
              firstPresentation->feedbackProvenanceIdentity);
    EXPECT_NE(repeatedPqFirstPresentation->feedbackProvenanceIdentity,
              sdrFirstPresentation->feedbackProvenanceIdentity);
    EXPECT_EQ(repeatedPqFirstPresentation->candidateRuntime.owner,
              repeatedPqCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(repeatedPqFirstPresentation->candidateRuntime.runtimeGeneration,
              repeatedPqCandidate->Generation());
    EXPECT_EQ(repeatedPqFirstPresentation->candidateTarget.identity,
              repeatedPqPreparing.preparing->identity);
    EXPECT_EQ(repeatedPqFirstPresentation->candidateTarget.generation,
              repeatedPqPreparing.preparing->generation);
    ASSERT_TRUE(repeatedPqFirstPresentation->predecessorTarget);
    EXPECT_EQ(repeatedPqFirstPresentation->predecessorTarget->identity,
              previousSdrTarget.identity);
    EXPECT_EQ(repeatedPqFirstPresentation->predecessorTarget->generation,
              previousSdrTarget.generation);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              repeatedPqCandidate);

    auto* const repeatedPqExecutionRuntime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_EQ(repeatedPqExecutionRuntime, repeatedPqCandidate);
    ASSERT_TRUE(SubmitEmptyGuiFrame(*repeatedPqExecutionRuntime));
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(repeatedPqExecutionRuntime->GuiGraph()->Frame().Poll(),
              VulkanGuiConsumerStatus::RECORDED);
    auto repeatedPqGuiInput = GuiOnlyFrameInput(*repeatedPqExecutionRuntime);
    ASSERT_TRUE(repeatedPqExecutionRuntime->OutputEnvironment());
    repeatedPqGuiInput.guiReferenceWhiteNits =
        repeatedPqExecutionRuntime->OutputEnvironment()->guiReferenceWhiteNits;
    ASSERT_EQ(repeatedPqExecutionRuntime->FrameCoordinator()->Advance(repeatedPqGuiInput),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(repeatedPqExecutionRuntime->FrameCoordinator()->Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE);
    ASSERT_TRUE(ProgressPqUntilPublished(*repeatedPqExecutionRuntime));
    ASSERT_TRUE(repeatedPqExecutionRuntime->PqPresentationGraph()->CanPresent());
    ASSERT_NE(repeatedPqExecutionRuntime->PqPresentationGraph()->ReadyOutput(), nullptr);

    const auto previousPresentCount = state.presents;
    const auto previousFeedbackRequestCount = feedbackRequests;
    system.PresentRender(true, false);
    descriptionHarness->executor->Drain();
    system.PresentRender(true, false);
    ASSERT_EQ(state.presents, previousPresentCount + 1);
    EXPECT_EQ(feedbackRequests, previousFeedbackRequestCount + 1)
        << "the exact repeated transition associates one fresh native presentation attempt";
    ASSERT_NE(associatedFeedbackId, 0U);
    EXPECT_NE(associatedFeedbackId, previousSdrFeedbackId);
    EXPECT_EQ(associatedAuthority, repeatedPqFirstPresentation->feedbackProvenanceIdentity);
    const auto repeatedPqFeedbackId = associatedFeedbackId;
    const auto repeatedPqFeedbackAuthority = associatedAuthority;
    ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));

    const auto repeatedPqPresentRelease = presentIdentityFor(*repeatedPqCandidate);
    ASSERT_TRUE(repeatedPqPresentRelease)
        << "the repeated PQ native presentation must expose its exact WSI release identity";
    EXPECT_NE(*repeatedPqPresentRelease, *previousSdrPresentRelease);
    EXPECT_EQ(repeatedPqPresentRelease->surfaceGeneration,
              repeatedPqCandidate->WaylandTarget()->SurfaceOwner()->SurfaceGeneration());
    EXPECT_EQ(repeatedPqPresentRelease->swapchainGeneration,
              repeatedPqCandidate->WaylandTarget()->Target().Swapchain()->Generation());
    EXPECT_EQ(repeatedPqPresentRelease->executionContext,
              repeatedPqCandidate->WaylandTarget()->Target().Swapchain()->ExecutionContext());
    EXPECT_NE(*repeatedPqPresentRelease, *firstPqPresentRelease);
    EXPECT_NE(repeatedPqFirstPresentation->feedbackProvenanceIdentity,
              firstPresentation->feedbackProvenanceIdentity);
    EXPECT_NE(repeatedPqFeedbackId, firstPqFeedbackId);
    EXPECT_EQ(repeatedPqExecutionRuntime->WaylandTarget()->Target().Swapchain()->PollPresentRelease(
                  *previousSdrPresentRelease),
              KODI::RENDERING::VULKAN::VulkanWaylandPresentReleaseStatus::STALE_OPERATION)
        << "a predecessor present-release identity must not release a successor swapchain image";

    // Late PRESENTED evidence from the already-consumed SDR transition must not promote the new
    // PQ PREPARING target. Only the exact fresh feedback id + FPA provenance may do so.
    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {previousSdrFeedbackId, previousSdrFeedbackAuthority,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {}, 0, 0});
    WaylandVulkanOutputRealizationTestAccess::ConsumeNativePresentationFeedback(system);
    const auto afterStaleRepeatEvidence = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(afterStaleRepeatEvidence.active);
    ASSERT_TRUE(afterStaleRepeatEvidence.preparing);
    EXPECT_EQ(afterStaleRepeatEvidence.active->generation, previousSdrTarget.generation);
    EXPECT_EQ(afterStaleRepeatEvidence.preparing->generation,
              repeatedPqFirstPresentation->candidateTarget.generation);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));

    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {repeatedPqFeedbackId, repeatedPqFeedbackAuthority,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                 16666667, 1});
    static_cast<void>(system.BeginRender());
    const auto repeatedPqPromoted = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(repeatedPqPromoted.active);
    ASSERT_TRUE(repeatedPqPromoted.retiring);
    EXPECT_FALSE(repeatedPqPromoted.preparing);
    EXPECT_EQ(repeatedPqPromoted.active->generation,
              repeatedPqFirstPresentation->candidateTarget.generation);
    EXPECT_EQ(repeatedPqPromoted.active->identity,
              repeatedPqFirstPresentation->candidateTarget.identity);
    EXPECT_EQ(repeatedPqPromoted.active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_EQ(repeatedPqPromoted.retiring->generation, previousSdrTarget.generation);
    EXPECT_EQ(repeatedPqPromoted.retiring->identity, previousSdrTarget.identity);
    EXPECT_EQ(repeatedPqPromoted.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              repeatedPqCandidate);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              repeatedPqFirstPresentation->reservation.coordinator.successorOwnerIdentity);
    EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());

    WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
    const auto repeatedPqTerminal = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(repeatedPqTerminal.active);
    ASSERT_TRUE(repeatedPqTerminal.terminal);
    EXPECT_EQ(repeatedPqTerminal.active->generation,
              repeatedPqFirstPresentation->candidateTarget.generation);
    EXPECT_EQ(repeatedPqTerminal.terminal->generation, previousSdrTarget.generation);
    EXPECT_EQ(repeatedPqTerminal.terminal->identity, previousSdrTarget.identity);
    EXPECT_FALSE(repeatedPqTerminal.retiring);
    auto repeatedPqReap =
        KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING;
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    for (unsigned int attempt = 0;
         attempt < 16 && repeatedPqReap !=
                              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
         ++attempt)
      repeatedPqReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    EXPECT_EQ(repeatedPqReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system),
              nullptr);
    const auto repeatedSdrBindings =
        transitionService.OwnerBindingsFor(previousSdrCoordinatorOwner);
    EXPECT_FALSE(repeatedSdrBindings.empty());
    EXPECT_TRUE(std::all_of(repeatedSdrBindings.begin(), repeatedSdrBindings.end(),
                            [](const auto& binding) {
                              return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL;
                            }))
        << "the SDR predecessor's GUI/resource owner bindings must be terminal before the "
           "repeated route is considered complete";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              repeatedPqCandidate);

    // Produce a fresh, exact GUI_ONLY/PQ request generation without publishing the intermediate
    // SDR preference. This exercises the non-destructive same-surface activation path rather
    // than relying on semantic equality or a retained predecessor pointer as preservation proof.
    ASSERT_EQ(applicationPolicy.GetGuiOutputMode(), GuiOutputMode::HDR);
    const auto skippedSdrPreference = applicationPolicy.SetGuiOutputMode(
        GuiOutputMode::SDR, system.SupportsHDRGuiOutput());
    ASSERT_TRUE(skippedSdrPreference.changed);
    const auto preservedPqRequest = applicationPolicy.SetGuiOutputMode(
        GuiOutputMode::HDR, system.SupportsHDRGuiOutput());
    ASSERT_TRUE(preservedPqRequest.changed);
    ASSERT_TRUE(preservedPqRequest.request.IsValid());
    EXPECT_GT(preservedPqRequest.request.generation, repeatedPqRequest.request.generation);
    EXPECT_EQ(preservedPqRequest.request.domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(preservedPqRequest.request.participants, RuntimeOutputParticipants::GUI_ONLY);
    system.OnRuntimeOutputRequestChanged(preservedPqRequest.request);
    std::optional<VulkanRuntimeStagedOutputRequestObservation> preservedObservation;
    for (unsigned int attempt = 0; attempt < 96 && !preservedObservation; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      static_cast<void>(system.BeginRender());
      const auto observation =
          WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
      if (observation && observation->request == preservedPqRequest.request &&
          observation->presentationCorrelation && observation->candidateScope)
        preservedObservation = observation;
    }
    ASSERT_TRUE(preservedObservation)
        << "request=" << preservedPqRequest.request.generation << "/"
        << static_cast<int>(preservedPqRequest.request.domain) << "/"
        << static_cast<int>(preservedPqRequest.request.participants)
        << " pendingRequest="
        << (WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system)
                ? WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system)
                      ->generation
                : 0)
        << " controllerState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(
                      system))
                : -1)
        << " currentRuntime="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->OwnerInstanceIdentity()
                      .value
                : 0)
        << " progressFailure="
        << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
               system);
    ASSERT_EQ(preservedObservation->request, preservedPqRequest.request);
    ASSERT_TRUE(preservedObservation->sigtQualification);
    ASSERT_TRUE(preservedObservation->presentationCorrelation);
    ASSERT_TRUE(preservedObservation->candidateScope);
    EXPECT_EQ(preservedObservation->armState, VulkanRuntimePresentationArmState::ARMED);
    auto* const preservedCandidate =
        WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
    ASSERT_NE(preservedCandidate, nullptr);
    ASSERT_TRUE(preservedCandidate->WaylandTarget());
    EXPECT_EQ(preservedCandidate->WaylandTarget()->SurfaceDomain(),
              repeatedPqCandidate->WaylandTarget()->SurfaceDomain());
    const auto preservedPredecessorTarget = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(preservedPredecessorTarget.active);
    ASSERT_TRUE(preservedPredecessorTarget.preparing);
    EXPECT_EQ(preservedPredecessorTarget.active->identity,
              repeatedPqCandidate->OutputPresentationTargetIdentity());
    EXPECT_EQ(preservedPredecessorTarget.active->generation.value,
              repeatedPqCandidate->OutputPresentationTargetGeneration());
    EXPECT_EQ(preservedPredecessorTarget.preparing->identity,
              preservedObservation->sigtQualification->presentationIdentity);
    EXPECT_EQ(preservedPredecessorTarget.preparing->generation,
              preservedObservation->sigtQualification->presentationGeneration);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
              PendingOutputState::READY);
    std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
        FirstPresentationAuthority>
        preservedFirstPresentation;
    auto preservedProgress = VulkanRuntimeGenerationProgress::WAITING;
    std::string preservedProgressTrace;
    for (unsigned int attempt = 0; attempt < 96 && !preservedFirstPresentation; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      preservedProgress =
          WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      const auto progression =
          WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system);
      preservedProgressTrace +=
          std::to_string(static_cast<int>(preservedProgress)) + ":" +
          std::to_string(controllerState ? static_cast<int>(*controllerState) : -1) + ":" +
          std::to_string(progression.staged) + ",";
      preservedFirstPresentation =
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      if (preservedProgress == VulkanRuntimeGenerationProgress::UNAVAILABLE)
        break;
    }
    ASSERT_TRUE(preservedFirstPresentation)
        << "progress=" << static_cast<int>(preservedProgress)
        << " progressTrace=" << preservedProgressTrace
        << " controllerState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(
                      system))
                : -1)
        << " staged=" << (WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system) !=
                           nullptr)
        << " currentOwner="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->OwnerInstanceIdentity()
                      .value
                : 0)
        << " progressFailure="
        << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
               system);
    ASSERT_TRUE(preservedFirstPresentation->IsValid());
    ASSERT_TRUE(preservedFirstPresentation->predecessorTarget);
    ASSERT_TRUE(preservedFirstPresentation->preservedPredecessorBacking);
    EXPECT_FALSE(preservedFirstPresentation->plan.destructiveActivationRequired);
    EXPECT_EQ(preservedFirstPresentation->plan.expectedDisposition,
              PreviousSurfaceDisposition::PRESERVED);
    EXPECT_EQ(preservedFirstPresentation->predecessorBacking,
              KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                  PredecessorBackingDisposition::PRESERVED);
    EXPECT_EQ(preservedFirstPresentation->preservedPredecessorBacking->predecessorRuntime,
              preservedFirstPresentation->plan.predecessorRuntimeIdentity);
    EXPECT_EQ(preservedFirstPresentation->preservedPredecessorBacking->successorRuntime,
              preservedFirstPresentation->plan.candidateRuntimeIdentity);
    EXPECT_EQ(preservedFirstPresentation->preservedPredecessorBacking->predecessorNativeTarget,
              repeatedPqCandidate->WaylandTarget()->Target().Identity());
    EXPECT_EQ(preservedFirstPresentation->preservedPredecessorBacking->successorNativeTarget,
              preservedCandidate->WaylandTarget()->Target().Identity());
    EXPECT_TRUE(preservedFirstPresentation->preservedPredecessorBacking->sharedSurfaceDomain);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::
                    IsPendingFirstPresentationAuthorityCurrent(system,
                                                               *preservedFirstPresentation));
    auto* const preservedExecutionRuntime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_EQ(preservedExecutionRuntime, preservedCandidate);
    const auto heldPreservedPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(heldPreservedPta.active);
    ASSERT_TRUE(heldPreservedPta.preparing);
    EXPECT_EQ(heldPreservedPta.active->identity,
              preservedFirstPresentation->predecessorTarget->identity);
    EXPECT_EQ(heldPreservedPta.active->generation,
              preservedFirstPresentation->predecessorTarget->generation);
    EXPECT_EQ(heldPreservedPta.preparing->identity,
              preservedFirstPresentation->candidateTarget.identity);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetPending());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetPending()->state,
              PendingOutputState::READY);

    ASSERT_TRUE(SubmitEmptyGuiFrame(*preservedExecutionRuntime));
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(preservedExecutionRuntime->GuiGraph()->Frame().Poll(),
              VulkanGuiConsumerStatus::RECORDED);
    auto preservedInput = GuiOnlyFrameInput(*preservedExecutionRuntime);
    ASSERT_TRUE(preservedExecutionRuntime->OutputEnvironment());
    preservedInput.guiReferenceWhiteNits =
        preservedExecutionRuntime->OutputEnvironment()->guiReferenceWhiteNits;
    ASSERT_EQ(preservedExecutionRuntime->FrameCoordinator()->Advance(preservedInput),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(preservedExecutionRuntime->FrameCoordinator()->Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE);
    ASSERT_TRUE(ProgressPqUntilPublished(*preservedExecutionRuntime));
    ASSERT_TRUE(preservedExecutionRuntime->PqPresentationGraph()->CanPresent());

    const auto preservedSubmitCount = state.presents;
    const auto preservedFeedbackCount = feedbackRequests;
    system.PresentRender(true, false);
    descriptionHarness->executor->Drain();
    system.PresentRender(true, false);
    ASSERT_EQ(state.presents, preservedSubmitCount + 1);
    ASSERT_EQ(feedbackRequests, preservedFeedbackCount + 1);
    const auto preservedFeedbackId = associatedFeedbackId;
    ASSERT_NE(preservedFeedbackId, 0U);
    const auto preservedFeedbackAuthority = associatedAuthority;
    EXPECT_EQ(preservedFeedbackAuthority,
              preservedFirstPresentation->feedbackProvenanceIdentity);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));

    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {preservedFeedbackId, preservedFeedbackAuthority,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                 16666667, 1});
    static_cast<void>(system.BeginRender());
    const auto preservedPromoted = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(preservedPromoted.active);
    ASSERT_TRUE(preservedPromoted.retiring);
    EXPECT_FALSE(preservedPromoted.preparing);
    EXPECT_EQ(preservedPromoted.active->identity,
              preservedFirstPresentation->candidateTarget.identity);
    EXPECT_EQ(preservedPromoted.active->generation,
              preservedFirstPresentation->candidateTarget.generation);
    EXPECT_EQ(preservedPromoted.retiring->identity,
              preservedFirstPresentation->predecessorTarget->identity);
    EXPECT_EQ(preservedPromoted.retiring->generation,
              preservedFirstPresentation->predecessorTarget->generation);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              preservedCandidate);
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              preservedFirstPresentation->reservation.coordinator.successorOwnerIdentity);
    EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());

    WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
    const auto preservedTerminal = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(preservedTerminal.terminal);
    EXPECT_EQ(preservedTerminal.terminal->identity,
              preservedFirstPresentation->predecessorTarget->identity);
    EXPECT_EQ(preservedTerminal.terminal->generation,
              preservedFirstPresentation->predecessorTarget->generation);
    EXPECT_FALSE(preservedTerminal.retiring);
    const auto sharedDomain = preservedCandidate->WaylandTarget()->SurfaceDomain();
    ASSERT_TRUE(sharedDomain);
    const auto nativeSurfaceDestroyCount = state.surfaceDestroys;
    const auto predecessorSwapchainDestroyCount = std::count(
        state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain");
    auto preservedReap =
        KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING;
    for (unsigned int attempt = 0;
         attempt < 16 && preservedReap !=
                              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
         ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      descriptionHarness->executor->Drain();
      preservedReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    }
    EXPECT_EQ(preservedReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system), nullptr);
    EXPECT_EQ(std::count(state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain"),
              predecessorSwapchainDestroyCount + 1)
        << "predecessor-specific swapchain is retired even though its shared native surface remains";
    EXPECT_EQ(preservedCandidate->WaylandTarget()->SurfaceDomain(), sharedDomain);
    EXPECT_TRUE(sharedDomain->IsValid());
    EXPECT_EQ(sharedDomain->SurfaceIdentity(),
              preservedFirstPresentation->preservedPredecessorBacking->sharedSurface);
    EXPECT_EQ(state.surfaceDestroys, nativeSurfaceDestroyCount)
        << "predecessor-specific swapchain/runtime retirement must not destroy the shared native "
           "surface still owned by the active successor";
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "reaping the exact predecessor must not remove the promoted coordinator active owner";
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              preservedFirstPresentation->reservation.coordinator.successorOwnerIdentity);
  }

  if (qualifyNativeVideoAdmission)
  {
    // The producer request uses the same deterministic libplacebo API fixture as graph tests.
    // Keep that fake GPU state alive for the runtime graph's lifetime; no real
    // pl_vulkan_import() is reached by this admission-only regression.
    CDVDClock clock;
    clock.Discontinuity(0.0);
    clock.SetTimelineGeneration(1);
    CTestVulkanNativeRenderMsg renderMessage;
    CRenderManager renderManager(clock, &renderMessage, system.GetPresentationTargetAuthority(),
                                 system.GetVideoColorPolicyAuthority(),
                                 system.GetVideoOutputPreparationAuthority(),
                                 system.GetVideoOutputTransitionService());
    struct RestoreWinSystem
    {
      CWinSystemBase* previous{CServiceBroker::GetWinSystem()};
      ~RestoreWinSystem() { CServiceBroker::RegisterWinSystem(previous); }
    } restoreWinSystem;
    CServiceBroker::RegisterWinSystem(&system);
    auto& graphicsContext = system.GetGfxContext();
    struct RestoreViewWindow
    {
      CGraphicContext& context;
      CRect previous;
      ~RestoreViewWindow()
      {
        context.SetViewWindow(previous.x1, previous.y1, previous.x2, previous.y2);
      }
    } restoreViewWindow{graphicsContext, graphicsContext.GetViewWindow()};
    graphicsContext.SetViewWindow(0.0F, 0.0F, 3840.0F, 2160.0F);
    g_videoGraphAttachState = &admissionState;
    admissionStateReset.armed = true;
    const bool admitted = system.AdmitNativeVideo(VideoGraphAttachRequest(), renderManager);
    ASSERT_TRUE(admitted);
    ASSERT_TRUE(system.GetVideoOutputTransitionService().Observer().Coordinator().GetActive())
        << "first native-video admission must not discard the already-promoted GUI-only PQ owner";

    auto* const runtime =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_NE(runtime, nullptr);
    ASSERT_NE(runtime->VideoGraph(), nullptr);
    auto executionAuthority =
        WaylandVulkanOutputRealizationTestAccess::RuntimeExecutionAuthority(system);
    ASSERT_NE(executionAuthority, nullptr);
    auto videoRenderer = std::make_unique<VulkanVideoRenderer>(
        *runtime->VideoGraph(), runtime->VideoGraph()->RuntimeValidityToken(),
        std::move(executionAuthority));

    VideoPicture picture;
    picture.identity = {91, 1, 1};
    picture.sourcePacketSequence = picture.identity.sequence;
    picture.sourceContributorIdentity = {picture.identity.sequence,
                                          picture.identity.timelineGeneration};
    picture.sourceDisplayGeometry = MakeVideoSourceDisplayGeometryState(
        1, 1, 0, 0, 0.0, false, 0);
    picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
    picture.executionScanState =
        KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
    picture.sourceColorState = KODI::VIDEO::BuildUnknownVideoSourceColorState(
        64, 36, 64, 36, AV_PIX_FMT_YUV420P,
        {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
         KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT});
    picture.sourceColorState.classification = KODI::VIDEO::VideoSourceClassification::SDR;
    picture.iWidth = 64;
    picture.iHeight = 36;
    picture.iDisplayWidth = 64;
    picture.iDisplayHeight = 36;
    picture.pts = 0.0;
    ASSERT_TRUE(videoRenderer->Configure(picture, 59.94F, 0));

    ASSERT_TRUE(CTestVulkanNativeTransportAccess::BindRenderer(renderManager, videoRenderer.get()));
    const auto renderInfo = videoRenderer->GetRenderInfo();
    ASSERT_GT(renderInfo.max_buffer_size, 1);
    CTestVulkanNativeTransportAccess::ConfigurePresentationPool(renderManager,
                                                                 renderInfo.max_buffer_size);
    ASSERT_TRUE(system.GetVideoColorPolicyAuthority().GetPublished());

    // Re-enter the production admission path with the real renderer owner so the RenderManager
    // publication and renderer context have the same lifetime as a playback session.
    ASSERT_TRUE(system.AdmitNativeVideo(VideoGraphAttachRequest(), renderManager));
    const auto coordinatorBeforeContent =
        system.GetVideoOutputTransitionService().Observer().Coordinator().GetActive();
    ASSERT_TRUE(coordinatorBeforeContent)
        << "idempotent native-video admission must preserve the already-promoted GUI-only PQ owner";
    const auto expectedPhysicalOutputOwner = coordinatorBeforeContent->ownerIdentity;
    WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(system,
                                                                                     nativeSnapshot);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "updating the runtime test snapshot must not mutate output ownership";

    WaylandVulkanOutputRealizationTestAccess::RefreshOutputEnvironmentForTesting(system);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "owner loss occurred while refreshing output-environment state";
    const auto refreshedPolicySnapshots =
        system.GetVideoColorPolicyAuthority().GetPublished();
    ASSERT_TRUE(refreshedPolicySnapshots);
    auto contentSnapshot = nativeSnapshot;
    contentSnapshot.outputEnvironmentIdentity =
        refreshedPolicySnapshots->outputEnvironment.Identity();
    WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
        system, contentSnapshot);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "updating the content snapshot must not mutate output ownership";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                  .outputEnvironment.Identity(),
              refreshedPolicySnapshots->outputEnvironment.Identity());

    const auto sourcePolicy = renderManager.ResolveColorPolicy(picture);
    const auto ownerAfterColorPolicy =
        transitionService.Observer().Coordinator().GetActive();
    ASSERT_TRUE(ownerAfterColorPolicy)
        << "color-policy resolution must not mutate physical output ownership";
    EXPECT_EQ(ownerAfterColorPolicy->ownerIdentity, expectedPhysicalOutputOwner)
        << "color-policy generation revocation must preserve the exact committed output owner";
    ASSERT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, sourcePolicy),
              KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT);
    ASSERT_EQ(sourcePolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::SDR_BT709);
    ASSERT_EQ(picture.sourceColorState.classification,
              KODI::VIDEO::VideoSourceClassification::SDR);
    ASSERT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);

    renderManager.UpdateSourceLifetimeEpoch(picture.identity.epoch,
                                            "PHASE6_SDR_CONTENT_PUBLICATION");
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "source-lifetime publication must not revoke the committed physical output owner";
    renderManager.PublishQualifiedRuntimeContentRequirement(picture, sourcePolicy);
    const auto ownerAfterContentPublication =
        transitionService.Observer().Coordinator().GetActive();
    ASSERT_TRUE(ownerAfterContentPublication)
        << "content-requirement publication must not replace the committed physical output owner";
    EXPECT_EQ(ownerAfterContentPublication->ownerIdentity, expectedPhysicalOutputOwner);
    auto publication =
        WaylandVulkanOutputRealizationTestAccess::PendingRuntimeContentRequirement(system);
    ASSERT_TRUE(publication);
    ASSERT_EQ(publication->requirement, KODI::WINDOWING::RuntimeContentRequirement::SDR);
    EXPECT_EQ(publication->sourceEpoch, picture.identity.epoch);
    EXPECT_EQ(publication->sourceSequence, picture.identity.sequence);
    EXPECT_EQ(publication->timelineGeneration, picture.identity.timelineGeneration);
    EXPECT_TRUE(renderManager.IsRuntimeContentRequirementPublicationCurrent(*publication));

    const auto activeBeforeContent = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(activeBeforeContent.active);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive())
        << "the active physical PQ target must have its exact coordinator owner before content "
           "changes its participant set";
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              expectedPhysicalOutputOwner);
    EXPECT_EQ(activeBeforeContent.active->identity.output.surfaceEncoding,
              OutputSurfaceEncoding::PQ);
    EXPECT_EQ(activeBeforeContent.active->identity.surface, nativeSnapshot.surfaceIdentity);
    EXPECT_EQ(activeBeforeContent.active->identity.drawable,
              nativeSnapshot.geometry.drawableGeneration);
    WaylandVulkanOutputRealizationTestAccess::ConsumeRuntimeContentRequirementForTesting(system);
    const auto systemPolicySnapshots = system.GetVideoColorPolicyAuthority().GetPublished();
    ASSERT_TRUE(systemPolicySnapshots);
    EXPECT_EQ(publication->rendererPolicyGeneration, systemPolicySnapshots->renderer.generation);
    EXPECT_EQ(publication->displayPolicyGeneration, systemPolicySnapshots->display.generation);
    EXPECT_EQ(publication->settingsPolicyGeneration, systemPolicySnapshots->settings.generation);
    EXPECT_TRUE(systemPolicySnapshots->display.hdrEnabled);
    EXPECT_TRUE(systemPolicySnapshots->display.pqBt2020);
    EXPECT_TRUE(systemPolicySnapshots->display.peakLuminanceNits);
    EXPECT_TRUE(systemPolicySnapshots->outputEnvironment.IsValidForDisplay(
        publication->displayPolicyGeneration));
    EXPECT_TRUE(systemPolicySnapshots->outputEnvironment.HasAuthoritativeGuiFacts());
    EXPECT_TRUE(systemPolicySnapshots->outputEnvironment.range);

    auto applicationRequest = applicationPolicy.CurrentRequest();
    ASSERT_TRUE(applicationRequest);
    EXPECT_EQ(applicationRequest->domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(applicationRequest->participants, RuntimeOutputParticipants::VIDEO_GUI);
    EXPECT_EQ(applicationPolicy.GetContentRequirement(),
              KODI::WINDOWING::RuntimeContentRequirement::SDR);
    auto preparationRequest =
        WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system);
    ASSERT_TRUE(preparationRequest)
        << "qualified SDR content plus persistent HDR GUI policy must publish the exact PQ video "
           "preparation request before runtime recipe consumption";
    EXPECT_EQ(preparationRequest->sourceIdentity.epoch, picture.identity.epoch);
    EXPECT_EQ(preparationRequest->sourceIdentity.sequence, picture.identity.sequence);
    EXPECT_EQ(preparationRequest->sourceIdentity.timelineGeneration,
              picture.identity.timelineGeneration);
    EXPECT_EQ(preparationRequest->desiredEncoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
    EXPECT_EQ(preparationRequest->desiredMode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
    ASSERT_TRUE(preparationRequest->outputProcessingIntent);
    EXPECT_EQ(preparationRequest->outputProcessingIntent->applicationRequest, *applicationRequest);
    EXPECT_EQ(preparationRequest->outputProcessingIntent->sourceRequirement.sourceEpoch,
              publication->sourceEpoch);
    EXPECT_EQ(preparationRequest->outputProcessingIntent->sourceRequirement.sourceSequence,
              publication->sourceSequence);
    EXPECT_EQ(preparationRequest->outputProcessingIntent->sourceRequirement.timelineGeneration,
              publication->timelineGeneration);
    EXPECT_EQ(preparationRequest->outputProcessingIntent->preparationIntentGeneration,
              preparationRequest->intentGeneration);
    EXPECT_TRUE(renderManager.IsVideoOutputPreparationRequestCurrent(*preparationRequest));
    EXPECT_EQ(preparationRequest->rendererPolicyGeneration,
              system.GetVideoColorPolicyAuthority().GetPublished()->renderer.generation);
    EXPECT_EQ(preparationRequest->displayPolicyGeneration,
              system.GetVideoColorPolicyAuthority().GetPublished()->display.generation);
    EXPECT_EQ(preparationRequest->settingsPolicyGeneration,
              system.GetVideoColorPolicyAuthority().GetPublished()->settings.generation);
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                     .outputTransitionCorrelation);
    const auto* exactActiveOwner =
        WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
            system, activeBeforeContent.active->generation, activeBeforeContent.active->identity);
    ASSERT_NE(exactActiveOwner, nullptr);
    ASSERT_TRUE(exactActiveOwner->OutputPolicy());
    EXPECT_EQ(exactActiveOwner->OutputPolicy()->encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(exactActiveOwner->OutputPolicy()->outputPrimaries, OutputColorPrimaries::BT2020);
    if (deferCandidateDescriptionReady)
      descriptionHarness->deferNextReady = true;
    WaylandVulkanOutputRealizationTestAccess::ConsumeVideoOutputPreparationForTesting(system);
    if (omitProcessingIntentForLivenessTest)
    {
      // Model the valid native-HDR/PQ preparation shape: this stable source/output route has no
      // SDR-to-PQ processing intent. Keep RenderManager's exact current request synchronized so
      // the normal owner-thread admission path validates the same optional-absent request.
      preparationRequest->outputProcessingIntent.reset();
      ASSERT_TRUE(preparationRequest->IsValid());
      ASSERT_TRUE(CTestVulkanNativeTransportAccess::ReplaceCurrentPreparationRequestForTesting(
          renderManager, *preparationRequest));
      system.OnVideoOutputPreparationRequested(*preparationRequest);
      WaylandVulkanOutputRealizationTestAccess::ConsumeVideoOutputPreparationForTesting(system);
    }
    // Finish the remaining production owner-thread phases after the preparation mailbox is
    // consumed: environment reconciliation and exact application-request acknowledgement.
    system.ProgressRuntimeStateBeforeRender();
    const auto completedOwnerSnapshots = system.GetVideoColorPolicyAuthority().GetPublished();
    ASSERT_TRUE(completedOwnerSnapshots);
    contentSnapshot.outputEnvironmentIdentity =
        completedOwnerSnapshots->outputEnvironment.Identity();
    WaylandVulkanOutputRealizationTestAccess::UpdateNativeRuntimeSnapshotForTesting(
        system, contentSnapshot);
    auto recipeAfterContent =
        WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
    EXPECT_EQ(recipeAfterContent.outputPolicy,
              WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system));
    EXPECT_EQ(recipeAfterContent.outputEnvironment.Identity(),
              system.GetVideoColorPolicyAuthority().GetPublished()->outputEnvironment.Identity());
    EXPECT_EQ(contentSnapshot.outputEnvironmentIdentity,
              system.GetVideoColorPolicyAuthority().GetPublished()->outputEnvironment.Identity());
    EXPECT_EQ(recipeAfterContent.runtimeOutputRequest, *applicationRequest);
    ASSERT_TRUE(recipeAfterContent.videoOutputPreparationIntent);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->sourceIdentity.epoch,
              picture.identity.epoch);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->sourceIdentity.sequence,
              picture.identity.sequence);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->sourceIdentity.timelineGeneration,
              picture.identity.timelineGeneration);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->desiredEncoding,
              KODI::VIDEO::OutputEncoding::PQ_BT2020);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->desiredMode,
              KODI::VIDEO::VideoOutputMode::HDR_PQ);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->outputProcessingIntent,
              preparationRequest->outputProcessingIntent);
    EXPECT_EQ(recipeAfterContent.outputPolicy.encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(recipeAfterContent.outputPolicy.outputPrimaries, OutputColorPrimaries::BT2020);
    EXPECT_TRUE(recipeAfterContent.videoRequest);

    const auto ptaAfterContent = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(ptaAfterContent.active);
    EXPECT_EQ(ptaAfterContent.active->identity, activeBeforeContent.active->identity);
    ASSERT_TRUE(ptaAfterContent.preparing);
    EXPECT_EQ(ptaAfterContent.preparing->identity,
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetIdentity);
    EXPECT_EQ(ptaAfterContent.preparing->generation.value,
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetGeneration.value);
    EXPECT_EQ(ptaAfterContent.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
    EXPECT_EQ(ptaAfterContent.active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_EQ(ptaAfterContent.active->identity, exactActiveOwner->OutputPresentationTargetIdentity());
    EXPECT_EQ(ptaAfterContent.active->generation.value,
              exactActiveOwner->OutputPresentationTargetGeneration());
    EXPECT_EQ(ptaAfterContent.preparing->lifecycle, PresentationTargetLifecycle::PREPARING);
    EXPECT_EQ(ptaAfterContent.preparing->useAdmission, PresentationTargetUseAdmission::CLOSED);
    EXPECT_EQ(ptaAfterContent.preparing->identity.surface, contentSnapshot.surfaceIdentity);
    ASSERT_TRUE(contentSnapshot.geometry.drawableGeneration);
    EXPECT_EQ(ptaAfterContent.preparing->identity.drawable,
              *contentSnapshot.geometry.drawableGeneration);
    EXPECT_EQ(ptaAfterContent.preparing->identity.output.surfaceEncoding,
              OutputSurfaceEncoding::PQ);
    EXPECT_EQ(ptaAfterContent.preparing->identity.output.primaries,
              OutputColorPrimaries::BT2020);
    EXPECT_EQ(ptaAfterContent.preparing->identity.output.transfer, OutputColorTransfer::PQ);
    EXPECT_EQ(ptaAfterContent.preparing->identity.output.targetEncoding,
              KODI::VIDEO::OutputEncoding::PQ_BT2020);
    EXPECT_TRUE(recipeAfterContent.videoOutputPreparationIntent->IsValid());
    EXPECT_EQ(recipeAfterContent.runtimeOutputRequest, applicationRequest);
    ASSERT_TRUE(recipeAfterContent.runtimeOutputRequest->IsValid());
    EXPECT_EQ(recipeAfterContent.runtimeOutputRequest->domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(recipeAfterContent.runtimeOutputRequest->participants,
              RuntimeOutputParticipants::VIDEO_GUI);
    EXPECT_TRUE(recipeAfterContent.outputPolicy.IsValid());
    EXPECT_EQ(recipeAfterContent.outputPolicy.encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(recipeAfterContent.outputPolicy.outputPrimaries, OutputColorPrimaries::BT2020);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->outputPolicyAuthorityIdentity,
              recipeAfterContent.outputPolicy.authorityIdentity);
    EXPECT_EQ(recipeAfterContent.videoOutputPreparationIntent->outputPolicyGeneration,
              recipeAfterContent.outputPolicy.generation);
    const auto brokerPolicy =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
    ASSERT_NE(brokerPolicy, nullptr);
    EXPECT_EQ(brokerPolicy.get(), &applicationPolicy);
    EXPECT_EQ(brokerPolicy->CurrentRequest(), recipeAfterContent.runtimeOutputRequest);
    EXPECT_TRUE(renderManager.IsVideoOutputPreparationRequestCurrent(*preparationRequest));
    EXPECT_EQ(ptaAfterContent.active->identity.output.surfaceEncoding,
              OutputSurfaceEncoding::PQ);
    EXPECT_EQ(ptaAfterContent.active->identity.output.primaries, OutputColorPrimaries::BT2020);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              exactActiveOwner);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system),
              exactActiveOwner);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
                  system, ptaAfterContent.active->generation, ptaAfterContent.active->identity),
              exactActiveOwner);
    ASSERT_TRUE(exactActiveOwner->OutputTransitionProvenance())
        << "this route must accept a physically committed PQ predecessor whose runtime retains "
           "the exact provenance of its already-presented transition";

    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::CanPrepareDesiredRecipeBesideCurrentRuntime(
        system))
        << "successor gate="
        << WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system);

    std::optional<VulkanRuntimeStagedOutputRequestObservation> stagedVideoCandidate;
    VulkanRuntimeGenerationProgress videoProgress = VulkanRuntimeGenerationProgress::WAITING;
    std::string videoProgressTrace;
    for (unsigned int attempt = 0; attempt < 48 && !stagedVideoCandidate; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      videoProgress = WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system);
      stagedVideoCandidate =
          WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      const auto* const executionRuntime =
          WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
      videoProgressTrace += std::to_string(static_cast<int>(videoProgress)) + ":" +
                            std::to_string(controllerState ? static_cast<int>(*controllerState)
                                                           : -1) + ":" +
                            std::to_string(executionRuntime ? executionRuntime->Generation() : 0) +
                            ":" +
                            std::to_string(
                                WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(
                                    system)
                                    .staged) +
                            ",";
    }
    ASSERT_TRUE(stagedVideoCandidate)
        << "VIDEO_GUI PQ candidate did not stage after exact SDR content publication; progress="
        << static_cast<int>(videoProgress) << " failure="
        << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
               system)
        << " failureCode="
        << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureCode(
               system)
        << " controllerState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(
                      system))
                : -1)
        << " stagedState="
        << WaylandVulkanOutputRealizationTestAccess::OutputProgressionState(system).staged
        << " activation="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system).present
        << ":"
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system).phase
        << " activationCandidatePublication="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .candidatePublicationAttempted
        << ":"
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .candidatePublicationReady
        << " currentRuntime="
        << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system) != nullptr)
        << " pendingFpa="
        << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
               .has_value()
        << " hostCanStage="
        << WaylandVulkanOutputRealizationTestAccess::CanPrepareDesiredRecipeBesideCurrentRuntime(
               system)
        << " successorGateReason="
        << WaylandVulkanOutputRealizationTestAccess::LastSuccessorGateReason(system)
        << " activeRuntime="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->Generation()
                : 0)
        << " activeMatchesRecipe="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system) &&
            recipeAfterContent.outputPolicy ==
                *WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                     ->OutputPolicy())
        << " progressTrace=" << videoProgressTrace;

    if (deferCandidateDescriptionReady)
    {
      auto* const pendingDescriptionCandidate =
          WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
      ASSERT_NE(pendingDescriptionCandidate, nullptr);
      ASSERT_TRUE(pendingDescriptionCandidate->CandidateImageDescription());
      EXPECT_EQ(pendingDescriptionCandidate->CandidateImageDescription()->GetSnapshot().state,
                WaylandCandidateImageDescriptionState::PENDING);
      const auto pendingDescriptionPreparation =
          WaylandVulkanOutputRealizationTestAccess::StagedPreparationObservation(system);
      ASSERT_TRUE(pendingDescriptionPreparation);
      EXPECT_FALSE(system.GetVideoOutputPreparationAuthority().CandidateScope())
          << "a pending physical description must not be published as OUTPUT_METADATA";
      ASSERT_TRUE(descriptionHarness->CompletePending());
      EXPECT_EQ(pendingDescriptionCandidate->CandidateImageDescription()->GetSnapshot().state,
                WaylandCandidateImageDescriptionState::READY);
      EXPECT_FALSE(system.GetVideoOutputPreparationAuthority().CandidateScope())
          << "READY alone does not publish metadata; the production preparation progression "
             "must consume a fresh exact frame intent";
    }

    if (refreshVideoIntentBeforeFirstCurrent)
    {
      // Exercise the black-run ordering: the exact candidate has staged, but the first frame
      // has not yet become PRESENT_CURRENT. A newer preparation-intent generation for the exact
      // source must refresh presentation qualification without revoking the runtime execution
      // route that will produce that first current frame.
      auto* const candidateBeforeIntentRefresh =
          WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
      ASSERT_NE(candidateBeforeIntentRefresh, nullptr);
      const auto preparationBeforeIntentRefresh =
          WaylandVulkanOutputRealizationTestAccess::StagedPreparationObservation(system);
      ASSERT_TRUE(preparationBeforeIntentRefresh);
      const auto candidateScopeBeforeRefresh =
          system.GetVideoOutputPreparationAuthority().CandidateScope();
      if (!deferCandidateDescriptionReady)
      {
        ASSERT_TRUE(candidateScopeBeforeRefresh);
      }
      VideoPicture nextPicture;
      nextPicture.SetParams(picture);
      ++nextPicture.identity.sequence;
      nextPicture.sourcePacketSequence = nextPicture.identity.sequence;
      nextPicture.sourceContributorIdentity = {nextPicture.identity.sequence,
                                               nextPicture.identity.timelineGeneration};
      auto nextPublication = *publication;
      ++nextPublication.publicationGeneration;
      nextPublication.sourceSequence = nextPicture.identity.sequence;
      ASSERT_TRUE(nextPublication.IsValid());
      CTestVulkanNativeTransportAccess::PublishPictureBoundContentRequirementForTesting(
          renderManager, nextPublication);
      publication = nextPublication;
      system.OnRuntimeContentRequirementChanged(nextPublication);
      WaylandVulkanOutputRealizationTestAccess::ConsumeRuntimeContentRequirementForTesting(system);
      applicationRequest = applicationPolicy.CurrentRequest();
      ASSERT_TRUE(applicationRequest);
      const auto refreshedSnapshots = system.GetVideoColorPolicyAuthority().GetPublished();
      ASSERT_TRUE(refreshedSnapshots);
      auto nextPreparationRequest =
          renderManager.CreateVideoOutputPreparationRequestForOutput(
              nextPublication, *applicationRequest, refreshedSnapshots->outputEnvironment,
              preparationRequest->desiredOutputState, *preparationRequest->outputImageDescription);
      ASSERT_TRUE(nextPreparationRequest);
      if (omitProcessingIntentForLivenessTest)
        nextPreparationRequest->outputProcessingIntent.reset();
      if (sameIntentGenerationRefresh)
      {
        nextPreparationRequest->intentGeneration = preparationRequest->intentGeneration;
        if (nextPreparationRequest->outputProcessingIntent)
          nextPreparationRequest->outputProcessingIntent->preparationIntentGeneration =
              nextPreparationRequest->intentGeneration;
      }
      if (changeTargetContractForRefresh)
      {
        ASSERT_TRUE(sameIntentGenerationRefresh);
        nextPreparationRequest->desiredOutputState.renderTarget.peakLuminanceNits = 900.0F;
      }
      ASSERT_TRUE(nextPreparationRequest->IsValid());
      if (omitProcessingIntentForLivenessTest || sameIntentGenerationRefresh ||
          changeTargetContractForRefresh)
      {
        ASSERT_TRUE(CTestVulkanNativeTransportAccess::ReplaceCurrentPreparationRequestForTesting(
            renderManager, *nextPreparationRequest));
      }
      EXPECT_NE(nextPreparationRequest->sourceIdentity.sequence,
                preparationRequest->sourceIdentity.sequence);
      system.OnVideoOutputPreparationRequested(*nextPreparationRequest);
      const auto pendingRefresh =
          WaylandVulkanOutputRealizationTestAccess::PendingVideoOutputPreparation(system);
      if (pendingRefresh && *pendingRefresh != *nextPreparationRequest)
      {
        WaylandVulkanOutputRealizationTestAccess::ConsumeVideoOutputPreparationForTesting(system);
        system.OnVideoOutputPreparationRequested(*nextPreparationRequest);
      }
      WaylandVulkanOutputRealizationTestAccess::ConsumeVideoOutputPreparationForTesting(system);
      ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                      .videoOutputPreparationIntent);
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system)
                    .videoOutputPreparationIntent->sourceIdentity.sequence,
                nextPreparationRequest->sourceIdentity.sequence)
          << "the owner-thread preparation path must publish the refreshed source intent";
      picture.SetParams(nextPicture);
      preparationRequest = nextPreparationRequest;
      recipeAfterContent = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);
      if (changeTargetContractForRefresh)
      {
        EXPECT_NE(WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system),
                  candidateBeforeIntentRefresh)
            << "same-generation target-contract changes must revoke, not refresh, the candidate";
        EXPECT_FALSE(system.GetVideoOutputPreparationAuthority().CandidateScope());
        system.DetachVideoRenderManager(renderManager);
        ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
        videoRenderer->UnInit();
        videoRenderer.reset();
        return;
      }
      stagedVideoCandidate =
          WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
      ASSERT_TRUE(stagedVideoCandidate);
      EXPECT_EQ(stagedVideoCandidate->armState,
                VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
      const auto refreshedStagedPreparation =
          WaylandVulkanOutputRealizationTestAccess::StagedPreparationObservation(system);
      ASSERT_TRUE(refreshedStagedPreparation);
      EXPECT_EQ(refreshedStagedPreparation->intent,
                *recipeAfterContent.videoOutputPreparationIntent);
      EXPECT_EQ(refreshedStagedPreparation->intent.sourceIdentity.sequence,
                picture.identity.sequence);
      auto* const retainedCandidate =
          WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
      ASSERT_NE(retainedCandidate, nullptr);
      EXPECT_EQ(retainedCandidate, candidateBeforeIntentRefresh)
          << "per-picture intent refresh must retain the exact staged execution candidate";
      EXPECT_EQ(retainedCandidate->State(), VulkanRuntimeState::PREPARING);
      EXPECT_FALSE(retainedCandidate->HasCompletedPqOutputForPresentation());
      const auto refreshedCandidateScope =
          system.GetVideoOutputPreparationAuthority().CandidateScope();
      ASSERT_TRUE(refreshedCandidateScope);
      EXPECT_EQ(refreshedCandidateScope->sourceIdentity, nextPreparationRequest->sourceIdentity);
      EXPECT_EQ(refreshedCandidateScope->intentGeneration,
                nextPreparationRequest->intentGeneration);
      EXPECT_EQ(refreshedCandidateScope->runtimeCandidateOwner,
                candidateBeforeIntentRefresh->OwnerInstanceIdentity());
      EXPECT_EQ(refreshedCandidateScope->runtimeGeneration,
                candidateBeforeIntentRefresh->Generation());
      if (candidateScopeBeforeRefresh)
      {
        EXPECT_EQ(refreshedCandidateScope->runtimeCandidateOwner,
                  candidateScopeBeforeRefresh->runtimeCandidateOwner);
        EXPECT_EQ(refreshedCandidateScope->runtimeGeneration,
                  candidateScopeBeforeRefresh->runtimeGeneration);
        EXPECT_EQ(refreshedCandidateScope->presentationGeneration,
                  candidateScopeBeforeRefresh->presentationGeneration);
        EXPECT_EQ(refreshedCandidateScope->presentationIdentity,
                  candidateScopeBeforeRefresh->presentationIdentity);
        EXPECT_EQ(refreshedCandidateScope->imageDescriptionResourceGeneration,
                  candidateScopeBeforeRefresh->imageDescriptionResourceGeneration);
      }
      const auto ptaDuringIntentRefresh = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(ptaDuringIntentRefresh.active);
      ASSERT_TRUE(ptaDuringIntentRefresh.preparing);
      EXPECT_EQ(ptaDuringIntentRefresh.active->identity, activeBeforeContent.active->identity);
      EXPECT_EQ(ptaDuringIntentRefresh.preparing->identity,
                recipeAfterContent.videoOutputPreparationIntent->presentationTargetIdentity);
      EXPECT_FALSE(
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system));

      // This regression ends at execution liveness. The next downstream boundary is collection
      // of the new frame's exact output-target facts; it is intentionally not allowed to alter
      // targetUse or canonical geometry semantics here.
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
                exactActiveOwner);
      EXPECT_EQ(retainedCandidate->VideoGraph() != nullptr, true);
      if (continueAfterIntentRefresh)
      {
        EXPECT_EQ(nextPreparationRequest->intentGeneration,
                  preparationBeforeIntentRefresh->intent.intentGeneration);
      }
      else
      {
      system.DetachVideoRenderManager(renderManager);
      ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
      videoRenderer->UnInit();
      videoRenderer.reset();
      return;
      }
    }
    EXPECT_EQ(stagedVideoCandidate->request, *applicationRequest);
    EXPECT_EQ(stagedVideoCandidate->armState,
              VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
    const auto stagedPreparation =
        WaylandVulkanOutputRealizationTestAccess::StagedPreparationObservation(system);
    ASSERT_TRUE(stagedPreparation);
    EXPECT_EQ(stagedPreparation->intent, *recipeAfterContent.videoOutputPreparationIntent);
    EXPECT_EQ(stagedPreparation->intent.outputProcessingIntent,
              preparationRequest->outputProcessingIntent);

    auto* const pqVideoCandidate =
        WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
    ASSERT_NE(pqVideoCandidate, nullptr);
    EXPECT_NE(pqVideoCandidate, exactActiveOwner);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              exactActiveOwner)
        << "staging a VIDEO_GUI participant successor must retain the exact PQ GUI predecessor "
           "as execution-current until the candidate's exact video output is ready";
    ASSERT_TRUE(pqVideoCandidate->OutputPolicy());
    EXPECT_EQ(pqVideoCandidate->OutputPolicy()->encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(pqVideoCandidate->OutputPolicy()->outputPrimaries, OutputColorPrimaries::BT2020);
    ASSERT_TRUE(pqVideoCandidate->WaylandTarget());
    ASSERT_TRUE(exactActiveOwner->WaylandTarget());
    EXPECT_EQ(pqVideoCandidate->WaylandTarget()->SurfaceDomain(),
              exactActiveOwner->WaylandTarget()->SurfaceDomain());
    EXPECT_EQ(pqVideoCandidate->OutputPresentationTargetGeneration(),
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetGeneration.value);
    EXPECT_EQ(pqVideoCandidate->OutputPresentationTargetIdentity(),
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetIdentity);
    EXPECT_EQ(applicationRequest->domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(applicationRequest->participants, RuntimeOutputParticipants::VIDEO_GUI);
    EXPECT_EQ(picture.sourceColorState.classification,
              KODI::VIDEO::VideoSourceClassification::SDR);
    EXPECT_EQ(picture.sourceColorState.encoding.primaries, AVCOL_PRI_BT709);
    EXPECT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);
    EXPECT_FALSE(recipeAfterContent.outputTransitionCorrelation);

    // Let the real candidate bootstrap publish its separate candidate execution route. The
    // controller's CurrentExecutionRuntime() continues to identify the active execution route;
    // candidate publication does not hand off that route or change physical currentness.
    for (unsigned int attempt = 0;
         attempt < 12 && !pqVideoCandidate->IsCandidateVideoExecutionReady(); ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      static_cast<void>(WaylandVulkanOutputRealizationTestAccess::ProgressRuntimeController(system));
    }
    ASSERT_TRUE(pqVideoCandidate->IsCandidateVideoExecutionReady())
        << "candidate-local GUI target bootstrap should qualify execution without promoting PTA";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              exactActiveOwner);
    const auto participantExecutionAuthority =
        WaylandVulkanOutputRealizationTestAccess::RuntimeExecutionAuthority(system);
    ASSERT_TRUE(participantExecutionAuthority);
    const auto participantExecution = participantExecutionAuthority->ObserveExecution();
    ASSERT_TRUE(participantExecution.active.published);
    EXPECT_EQ(participantExecution.active.owner, exactActiveOwner->OwnerInstanceIdentity());
    EXPECT_EQ(participantExecution.active.runtimeGeneration, exactActiveOwner->Generation());
    ASSERT_TRUE(participantExecution.candidate.published);
    EXPECT_TRUE(participantExecution.candidate.executable);
    EXPECT_EQ(participantExecution.candidate.owner, pqVideoCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(participantExecution.candidate.runtimeGeneration, pqVideoCandidate->Generation());
    const auto heldParticipantPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(heldParticipantPta.active);
    ASSERT_TRUE(heldParticipantPta.preparing);
    EXPECT_EQ(heldParticipantPta.active->identity, activeBeforeContent.active->identity);
    EXPECT_EQ(heldParticipantPta.active->generation, activeBeforeContent.active->generation);
    EXPECT_EQ(heldParticipantPta.preparing->identity,
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetIdentity);
    EXPECT_EQ(heldParticipantPta.preparing->generation.value,
              recipeAfterContent.videoOutputPreparationIntent->presentationTargetGeneration.value);
    EXPECT_FALSE(pqVideoCandidate->HasCompletedPqOutputForPresentation());
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system));
    const auto heldVideoObservation =
        WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
    ASSERT_TRUE(heldVideoObservation);
    EXPECT_EQ(heldVideoObservation->armState,
              VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
    ASSERT_NE(pqVideoCandidate->VideoGraph(), nullptr);
    auto* const candidateRuntime = const_cast<VulkanRuntimeBundle*>(pqVideoCandidate);
    auto* const candidateGraph = candidateRuntime->VideoGraph();
    KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::SetSoftwareImporter(
        *candidateGraph, std::make_unique<Hdr10TestSourceImporter>());
    EXPECT_EQ(sourcePolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::SDR_BT709);
    const auto sdrToPqPolicy = renderManager.ResolveColorPolicy(picture);
    EXPECT_EQ(picture.sourceColorState.classification,
              KODI::VIDEO::VideoSourceClassification::SDR);
    EXPECT_EQ(picture.sourceColorState.encoding.primaries, AVCOL_PRI_BT709);
    EXPECT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);
    EXPECT_FALSE(picture.sourceColorState.staticMetadata.masteringDisplay);
    EXPECT_FALSE(picture.sourceColorState.staticMetadata.contentLight);
    EXPECT_FALSE(picture.sourceColorState.HasUsableDynamicMetadata());
    EXPECT_EQ(sdrToPqPolicy.disposition, KODI::VIDEO::PolicyDisposition::SUPPORTED);
    EXPECT_EQ(sdrToPqPolicy.execution, KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
    EXPECT_EQ(sdrToPqPolicy.processing.path, KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR);
    EXPECT_EQ(sdrToPqPolicy.processing.colorMap.mode,
              KODI::VIDEO::VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE);
    EXPECT_EQ(sdrToPqPolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
    EXPECT_EQ(sdrToPqPolicy.desiredOutput.mode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
    EXPECT_EQ(sdrToPqPolicy.desiredOutput.outputSignal.decision,
              KODI::VIDEO::OutputStaticMetadataDecision::OMIT);
    ASSERT_TRUE(sdrToPqPolicy.outputProcessingIntent);
    EXPECT_EQ(*sdrToPqPolicy.outputProcessingIntent,
              *preparationRequest->outputProcessingIntent);
    EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, sdrToPqPolicy),
              KODI::VIDEO::ColorPolicyTransportStatus::VALID_QUALIFIED);

    const auto reservation = renderManager.ReservePresentation(picture.identity);
    ASSERT_TRUE(reservation);
    CTestVulkanNativeTransportAccess::ConfigureFrameSchedulerForTest(renderManager, picture,
                                                                       59.94F);
    renderManager.ShowVideo(true);
    volatile std::atomic_bool stop{false};
    const auto videoSubmission = renderManager.AddVideoPicture(
        picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *reservation, sdrToPqPolicy);
    ASSERT_EQ(videoSubmission.result, CRenderManager::PictureSubmissionResult::ACCEPTED)
        << "the production RenderManager path must admit the exact generation-qualified SDR→PQ "
           "request, acknowledge the output, and submit through the candidate graph";
    if (advanceIntentAfterFrameAdmission)
    {
      const auto admittedFrameAuthorization =
          CTestVulkanNativeTransportAccess::CandidateFrameAuthorizationForTesting(
              renderManager, reservation->handle);
      ASSERT_TRUE(admittedFrameAuthorization)
          << "frame 18 must own its exact candidate execution authorization at admission";
      EXPECT_EQ(admittedFrameAuthorization->frameIdentity, picture.identity);
      EXPECT_EQ(admittedFrameAuthorization->frameHandle, reservation->handle);

      auto* const candidateBeforeRefresh =
          WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system);
      ASSERT_NE(candidateBeforeRefresh, nullptr);
      VideoPicture nextPicture;
      nextPicture.SetParams(picture);
      ++nextPicture.identity.sequence;
      nextPicture.sourcePacketSequence = nextPicture.identity.sequence;
      nextPicture.sourceContributorIdentity = {nextPicture.identity.sequence,
                                               nextPicture.identity.timelineGeneration};
      auto nextPublication = *publication;
      ++nextPublication.publicationGeneration;
      nextPublication.sourceSequence = nextPicture.identity.sequence;
      ASSERT_TRUE(nextPublication.IsValid());
      CTestVulkanNativeTransportAccess::PublishPictureBoundContentRequirementForTesting(
          renderManager, nextPublication);
      publication = nextPublication;
      system.OnRuntimeContentRequirementChanged(nextPublication);
      WaylandVulkanOutputRealizationTestAccess::ConsumeRuntimeContentRequirementForTesting(system);

      applicationRequest = applicationPolicy.CurrentRequest();
      ASSERT_TRUE(applicationRequest);
      const auto snapshots = system.GetVideoColorPolicyAuthority().GetPublished();
      ASSERT_TRUE(snapshots);
      auto nextPreparationRequest = renderManager.CreateVideoOutputPreparationRequestForOutput(
          nextPublication, *applicationRequest, snapshots->outputEnvironment,
          preparationRequest->desiredOutputState, *preparationRequest->outputImageDescription);
      ASSERT_TRUE(nextPreparationRequest);
      EXPECT_NE(nextPreparationRequest->sourceIdentity, picture.identity);
      system.OnVideoOutputPreparationRequested(*nextPreparationRequest);
      WaylandVulkanOutputRealizationTestAccess::ConsumeVideoOutputPreparationForTesting(system);
      preparationRequest = nextPreparationRequest;
      recipeAfterContent = WaylandVulkanOutputRealizationTestAccess::DesiredRecipe(system);

      const auto refreshedScope = system.GetVideoOutputPreparationAuthority().CandidateScope();
      ASSERT_TRUE(refreshedScope);
      EXPECT_EQ(refreshedScope->sourceIdentity, nextPreparationRequest->sourceIdentity);
      EXPECT_EQ(refreshedScope->runtimeCandidateOwner,
                candidateBeforeRefresh->OwnerInstanceIdentity());
      EXPECT_EQ(refreshedScope->runtimeGeneration, candidateBeforeRefresh->Generation());
      EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system),
                candidateBeforeRefresh)
          << "advancing the intent must not revoke the candidate that admitted frame 18";
      const auto stillOwnedAuthorization =
          CTestVulkanNativeTransportAccess::CandidateFrameAuthorizationForTesting(
              renderManager, reservation->handle);
      ASSERT_TRUE(stillOwnedAuthorization);
      EXPECT_EQ(*stillOwnedAuthorization, *admittedFrameAuthorization);
    }
    EXPECT_TRUE(candidateGraph->HasPendingSubmission());
    EXPECT_FALSE(candidateGraph->Producer().Publication().Current());
    EXPECT_EQ(admissionState.renderCalls, 1U)
        << "the candidate graph must execute the deterministic producer exactly once";
    EXPECT_EQ(pqVideoCandidate->OutputPolicy()->encoding, OutputSurfaceEncoding::PQ);
    auto sdrOutputRoute = participantExecutionAuthority->AcquireExecutableForOutput(
        sourcePolicy.desiredOutput);
    EXPECT_FALSE(sdrOutputRoute)
        << "the real SDR source policy has no exact executable route while both physical/current "
           "and staged VIDEO_GUI candidates are PQ";
    EXPECT_FALSE(heldVideoObservation->presentationCorrelation);
    EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending())
        << "do not fabricate an output-transition transaction for a participant-only change";

    // Continue through the ordinary scheduler/render/window-system bridge. The frame identity
    // was accepted above by AddVideoPicture; FrameMove selects that exact queued frame, BeginRender
    // publishes it to the active and staged runtime graphs, and RenderManager::Render publishes
    // the real output-target preparation facts. PresentRender still presents the exact ACTIVE
    // GUI-only predecessor until the candidate obtains its own PRESENTED proof.
    renderManager.FrameMove();
    const auto selectedPresentation = renderManager.GetVideoPresentationInfo();
    ASSERT_TRUE(selectedPresentation.IsCurrent());
    EXPECT_EQ(selectedPresentation.identity.epoch, picture.identity.epoch);
    EXPECT_EQ(selectedPresentation.identity.sequence, picture.identity.sequence);
    EXPECT_EQ(selectedPresentation.identity.timelineGeneration,
              picture.identity.timelineGeneration);
    ASSERT_TRUE(selectedPresentation.geometry);
    ASSERT_NE(selectedPresentation.rendererCapabilities.rendererExecutionGeneration, 0U);

    const auto pqOutputDrawCallsBeforeCandidateProgress = state.pqOutputDrawCalls;
    const auto exactCandidateScope =
        system.GetVideoOutputPreparationAuthority().CandidateScope();
    ASSERT_TRUE(exactCandidateScope);
    std::optional<CurrentOutputAuthorizationCommand> handedOffCandidateCommand;
    unsigned int candidateHandoffCalls{};
    GuiCompositeParticipant fakeGuiParticipant;
    bool exposeFakeGuiParticipant{true};
    WaylandVulkanOutputRealizationTestAccess::SetOutputAuthorizationHandoffForTesting(
        system, [&handedOffCandidateCommand, &candidateHandoffCalls, &exactCandidateScope,
                 &picture](const CurrentOutputAuthorizationCommand& command) {
          using Delivery = CurrentOutputAuthorizationCommandDeliveryStatus;
          if (!command.IsTransportValid() || !command.candidatePreparationScope ||
              *command.candidatePreparationScope != *exactCandidateScope ||
              !command.candidateFrameAuthorization ||
              command.candidateFrameAuthorization->frameIdentity != picture.identity ||
              command.candidateFrameAuthorization->candidateScope.sourceIdentity.sequence >
                  command.candidatePreparationScope->sourceIdentity.sequence ||
              !command.authorization.targetUse ||
              command.authorization.targetUse->targetGeneration !=
                  exactCandidateScope->presentationGeneration ||
              command.authorization.targetUse->targetIdentity !=
                  exactCandidateScope->presentationIdentity ||
              command.authorization.identity.epoch != picture.identity.epoch ||
              command.authorization.identity.sequence != picture.identity.sequence ||
              command.authorization.identity.timelineGeneration !=
                  picture.identity.timelineGeneration ||
              command.policy.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
              !command.preparation || !command.guiPreparation)
            return Delivery::INVALID;

          ++candidateHandoffCalls;
          if (!handedOffCandidateCommand)
          {
            handedOffCandidateCommand = command;
            return Delivery::ACCEPTED;
          }
          return HasSameQualifiedOutputCommand(*handedOffCandidateCommand, command)
                     ? Delivery::DUPLICATE
                     : Delivery::STALE;
        });
    WaylandVulkanOutputRealizationTestAccess::SetGuiCompositePreparationForTesting(
        system,
        [&fakeGuiParticipant, &handedOffCandidateCommand](
            const GuiCompositePreparationRequest& request,
            GuiCompositeResourceIdentity resource) {
          if (!handedOffCandidateCommand || !handedOffCandidateCommand->guiPreparation ||
              !SameGuiCompositePreparationRequest(
                  request, *handedOffCandidateCommand->guiPreparation))
            return false;
          const auto requestStatus = fakeGuiParticipant.Request(request);
          if (requestStatus != GuiCompositeParticipantStatus::ACCEPTED &&
              requestStatus != GuiCompositeParticipantStatus::DUPLICATE &&
              requestStatus != GuiCompositeParticipantStatus::REQUALIFIED)
            return false;
          const auto readyStatus = fakeGuiParticipant.ReportPreparation(
              request, GuiCompositeBackendPreparationResult::READY, resource);
          const auto snapshot = fakeGuiParticipant.GetSnapshot();
          return (readyStatus == GuiCompositeParticipantStatus::READY ||
                  readyStatus == GuiCompositeParticipantStatus::DUPLICATE) &&
                 snapshot.ready && snapshot.ready->resource == resource &&
                 SameGuiCompositePreparationRequest(snapshot.ready->request, request);
        },
        [&fakeGuiParticipant, &exposeFakeGuiParticipant]()
            -> std::optional<GuiCompositeParticipantSnapshot> {
          if (!exposeFakeGuiParticipant)
            return std::nullopt;
          return fakeGuiParticipant.GetSnapshot();
        });
    CScopedVulkanTestProcessThread processThread;
    ASSERT_TRUE(CServiceBroker::GetAppMessenger()->IsProcessThread());
    bool videoTargetValidAfterVideoPass{false};
    bool videoTargetValidAfterGuiPass{false};
    for (unsigned int frame = 0;
         frame < 24 && !pqVideoCandidate->HasCompletedVideoPqOutputForPresentation(); ++frame)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      const bool began = system.BeginRender();
      if (!began)
      {
        const auto controllerState =
            WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
        ASSERT_TRUE(pqVideoCandidate->HasCompletedVideoPqOutputForPresentation() && controllerState &&
                    *controllerState == VulkanRuntimeGenerationState::State::QUIESCING)
            << "BeginRender may decline only after the exact armed candidate has completed its PQ "
               "output and the controller has entered the existing predecessor-quiescence "
               "transition"
            << " controllerState=" << (controllerState ? static_cast<int>(*controllerState) : -1)
            << " activationPhase="
            << (WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system)
                    ? static_cast<int>(
                          *WaylandVulkanOutputRealizationTestAccess::ActivationPhase(system))
                    : -1)
            << " candidateRuntime=" << pqVideoCandidate->Generation()
            << " candidateState=" << static_cast<int>(pqVideoCandidate->State())
            << " candidateOutputComplete="
            << pqVideoCandidate->HasCompletedPqOutputForPresentation()
            << " fpa="
            << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
                   .has_value();
        break;
      }
      // Match Kodi's two-pass frame order. The video pass drives the exact renderer RenderUpdate
      // and output-target publication; the GUI pass then collects the completed S/I/T/G facts.
      renderManager.Render(true, 0, 255, false);
      videoTargetValidAfterVideoPass |=
          videoRenderer->GetOutputPreparationRenderTargetSnapshot().IsValid();
      renderManager.Render(true, 0, 255, true);
      videoTargetValidAfterGuiPass |=
          videoRenderer->GetOutputPreparationRenderTargetSnapshot().IsValid();
      system.PresentRender(true, false);
    }

    EXPECT_TRUE(candidateGraph->Producer().Publication().Current())
        << "the exact SDR source frame must publish through the staged candidate producer";
    const auto candidateTrace = CTestVulkanNativeTransportAccess::InspectCandidatePreparation(
        renderManager, *exactCandidateScope);
    ASSERT_TRUE(handedOffCandidateCommand)
        << "the real output-shadow command must cross the deterministic platform handoff"
        << " candidateRecord=" << candidateTrace.candidateRecordPresent
        << " components=" << static_cast<unsigned int>(candidateTrace.candidateComponents)
        << " prepared=" << candidateTrace.candidatePrepared
        << " correlated=" << candidateTrace.candidateCorrelation
        << " requestPresent=" << candidateTrace.requestPresent
        << " requestCurrent=" << candidateTrace.requestCurrent
        << " requestIntentMatches=" << candidateTrace.requestIntentMatches
        << " shadowCommand=" << candidateTrace.shadowCommandPresent
        << " shadowCandidate=" << candidateTrace.shadowCommandCandidate
        << " shadowPrepared=" << candidateTrace.shadowCommandPrepared
        << " shadowGui=" << candidateTrace.shadowCommandGui
        << " mailboxEvent=" << candidateTrace.mailboxEventPresent
        << " mailboxCandidate=" << candidateTrace.mailboxEventCandidate
        << " mailboxTransportValid=" << candidateTrace.mailboxCommandTransportValid
        << " mailboxAuthorizationValid=" << candidateTrace.mailboxCommandAuthorizationValid
        << " mailboxScopeMatchesFrame=" << candidateTrace.mailboxCommandCandidateScopeMatchesFrame
        << " mailboxFrameMatchesAuthorization="
        << candidateTrace.mailboxCommandFrameIdentityMatchesAuthorization
        << " mailboxTargetUseMatches=" << candidateTrace.mailboxCommandTargetUseMatchesCandidate
        << " mailboxRequiresHandoff=" << candidateTrace.mailboxEventRequiresPlatformHandoff
        << " mailboxPendingCount=" << candidateTrace.mailboxPendingCount
        << " activationDeferred=" << candidateTrace.activationDeferred
        << " handoffCalls=" << candidateHandoffCalls
        << " videoTargetAfterVideo=" << videoTargetValidAfterVideoPass
        << " videoTargetAfterGui=" << videoTargetValidAfterGuiPass;
    ASSERT_TRUE(handedOffCandidateCommand->candidatePreparationScope);
    ASSERT_TRUE(handedOffCandidateCommand->candidateFrameAuthorization);
    EXPECT_EQ(*handedOffCandidateCommand->candidatePreparationScope, *exactCandidateScope);
    EXPECT_EQ(handedOffCandidateCommand->candidateFrameAuthorization->frameIdentity,
              picture.identity);
    if (advanceIntentAfterFrameAdmission)
      EXPECT_LT(handedOffCandidateCommand->candidateFrameAuthorization->candidateScope
                    .sourceIdentity.sequence,
                handedOffCandidateCommand->candidatePreparationScope->sourceIdentity.sequence);
    else
      EXPECT_EQ(handedOffCandidateCommand->candidateFrameAuthorization->candidateScope,
                *handedOffCandidateCommand->candidatePreparationScope);
    EXPECT_GE(candidateHandoffCalls, 1U);
    if (advanceIntentAfterFrameAdmission)
    {
      const auto latestCandidateScope =
          system.GetVideoOutputPreparationAuthority().CandidateScope();
      ASSERT_TRUE(latestCandidateScope);
      EXPECT_EQ(*latestCandidateScope, *exactCandidateScope);
      EXPECT_TRUE(candidateTrace.requestCurrent);
      EXPECT_TRUE(candidateTrace.requestIntentMatches)
          << "frame-18 output consumption must not invalidate the independently current frame-19 "
             "preparation request";
    }
    EXPECT_TRUE(pqVideoCandidate->HasCompletedVideoPqOutputForPresentation())
        << "the joined SDR→PQ VIDEO_GUI frame must reach candidate PQ output completion; "
        << "frames=24 candidateExpected=" << pqVideoCandidate->IsVideoFrameExpected()
        << " candidateFrame=" << pqVideoCandidate->HasPresentedVideoFrame()
        << " graphState=" << static_cast<int>(candidateRuntime->FrameCoordinator()->State())
        << " producerCurrent=" << candidateGraph->Producer().Publication().Current().has_value()
        << " compositionCurrent="
        << candidateRuntime->CompositionGraph()->Publication().Current().has_value()
        << " guiHasCurrentContent="
        << candidateRuntime->GuiGraph()->Frame().HasCurrentContent()
        << " guiExecutorState="
        << static_cast<int>(candidateRuntime->GuiGraph()->Frame().State())
        << " stagedVideoSource="
        << (VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrameSource(
                *candidateRuntime)
                ? std::to_string(VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrameSource(
                                    *candidateRuntime)->epoch) + ":" +
                      std::to_string(VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrameSource(
                                         *candidateRuntime)->sequence) + ":" +
                      std::to_string(VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrameSource(
                                         *candidateRuntime)->timelineGeneration)
                : std::string{"none"})
        << " selectedSource=" << selectedPresentation.identity.epoch << ':'
        << selectedPresentation.identity.sequence << ':'
        << selectedPresentation.identity.timelineGeneration << " exactProducerSource="
        << (candidateGraph->Producer().Publication().Current()
                ? std::to_string(candidateGraph->Producer().Publication().Current()->source.epoch) +
                      ":" + std::to_string(candidateGraph->Producer()
                                                 .Publication()
                                                 .Current()
                                                 ->source.sequence) +
                      ":" + std::to_string(candidateGraph->Producer()
                                                 .Publication()
                                                 .Current()
                                                 ->source.timelineGeneration)
                : std::string{"none"})
        << " stagedFrameValid="
        << (VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(*candidateRuntime) &&
            VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(*candidateRuntime)->IsValid())
        << " stagedRequiresExecution=" << candidateRuntime->RequiresCandidateVideoExecution()
        << " stagedExecutionReady=" << candidateRuntime->IsCandidateVideoExecutionReady()
        << " stagedPreparedWithoutPresentation="
        << candidateRuntime->IsPreparedWithoutPresentation()
        << " stagedState=" << static_cast<int>(candidateRuntime->State())
        << " stagedStillControllerCandidate="
        << (WaylandVulkanOutputRealizationTestAccess::StagedCandidate(system) == candidateRuntime)
        << " producerExactSelected="
        << (candidateGraph->Producer().Publication().FindExact(selectedPresentation.identity) != nullptr)
        << " producerCurrentStructurallyValid="
        << (candidateGraph->Producer().Publication().Current() &&
            candidateGraph->Producer().Publication().Current()->IsStructurallyValid())
        << " producerCurrentForCandidate="
        << (candidateGraph->Producer().Publication().Current() &&
            VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(*candidateRuntime) &&
            candidateGraph->Producer().Publication().Current()->IsCurrentFor(
                candidateGraph->ExecutionContext(),
                VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(*candidateRuntime)->source,
                candidateGraph->Producer().Publication().Current()->targetGeneration,
                candidateGraph->Producer().Publication().Current()->imageGeneration))
        << " lastCompositionMode="
        << static_cast<int>(candidateRuntime->FrameCoordinator()->LastAcceptedCompositionMode())
        << " compositionExecutorState="
        << static_cast<int>(candidateRuntime->CompositionGraph()->Executor().State())
        << " compositionHasCompleted="
        << candidateRuntime->CompositionGraph()->Executor().HasCompletedResult()
        << " compositionHasVideoLease="
        << candidateRuntime->CompositionGraph()->Executor().HasVideoLease()
        << " pqCanAcceptComposition="
        << candidateRuntime->PqOutputGraph()->CanAcceptComposition()
        << " pqOutputDrawCalls=" << state.pqOutputDrawCalls
        << " pqOutputDrawCallDelta="
        << state.pqOutputDrawCalls - pqOutputDrawCallsBeforeCandidateProgress
        << " retainedComposition="
        << candidateRuntime->FrameCoordinator()->HasRetainedComposition()
        << " compositionTargetsOutstanding="
        << candidateRuntime->CompositionGraph()->Targets().HasOutstandingOwnership()
        << " pqTransformValid=" << candidateRuntime->OutputTransform().IsValid()
        << " pqTransformInputTargetValid="
        << candidateRuntime->OutputTransform().inputTarget.IsValid()
        << " pqTransformInputTargetGeneration="
        << candidateRuntime->OutputTransform().inputTarget.targetGeneration
        << " pqContractInputTargetGeneration="
        << (candidateRuntime->PqOutputContract()
                ? candidateRuntime->PqOutputContract()->input.target.targetGeneration
                : 0)
        << " pqOutputExecutor="
        << static_cast<int>(candidateRuntime->PqOutputGraph()->Executor().State())
        << " pqOutputPublished=" << candidateRuntime->PqOutputGraph()->Publication().HasCurrent()
        << " pqOutputPending=" << candidateRuntime->PqOutputGraph()->Executor().HasCompletedResult()
        << " renderCalls=" << admissionState.renderCalls;
    const auto executionAfterOutput =
        participantExecutionAuthority->ObserveExecution();
    EXPECT_FALSE(executionAfterOutput.active.published)
        << "the exact candidate is crossing the existing activation/quiescence boundary; this "
           "must not be confused with physical promotion"
        << " active=" << executionAfterOutput.active.published << ':'
        << executionAfterOutput.active.owner.value << ':'
        << executionAfterOutput.active.runtimeGeneration
        << " candidate=" << executionAfterOutput.candidate.published << ':'
        << executionAfterOutput.candidate.owner.value << ':'
        << executionAfterOutput.candidate.runtimeGeneration;
    ASSERT_TRUE(executionAfterOutput.candidate.published);
    EXPECT_EQ(executionAfterOutput.candidate.owner, pqVideoCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(executionAfterOutput.candidate.runtimeGeneration, pqVideoCandidate->Generation());
    EXPECT_TRUE(executionAfterOutput.candidate.executable);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system),
              exactActiveOwner)
        << "the controller still retains the exact physical predecessor while candidate "
           "execution readiness advances";
    const auto postExecutionPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(postExecutionPta.active);
    ASSERT_TRUE(postExecutionPta.preparing);
    EXPECT_EQ(postExecutionPta.active->identity, activeBeforeContent.active->identity);
    EXPECT_EQ(postExecutionPta.preparing->identity, pqVideoCandidate->OutputPresentationTargetIdentity());
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system))
        << "candidate output completion and execution publication are not FPA or physical "
           "presentation proof";
    const auto qualifiedVideoObservation =
        WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
    ASSERT_TRUE(qualifiedVideoObservation);
    EXPECT_EQ(qualifiedVideoObservation->request, *applicationRequest);
    EXPECT_EQ(qualifiedVideoObservation->candidateOwner,
              pqVideoCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(qualifiedVideoObservation->candidateRuntimeGeneration,
              pqVideoCandidate->Generation());
    const auto videoPending = transitionService.Observer().Coordinator().GetPending();
    const auto ownerWhileVideoPending =
        transitionService.Observer().Coordinator().GetActive();
    ASSERT_TRUE(ownerWhileVideoPending)
        << "VIDEO_GUI candidate readiness must not unpublish its physical predecessor";
    EXPECT_EQ(ownerWhileVideoPending->ownerIdentity, expectedPhysicalOutputOwner);
    ASSERT_TRUE(videoPending);
    EXPECT_EQ(videoPending->state, PendingOutputState::READY);
    EXPECT_EQ(pqVideoCandidate->PresentationEligibility(),
              VulkanRuntimePresentationEligibility::ELIGIBLE);
    const auto videoTargetSnapshot = videoRenderer->GetOutputPreparationRenderTargetSnapshot();
    const auto videoTargetTrace = CTestVulkanNativeTransportAccess::InspectVideoOutputPreparation(
        *videoRenderer, selectedPresentation.handle);
    const auto renderDispatchTrace = CTestVulkanNativeTransportAccess::InspectRenderDispatch(
        renderManager, *videoRenderer, selectedPresentation.handle);
    const auto targetUseQualification =
        CTestVulkanNativeTransportAccess::InspectCurrentTargetUse(renderManager);
    const auto videoCandidateScope = system.GetVideoOutputPreparationAuthority().CandidateScope();
    const auto videoTransitionEvent = transitionService.Mailbox().Peek();
    const auto candidatePreparationTrace =
        videoCandidateScope
            ? CTestVulkanNativeTransportAccess::InspectCandidatePreparation(
                  renderManager, *videoCandidateScope)
            : CTestVulkanNativeTransportAccess::CandidatePreparationTrace{};
    EXPECT_EQ(qualifiedVideoObservation->armState,
              VulkanRuntimePresentationArmState::ARMED)
        << "the exact post-render S/I/T/G candidate publication must bind the real coordinator "
           "correlation before first-presentation authority can be issued"
        << " pending=" << static_cast<bool>(videoPending)
        << " pendingState=" << (videoPending ? static_cast<int>(videoPending->state) : -1)
        << " pendingTransition=" << (videoPending ? videoPending->transitionGeneration : 0)
        << " correlation=" << qualifiedVideoObservation->presentationCorrelation.has_value()
        << " scope=" << qualifiedVideoObservation->candidateScope.has_value()
        << " sigt=" << qualifiedVideoObservation->sigtQualification.has_value()
        << " sigtRequest=" << (qualifiedVideoObservation->sigtQualification
                                     ? qualifiedVideoObservation->sigtQualification->requestGeneration
                                     : 0)
        << " sigtSurface=" << (qualifiedVideoObservation->sigtQualification
                                     ? qualifiedVideoObservation->sigtQualification->surfaceQualified
                                     : false)
        << " sigtDescription=" << (qualifiedVideoObservation->sigtQualification
                                        ? qualifiedVideoObservation->sigtQualification
                                              ->imageDescriptionQualified
                                        : false)
        << " sigtGui=" << (qualifiedVideoObservation->sigtQualification
                                ? qualifiedVideoObservation->sigtQualification->guiQualified
                                : false)
        << " targetValid=" << videoTargetSnapshot.IsValid()
        << " videoBlocked=" << system.IsVideoOutputPresentationBlocked()
        << " rendererConfigured=" << videoRenderer->IsConfigured()
        << " rendererMatches=" << renderDispatchTrace.rendererMatches
        << " rendererGuiLayer=" << renderDispatchTrace.rendererGuiLayer
        << " currentHandleMatches=" << renderDispatchTrace.currentHandleMatches
        << " snapshotHandleMatches=" << renderDispatchTrace.snapshotHandleMatches
        << " currentHandleValid=" << renderDispatchTrace.currentHandleValid
        << " renderManagerState=" << renderDispatchTrace.renderState
        << " queueSize=" << renderDispatchTrace.queueSize
        << " presentStep=" << renderDispatchTrace.presentStep
        << " targetValidAfterVideoPass=" << videoTargetValidAfterVideoPass
        << " targetValidAfterGuiPass=" << videoTargetValidAfterGuiPass
        << " targetUseQualification=" << static_cast<int>(targetUseQualification)
        << " targetUseBootstrapRecoverable="
        << KODI::VIDEO::IsPresentationTargetUseBootstrapRecoverable(targetUseQualification)
        << " targetPublication=" << videoTargetSnapshot.publicationGeneration
        << " targetEncoding=" << static_cast<int>(videoTargetSnapshot.facts.encoding)
        << " targetExecution=" << videoTargetSnapshot.facts.executionContextGeneration
        << " targetExtent=" << videoTargetSnapshot.facts.allocationWidth << 'x'
        << videoTargetSnapshot.facts.allocationHeight
        << " candidateScope=" << videoCandidateScope.has_value()
        << " candidateScopeValid=" << (videoCandidateScope && videoCandidateScope->IsValid())
        << " candidateScopeSource="
        << (videoCandidateScope ? videoCandidateScope->sourceIdentity.epoch : 0) << ':'
        << (videoCandidateScope ? videoCandidateScope->sourceIdentity.sequence : 0) << ':'
        << (videoCandidateScope ? videoCandidateScope->sourceIdentity.timelineGeneration : 0)
        << " candidateScopeIntent="
        << (videoCandidateScope ? videoCandidateScope->intentGeneration : 0)
        << " candidateScopeCurrent="
        << (videoCandidateScope && system.IsOutputPreparationCandidateCurrent(*videoCandidateScope))
        << " serviceEvent=" << videoTransitionEvent.has_value()
        << " serviceEventType="
        << (videoTransitionEvent ? static_cast<int>(videoTransitionEvent->type) : -1)
        << " serviceEventRuntimeCandidate="
        << (videoTransitionEvent && videoTransitionEvent->command &&
            videoTransitionEvent->command->runtimeOutputCandidateScope.has_value())
        << " serviceEventCandidatePrep="
        << (videoTransitionEvent && videoTransitionEvent->command &&
            videoTransitionEvent->command->candidatePreparationScope.has_value())
        << " candidateRequest=" << candidatePreparationTrace.requestPresent
        << ":" << candidatePreparationTrace.requestCurrent
        << ":" << candidatePreparationTrace.requestIntentMatches
        << " candidateRecord=" << candidatePreparationTrace.candidateRecordPresent
        << " candidateComponents=" << static_cast<int>(candidatePreparationTrace.candidateComponents)
        << " candidatePrepared=" << candidatePreparationTrace.candidatePrepared
        << " candidateCorrelation=" << candidatePreparationTrace.candidateCorrelation
        << " activationDeferred=" << candidatePreparationTrace.activationDeferred
        << " shadowCommand=" << candidatePreparationTrace.shadowCommandPresent
        << ":" << candidatePreparationTrace.shadowCommandCandidate
        << ":" << candidatePreparationTrace.shadowCommandPrepared
        << ":" << candidatePreparationTrace.shadowCommandGui
        << " mailboxEvent=" << candidatePreparationTrace.mailboxEventPresent
        << ":" << candidatePreparationTrace.mailboxEventCandidate
        << " frameRecord=" << videoTargetTrace.frameRecord
        << " executionLease=" << videoTargetTrace.executionLease
        << " frameGraphMatches=" << videoTargetTrace.frameGraphMatches
        << " exactTarget=" << videoTargetTrace.exactTarget
        << " targetStructurallyValid=" << videoTargetTrace.targetStructurallyValid
        << " targetFactsValid=" << videoTargetTrace.targetFactsValid
        << " graphContext=" << videoTargetTrace.contextGeneration
        << " targetContext=" << videoTargetTrace.targetContextGeneration
        << " targetGeneration=" << videoTargetTrace.targetGeneration
        << " imageGeneration=" << videoTargetTrace.imageGeneration
        << " format=" << videoTargetTrace.format
        << " colorModel=" << videoTargetTrace.colorModel
        << " colorPrimaries=" << videoTargetTrace.colorPrimaries
        << " colorTransfer=" << videoTargetTrace.colorTransfer
        << " qualification=" << videoTargetTrace.qualification
        << " referenceWhiteIsSdr=" << videoTargetTrace.referenceWhiteIsSdr
        << " alphaOpaque=" << videoTargetTrace.alphaOpaque;
    ASSERT_TRUE(qualifiedVideoObservation->presentationCorrelation);
    ASSERT_TRUE(videoPending)
        << "the exact VIDEO_GUI participant contract change must produce the coordinator "
           "transition that authorizes candidate first presentation";
    EXPECT_EQ(videoPending->authorization.identity.epoch, picture.identity.epoch);
    EXPECT_EQ(videoPending->authorization.identity.sequence, picture.identity.sequence);
    EXPECT_EQ(videoPending->authorization.identity.timelineGeneration,
              picture.identity.timelineGeneration);
    EXPECT_EQ(transitionService.Observer().Coordinator().Correlate(
                  videoPending->transitionGeneration),
              qualifiedVideoObservation->presentationCorrelation);
    if (stopAfterVideoCandidateArm)
    {
      EXPECT_TRUE(videoTargetTrace.exactTarget);
      EXPECT_TRUE(videoTargetTrace.targetFactsValid);
      EXPECT_TRUE(videoTargetSnapshot.IsValid());
      EXPECT_TRUE(renderDispatchTrace.currentHandleMatches);
      EXPECT_TRUE(selectedPresentation.geometry);
      ASSERT_TRUE(videoCandidateScope);
      EXPECT_TRUE(system.IsOutputPreparationCandidateCurrent(*videoCandidateScope));
      EXPECT_EQ(videoCandidateScope->sourceIdentity.sequence,
                advanceIntentAfterFrameAdmission ? preparationRequest->sourceIdentity.sequence
                                                 : picture.identity.sequence);
      if (advanceIntentAfterFrameAdmission)
      {
        constexpr uint8_t requiredCandidateComponents =
            static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
            static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
            static_cast<uint8_t>(OutputPreparationComponentMask::GUI);
        EXPECT_EQ(candidatePreparationTrace.candidateComponents & requiredCandidateComponents,
                  requiredCandidateComponents);
        EXPECT_TRUE(candidatePreparationTrace.candidatePrepared);
        EXPECT_TRUE(candidatePreparationTrace.candidateCorrelation);
      }
      if (advanceIntentAfterFrameAdmission)
      {
        const auto frameAuthorization =
            CTestVulkanNativeTransportAccess::CandidateFrameAuthorizationForTesting(
                renderManager, selectedPresentation.handle);
        ASSERT_TRUE(frameAuthorization);
        EXPECT_EQ(frameAuthorization->frameIdentity, selectedPresentation.identity);
        EXPECT_LT(frameAuthorization->frameIdentity.sequence,
                  videoCandidateScope->sourceIdentity.sequence);
        EXPECT_EQ(frameAuthorization->candidateScope.sourceIdentity.sequence,
                  selectedPresentation.identity.sequence);
        EXPECT_EQ(frameAuthorization->executionBinding.owner,
                  pqVideoCandidate->OwnerInstanceIdentity());
        EXPECT_EQ(frameAuthorization->executionBinding.runtimeGeneration,
                  pqVideoCandidate->Generation());
        const auto preparedFrameAuthorization =
            system.GetVideoOutputPreparationAuthority().PreparedCandidateFrameAuthorization();
        ASSERT_TRUE(preparedFrameAuthorization);
        EXPECT_EQ(*preparedFrameAuthorization, *frameAuthorization);
        EXPECT_EQ(system.GetVideoOutputPreparationAuthority().CandidateCorrelation(
                      *frameAuthorization),
                  qualifiedVideoObservation->presentationCorrelation);
        EXPECT_TRUE(pqVideoCandidate->HasCompletedPqOutputForPresentation());
        const auto* const completedOutput =
            pqVideoCandidate->PqPresentationGraph()->ReadyOutput();
        ASSERT_NE(completedOutput, nullptr);
        const auto bridgedPresentation = renderManager.GetVideoPresentationInfo();
        const auto semanticGeometry =
            CTestVulkanNativeTransportAccess::SemanticGeometryForTesting(renderManager);
        EXPECT_EQ(completedOutput->videoSourceIdentity,
                  std::optional{selectedPresentation.identity})
            << "selected=" << selectedPresentation.identity.epoch << ':'
            << selectedPresentation.identity.sequence << ':'
            << selectedPresentation.identity.timelineGeneration << " candidateExpected="
            << pqVideoCandidate->IsVideoFrameExpected() << " candidateHasFrame="
            << pqVideoCandidate->HasPresentedVideoFrame() << " lastCompositionMode="
            << static_cast<int>(candidateRuntime->FrameCoordinator()->LastAcceptedCompositionMode())
            << " candidateFrame="
            << (VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(*pqVideoCandidate)
                    ? std::to_string(VTEST::VulkanRuntimeBundleTestAccess::PresentedVideoFrame(
                                         *pqVideoCandidate)
                                         ->source.sequence)
                    : std::string{"none"})
            << " producerCurrent="
            << (candidateGraph->Producer().Publication().Current()
                    ? std::to_string(candidateGraph->Producer().Publication().Current()->source.epoch) +
                          ":" + std::to_string(candidateGraph->Producer().Publication().Current()->source.sequence) +
                          ":" + std::to_string(candidateGraph->Producer().Publication().Current()->source.timelineGeneration)
                    : std::string{"none"})
            << " producerExactSelected="
            << (candidateGraph->Producer().Publication().FindExact(selectedPresentation.identity) !=
                nullptr)
            << " bridgedCurrent=" << bridgedPresentation.IsCurrent()
            << " bridgedSource=" << bridgedPresentation.identity.epoch << ':'
            << bridgedPresentation.identity.sequence << ':'
            << bridgedPresentation.identity.timelineGeneration
            << " bridgedGeometry=" << static_cast<bool>(bridgedPresentation.geometryPublication)
            << " bridgedLayoutValid=" << bridgedPresentation.source.Layout().IsStructurallyValid()
            << " bridgedSar=" << bridgedPresentation.source.displayGeometry.sampleAspectRatio.numerator
            << '/' << bridgedPresentation.source.displayGeometry.sampleAspectRatio.denominator
            << " bridgedOrientationOrigin="
            << static_cast<int>(bridgedPresentation.source.displayGeometry.orientationOrigin)
            << " bridgedOrientation="
            << bridgedPresentation.source.displayGeometry.orientationDegrees
            << " bridgedGeometryFacts=" << static_cast<bool>(bridgedPresentation.geometry)
            << " bridgedExactProducer="
            << (candidateGraph->Producer().Publication().FindExact(bridgedPresentation.identity) !=
                nullptr)
            << " semanticAuthority=" << static_cast<bool>(semanticGeometry)
            << " semanticIdentity=" << (semanticGeometry ? semanticGeometry->identity.value : 0);
        EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
                         system));
      }
      EXPECT_EQ(qualifiedVideoObservation->armState,
                VulkanRuntimePresentationArmState::ARMED);
      if (deferCandidateDescriptionReady)
      {
        ASSERT_TRUE(candidatePreparationTrace.requestCurrent);
        ASSERT_TRUE(candidatePreparationTrace.candidateRecordPresent);
        EXPECT_TRUE(candidatePreparationTrace.candidatePrepared);
        EXPECT_TRUE(candidatePreparationTrace.candidateCorrelation);
        constexpr uint8_t requiredComponents =
            static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
            static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
            static_cast<uint8_t>(OutputPreparationComponentMask::GUI);
        EXPECT_EQ(candidatePreparationTrace.candidateComponents & requiredComponents,
                  requiredComponents);
        EXPECT_TRUE(candidatePreparationTrace.candidateComponents &
                    static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA));
        EXPECT_NE(videoCandidateScope->imageDescriptionResourceGeneration, 0U);
        EXPECT_EQ(videoCandidateScope->presentationIdentity,
                  pqVideoCandidate->OutputPresentationTargetIdentity());
      }
      const auto ptaAtVideoArm = system.GetPresentationTargetAuthority().Snapshot();
      ASSERT_TRUE(ptaAtVideoArm.active);
      ASSERT_TRUE(ptaAtVideoArm.preparing);
      EXPECT_EQ(ptaAtVideoArm.active->identity, activeBeforeContent.active->identity);
      EXPECT_EQ(ptaAtVideoArm.preparing->identity,
                pqVideoCandidate->OutputPresentationTargetIdentity());
      EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(
                       system));
      system.DetachVideoRenderManager(renderManager);
      ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
      videoRenderer->UnInit();
      videoRenderer.reset();
      return;
    }
    // The test double supplied exact READY evidence for the candidate's runtime-owned G binding.
    // Once that binding is correlated/ARMED, the native Vulkan composition graph is the physical
    // owner; this headless fixture has no independent platform GUI participant to retain it.
    exposeFakeGuiParticipant = false;
    EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system))
        << "the next owner-thread controller progression, not output completion alone, creates "
           "the exact candidate FPA";

    std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> videoFpa;
    VulkanRuntimeGenerationProgress videoActivationProgress =
        VulkanRuntimeGenerationProgress::WAITING;
    for (unsigned int attempt = 0; attempt < 96 && !videoFpa; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      // Match the application loop: player FrameMove runs before DriveRenderLoop even when the
      // window system cannot begin a frame during candidate activation. It drains accepted
      // output-shadow commands through the same production observer path.
      renderManager.FrameMove();
      const bool began = system.BeginRender();
      videoActivationProgress = began ? VulkanRuntimeGenerationProgress::CURRENT
                                      : VulkanRuntimeGenerationProgress::WAITING;
      const auto controllerState =
          WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
      ASSERT_TRUE(began || (controllerState &&
                            (*controllerState == VulkanRuntimeGenerationState::State::QUIESCING ||
                             *controllerState == VulkanRuntimeGenerationState::State::REALIZING)))
          << "the production render boundary may decline only while the exact candidate's "
             "activation transaction is advancing"
          << " controllerState=" << (controllerState ? static_cast<int>(*controllerState) : -1)
          << " failure="
          << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
                 system)
          << " outputActivationStage="
          << static_cast<int>(
                 WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system).stage)
          << " outputActivationReason="
          << (WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
                      .failureReason
                  ? WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
                        .failureReason
                  : "NONE");
      videoFpa =
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
      if (began && !videoFpa)
      {
        // A successful ordinary begin before FPA is available still belongs to the physically
        // active predecessor. Advance it through the normal GUI/video render and present calls;
        // no feedback/result state is injected here.
        renderManager.Render(true, 0, 255, false);
        renderManager.Render(true, 0, 255, true);
        system.PresentRender(true, false);
      }
    }
    ASSERT_TRUE(videoFpa)
        << "the qualified SDR-source/PQ-output candidate did not reach exact first-presentation "
           "authority; progress="
        << static_cast<int>(videoActivationProgress) << " failure="
        << WaylandVulkanOutputRealizationTestAccess::RuntimeControllerLastProgressFailureReason(
               system)
        << " controllerState="
        << (WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system)
                ? static_cast<int>(
                      *WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system))
                : -1)
        << " currentRuntime="
        << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                      ->Generation()
                : 0)
        << " executionRuntime="
        << (WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system)
                      ->Generation()
                : 0)
        << " candidateRuntime=" << pqVideoCandidate->Generation()
        << " candidateState=" << static_cast<int>(pqVideoCandidate->State())
        << " candidatePrepared=" << pqVideoCandidate->IsPreparedWithoutPresentation()
        << " candidatePreparedForActivation=" << pqVideoCandidate->IsPreparedForActivation()
        << " candidateEligibility="
        << static_cast<int>(pqVideoCandidate->PresentationEligibility())
        << " candidateVideoReady=" << pqVideoCandidate->IsCandidateVideoExecutionReady()
        << " candidateOutputComplete="
        << pqVideoCandidate->HasCompletedPqOutputForPresentation()
        << " pqOutputGraph=" << (pqVideoCandidate->PqOutputGraph() != nullptr)
        << " pqPresentationGraph=" << (pqVideoCandidate->PqPresentationGraph() != nullptr)
        << " pqRepresentation="
        << (pqVideoCandidate->WaylandTarget() &&
            pqVideoCandidate->WaylandTarget()->PreparedPqPresentationRepresentation().has_value())
        << " pqRepresentationValid="
        << (pqVideoCandidate->WaylandTarget() &&
            pqVideoCandidate->WaylandTarget()->PreparedPqPresentationRepresentation() &&
            pqVideoCandidate->WaylandTarget()->PreparedPqPresentationRepresentation()->IsValid())
        << " imageDescriptionState="
        << (pqVideoCandidate->CandidateImageDescription()
                ? static_cast<int>(pqVideoCandidate->CandidateImageDescription()->GetSnapshot().state)
                : -1)
        << " transaction="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system).present
        << ':'
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system).phase
        << " transactionPublication="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .candidatePublicationAttempted
        << ':'
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .candidatePublicationReady
        << " reservation="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .outputReservationValid
        << " plan="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .physicalActivationPlanValid
        << " hostTicket="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .hostTicketPresent
        << " runtimeTicket="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .runtimeTicketPresent
        << " outputDeferralBegun="
        << WaylandVulkanOutputRealizationTestAccess::ActivationTransactionState(system)
               .outputDeferralBegun
        << " outputActivationStage="
        << static_cast<int>(
               WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system).stage)
        << " outputCoordinatorResult="
        << WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
               .coordinatorResult
        << " ownerBindingStatus="
        << WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
               .ownerBindingStatus
        << " ownerBindingFailure="
        << WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
               .ownerBindingFailure
        << " ownerBindingResource="
        << WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
               .ownerBindingResourceKind
        << " ownerBindingMatches="
        << WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system)
               .ownerBindingMatchCount
        << " pendingCoordinator="
        << static_cast<bool>(transitionService.Observer().Coordinator().GetPending())
        << " pendingCoordinatorState="
        << (transitionService.Observer().Coordinator().GetPending()
                ? static_cast<int>(transitionService.Observer().Coordinator().GetPending()->state)
                : -1)
        << " coordinatorActive="
        << static_cast<bool>(transitionService.Observer().Coordinator().GetActive())
        << " coordinatorActiveOwner="
        << (transitionService.Observer().Coordinator().GetActive()
                ? transitionService.Observer().Coordinator().GetActive()->ownerIdentity.value
                : 0)
        << " predecessorRuntimeOwner=" << exactActiveOwner->OwnerInstanceIdentity().value
        << " predecessorRuntimeGeneration=" << exactActiveOwner->Generation()
        << " controllerRuntimeOwner="
        << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                      ->OwnerInstanceIdentity()
                      .value
                : 0)
        << " controllerRuntimeGeneration="
        << (WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                ? WaylandVulkanOutputRealizationTestAccess::ControllerCurrentRuntime(system)
                      ->Generation()
                : 0)
        << " candidateOwner=" << pqVideoCandidate->OwnerInstanceIdentity().value
        << " pendingCorrelationMatchesRuntime="
        << (videoPending && pqVideoCandidate->OutputTransitionProvenance() &&
            transitionService.Observer().Coordinator().Correlate(
                videoPending->transitionGeneration) ==
                pqVideoCandidate->OutputTransitionProvenance())
        << " outputMailboxEmpty=" << transitionService.Mailbox().Empty()
        << " outputMailboxPending=" << transitionService.Mailbox().PendingCount()
        << " outputMailboxLatestCommand="
        << transitionService.Mailbox().LatestCommand().has_value()
        << " outputMailboxEvent=" << transitionService.Mailbox().Peek().has_value()
        << " outputMailboxActivationDeferral="
        << transitionService.Mailbox().ActivationDeferral().has_value()
        << " fpa="
        << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
               .has_value();
    ASSERT_TRUE(videoFpa->IsValid());
    ASSERT_TRUE(videoFpa->videoOutputActivationAuthority)
        << "a VIDEO_GUI first presentation must carry the exact preparation authority sealed "
           "before activation; a generic GUI_ONLY scope is not interchangeable";
    const auto& sealedVideoAuthority = *videoFpa->videoOutputActivationAuthority;
    EXPECT_FALSE(videoFpa->runtimeOutputCandidateScope);
    EXPECT_EQ(sealedVideoAuthority.intent,
              *recipeAfterContent.videoOutputPreparationIntent);
    const auto expectedIntentIdentity = advanceIntentAfterFrameAdmission
                                            ? preparationRequest->sourceIdentity
                                            : picture.identity;
    EXPECT_EQ(sealedVideoAuthority.intent.sourceIdentity, expectedIntentIdentity);
    ASSERT_TRUE(sealedVideoAuthority.intent.outputProcessingIntent);
    EXPECT_EQ(sealedVideoAuthority.intent.outputProcessingIntent->applicationRequest,
              *applicationRequest);
    EXPECT_EQ(sealedVideoAuthority.intent.outputProcessingIntent->sourceRequirement.requirement,
              KODI::WINDOWING::RuntimeContentRequirement::SDR);
    EXPECT_EQ(sealedVideoAuthority.intent.outputProcessingIntent->sourceRequirement.sourceEpoch,
              expectedIntentIdentity.epoch);
    EXPECT_EQ(sealedVideoAuthority.intent.outputProcessingIntent->sourceRequirement.sourceSequence,
              expectedIntentIdentity.sequence);
    EXPECT_EQ(sealedVideoAuthority.intent.outputProcessingIntent->sourceRequirement.timelineGeneration,
              expectedIntentIdentity.timelineGeneration);
    EXPECT_EQ(sealedVideoAuthority.intent.desiredEncoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
    EXPECT_EQ(sealedVideoAuthority.intent.desiredMode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
    ASSERT_TRUE(sealedVideoAuthority.intent.outputImageDescription);
    EXPECT_EQ(sealedVideoAuthority.intent.outputImageDescription->encoding,
              KODI::VIDEO::OutputSurfaceEncoding::PQ);
    EXPECT_EQ(sealedVideoAuthority.intent.outputImageDescription->primaries,
              KODI::VIDEO::OutputColorPrimaries::BT2020);
    EXPECT_EQ(sealedVideoAuthority.intent.outputImageDescription->transfer,
              KODI::VIDEO::OutputColorTransfer::PQ);
    EXPECT_FALSE(sealedVideoAuthority.intent.outputImageDescription->staticMetadata.masteringDisplay);
    EXPECT_FALSE(sealedVideoAuthority.intent.outputImageDescription->staticMetadata.contentLight);
    EXPECT_TRUE(sealedVideoAuthority.candidatePreparation.IsValid());
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.correlation,
              videoFpa->reservation.correlation);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.scope.sourceIdentity,
              expectedIntentIdentity);
    ASSERT_TRUE(sealedVideoAuthority.candidatePreparation.frameAuthorization);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.frameAuthorization->frameIdentity,
              picture.identity);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.composedVideoSourceIdentity,
              picture.identity);
    if (advanceIntentAfterFrameAdmission)
    {
      EXPECT_NE(sealedVideoAuthority.intent.sourceIdentity,
                sealedVideoAuthority.candidatePreparation.frameAuthorization->frameIdentity);
      auto unrelatedComposition = sealedVideoAuthority;
      unrelatedComposition.candidatePreparation.composedVideoSourceIdentity =
          sealedVideoAuthority.intent.sourceIdentity;
      EXPECT_FALSE(unrelatedComposition.IsValid())
          << "the latest candidate intent cannot be substituted for the exact frame composed "
             "into the completed PQ output";
    }
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.scope.runtimeCandidateOwner,
              videoFpa->candidateRuntime.owner);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.scope.runtimeGeneration,
              videoFpa->candidateRuntime.runtimeGeneration);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.scope.presentationGeneration,
              videoFpa->candidateTarget.generation);
    EXPECT_EQ(sealedVideoAuthority.candidatePreparation.scope.presentationIdentity,
              videoFpa->candidateTarget.identity);
    EXPECT_EQ(picture.sourceColorState.classification,
              KODI::VIDEO::VideoSourceClassification::SDR);
    EXPECT_EQ(picture.sourceColorState.encoding.primaries, AVCOL_PRI_BT709);
    EXPECT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);
    EXPECT_FALSE(picture.sourceColorState.staticMetadata.masteringDisplay);
    EXPECT_FALSE(picture.sourceColorState.staticMetadata.contentLight);

    auto wrongVideoSource = *videoFpa;
    ++wrongVideoSource.videoOutputActivationAuthority->intent.sourceIdentity.sequence;
    EXPECT_FALSE(wrongVideoSource.IsValid())
        << "source sequence is part of the exact sealed VIDEO_GUI authority";
    EXPECT_EQ(videoFpa->provenance,
              VulkanRuntimeGenerationController::FirstPresentationProvenance::TRANSITION);
    EXPECT_EQ(videoFpa->candidateRuntime,
              (KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                  pqVideoCandidate->OwnerInstanceIdentity(), pqVideoCandidate->Generation()}));
    EXPECT_EQ(videoFpa->candidateTarget.identity, pqVideoCandidate->OutputPresentationTargetIdentity());
    EXPECT_EQ(videoFpa->candidateTarget.generation.value,
              pqVideoCandidate->OutputPresentationTargetGeneration());
    ASSERT_TRUE(videoFpa->predecessorTarget);
    EXPECT_EQ(videoFpa->predecessorTarget->identity, activeBeforeContent.active->identity);
    EXPECT_EQ(videoFpa->predecessorTarget->generation, activeBeforeContent.active->generation);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *videoFpa));
    ASSERT_EQ(videoFpa->predecessorBacking,
              VulkanRuntimeGenerationController::PredecessorBackingDisposition::PRESERVED);
    ASSERT_TRUE(videoFpa->preservedPredecessorBacking);
    const auto preservedVideoBacking = *videoFpa->preservedPredecessorBacking;
    EXPECT_TRUE(preservedVideoBacking.IsValid());
    EXPECT_EQ(preservedVideoBacking.predecessorRuntime,
              videoFpa->plan.predecessorRuntimeIdentity);
    EXPECT_EQ(preservedVideoBacking.successorRuntime, videoFpa->plan.candidateRuntimeIdentity);
    EXPECT_EQ(preservedVideoBacking.predecessorNativeTarget,
              exactActiveOwner->WaylandTarget()->Target().Identity());
    EXPECT_EQ(preservedVideoBacking.successorNativeTarget,
              pqVideoCandidate->WaylandTarget()->Target().Identity());
    EXPECT_EQ(preservedVideoBacking.sharedSurface,
              exactActiveOwner->WaylandTarget()->SurfaceDomain()->SurfaceIdentity());
    EXPECT_TRUE(preservedVideoBacking.sharedSurfaceDomain);
    EXPECT_NE(preservedVideoBacking.predecessorNativeTarget.swapchainGeneration,
              preservedVideoBacking.successorNativeTarget.swapchainGeneration);
    const auto videoSharedSurfaceDomain = pqVideoCandidate->WaylandTarget()->SurfaceDomain();
    ASSERT_TRUE(videoSharedSurfaceDomain);
    EXPECT_EQ(videoSharedSurfaceDomain, exactActiveOwner->WaylandTarget()->SurfaceDomain());
    const auto videoPredecessorCoordinator =
        transitionService.Observer().Coordinator().GetActive();
    ASSERT_TRUE(videoPredecessorCoordinator);
    const auto videoPredecessorOwner = videoPredecessorCoordinator->ownerIdentity;
    EXPECT_EQ(videoPredecessorOwner, expectedPhysicalOutputOwner)
        << "the exact old owner remains physical-current at presentation eligibility";
    const auto videoPredecessorRuntimeOwner = exactActiveOwner->OwnerInstanceIdentity();
    const auto videoPredecessorRuntimeGeneration = exactActiveOwner->Generation();
    const auto videoPredecessorPresentRelease = presentIdentityFor(*exactActiveOwner);
    ASSERT_TRUE(videoPredecessorPresentRelease)
        << "the exact ACTIVE predecessor must retain its own WSI present-release identity";
    EXPECT_EQ(videoPredecessorPresentRelease->executionContext,
              exactActiveOwner->WaylandTarget()->Target().Identity().executionContext);
    EXPECT_EQ(videoPredecessorPresentRelease->surfaceGeneration,
              exactActiveOwner->WaylandTarget()->Target().Identity().surface.generation);
    EXPECT_EQ(videoPredecessorPresentRelease->swapchainGeneration,
              exactActiveOwner->WaylandTarget()->Target().Identity().swapchainGeneration);

    const auto beforeVideoPresented = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(beforeVideoPresented.active);
    ASSERT_TRUE(beforeVideoPresented.preparing);
    EXPECT_EQ(beforeVideoPresented.active->identity, activeBeforeContent.active->identity);
    EXPECT_EQ(beforeVideoPresented.preparing->identity, videoFpa->candidateTarget.identity);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              pqVideoCandidate)
        << "execution handoff may precede presentation, but PTA must still identify the "
           "predecessor as physically ACTIVE";
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              expectedPhysicalOutputOwner)
        << "execution-current candidate is not physical-current before PRESENTED";

    ASSERT_NE(pqVideoCandidate->PqPresentationGraph(), nullptr);
    ASSERT_TRUE(pqVideoCandidate->PqPresentationGraph()->CanPresent());
    ASSERT_NE(pqVideoCandidate->PqPresentationGraph()->ReadyOutput(), nullptr);
    ASSERT_TRUE(pqVideoCandidate->PqPresentationGraph()->ReadyOutput()->videoSourceIdentity);
    EXPECT_EQ(*pqVideoCandidate->PqPresentationGraph()->ReadyOutput()->videoSourceIdentity,
              sealedVideoAuthority.candidatePreparation.composedVideoSourceIdentity);
    constexpr uint64_t videoFeedbackId = 7401;
    uint64_t associatedVideoFeedbackId{};
    uint64_t associatedVideoAuthority{};
    std::optional<WaylandCandidateImageDescriptionIdentity> videoDescriptionAttached;
    std::optional<WaylandCandidateImageDescriptionIdentity> videoDescriptionCleared;
    WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
        system,
        [](bool requestFeedback, bool) { return requestFeedback ? videoFeedbackId : 0; },
        [&associatedVideoFeedbackId, &associatedVideoAuthority, &videoFpa](uint64_t id,
                                                                           uint64_t authority) {
          associatedVideoFeedbackId = id;
          associatedVideoAuthority = authority;
          return id == videoFeedbackId && authority == videoFpa->feedbackProvenanceIdentity;
        },
        [](uint64_t id, uint64_t authority) { return id != 0 && authority != 0; },
        [&videoDescriptionAttached](const auto& identity) {
          videoDescriptionAttached = identity;
          return true;
        },
        [&videoDescriptionCleared](const auto& identity) {
          videoDescriptionCleared = identity;
          return true;
        });
    WaylandVulkanOutputRealizationTestAccess::SetMainSurfaceCommitForTesting(system, [] {});

    const auto videoPresentCount = state.presents;
    system.PresentRender(true, false);
    EXPECT_EQ(state.presents, videoPresentCount)
        << "the first exact candidate attempt must defer while image-description attachment is "
           "queued on its owner executor";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(system),
              VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *videoFpa));
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              expectedPhysicalOutputOwner)
        << "queued image-description work does not promote the successor";

    // The production owner executor completes the queued protocol mutation asynchronously. Drain
    // that exact task, then retry the still-current FPA; do not manufacture marshal or present
    // state in the fixture.
    descriptionHarness->executor->Drain();
    EXPECT_EQ(pqVideoCandidate->CandidateImageDescription()->GetSnapshot().attachmentState,
              WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
    system.PresentRender(true, false);
    EXPECT_EQ(state.presents, videoPresentCount + 1)
        << "exact first-present lane did not submit; activationPhase="
        << (WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(system)
                ? static_cast<int>(*WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(
                      system))
                : -1)
        << " claimedFpa="
        << WaylandVulkanOutputRealizationTestAccess::HasClaimedFirstPresentationAuthority(system)
        << " fpaPending="
        << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
               .has_value()
        << " fpaCurrent="
        << WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
               system, *videoFpa)
        << " attempt=" << static_cast<int>(
               WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system))
        << " outputActivationStage="
        << static_cast<int>(
               WaylandVulkanOutputRealizationTestAccess::OutputActivationDiagnostics(system).stage)
        << " candidateDescriptionState="
        << static_cast<int>(pqVideoCandidate->CandidateImageDescription()->GetSnapshot().state);
    const auto videoCandidatePresentRelease = presentIdentityFor(*pqVideoCandidate);
    ASSERT_TRUE(videoCandidatePresentRelease)
        << "the exact VIDEO_GUI candidate first present must expose its WSI release identity";
    EXPECT_NE(*videoCandidatePresentRelease, *videoPredecessorPresentRelease);
    EXPECT_EQ(videoCandidatePresentRelease->executionContext,
              pqVideoCandidate->WaylandTarget()->Target().Identity().executionContext);
    EXPECT_EQ(videoCandidatePresentRelease->surfaceGeneration,
              pqVideoCandidate->WaylandTarget()->Target().Identity().surface.generation);
    EXPECT_EQ(videoCandidatePresentRelease->swapchainGeneration,
              pqVideoCandidate->WaylandTarget()->Target().Identity().swapchainGeneration);
    EXPECT_FALSE(pqVideoCandidate->HasCompletedPqOutputForPresentation())
        << "native presentation consumes the exact one-shot PQ publication into its executor; "
           "this must not invalidate the already-sealed completion authority";
    EXPECT_EQ(associatedVideoFeedbackId, videoFeedbackId);
    EXPECT_EQ(associatedVideoAuthority, videoFpa->feedbackProvenanceIdentity);
    ASSERT_NE(pqVideoCandidate->CandidateImageDescription(), nullptr);
    EXPECT_EQ(videoDescriptionAttached,
              pqVideoCandidate->CandidateImageDescription()->GetSnapshot().identity);
    ASSERT_TRUE(videoDescriptionAttached);
    EXPECT_EQ(videoDescriptionCleared, videoDescriptionAttached)
        << "the one-shot surface attachment authority is cleared for the exact submitted video "
           "candidate; predecessor image-description retirement is proven by terminal reap";
    EXPECT_EQ(videoDescriptionAttached->runtimeCandidate,
              pqVideoCandidate->OwnerInstanceIdentity());
    EXPECT_EQ(videoDescriptionAttached->runtimeGeneration, pqVideoCandidate->Generation());
    EXPECT_EQ(videoDescriptionAttached->surface,
              pqVideoCandidate->WaylandTarget()->Target().Identity().surface);
    EXPECT_EQ(videoDescriptionAttached->drawable,
              pqVideoCandidate->WaylandTarget()->Target().Identity().drawable);
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsFirstPresentationPending(system));
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              expectedPhysicalOutputOwner)
        << "native present submission is not physical promotion";
    const auto afterVideoSubmit = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(afterVideoSubmit.active);
    ASSERT_TRUE(afterVideoSubmit.preparing);
    EXPECT_EQ(afterVideoSubmit.active->identity, videoFpa->predecessorTarget->identity);
    EXPECT_EQ(afterVideoSubmit.preparing->identity, videoFpa->candidateTarget.identity)
        << "native queue/present submission is not compositor presentation proof";

    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {videoFeedbackId, videoFpa->feedbackProvenanceIdentity,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                 16666667, 1});
    const auto controllerStateAfterFeedbackCallback =
        WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system);
    EXPECT_EQ(controllerStateAfterFeedbackCallback,
              VulkanRuntimeGenerationState::State::ACTIVE)
        << "the Wayland callback only queues evidence and must not mutate runtime state";
    system.ProgressRuntimeStateBeforeRender();
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
              VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(system),
              controllerStateAfterFeedbackCallback)
        << "owner-thread feedback consumption records evidence but does not progress activation";
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
        system, *videoFpa))
        << "the exact sealed FPA must remain current after owner-thread input consumption";
    // Owner-thread progression consumes the exact feedback and may decline an ordinary frame
    // while the activation controller completes its transition. Promotion is asserted below from
    // PTA, coordinator and owner state, not inferred from BeginRender's frame-dispatch result.
    static_cast<void>(system.BeginRender());
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system),
              VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED)
        << "exact feedback was not accepted by the controller; submitted="
        << WaylandVulkanOutputRealizationTestAccess::HasFirstPresentationBeenSubmitted(system)
        << " fpaCurrent="
        << WaylandVulkanOutputRealizationTestAccess::IsPendingFirstPresentationAuthorityCurrent(
               system, *videoFpa)
        << " activationTransaction="
        << WaylandVulkanOutputRealizationTestAccess::HasActivationTransaction(system)
        << " attempt=" << static_cast<int>(
               WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system));
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::FirstPresentationAttemptStatus(system),
              VulkanRuntimeGenerationController::FirstPresentationAttemptState::PRESENTED)
        << "accepted feedback has not committed promotion; activationTransaction="
        << WaylandVulkanOutputRealizationTestAccess::HasActivationTransaction(system)
        << " pendingOutcome="
        << WaylandVulkanOutputRealizationTestAccess::FirstPresentationOutcome(system).has_value()
        << " pendingAuthority="
        << WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system)
               .has_value()
        << " controllerState="
        << static_cast<int>(WaylandVulkanOutputRealizationTestAccess::RuntimeControllerState(
               system).value_or(VulkanRuntimeGenerationState::State::NO_RUNTIME))
        << " runtimeOutputScope=" << videoFpa->runtimeOutputCandidateScope.has_value()
        << " runtimeOutputParticipants="
        << (videoFpa->runtimeOutputCandidateScope
                ? static_cast<int>(videoFpa->runtimeOutputCandidateScope->request.participants)
                : -1)
        << " pendingParticipants="
        << (transitionService.Observer().Coordinator().GetPending()
                ? static_cast<int>(transitionService.Observer().Coordinator().GetPending()
                                       ->contracts.participants)
                : -1)
        << " pendingVideoTargetRequired="
        << (transitionService.Observer().Coordinator().GetPending()
                ? transitionService.Observer().Coordinator().GetPending()
                      ->contracts.videoRenderTargetRequired
                : false)
        << " physicalPromotionRejection="
        << (WaylandVulkanOutputRealizationTestAccess::PhysicalPromotionRejection(system)
                ? WaylandVulkanOutputRealizationTestAccess::PhysicalPromotionRejection(system)
                : "none");
    EXPECT_TRUE(WaylandVulkanOutputRealizationTestAccess::FirstPresentationPromotionConsumed(system));

    const auto videoPromotedPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(videoPromotedPta.active);
    ASSERT_TRUE(videoPromotedPta.retiring);
    EXPECT_FALSE(videoPromotedPta.preparing);
    EXPECT_EQ(videoPromotedPta.active->identity, videoFpa->candidateTarget.identity);
    EXPECT_EQ(videoPromotedPta.active->generation, videoFpa->candidateTarget.generation);
    EXPECT_EQ(videoPromotedPta.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
    EXPECT_EQ(videoPromotedPta.active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_EQ(videoPromotedPta.retiring->identity, videoFpa->predecessorTarget->identity);
    EXPECT_EQ(videoPromotedPta.retiring->generation, videoFpa->predecessorTarget->generation);
    EXPECT_EQ(videoPromotedPta.retiring->lifecycle, PresentationTargetLifecycle::RETIRING);
    EXPECT_EQ(videoPromotedPta.retiring->useAdmission, PresentationTargetUseAdmission::CLOSED);
    EXPECT_EQ(videoPromotedPta.terminal.has_value(), activeBeforeContent.terminal.has_value());
    if (activeBeforeContent.terminal)
    {
      ASSERT_TRUE(videoPromotedPta.terminal);
      EXPECT_EQ(videoPromotedPta.terminal->identity, activeBeforeContent.terminal->identity);
      EXPECT_EQ(videoPromotedPta.terminal->generation, activeBeforeContent.terminal->generation);
    }
    if (videoPromotedPta.terminal)
    {
      EXPECT_NE(videoPromotedPta.terminal->generation, videoFpa->predecessorTarget->generation)
          << "the newly promoted predecessor must remain RETIRING until its exact retirement "
             "evidence is consumed; an older terminal slot is historical state";
    }
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              pqVideoCandidate);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::ResolveCommittedPresentationOwner(
                  system, videoPromotedPta.active->generation, videoPromotedPta.active->identity),
              pqVideoCandidate);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              videoFpa->reservation.coordinator.successorOwnerIdentity);

    auto* const retainedVideoPredecessor =
        WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system);
    ASSERT_EQ(retainedVideoPredecessor, exactActiveOwner);
    EXPECT_EQ(retainedVideoPredecessor->OwnerInstanceIdentity(), videoPredecessorRuntimeOwner);
    EXPECT_EQ(retainedVideoPredecessor->Generation(), videoPredecessorRuntimeGeneration);
    const auto videoGuiOutputOwner =
        transitionService.Observer().Coordinator().GetActive()->ownerIdentity;
    system.DetachVideoRenderManager(renderManager);
    if (pqVideoCandidate->VideoGraph())
      system.ProgressRuntimeStateBeforeRender();
    EXPECT_EQ(pqVideoCandidate->VideoGraph(), nullptr)
        << "video participant teardown must detach its exact active runtime graph while retaining "
           "the physical GUI/PQ runtime";
    EXPECT_EQ(pqVideoCandidate->State(), VulkanRuntimeState::ACTIVE);
    EXPECT_TRUE(pqVideoCandidate->HasNativeGraph());
    ASSERT_TRUE(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(renderManager));
    videoRenderer->UnInit();
    videoRenderer.reset(); // RenderManager normally destroys it after its exact drain completes.
    ASSERT_FALSE(WaylandVulkanOutputRealizationTestAccess::RenderManagerAttached(system));
    const auto nativeSurfaceDestroyCount = state.surfaceDestroys;
    const auto predecessorSwapchainDestroyCount = std::count(
        state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain");
    WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
    const auto videoTerminal = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(videoTerminal.active);
    EXPECT_EQ(videoTerminal.active->identity, videoFpa->candidateTarget.identity);
    ASSERT_TRUE(videoTerminal.terminal);
    EXPECT_EQ(videoTerminal.terminal->identity, videoFpa->predecessorTarget->identity);
    EXPECT_EQ(videoTerminal.terminal->generation, videoFpa->predecessorTarget->generation);
    EXPECT_FALSE(videoTerminal.retiring);
    EXPECT_EQ(videoTerminal.active->useAdmission, PresentationTargetUseAdmission::OPEN);
    EXPECT_EQ(videoSharedSurfaceDomain, pqVideoCandidate->WaylandTarget()->SurfaceDomain());
    EXPECT_TRUE(videoSharedSurfaceDomain->IsValid());
    EXPECT_EQ(videoSharedSurfaceDomain->SurfaceIdentity(), preservedVideoBacking.sharedSurface);
    ASSERT_TRUE(retainedVideoPredecessor->WaylandTarget());
    ASSERT_TRUE(retainedVideoPredecessor->WaylandTarget()->Target().IsReady());
    EXPECT_EQ(qualifyExactWsiRelease(*retainedVideoPredecessor,
                                     *videoPredecessorPresentRelease),
              KODI::RENDERING::VULKAN::VulkanWaylandPresentReleaseStatus::RELEASED)
        << "retirement must consume this predecessor's exact WSI release, independently of "
           "the successor's Wayland PRESENTED feedback";

    auto videoPredecessorReap =
        KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING;
    for (unsigned int attempt = 0;
         attempt < 16 && videoPredecessorReap !=
                             KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
         ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      descriptionHarness->executor->Drain();
      videoPredecessorReap =
          WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    }
    const auto actualGuiParticipant =
        WaylandVulkanOutputRealizationTestAccess::PlatformGuiCompositeParticipant(system);
    const auto observedGuiParticipant = fakeGuiParticipant.GetSnapshot();
    EXPECT_EQ(videoPredecessorReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        << "predecessor runtime state=" << static_cast<int>(retainedVideoPredecessor->State())
        << " owner=" << retainedVideoPredecessor->OwnerInstanceIdentity().value
        << " runtimeGeneration=" << retainedVideoPredecessor->Generation()
        << " activeOutputOwner="
        << retainedVideoPredecessor->ActiveOutputOwnerIdentity().value
        << " locallyQuiescent=" << retainedVideoPredecessor->IsLocallyQuiescent()
        << " foundationQuiescent=" << retainedVideoPredecessor->IsSharedFoundationQuiescent()
        << " descriptionTerminal="
        << retainedVideoPredecessor->IsCandidateImageDescriptionRetirementTerminal()
        << " outstanding(gui/composition/output/presentation/video)="
        << retainedVideoPredecessor->ObserveOutstandingOwnership().gui << "/"
        << retainedVideoPredecessor->ObserveOutstandingOwnership().composition << "/"
        << retainedVideoPredecessor->ObserveOutstandingOwnership().output << "/"
        << retainedVideoPredecessor->ObserveOutstandingOwnership().presentation << "/"
        << retainedVideoPredecessor->ObserveOutstandingOwnership().video
        << " sdrOutputOutstanding="
        << (retainedVideoPredecessor->OutputGraph()
                ? retainedVideoPredecessor->OutputGraph()->HasOutstandingOwnership()
                : false)
        << " pqOutputOutstanding="
        << (retainedVideoPredecessor->PqOutputGraph()
                ? retainedVideoPredecessor->PqOutputGraph()->HasOutstandingOwnership()
                : false)
        << " pqPresentationOutstanding="
        << (retainedVideoPredecessor->PqPresentationGraph()
                ? retainedVideoPredecessor->PqPresentationGraph()->HasOutstandingOwnership()
                : false)
        << " pqPresentationPending="
        << (retainedVideoPredecessor->PqPresentationGraph()
                ? retainedVideoPredecessor->PqPresentationGraph()->IsPending()
                : false)
        << " metadataPreparedGeneration="
        << (retainedVideoPredecessor->CandidateImageDescription()
                ? retainedVideoPredecessor->CandidateImageDescription()
                      ->GetSnapshot().preparedResourceGeneration
                : 0)
        << " metadataCreateStatus="
        << (retainedVideoPredecessor->CandidateImageDescription()
                ? static_cast<int>(retainedVideoPredecessor->CandidateImageDescription()
                                       ->GetSnapshot().createStatus)
                : -1)
        << " metadataAttachmentState="
        << (retainedVideoPredecessor->CandidateImageDescription()
                ? static_cast<int>(retainedVideoPredecessor->CandidateImageDescription()
                                       ->GetSnapshot().attachmentState)
                : -1)
        << " guiState="
        << static_cast<int>(observedGuiParticipant.state)
        << " guiActiveGeneration="
        << (observedGuiParticipant.active
                ? observedGuiParticipant.active->resource.generation
                : 0)
        << " guiActiveResourceOwner="
        << (observedGuiParticipant.active
                ? observedGuiParticipant.active->resource.ownerInstanceIdentity.value
                : 0)
        << " guiReadyGeneration="
        << (observedGuiParticipant.ready
                ? observedGuiParticipant.ready->resource.generation
                : 0)
        << " guiReadyResourceOwner="
        << (observedGuiParticipant.ready
                ? observedGuiParticipant.ready->resource.ownerInstanceIdentity.value
                : 0)
        << " guiRetiringCount=" << observedGuiParticipant.retiring.size()
        << " actualGuiState="
        << (actualGuiParticipant ? static_cast<int>(actualGuiParticipant->state) : -1)
        << " actualGuiActiveGeneration="
        << (actualGuiParticipant && actualGuiParticipant->active
                ? actualGuiParticipant->active->resource.generation
                : 0)
        << " actualGuiReadyGeneration="
        << (actualGuiParticipant && actualGuiParticipant->ready
                ? actualGuiParticipant->ready->resource.generation
                : 0)
        << " actualGuiRetiringCount="
        << (actualGuiParticipant ? actualGuiParticipant->retiring.size() : 0);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system), nullptr);
    EXPECT_EQ(std::count(state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain"),
              predecessorSwapchainDestroyCount + 1)
        << "VIDEO_GUI successor retirement must destroy the predecessor-specific swapchain";
    EXPECT_EQ(state.surfaceDestroys, nativeSurfaceDestroyCount)
        << "the successor continues owning the exact shared physical Wayland surface";
    const auto videoPredecessorBindings =
        transitionService.Observer().OwnerBindingsFor(videoPredecessorOwner);
    ASSERT_FALSE(videoPredecessorBindings.empty());
    for (const auto& binding : videoPredecessorBindings)
    {
      if (binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL)
      {
        ADD_FAILURE() << "unresolved predecessor binding kind="
                      << static_cast<int>(binding.kind)
                      << " lifecycle=" << static_cast<int>(binding.lifecycle)
                      << " currentOwner=" << binding.currentOwner.value
                      << " correlation="
                      << (binding.correlation ? binding.correlation->transitionGeneration : 0)
                      << " runtimeOwner="
                      << (binding.ownerInstanceIdentity ? binding.ownerInstanceIdentity->value : 0)
                      << " creationOwner="
                      << (binding.creationOwnerInstanceIdentity
                              ? binding.creationOwnerInstanceIdentity->value
                              : 0)
                      << " ownerResourceGeneration="
                      << binding.ownerResourceGeneration.value_or(0)
                      << " token="
                      << (binding.requirement.token ? binding.requirement.token->generation : 0)
                      << " requirementState="
                      << static_cast<int>(binding.requirement.state)
                      << " hasToken=" << binding.requirement.HasToken();
      }
    }
    EXPECT_TRUE(std::all_of(videoPredecessorBindings.begin(), videoPredecessorBindings.end(),
        [](const auto& binding) { return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL; }));

    const auto guiOnlyPqRequest = applicationPolicy.CurrentRequest();
    ASSERT_TRUE(guiOnlyPqRequest);
    EXPECT_GT(guiOnlyPqRequest->generation, applicationRequest->generation);
    EXPECT_EQ(guiOnlyPqRequest->domain, RuntimeOutputDomain::HDR);
    EXPECT_EQ(guiOnlyPqRequest->participants, RuntimeOutputParticipants::GUI_ONLY);
    EXPECT_EQ(applicationPolicy.GetGuiOutputMode(), GuiOutputMode::HDR)
        << "video detach clears only content participation; persistent HDR GUI preference remains";
    EXPECT_EQ(applicationPolicy.GetContentRequirement(), RuntimeContentRequirement::NONE);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeOutputRequest(system),
              guiOnlyPqRequest);

    std::optional<VulkanRuntimeStagedOutputRequestObservation> reverseArmedObservation;
    std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority> reverseFpa;
    for (unsigned int attempt = 0; attempt < 96 && !reverseFpa; ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      if (const auto observation =
              WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
          observation && observation->request == *guiOnlyPqRequest &&
          observation->armState == VulkanRuntimePresentationArmState::ARMED)
        reverseArmedObservation = observation;
      static_cast<void>(system.BeginRender());
      if (!reverseArmedObservation)
      {
        if (const auto observation =
                WaylandVulkanOutputRealizationTestAccess::StagedOutputRequestObservation(system);
            observation && observation->request == *guiOnlyPqRequest &&
            observation->armState == VulkanRuntimePresentationArmState::ARMED)
          reverseArmedObservation = observation;
      }
      reverseFpa =
          WaylandVulkanOutputRealizationTestAccess::PendingFirstPresentationAuthority(system);
    }
    ASSERT_TRUE(reverseArmedObservation)
        << "video detach must create a real exact GUI_ONLY/PQ coordinator arm, not force SDR";
    EXPECT_EQ(reverseArmedObservation->request, *guiOnlyPqRequest);
    ASSERT_TRUE(reverseArmedObservation->presentationCorrelation);
    ASSERT_TRUE(reverseArmedObservation->candidateScope);
    ASSERT_TRUE(reverseFpa)
        << "the exact GUI_ONLY/PQ successor did not reach first-presentation authority";
    ASSERT_TRUE(reverseFpa->IsValid());
    EXPECT_EQ(reverseFpa->provenance,
              VulkanRuntimeGenerationController::FirstPresentationProvenance::TRANSITION);
    EXPECT_EQ(reverseFpa->candidateRuntime.owner,
              reverseArmedObservation->candidateOwner);
    EXPECT_EQ(reverseFpa->candidateRuntime.runtimeGeneration,
              reverseArmedObservation->candidateRuntimeGeneration);
    EXPECT_EQ(reverseFpa->candidateTarget.identity,
              reverseArmedObservation->candidateScope->presentationIdentity);
    EXPECT_EQ(reverseFpa->candidateTarget.generation,
              reverseArmedObservation->candidateScope->presentationGeneration);
    EXPECT_EQ(reverseFpa->reservation.correlation,
              *reverseArmedObservation->presentationCorrelation);
    ASSERT_TRUE(reverseFpa->predecessorTarget);
    ASSERT_EQ(reverseFpa->predecessorBacking,
              VulkanRuntimeGenerationController::PredecessorBackingDisposition::PRESERVED);
    ASSERT_TRUE(reverseFpa->preservedPredecessorBacking);
    EXPECT_TRUE(reverseFpa->preservedPredecessorBacking->IsValid());
    EXPECT_EQ(reverseFpa->preservedPredecessorBacking->predecessorRuntime,
              (KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                  pqVideoCandidate->OwnerInstanceIdentity(), pqVideoCandidate->Generation()}));
    EXPECT_EQ(reverseFpa->preservedPredecessorBacking->sharedSurface,
              videoSharedSurfaceDomain->SurfaceIdentity());
    EXPECT_NE(reverseFpa->preservedPredecessorBacking->predecessorNativeTarget.swapchainGeneration,
              reverseFpa->preservedPredecessorBacking->successorNativeTarget.swapchainGeneration);
    auto* const reverseGuiCandidate =
        WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system);
    ASSERT_NE(reverseGuiCandidate, nullptr);
    ASSERT_TRUE(reverseGuiCandidate->OutputPolicy());
    EXPECT_EQ(reverseGuiCandidate->OutputPolicy()->encoding, OutputSurfaceEncoding::PQ);
    EXPECT_EQ(reverseGuiCandidate->OutputPresentationTargetIdentity(),
              reverseFpa->candidateTarget.identity);
    ASSERT_TRUE(reverseGuiCandidate->WaylandTarget());
    ASSERT_TRUE(reverseGuiCandidate->CompositionGraph());
    ASSERT_NE(reverseGuiCandidate->PqPresentationGraph(), nullptr);
    EXPECT_FALSE(reverseGuiCandidate->PqPresentationGraph()->CanPresent())
        << "GUI_ONLY/PQ must produce its exact GUI output before first present";
    ASSERT_TRUE(SubmitEmptyGuiFrame(*reverseGuiCandidate));
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(reverseGuiCandidate->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
    auto reverseGuiInput = GuiOnlyFrameInput(*reverseGuiCandidate);
    ASSERT_TRUE(reverseGuiCandidate->OutputEnvironment());
    reverseGuiInput.guiReferenceWhiteNits =
        reverseGuiCandidate->OutputEnvironment()->guiReferenceWhiteNits;
    ASSERT_EQ(reverseGuiCandidate->FrameCoordinator()->Advance(reverseGuiInput),
              VulkanRuntimeFrameCoordinatorStatus::PENDING);
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    ASSERT_EQ(reverseGuiCandidate->FrameCoordinator()->Reconcile(),
              VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE);
    ASSERT_TRUE(ProgressPqUntilPublished(*reverseGuiCandidate));
    ASSERT_TRUE(reverseGuiCandidate->PqPresentationGraph()->CanPresent());
    ASSERT_NE(reverseGuiCandidate->PqPresentationGraph()->ReadyOutput(), nullptr);
    const auto reverseNativeSurfaceDestroyCount = state.surfaceDestroys;
    const auto reversePredecessorSwapchainDestroyCount = std::count(
        state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain");

    constexpr uint64_t reverseFeedbackId = 7402;
    uint64_t associatedReverseFeedbackId{};
    uint64_t associatedReverseAuthority{};
    ASSERT_NE(reverseGuiCandidate->CandidateImageDescription(), nullptr);
    std::optional<WaylandCandidateImageDescriptionIdentity> reverseDescriptionAttached;
    std::optional<WaylandCandidateImageDescriptionIdentity> reverseDescriptionCleared;
    const auto reverseDescriptionIdentity =
        reverseGuiCandidate->CandidateImageDescription()->GetSnapshot().identity;
    WaylandVulkanOutputRealizationTestAccess::SetFirstPresentationPlatformHooksForTesting(
        system,
        [](bool requestFeedback, bool) { return requestFeedback ? reverseFeedbackId : 0; },
        [&associatedReverseFeedbackId, &associatedReverseAuthority,
         &reverseFpa](uint64_t id, uint64_t authority) {
          associatedReverseFeedbackId = id;
          associatedReverseAuthority = authority;
          return id == reverseFeedbackId && authority == reverseFpa->feedbackProvenanceIdentity;
        },
        [](uint64_t id, uint64_t authority) { return id != 0 && authority != 0; },
        [&reverseDescriptionAttached, &reverseDescriptionIdentity](const auto& identity) {
          reverseDescriptionAttached = identity;
          return identity == reverseDescriptionIdentity;
        },
        [&reverseDescriptionCleared](const auto& identity) {
          reverseDescriptionCleared = identity;
          return true;
        });
    const auto reversePresentCount = state.presents;
    system.PresentRender(true, false);
    EXPECT_EQ(state.presents, reversePresentCount)
        << "first present waits for the exact candidate image-description owner task";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PqActivationPhase(system),
              VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED);
    descriptionHarness->executor->Drain();
    EXPECT_EQ(reverseGuiCandidate->CandidateImageDescription()->GetSnapshot().attachmentState,
              WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
    EXPECT_EQ(reverseDescriptionAttached, reverseDescriptionIdentity);
    system.PresentRender(true, false);
    EXPECT_EQ(state.presents, reversePresentCount + 1);
    EXPECT_EQ(reverseDescriptionCleared, reverseDescriptionAttached)
        << "submission closes the same one-shot candidate attachment authority";
    const auto reversePresentRelease = presentIdentityFor(*reverseGuiCandidate);
    ASSERT_TRUE(reversePresentRelease)
        << "the reverse GUI_ONLY successor first present must expose fresh WSI release identity";
    EXPECT_NE(*reversePresentRelease, *videoCandidatePresentRelease);
    EXPECT_EQ(reversePresentRelease->executionContext,
              reverseGuiCandidate->WaylandTarget()->Target().Identity().executionContext);
    EXPECT_EQ(reversePresentRelease->surfaceGeneration,
              reverseGuiCandidate->WaylandTarget()->Target().Identity().surface.generation);
    EXPECT_EQ(reversePresentRelease->swapchainGeneration,
              reverseGuiCandidate->WaylandTarget()->Target().Identity().swapchainGeneration);
    EXPECT_EQ(associatedReverseFeedbackId, reverseFeedbackId);
    EXPECT_EQ(associatedReverseAuthority, reverseFpa->feedbackProvenanceIdentity);
    const auto reverseBeforePresented = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(reverseBeforePresented.active);
    ASSERT_TRUE(reverseBeforePresented.preparing);
    EXPECT_EQ(reverseBeforePresented.active->identity, reverseFpa->predecessorTarget->identity);
    EXPECT_EQ(reverseBeforePresented.preparing->identity, reverseFpa->candidateTarget.identity);
    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(
        system, {reverseFeedbackId, reverseFpa->feedbackProvenanceIdentity,
                 CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED, {},
                 16666667, 1});
    ASSERT_TRUE(system.BeginRender());
    const auto reversePromotedPta = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(reversePromotedPta.active);
    ASSERT_TRUE(reversePromotedPta.retiring);
    EXPECT_FALSE(reversePromotedPta.preparing);
    EXPECT_EQ(reversePromotedPta.active->identity, reverseFpa->candidateTarget.identity);
    EXPECT_EQ(reversePromotedPta.active->generation, reverseFpa->candidateTarget.generation);
    EXPECT_EQ(reversePromotedPta.retiring->identity, reverseFpa->predecessorTarget->identity);
    EXPECT_EQ(reversePromotedPta.retiring->generation, reverseFpa->predecessorTarget->generation);
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system),
              reverseGuiCandidate);
    ASSERT_TRUE(transitionService.Observer().Coordinator().GetActive());
    EXPECT_EQ(transitionService.Observer().Coordinator().GetActive()->ownerIdentity,
              reverseFpa->reservation.coordinator.successorOwnerIdentity);
    EXPECT_FALSE(transitionService.Observer().Coordinator().GetPending());

    WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
    const auto reverseTerminal = system.GetPresentationTargetAuthority().Snapshot();
    ASSERT_TRUE(reverseTerminal.terminal);
    EXPECT_EQ(reverseTerminal.terminal->identity, reverseFpa->predecessorTarget->identity);
    EXPECT_EQ(reverseTerminal.terminal->generation, reverseFpa->predecessorTarget->generation);
    EXPECT_FALSE(reverseTerminal.retiring);
    auto* const retainedVideoGuiRuntime =
        WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system);
    ASSERT_EQ(retainedVideoGuiRuntime, pqVideoCandidate);
    ASSERT_TRUE(retainedVideoGuiRuntime->WaylandTarget());
    ASSERT_TRUE(retainedVideoGuiRuntime->WaylandTarget()->Target().IsReady());
    const auto reverseDescriptionOwner = retainedVideoGuiRuntime->CandidateImageDescription();
    ASSERT_NE(reverseDescriptionOwner, nullptr);
    const bool reverseLocallyQuiescent = retainedVideoGuiRuntime->IsLocallyQuiescent();
    const bool reverseFoundationQuiescent =
        retainedVideoGuiRuntime->IsSharedFoundationQuiescent();
    const bool reverseDescriptionTerminalBeforeReap =
        retainedVideoGuiRuntime->IsCandidateImageDescriptionRetirementTerminal();
    const auto reverseOutstanding = retainedVideoGuiRuntime->ObserveOutstandingOwnership();
    const bool reverseRuntimeRequiredByPta =
        system.RuntimeRequiredByPresentationAuthority(*retainedVideoGuiRuntime);
    const auto reverseRetainedExecutionLeases =
        WaylandVulkanOutputRealizationTestAccess::RetainedExecutionOutstandingLeases(system);
    EXPECT_EQ(qualifyExactWsiRelease(*retainedVideoGuiRuntime, *videoCandidatePresentRelease),
              KODI::RENDERING::VULKAN::VulkanWaylandPresentReleaseStatus::RELEASED)
        << "the VIDEO_GUI predecessor must retire only after its own exact WSI release";
    auto reverseVideoReap =
        KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::PENDING;
    for (unsigned int attempt = 0;
         attempt < 16 && reverseVideoReap !=
                             KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE;
         ++attempt)
    {
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      descriptionHarness->executor->Drain();
      reverseVideoReap = WaylandVulkanOutputRealizationTestAccess::ReapRetainedPredecessor(system);
    }
    const auto reverseGuiParticipant = fakeGuiParticipant.GetSnapshot();
    const auto reverseDescription = reverseDescriptionOwner
                                       ? reverseDescriptionOwner->GetSnapshot()
                                       : WaylandCandidateImageDescriptionSnapshot{};
    const auto reverseDescriptionCompletion = reverseDescriptionOwner
                                                 ? reverseDescriptionOwner->GetPhysicalCompletionRecord()
                                                 : nullptr;
    const auto reverseDescriptionPhysical = reverseDescriptionCompletion
                                                ? reverseDescriptionCompletion->GetSnapshot()
                                                : WaylandImageDescriptionPhysicalCompletionSnapshot{};
    const auto reversePtaForReap = system.GetPresentationTargetAuthority().Snapshot();
    EXPECT_EQ(reverseVideoReap,
              KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        << "locallyQuiescent=" << reverseLocallyQuiescent
        << " foundationQuiescent=" << reverseFoundationQuiescent
        << " descriptionTerminal=" << reverseDescriptionTerminalBeforeReap
        << " outstanding(gui/composition/output/presentation/video)="
        << reverseOutstanding.gui << "/" << reverseOutstanding.composition << "/"
        << reverseOutstanding.output << "/" << reverseOutstanding.presentation << "/"
        << reverseOutstanding.video
        << " guiState=" << static_cast<int>(reverseGuiParticipant.state)
        << " guiActiveGeneration="
        << (reverseGuiParticipant.active
                ? reverseGuiParticipant.active->resource.generation
                : 0)
        << " guiReadyGeneration="
        << (reverseGuiParticipant.ready
                ? reverseGuiParticipant.ready->resource.generation
                : 0)
        << " guiRetiringCount=" << reverseGuiParticipant.retiring.size()
        << " descriptionState=" << static_cast<int>(reverseDescription.state)
        << " descriptionCreateStatus=" << static_cast<int>(reverseDescription.createStatus)
        << " descriptionPreparedGeneration=" << reverseDescription.preparedResourceGeneration
        << " descriptionCompletionCount=" << reverseDescription.physicalCompletionCount
        << " physicalRetirementRequested=" << reverseDescriptionPhysical.retirementRequested
        << " physicalComplete=" << reverseDescriptionPhysical.complete
        << " physicalCompletionCount=" << reverseDescriptionPhysical.completionCount
        << " physicalCleanupState=" << static_cast<int>(reverseDescriptionPhysical.cleanupState)
        << " physicalTaskSubmission="
        << static_cast<int>(reverseDescriptionPhysical.ownerTaskSubmission)
        << " runtimeRequiredByPta=" << reverseRuntimeRequiredByPta
        << " retainedExecutionLeases=" << reverseRetainedExecutionLeases
        << " ptaActiveGeneration="
        << (reversePtaForReap.active ? reversePtaForReap.active->generation.value : 0)
        << " ptaRetiringPresent=" << reversePtaForReap.retiring.has_value()
        << " descriptionDestroyCalls="
        << (descriptionHarness->backend.facts.empty()
                ? 0
                : descriptionHarness->backend.facts.back()->destroyCalls);
    EXPECT_EQ(std::count(state.shutdownEvents.begin(), state.shutdownEvents.end(), "swapchain"),
              reversePredecessorSwapchainDestroyCount + 1);
    EXPECT_EQ(state.surfaceDestroys, reverseNativeSurfaceDestroyCount)
        << "VIDEO_GUI predecessor retirement must preserve the successor's native Wayland surface";
    EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::RetainedPredecessorRuntime(system), nullptr);
    const auto retiredVideoBindings =
        transitionService.Observer().OwnerBindingsFor(videoGuiOutputOwner);
    ASSERT_FALSE(retiredVideoBindings.empty());
    for (const auto& binding : retiredVideoBindings)
    {
      if (binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL)
      {
        ADD_FAILURE() << "reverse unresolved predecessor binding kind="
                      << static_cast<int>(binding.kind)
                      << " lifecycle=" << static_cast<int>(binding.lifecycle)
                      << " currentOwner=" << binding.currentOwner.value
                      << " runtimeOwner="
                      << (binding.ownerInstanceIdentity
                              ? binding.ownerInstanceIdentity->value
                              : 0)
                      << " creationOwner="
                      << (binding.creationOwnerInstanceIdentity
                              ? binding.creationOwnerInstanceIdentity->value
                              : 0)
                      << " ownerResourceGeneration="
                      << binding.ownerResourceGeneration.value_or(0)
                      << " token="
                      << (binding.requirement.token ? binding.requirement.token->generation : 0)
                      << " requirementState=" << static_cast<int>(binding.requirement.state);
      }
    }
    EXPECT_TRUE(std::all_of(retiredVideoBindings.begin(), retiredVideoBindings.end(),
                            [](const auto& binding) {
                              return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL;
                            }));
    EXPECT_EQ(reverseGuiCandidate->WaylandTarget()->SurfaceDomain(), videoSharedSurfaceDomain);
    EXPECT_TRUE(videoSharedSurfaceDomain->IsValid());
  }
}

TEST(VulkanNativeRuntimeBuilderTest,
     ApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0);
}

TEST(VulkanNativeRuntimeBuilderTest,
     InitialForcedHdrStartupReachesInitialPresentationHandoffBeforePhysicalPromotion)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     ClaimedInitialPqPresentationCanBeSupersededBeforeNativeSubmission)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(11, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     SubmittedInitialPqPresentationCannotBeRevokedByDrawableSupersession)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(12, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     PendingInitialGuiMaterializationDrainsObsoleteDrawableAndBuildsLatestSuccessor)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(13, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     CompletedInitialGuiMaterializationIsSuppressedBeforeCompositionOnSupersession)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(14, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     SubmittedInitialGuiCompositionIsDrainedWithoutStaleOutputOnSupersession)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(15, false, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest, NativeVideoAdmissionUsesQualifiedFakeProducerFixture)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     StagedVideoExecutionSurvivesNewPictureIntentBeforeFirstCurrentFrame)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true, false, false,
                                                                        true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     StagedNativeHdrVideoExecutionSurvivesIntentRefreshWithoutProcessingIntent)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true, false, false,
                                                                        true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     StagedNativeHdrVideoExecutionSurvivesSameGenerationFrameRefresh)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true, false, false,
                                                                        true, true, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     SameGenerationTargetContractChangeRevokesStagedHdrVideoCandidate)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true, false, false,
                                                                        true, true, true, false,
                                                                        true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     SameGenerationHdrCandidateRefreshReachesExactVideoGeometryConsumption)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(0, true, false, false,
                                                                        true, false, true, true,
                                                                        false, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     AdmittedFrameCompletesExactCandidateOutputAfterNextIntentAdvances)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(
      0, true, false, false, false, false, false, false, false, true, false, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     AdmittedFrameWithAdvancedIntentReachesExactFirstPresentation)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(
      0, true, false, false, false, false, false, false, false, false, false, true);
}

TEST(VulkanNativeRuntimeBuilderTest,
     AsyncCandidateImageDescriptionReadinessPublishesExactMetadataAndCompletesHdrOutput)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(
      0, true, false, false, true, false, true, true, false, true, true);
}


TEST(VulkanNativeRuntimeBuilderTest,
     ClaimedInitialFirstPresentationCanBeSupersededBeforeNativeSubmission)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(9);
}

TEST(VulkanNativeRuntimeBuilderTest,
     DrawableSupersessionRefreshesInitialFirstPresentationAuthority)
{
  RunApplicationGuiOnlyPqRequestPromotesOnlyAfterExactPresentedFeedback(10);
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
     WaylandDrawableChangeSupersedesUnpresentedPreparingRuntimeCandidate)
{
  namespace VTEST = KODI::RENDERING::VULKAN::TEST;
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  VTEST::NativeGraphState state;
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));
  ASSERT_TRUE(system.RequestSystemNeutralOutputPolicy(OutputSurfaceEncoding::SDR,
                                                       OutputColorPrimaries::BT709));
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  ASSERT_TRUE(PublishOutputEnvironment(system, recipe));
  CApplicationPresentationPolicy applicationPolicy;
  const auto guiRequest = applicationPolicy.SetGuiOutputMode(GuiOutputMode::SDR, true).request;
  ASSERT_TRUE(guiRequest.IsValid());
  recipe.runtimeOutputRequest = guiRequest;

  constexpr PresentationSurfaceIdentity surface{1};
  PresentationGeometry initialGeometry{{64, 36}, {64, 36}, {64, 36}, 1.0,
                                       PresentationGeneration{2},
                                       PresentationDrawableGeneration{2}};
  WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
      system, surface, initialGeometry);
  auto snapshotD1 = VTEST::GuiOnlySnapshot(recipe, 2);
  snapshotD1.surfaceIdentity = surface;
  snapshotD1.geometry = initialGeometry;
  snapshotD1.guiExtent = {64, 36};
  state.surfaceExtent = {64, 36};
  state.draw.maxImageExtent = {128, 72, 1};
  WaylandVulkanOutputRealizationTestAccess::ConfigureJoinedOutputRequestTest(
      system, snapshotD1, VTEST::NativeApis(), {},
      [](VulkanRuntimeBundle::OutputRealizationInput& output) {
        output.outputPipelineApi = VTEST::PipelineApi();
        output.outputImageApi = VTEST::ImageApi();
        output.outputOffscreenApi = VTEST::OffscreenApi();
      });

  ASSERT_EQ(system.PublishGuiPresentationTarget(surface, PresentationDrawableGeneration{2}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto initialPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(initialPta.preparing);
  const auto targetD1 = *initialPta.preparing;
  EXPECT_EQ(targetD1.identity.drawable, PresentationDrawableGeneration{2});

  VulkanRuntimeGenerationState runtimeState;
  ASSERT_TRUE(runtimeState.PublishInitial(targetD1.identity.drawable.value));
  EXPECT_EQ(runtimeState.AdmittedGeneration(), targetD1.identity.drawable.value);

  const auto buildCandidate = [&system, &guiRequest, &recipe, &state](
                                  const VulkanNativeRuntimeSnapshot& snapshot) {
    auto nativeApis = VTEST::NativeApis();
    auto resolver = [&system, &guiRequest, &nativeApis](
                       VulkanRuntimeBundle& candidate,
                       const VulkanNativeRuntimeSnapshot& fresh)
        -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
      const WaylandNativeSurfaceSnapshot native{fresh.display, fresh.surface,
                                                fresh.surfaceIdentity, fresh.geometry,
                                                std::nullopt, 0};
      auto output = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
          system, candidate, native, std::nullopt, guiRequest);
      if (!output)
        return std::nullopt;
      output->outputPipelineApi = VTEST::PipelineApi();
      output->outputImageApi = VTEST::ImageApi();
      output->outputOffscreenApi = VTEST::OffscreenApi();
      output->presentationApi = nativeApis.presentation;
      return output;
    };
    VTEST::g_nativeGraphState = &state;
    VTEST::g_state = &state.draw;
    return VulkanNativeRuntimeBuilder::CreateFromRecipe(recipe, snapshot, resolver, nativeApis);
  };

  auto runtimeD1 = buildCandidate(snapshotD1);
  ASSERT_TRUE(runtimeD1.Succeeded())
      << "D1 builder=" << static_cast<int>(runtimeD1.status) << " resolver="
      << WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system);
  ASSERT_NE(runtimeD1.bundle, nullptr);
  EXPECT_EQ(runtimeD1.bundle->OutputPresentationTargetIdentity(), targetD1.identity);
  EXPECT_EQ(runtimeD1.bundle->OutputPresentationTargetGeneration(), targetD1.generation.value);

  // Match production startup: host activation prepares and retains the exact PTA ticket, but
  // this initial runtime has no transition correlation and therefore no first-presentation
  // feedback transaction yet. A subsequent authoritative drawable change must not leave that
  // ticket pinning T1 forever.
  ASSERT_TRUE(runtimeD1.bundle->CommitPresentation(nullptr).Succeeded());
  const auto initialHostTicket = system.PrepareHostActivation(*runtimeD1.bundle);
  ASSERT_TRUE(initialHostTicket);
  ASSERT_TRUE(initialHostTicket->presentation);
  system.CommitHostActivation(*initialHostTicket);
  ASSERT_TRUE(runtimeD1.bundle->IsActive());
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::InstallCommittedRuntime(
      system, std::move(runtimeD1.bundle)));
  system.OutputActivationCommitted(
      nullptr, *WaylandVulkanOutputRealizationTestAccess::CurrentExecutionRuntime(system), {},
      *initialHostTicket);
  ASSERT_TRUE(system.GetPresentationTargetAuthority().IsActivationTicketCurrent(
      *initialHostTicket->presentation));

  const PresentationDrawableGeneration drawableD2{3};
  EXPECT_NE(targetD1.identity.drawable, drawableD2)
      << "candidate identity validation must not bind a D2 realization to T1/D1";

  auto snapshotD2 = snapshotD1;
  snapshotD2.drawableGeneration = drawableD2;
  snapshotD2.geometry = {{64, 36}, {64, 36}, {128, 72}, 2.0,
                         PresentationGeneration{3}, drawableD2};
  snapshotD2.guiExtent = {128, 72};
  auto rejectedD2 = buildCandidate(snapshotD2);
  EXPECT_FALSE(rejectedD2.Succeeded());
  EXPECT_STREQ(WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system),
               "gui_only_sdr_candidate_facts_invalid");
  const auto stillD1 = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(stillD1.preparing);
  EXPECT_EQ(stillD1.preparing->generation, targetD1.generation);
  EXPECT_EQ(stillD1.preparing->identity, targetD1.identity);
  EXPECT_EQ(runtimeState.Observe(drawableD2.value),
            VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED);
  EXPECT_EQ(runtimeState.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);

  // UpdateSizeVariables is the production geometry commit point and calls this virtual publisher
  // after advancing drawable generation. Model its authoritative D2 output, then exercise the
  // same production publisher without constructing Wayland's window decorator in a headless test.
  const PresentationGeometry settledGeometry{{64, 36}, {64, 36}, {128, 72}, 2.0,
                                             PresentationGeneration{3}, drawableD2};
  WaylandVulkanOutputRealizationTestAccess::SeedPresentationGeometryForTesting(
      system, surface, settledGeometry);
  ASSERT_EQ(system.PublishGuiPresentationTarget(surface, drawableD2),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_GT(settledGeometry.drawableGeneration->value, targetD1.identity.drawable.value);
  const auto supersededPta = system.GetPresentationTargetAuthority().Snapshot();
  ASSERT_TRUE(supersededPta.preparing);
  EXPECT_NE(supersededPta.preparing->generation, targetD1.generation);
  EXPECT_EQ(supersededPta.preparing->identity.drawable, drawableD2);
  ASSERT_TRUE(supersededPta.terminal);
  EXPECT_EQ(supersededPta.terminal->generation, targetD1.generation);
  EXPECT_EQ(supersededPta.terminal->identity, targetD1.identity);

  auto staleD1 = buildCandidate(snapshotD1);
  EXPECT_FALSE(staleD1.Succeeded())
      << "a recipe/runtime snapshot for D1 must not be rebound to the fresh D2 target";
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().preparing->generation,
            supersededPta.preparing->generation);
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().preparing->identity,
            supersededPta.preparing->identity);

  snapshotD2.geometry = settledGeometry;
  auto runtimeD2 = buildCandidate(snapshotD2);
  ASSERT_TRUE(runtimeD2.Succeeded())
      << "D2 builder=" << static_cast<int>(runtimeD2.status) << " resolver="
      << WaylandVulkanOutputRealizationTestAccess::LastOutputResolveFailureReason(system);
  ASSERT_NE(runtimeD2.bundle, nullptr);
  ASSERT_TRUE(runtimeD2.bundle->RealizationKey());
  EXPECT_EQ(runtimeD2.bundle->RealizationKey()->drawable, drawableD2);
  EXPECT_EQ(runtimeD2.bundle->OutputPresentationTargetIdentity(),
            supersededPta.preparing->identity);
  EXPECT_EQ(runtimeD2.bundle->OutputPresentationTargetGeneration(),
            supersededPta.preparing->generation.value);
  ASSERT_TRUE(runtimeState.MarkQuiescent());
  EXPECT_EQ(runtimeState.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  ASSERT_TRUE(runtimeState.PublishReplacement(drawableD2.value));
  EXPECT_TRUE(runtimeState.CanBeginRender(drawableD2.value));
  EXPECT_EQ(runtimeState.AdmittedGeneration(), drawableD2.value);
  EXPECT_FALSE(system.GetPresentationTargetAuthority().Snapshot().active);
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

  // The first drain progression may issue graph-owned command work after the test's own
  // submission. Complete every exact timeline value issued so far; completing only `token`
  // would leave the GUI frame's independently-owned slot pending in the shared Foundation.
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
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
  EXPECT_FALSE(commands.IsQuiescent())
      << "outstanding command slots=" << outstandingCommandSlots
      << " guiFrame=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
      << " composition=" << static_cast<int>(bundle.CompositionGraph()->Executor().State())
      << " output=" << static_cast<int>(bundle.OutputGraph()->Executor().State())
      << " completed=" << state.completedValue << " ownToken=" << token.timelineValue;
  EXPECT_FALSE(bundle.ProgressQuiesce());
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
      << " composition=" << static_cast<int>(bundle.CompositionGraph()->Executor().State())
      << " output=" << static_cast<int>(bundle.OutputGraph()->Executor().State())
      << " completed=" << state.completedValue << " lastSignal=" << state.lastTimelineSignalValue;
  EXPECT_EQ(bundle.State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(bundle.IsQuiescent());
  ASSERT_TRUE(bundle.BeginRetire());
  ASSERT_TRUE(bundle.FinishRetire());
}

TEST(VulkanNativeRuntimeBuilderTest,
     RetiresOnlyCompletedExactCandidateGuiOnlyPqOutputForVideoComposition)
{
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
  ASSERT_TRUE(bundle.Activate());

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
  const VulkanRuntimeFrameInput::VideoFrame videoFrame = MakeCanonicalVideoFrame(bundle, source);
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

TEST(VulkanNativeRuntimeBuilderTest,
     VideoGuiIntentWithoutExactCurrentPublicationStillComposesGuiOnly)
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
  ASSERT_FALSE(bundle.VideoGraph()->Producer().Publication().Current());
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));

  for (unsigned int attempt = 0;
       attempt < 32 && !bundle.OutputGraph()->Publication().Current(); ++attempt)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    bundle.ProgressNativeFrameWork();
  }
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_GT(state.outputDrawCalls, 0U);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  EXPECT_TRUE(bundle.VideoGraph())
      << "temporary lack of a frame must not detach persistent VIDEO_GUI participation";
  EXPECT_TRUE(bundle.VideoGraph()->IsAcceptingNewWork());
  EXPECT_TRUE(bundle.VideoGraph()->Producer().Publication().Current() == std::nullopt);
  const VideoPictureIdentity nextSource{8, 92, 4};
  ASSERT_TRUE(PublishVideoTarget(*bundle.VideoGraph(), *bundle.Foundation(), nextSource, 92, 0));
  const auto nextFrame = MakeCanonicalVideoFrame(bundle, nextSource);
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(true, nextFrame))
      << "the same video participant must remain able to publish its next frame";
  result.bundle.reset();
  g_videoGraphAttachState = nullptr;
}

TEST(VulkanNativeRuntimeBuilderTest,
     MismatchedVideoPublicationIsRejectedWhileGuiCompositionProgresses)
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
  ASSERT_TRUE(bundle.VideoGraph()->Producer().Publication().Current());
  EXPECT_NE(bundle.VideoGraph()->Producer().Publication().Current()->source.sequence,
            requestedSource.sequence);
  ASSERT_TRUE(SubmitEmptyGuiFrame(bundle));

  for (unsigned int attempt = 0;
       attempt < 32 && !bundle.OutputGraph()->Publication().Current(); ++attempt)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    bundle.ProgressNativeFrameWork();
  }
  EXPECT_TRUE(bundle.OutputGraph()->Publication().Current());
  EXPECT_GT(state.outputDrawCalls, 0U);
  EXPECT_EQ(bundle.FrameCoordinator()->LastAcceptedCompositionMode(),
            VulkanCompositionMode::GUI_ONLY);
  ASSERT_TRUE(bundle.VideoGraph()->Producer().Publication().Current());
  EXPECT_NE(bundle.VideoGraph()->Producer().Publication().Current()->source.sequence,
            requestedSource.sequence)
      << "stale publication remains rejected as video input";
  EXPECT_TRUE(bundle.VideoGraph()->IsAcceptingNewWork());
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

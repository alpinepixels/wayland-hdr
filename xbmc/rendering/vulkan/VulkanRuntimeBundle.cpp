#include "VulkanRuntimeBundle.h"
#include "utils/VulkanDiagnosticControl.h"
#include "VulkanVideoRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/log.h"

#include <cassert>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
const char* RuntimeStateName(VulkanRuntimeState state) noexcept
{
  switch (state)
  {
    case VulkanRuntimeState::UNINITIALIZED: return "UNINITIALIZED";
    case VulkanRuntimeState::PREPARING: return "PREPARING";
    case VulkanRuntimeState::READY: return "READY";
    case VulkanRuntimeState::ACTIVE: return "ACTIVE";
    case VulkanRuntimeState::QUIESCING: return "QUIESCING";
    case VulkanRuntimeState::QUIESCENT: return "QUIESCENT";
    case VulkanRuntimeState::RETIRING: return "RETIRING";
    case VulkanRuntimeState::TERMINAL: return "TERMINAL";
  }
  return "UNKNOWN";
}

const char* RuntimeVideoGraphStatusName(VulkanRuntimeVideoGraphStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeVideoGraphStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeVideoGraphStatus::INVALID_INPUT: return "INVALID_INPUT";
    case VulkanRuntimeVideoGraphStatus::PRODUCER_FAILED: return "PRODUCER_FAILED";
  }
  return "UNKNOWN";
}
} // namespace

const char* VulkanRuntimeOutputRealizationStatusToString(
    VulkanRuntimeOutputRealizationStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeOutputRealizationStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeOutputRealizationStatus::INVALID_STATE: return "INVALID_STATE";
    case VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT: return "INVALID_CONTRACT";
    case VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION:
      return "INVALID_PRESENTATION_GENERATION";
    case VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE:
      return "TARGET_PREPARATION_UNAVAILABLE";
    case VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED:
      return "WAYLAND_TARGET_FAILED";
    case VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED:
      return "OUTPUT_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED:
      return "PRESENTATION_GRAPH_FAILED";
  }
  return "UNKNOWN";
}

VulkanRuntimeBundle::~VulkanRuntimeBundle()
{
  if (m_native.video)
    m_native.video->Invalidate();
}

VIDEOPLAYER::RendererCreationContext VulkanRuntimeBundle::RendererContext() const noexcept
{
  if (!m_native.video)
    return {};
  return {m_native.video.get(), m_native.video->RuntimeValidityToken()};
}

void VulkanRuntimeBundle::PublishRendererContext(CRenderManager& renderManager) const noexcept
{
  renderManager.SetRendererCreationContext(RendererContext());
}

std::pair<VulkanRuntimeBundle::NativeCreateStatus, std::unique_ptr<VulkanRuntimeBundle>>
VulkanRuntimeBundle::CreateNative(NativeGraphSet graphSet)
{
  if (!graphSet.foundation || !graphSet.wayland || !graphSet.gui ||
      !graphSet.composition || (graphSet.presentation && !graphSet.output))
    return {NativeCreateStatus::INVALID_GRAPH, nullptr};
  const auto* foundation = graphSet.foundation.get();
  const auto identity = foundation->Device().ExecutionContext();
  if (graphSet.gui->ExecutionContext() != identity ||
      graphSet.composition->ExecutionContext() != identity ||
      !graphSet.wayland->SurfaceOwner() ||
      graphSet.wayland->SurfaceOwner()->ExecutionContext() != identity ||
      (graphSet.video && graphSet.video->ExecutionContext() != identity) ||
      (graphSet.output && graphSet.output->ExecutionContext() != identity) ||
      (graphSet.presentation && graphSet.presentation->ExecutionContext() != identity))
  {
    return {NativeCreateStatus::IDENTITY_MISMATCH, nullptr};
  }
  auto bundle = std::unique_ptr<VulkanRuntimeBundle>(new VulkanRuntimeBundle);
  const auto ownerIdentity = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  if (!ownerIdentity)
    return {NativeCreateStatus::OWNER_IDENTITY_EXHAUSTED, nullptr};
  bundle->m_ownerInstanceIdentity = *ownerIdentity;
  bundle->m_native = std::move(graphSet);
  if (bundle->m_native.output && bundle->m_native.video)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.video, *bundle->m_native.composition,
        *bundle->m_native.output);
  else if (bundle->m_native.output)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition, *bundle->m_native.output);
  else
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition);
  bundle->m_nativeReady = true;
  VulkanVideoRenderer::Register();
  bundle->m_state = bundle->m_native.output && bundle->m_native.presentation
                        ? VulkanRuntimeState::READY
                        : VulkanRuntimeState::PREPARING;
  return {NativeCreateStatus::SUCCESS, std::move(bundle)};
}

VulkanRuntimeBundle::VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept
  : m_capabilities(std::move(capabilities))
{
}

bool VulkanRuntimeBundle::MarkReady(VulkanRuntimeCapabilities capabilities) noexcept
{
  if ((m_state != VulkanRuntimeState::UNINITIALIZED && m_state != VulkanRuntimeState::PREPARING) ||
      (m_activationPrepared && !m_outputPrepared))
    return false;
  m_capabilities = std::move(capabilities);
  m_state = VulkanRuntimeState::READY;
  return true;
}

bool VulkanRuntimeBundle::Activate() noexcept
{
  if (m_state == VulkanRuntimeState::ACTIVE)
    return true;
  if (!PrepareActivation())
    return false;
  CommitPreparedActivation();
  return true;
}

bool VulkanRuntimeBundle::PrepareActivation() noexcept
{
  if (!IsPreparedForActivation() || m_activationPrepared)
    return false;
  m_activationPrepared = true;
  return true;
}

void VulkanRuntimeBundle::CommitPreparedActivation() noexcept
{
  assert(m_activationPrepared && m_state == VulkanRuntimeState::READY);
  if (!m_activationPrepared || m_state != VulkanRuntimeState::READY)
    return;
  m_activationPrepared = false;
  m_state = VulkanRuntimeState::ACTIVE;
  if (m_native.video)
    m_native.video->SetAcceptingNewWork(true);
}

void VulkanRuntimeBundle::CancelPreparedActivation() noexcept
{
  m_activationPrepared = false;
}

bool VulkanRuntimeBundle::BeginQuiesce() noexcept
{
  if (m_activationPrepared)
    return false;
  if (m_state == VulkanRuntimeState::QUIESCING || m_state == VulkanRuntimeState::QUIESCENT)
    return true;
  if (m_state != VulkanRuntimeState::ACTIVE && m_state != VulkanRuntimeState::READY &&
      !(m_state == VulkanRuntimeState::PREPARING && m_outputPrepared))
    return false;
  m_state = VulkanRuntimeState::QUIESCING;
  if (m_native.video)
    m_native.video->SetAcceptingNewWork(false);
  if (ObserveOutstandingOwnership().Empty())
    m_state = VulkanRuntimeState::QUIESCENT;
  return true;
}

VulkanRuntimeOutstandingOwnership VulkanRuntimeBundle::ObserveOutstandingOwnership() const noexcept
{
  VulkanRuntimeOutstandingOwnership ownership;
  if (!m_nativeReady)
    return ownership;
  ownership.gui = m_native.gui && m_native.gui->HasOutstandingOwnership();
  ownership.composition = m_native.composition && m_native.composition->HasOutstandingOwnership();
  ownership.output = m_native.output && m_native.output->HasOutstandingOwnership();
  ownership.presentation = m_native.presentation && m_native.presentation->Coordinator().IsPending();
  ownership.video = m_native.video && m_native.video->HasOutstandingOwnership();
  return ownership;
}

bool VulkanRuntimeBundle::ProgressQuiesce() noexcept
{
  if (m_state == VulkanRuntimeState::QUIESCENT)
    return true;
  if (m_state != VulkanRuntimeState::QUIESCING)
    return false;

  ProgressNativeFrame(NativeFrameProgressMode::DRAIN);
  const auto ownership = ObserveOutstandingOwnership();
  if (!ownership.Empty())
  {
    return false;
  }
  if (Foundation() && !Foundation()->IsQuiescent())
    return false;
  m_state = VulkanRuntimeState::QUIESCENT;
  return true;
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::RealizeOutput(
    const OutputRealizationInput& input) noexcept
{
  auto result = PrepareOutput(input);
  if (!result.Succeeded())
    return result;
  return CommitPresentation(nullptr);
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::PrepareOutput(
    const OutputRealizationInput& input) noexcept
{
  VulkanRuntimeOutputRealizationResult result;
  auto* foundation = Foundation();
  if (!m_nativeReady || m_native.output || !foundation || !m_native.wayland ||
      !m_native.composition || m_state != VulkanRuntimeState::PREPARING)
    return result;
  if (!input.contract.IsValid())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (input.presentationGeneration == 0)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
    return result;
  }
  if (!m_native.composition->ObserveTargetPreparation())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE;
    return result;
  }
  result.waylandTargetStatus =
      m_native.wayland->PrepareOutput(input.contract, input.presentationGeneration);
  if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
    return result;
  }
  VulkanRuntimeSdrOutputGraphInput outputInput{
      *foundation, *m_native.composition, m_native.wayland->Realization(),
      VkExtent2D{static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Width()),
                 static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Height())},
      m_nextOutputPoolGeneration++, input.outputPipelineApi, input.outputImageApi,
      input.outputOffscreenApi, input.outputApi, input.descriptorApi};
  auto outputResult = VulkanRuntimeSdrOutputGraph::Create(outputInput);
  result.outputGraphStatus = outputResult.first;
  if (outputResult.first != VulkanRuntimeSdrOutputGraphStatus::SUCCESS ||
      !outputResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED;
    return result;
  }
  auto output = std::move(outputResult.second);
  m_native.output = std::move(output);
  m_pendingPresentationGeneration = input.presentationGeneration;
  m_pendingPresentationApi = input.presentationApi;
  m_pendingOldSwapchain = input.oldSwapchain;
  m_pendingSwapchainGeneration = input.swapchainGeneration;
  m_outputPrepared = true;
  m_frameCoordinator.reset();
  if (m_native.video)
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.video, *m_native.composition, *m_native.output);
  else
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.composition, *m_native.output);
  m_outputTransform = input.contract;
  m_outputTransformGeneration = input.contract.generations.renderTargetAdapterGeneration;
  m_presentationTargetIdentity = input.presentationTargetIdentity;
  result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
  return result;
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::CommitPresentation(
    VulkanRuntimeBundle* predecessor) noexcept
{
  VulkanRuntimeOutputRealizationResult result;
  auto* foundation = Foundation();
  if (!m_nativeReady || !m_outputPrepared || !m_native.output || !m_native.wayland ||
      !foundation || m_native.presentation || m_state != VulkanRuntimeState::PREPARING ||
      m_pendingPresentationGeneration == 0)
    return result;

  VkSwapchainKHR oldSwapchain = m_pendingOldSwapchain;
  uint64_t swapchainGeneration = m_pendingSwapchainGeneration;
  if (predecessor)
  {
    auto* oldWayland = predecessor->WaylandTarget();
    if (!predecessor->IsQuiescent() || !oldWayland || !oldWayland->Target().IsReady() ||
        !predecessor->FoundationDomain() || predecessor->FoundationDomain() != FoundationDomain())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
      return result;
    }
    const bool sameSurfaceDomain =
        oldWayland->SurfaceDomain() == m_native.wayland->SurfaceDomain();
    if (sameSurfaceDomain)
    {
      if (oldWayland->Target().Identity().surface !=
              m_native.wayland->SurfaceOwner()->SurfaceIdentity() ||
          !oldWayland->Target().Swapchain() ||
          oldWayland->Target().Swapchain()->Swapchain() == VK_NULL_HANDLE ||
          oldWayland->Target().Identity().swapchainGeneration ==
              std::numeric_limits<uint64_t>::max())
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
        return result;
      }
      oldSwapchain = oldWayland->Target().Swapchain()->Swapchain();
      swapchainGeneration = oldWayland->Target().Identity().swapchainGeneration + 1;
    }
    else if (oldWayland->Target().Identity().surface ==
             m_native.wayland->SurfaceOwner()->SurfaceIdentity())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
      return result;
    }
    else if (oldSwapchain != VK_NULL_HANDLE)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
      return result;
    }
  }
  if (swapchainGeneration == 0)
    swapchainGeneration = 1;

  // This call is the irreversible presentation-generation boundary. From this point onward,
  // failure is fail-closed; the predecessor is never described as resumable.
  result.irreversiblePresentationAttemptStarted = true;
  result.waylandTargetStatus =
      m_native.wayland->RealizeOutput(m_outputTransform, m_pendingPresentationGeneration,
                                      swapchainGeneration, oldSwapchain);
  if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
    return result;
  }

  VulkanRuntimePresentationGraphInput presentationInput{
      *foundation, *m_native.wayland, *m_native.output, m_pendingPresentationApi};
  auto presentationResult = VulkanRuntimePresentationGraph::Create(presentationInput);
  result.presentationGraphStatus = presentationResult.first;
  if (presentationResult.first != VulkanRuntimePresentationGraphStatus::SUCCESS ||
      !presentationResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED;
    return result;
  }
  m_native.presentation = std::move(presentationResult.second);
  m_realizationGeneration = m_native.wayland->Target().Identity().swapchainGeneration;
  m_lastPresentedOutput.reset();
  m_state = VulkanRuntimeState::READY;
  m_pendingOldSwapchain = VK_NULL_HANDLE;
  m_pendingSwapchainGeneration = 0;
  result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
  return result;
}

VulkanRuntimeVideoGraphAttachResult VulkanRuntimeBundle::AttachVideoGraph(
    const VulkanLibplaceboProducerBundleRequest& request) noexcept
{
  auto* foundation = Foundation();
  const bool stateAllowsAttach = m_state == VulkanRuntimeState::PREPARING ||
                                 m_state == VulkanRuntimeState::READY ||
                                 m_state == VulkanRuntimeState::ACTIVE;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_CHECK runtimeGeneration={} state={} "
            "nativeReady={} videoAlreadyPresent={} foundationPresent={} guiPresent={} "
            "compositionPresent={} frameCoordinatorPresent={} frameCoordinatorState={} "
            "stateAllowsAttach={}",
            m_generation, RuntimeStateName(m_state),
            m_nativeReady, m_native.video != nullptr, foundation != nullptr, m_native.gui != nullptr,
            m_native.composition != nullptr, m_frameCoordinator != nullptr,
            m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
            stateAllowsAttach);
  if (!m_nativeReady || m_native.video || !foundation || !m_native.gui || !m_native.composition ||
      !stateAllowsAttach)
  {
    const char* reason = !m_nativeReady ? "NATIVE_NOT_READY" :
                         m_native.video ? "VIDEO_GRAPH_ALREADY_PRESENT" :
                         !foundation ? "FOUNDATION_MISSING" :
                         !m_native.gui ? "GUI_GRAPH_MISSING" :
                         !m_native.composition ? "COMPOSITION_GRAPH_MISSING" :
                                                 "RUNTIME_STATE_DISALLOWS_ATTACH";
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED reason={}", reason);
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, reason};
  }
  VulkanRuntimeVideoGraphInput graphInput{*foundation, request};
  auto result = VulkanRuntimeVideoGraph::Create(graphInput);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status={} graphPresent={}",
            RuntimeVideoGraphStatusName(result.first), result.second != nullptr);
  if (result.first != VulkanRuntimeVideoGraphStatus::SUCCESS || !result.second)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
              "reason=VIDEO_GRAPH_CREATE_FAILED graphStatus={}",
              RuntimeVideoGraphStatusName(result.first));
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "VIDEO_GRAPH_CREATE_FAILED"};
  }
  const auto graphIdentity = result.second->ExecutionContext();
  const auto foundationIdentity = foundation->Device().ExecutionContext();
  const bool identityMatches = graphIdentity == foundationIdentity;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=GRAPH_IDENTITY graphGeneration={} "
            "foundationGeneration={} matches={}",
            graphIdentity.contextGeneration, foundationIdentity.contextGeneration, identityMatches);
  if (!identityMatches)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
              "reason=EXECUTION_CONTEXT_MISMATCH");
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            "EXECUTION_CONTEXT_MISMATCH"};
  }
  if (m_frameCoordinator)
  {
    // Keep the existing coordinator: its composition executor may own a
    // pending GUI-only transaction that must continue to reconcile after the
    // video graph is attached. Replacing the coordinator would strand that
    // executor in PENDING and turn the next Execute() into INVALID_INPUT.
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_ENTER coordinatorPresent=1");
    const auto attachResult = m_frameCoordinator->AttachVideoGraph(*result.second, m_generation);
    if (!attachResult.IsAccepted())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_RESULT status=REJECTED "
                "reason={}", attachResult.reason);
      return attachResult;
    }
    m_native.video = std::move(result.second);
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status={} reason={}",
              attachResult.disposition ==
                      VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE
                  ? "ACTIVE"
                  : "PENDING",
              attachResult.reason);
    return attachResult;
  }
  else
  {
    m_native.video = std::move(result.second);
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
    if (m_native.output)
      m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
          *m_native.gui, *m_native.composition, *m_native.output);
    else
      m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
          *m_native.gui, *m_native.composition);
    const auto attachResult = m_frameCoordinator->AttachVideoGraph(*m_native.video, m_generation);
    if (!attachResult.IsAccepted())
    {
      m_native.video->Invalidate();
      m_native.video.reset();
      m_frameCoordinator.reset();
      return attachResult;
    }
    return attachResult;
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=SUCCESS "
            "runtimeGeneration={} graphPresent=1 runtimeState={} coordinatorPresent={} "
            "coordinatorState={}",
            m_generation, RuntimeStateName(m_state), m_frameCoordinator != nullptr,
            m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1);
  return {VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE,
          "COORDINATOR_CREATED_WITH_VIDEO_GRAPH"};
}

bool VulkanRuntimeBundle::DetachVideoGraph() noexcept
{
  if (!m_native.video)
    return false;
  if (m_frameCoordinator && m_frameCoordinator->HasPendingVideoGraphAttachment())
  {
    if (!m_frameCoordinator->CancelPendingVideoGraph(*m_native.video) ||
        m_native.video->HasOutstandingOwnership())
      return false;
  }
  else if (!ObserveOutstandingOwnership().Empty())
    return false;
  else
    m_frameCoordinator.reset();
  m_native.video->Invalidate();
  m_native.video.reset();
  return true;
}

bool VulkanRuntimeBundle::SetPresentedVideoFrame(
    bool videoExpected,
    std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame) noexcept
{
  const bool oldExpected = m_videoFrameExpected;
  const bool oldFramePresent = m_presentedVideoFrame.has_value();
  if (videoExpected)
  {
    if (videoFrame &&
        (!videoFrame->IsValid() || videoFrame->runtimeGeneration != m_generation))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 reason=INVALID_FRAME "
                "expected={} framePresent={} oldExpected={} oldFramePresent={}",
                videoExpected, videoFrame.has_value(), oldExpected, oldFramePresent);
      return false;
    }
  }
  else if (videoFrame)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 "
              "reason=FRAME_WITHOUT_EXPECTATION expected=0 framePresent=1 "
              "oldExpected={} oldFramePresent={}",
              oldExpected, oldFramePresent);
    return false;
  }

  m_videoFrameExpected = videoExpected;
  m_presentedVideoFrame = std::move(videoFrame);
  if (m_native.video)
  {
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
  }
  const char* reason = !videoExpected
                           ? "RENDERER_NOT_CONFIGURED"
                       : m_presentedVideoFrame
                           ? "CURRENT_PRESENTATION_PUBLISHED"
                           : "CURRENT_PRESENTATION_UNAVAILABLE";
  if (oldExpected != m_videoFrameExpected)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-FRAME-BRIDGE EXPECTATION old={} new={} reason={}",
              oldExpected, m_videoFrameExpected, reason);
  }
  if (!m_presentedVideoFrame)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE CLEAR reason={} previousFramePresent={} "
              "expectedBefore={} expectedAfter={}",
              reason, oldFramePresent, oldExpected, m_videoFrameExpected);
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=1 expected={} "
            "framePresent={} reason={}",
            m_videoFrameExpected, m_presentedVideoFrame.has_value(), reason);
  return true;
}

bool VulkanRuntimeBundle::BeginFrame() noexcept
{
  return IsActive() && (!m_callbacks.begin || m_callbacks.begin(m_callbacks.context));
}

bool VulkanRuntimeBundle::EndFrame() noexcept
{
  return IsActive() && (!m_callbacks.end || m_callbacks.end(m_callbacks.context));
}

void VulkanRuntimeBundle::ProgressNativeFrameWork() noexcept
{
  ProgressNativeFrameWork(NativeFrameProgressMode::NORMAL);
}

void VulkanRuntimeBundle::ProgressNativeFrameWork(NativeFrameProgressMode mode) noexcept
{
  if (m_frameCoordinator && m_native.video &&
      m_frameCoordinator->HasPendingVideoGraphAttachment() &&
      m_frameCoordinator->PendingVideoGraphRuntimeGeneration() != m_generation)
  {
    const uint64_t requestedGeneration =
        m_frameCoordinator->PendingVideoGraphRuntimeGeneration();
    if (m_frameCoordinator->CancelPendingVideoGraph(*m_native.video))
    {
      m_native.video->Invalidate();
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGWARNING,
                "VULKAN-VIDEO-ATTACH state=CANCELLED reason=RUNTIME_GENERATION_CHANGED "
                "requestedGeneration={} currentGeneration={}",
                requestedGeneration, m_generation);
    }
  }
  const auto coordinatorState = m_frameCoordinator
                                    ? static_cast<int>(m_frameCoordinator->State())
                                    : -1;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_BEGIN mode={} runtimeState={} active={} "
            "gui={} coordinator={} coordinatorState={} videoPending={} videoActive={} "
            "presentationPending={}",
            static_cast<int>(mode), static_cast<int>(m_state), IsActive(), m_native.gui != nullptr,
            m_frameCoordinator != nullptr, coordinatorState,
            m_native.video && m_native.video->HasPendingSubmission(),
            m_native.video && m_native.video->Producer().HasActiveTransaction(),
            m_native.presentation && m_native.presentation->Coordinator().IsPending());
  if (Foundation())
    Foundation()->Retirement().Poll();
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING) ||
      !m_native.gui || !m_frameCoordinator)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_SKIPPED mode={} runtimeState={} active={} "
              "gui={} coordinator={}",
              static_cast<int>(mode), static_cast<int>(m_state), IsActive(),
              m_native.gui != nullptr, m_frameCoordinator != nullptr);
    return;
  }

  const auto guiPoll = m_native.gui->Frame().Poll();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH GUI_PROGRESS status={}",
            static_cast<int>(guiPoll));

  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.outputTransform = m_outputTransform;
  input.outputTransformGeneration = m_outputTransformGeneration;
  input.realizationGeneration = m_realizationGeneration;
  input.videoExpected = m_videoFrameExpected;
  input.videoFrame = m_presentedVideoFrame;
  input.compositionMode = m_videoFrameExpected ? VulkanCompositionMode::VIDEO_GUI
                                                : VulkanCompositionMode::GUI_ONLY;

  // Producer completion is a runtime-graph authority, not renderer-instance
  // bookkeeping. Drive it before composition so a completed video target can
  // become the exact input for the next composition transaction.
  if (m_native.video)
  {
    const auto producerBeforePending = m_native.video->HasPendingSubmission();
    const auto producerBeforeActive = m_native.video->Producer().HasActiveTransaction();
    const auto producerResult = m_native.video->ReconcilePendingSubmission();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRODUCER beforePending={} beforeActive={} "
              "status={} pending={} completed={} contained={} afterPending={} afterActive={}",
              producerBeforePending, producerBeforeActive,
              static_cast<int>(producerResult.status), producerResult.pending,
              producerResult.completed, producerResult.contained,
              m_native.video->HasPendingSubmission(),
              m_native.video->Producer().HasActiveTransaction());
  }

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;
  if (presentation && presentation->IsPending())
  {
    const auto presentationResult = presentation->Reconcile();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRESENTATION status={} pendingAfter={}",
              static_cast<int>(presentationResult.result), presentation->IsPending());
    if (!presentation->IsPending() && m_native.output &&
        m_native.output->Publication().Current())
    {
      const bool retired = m_native.output->Publication().Retire();
      if (retired)
        m_lastPresentedOutput.reset();
    }
  }

  // ProgressAccepted only consumes GUI/video work that was already accepted
  // by their producer owners. It never begins a GUI frame or admits a video
  // producer request; those gates are held at BeginFrame()/VulkanRuntimeVideoGraph.
  // Drain mode must therefore continue this progression after admission closes.
  if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=RECONCILE "
              "stateBefore={} executorState={} tokenValid={} tokenValue={}",
              static_cast<int>(m_frameCoordinator->State()),
              static_cast<int>(m_native.composition->Executor().State()),
              m_native.composition->Executor().HasPendingCompletionToken(),
              m_native.composition->Executor().PendingCompletionValue());
    const auto status = m_frameCoordinator->Reconcile();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_RECONCILE status={}",
              static_cast<int>(status));
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR result=RECONCILE "
              "status={} stateAfter={} executorStateAfter={} tokenValidAfter={} tokenValueAfter={}",
              static_cast<int>(status), static_cast<int>(m_frameCoordinator->State()),
              static_cast<int>(m_native.composition->Executor().State()),
              m_native.composition->Executor().HasPendingCompletionToken(),
              m_native.composition->Executor().PendingCompletionValue());
  }
  else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
           m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=PROGRESS_ACCEPTED "
              "stateBefore={}",
              static_cast<int>(m_frameCoordinator->State()));
    const auto status = m_frameCoordinator->ProgressAccepted(input);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_PROGRESS status={}",
              static_cast<int>(status));
  }
  else if (m_frameCoordinator->State() ==
           VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH COORDINATOR_GATE state=COMPOSITION_FAILED "
              "startAllowed=0 reconcileAllowed=0 reason=STATUS6_STICKY_STATE "
              "videoGraph={} outputGraph={} videoExpected={} hasVideoFrame={}",
              m_native.video != nullptr, m_native.output != nullptr, m_videoFrameExpected,
              m_presentedVideoFrame.has_value());
  }
  else
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=NONE state={}",
              static_cast<int>(m_frameCoordinator->State()));
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_END runtimeState={} coordinatorState={} "
            "videoPending={} videoActive={} presentationPending={}",
            static_cast<int>(m_state), static_cast<int>(m_frameCoordinator->State()),
            m_native.video && m_native.video->HasPendingSubmission(),
            m_native.video && m_native.video->Producer().HasActiveTransaction(),
            m_native.presentation && m_native.presentation->Coordinator().IsPending());
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedNativeFrame(uint64_t presentationFeedbackId) noexcept
{
  return PresentCompletedNativeFrame(NativeFrameProgressMode::NORMAL, presentationFeedbackId);
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedNativeFrame(
    NativeFrameProgressMode mode, uint64_t presentationFeedbackId) noexcept
{
  VulkanNativeFrameProgressResult result;
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING))
    return result;

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;

  if (!m_native.presentation || !m_native.output || !m_native.wayland ||
      !m_native.output->Publication().Current())
    return result;

  if (!presentation || presentation->IsPending())
    return result;

  const auto& output = *m_native.output->Publication().Current();
  if (m_lastPresentedOutput && *m_lastPresentedOutput == output.view.handle)
    return result;

  const auto& targetIdentity = m_native.wayland->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &m_native.output->Publication();
  request.targetIdentity = m_presentationTargetIdentity;
  request.targetGeneration = {targetIdentity.presentationGeneration};
  request.geometry = m_native.wayland->Geometry();
  request.surfaceIdentity = targetIdentity.surface;
  request.drawableGeneration = targetIdentity.drawable;
  request.realization = m_native.wayland->Realization();
  const auto* foundation = Foundation();
  if (!foundation)
    return result;
  request.executionContext = foundation->Device().ExecutionContext();
  request.realizationGeneration = m_realizationGeneration;
  request.semaphoreIndex = 0;
  const auto receipt = presentation->Present(request);
  if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
      receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
  {
    const char* presentResult = receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL
                                    ? "SUBOPTIMAL"
                                    : "PRESENTED";
    if (m_frameCoordinator &&
        m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::VIDEO_GUI)
    {
      const auto* const swapchain = m_native.wayland->Target().Swapchain();
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-NATIVE-PRESENT phase=SUBMIT presentationFeedbackId={} "
                "outputTargetGeneration={} "
                "outputImageGeneration={} outputPoolGeneration={} outputSlot={} "
                "outputSlotGeneration={} outputPublicationGeneration={} "
                "outputRealizationGeneration={} outputExtent={}x{} outputLayout={} "
                "executionPhysicalDevice={} executionContextGeneration={} "
                "presentationTargetGeneration={} surfaceGeneration={} drawableGeneration={} "
                "swapchainGeneration={} swapchainVkFormat={} acquiredImageIndex={} "
                "acquiredImageGeneration={} "
                "commandSubmitAttempted={} commandSubmitVkResult={} queuePresentResult={} "
                "feedbackAvailable={} result=SUBMITTED",
                presentationFeedbackId, output.view.handle.targetGeneration,
                output.view.handle.imageGeneration,
                output.view.handle.poolGeneration, output.view.handle.slot,
                output.view.handle.slotGeneration, output.outputTransformGeneration,
                output.realizationGeneration, output.view.extent.width,
                output.view.extent.height, static_cast<int>(output.view.layout),
                output.view.handle.executionContext.physicalDevice.value,
                output.view.handle.executionContext.contextGeneration,
                targetIdentity.presentationGeneration, targetIdentity.surface.generation,
                targetIdentity.drawable.value, targetIdentity.swapchainGeneration,
                swapchain ? static_cast<int>(swapchain->Format())
                          : static_cast<int>(VK_FORMAT_UNDEFINED),
                receipt.imageIndex, receipt.imageGeneration, receipt.nativeSubmitAttempted,
                static_cast<int>(receipt.nativeSubmitResult), presentResult,
                presentationFeedbackId != 0);
    }
    m_lastPresentedOutput = output.view.handle;
    result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
  }
  else if (receipt.result != VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
           receipt.result != VulkanSdrWaylandPresentationResult::COMPLETION_PENDING)
  {
    result.presentation = VulkanNativePresentationDisposition::FAILED;
  }
  return result;
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult VulkanRuntimeBundle::ProgressNativeFrame(
    NativeFrameProgressMode mode) noexcept
{
  if (mode != NativeFrameProgressMode::DRAIN || m_state != VulkanRuntimeState::QUIESCING)
    return {};
  ProgressNativeFrameWork(NativeFrameProgressMode::DRAIN);
  return PresentCompletedNativeFrame(NativeFrameProgressMode::DRAIN);
}

void VulkanRuntimeBundle::Present(bool rendered, bool videoLayer) noexcept
{
  if (IsActive() && m_callbacks.present)
    m_callbacks.present(m_callbacks.context, rendered, videoLayer);
}

bool VulkanRuntimeBundle::Reset(int width, int height) noexcept
{
  if (!IsActive() || width <= 0 || height <= 0 ||
      (m_callbacks.reset && !m_callbacks.reset(m_callbacks.context, width, height)))
    return false;
  ++m_generation;
  return true;
}

bool VulkanRuntimeBundle::ReleaseRetiredOutputTarget() noexcept
{
  if (!m_nativeReady ||
      (m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING))
    return false;
  if (!m_native.output)
    return true;
  if (m_native.output->HasOutstandingOwnership() ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()))
    return false;

  // The frame coordinator and presentation graph borrow the persistent output graph. Tear
  // those dependents down first; the remaining pool/image lifetime then ends at graph reset.
  m_frameCoordinator.reset();
  m_native.presentation.reset();
  m_native.output.reset();
  return true;
}

bool VulkanRuntimeBundle::ReleaseRetiredWaylandTarget() noexcept
{
  if (!m_nativeReady || !m_native.wayland ||
      (m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING) ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()))
    return false;
  if (!m_native.wayland->Target().IsReady())
    return true;

  // No frame work may use these borrowed targets after quiescence. Keep the Vulkan target's
  // CanDestroy/FREE-image guard as the authority for native swapchain/surface release.
  m_frameCoordinator.reset();
  m_native.presentation.reset();
  return m_native.wayland->DestroyForDestructiveActivation();
}

bool VulkanRuntimeBundle::BeginRetire() noexcept
{
  if (m_activationPrepared)
    return false;
  if (m_nativeReady && m_state != VulkanRuntimeState::QUIESCENT)
    return false;
  if (!m_nativeReady && m_state != VulkanRuntimeState::ACTIVE &&
      m_state != VulkanRuntimeState::READY && m_state != VulkanRuntimeState::QUIESCENT)
    return false;
  m_state = VulkanRuntimeState::RETIRING;
  if (m_native.video)
    m_native.video->Invalidate();
  return true;
}

bool VulkanRuntimeBundle::FinishRetire() noexcept
{
  if (m_state != VulkanRuntimeState::RETIRING)
    return false;
  m_state = VulkanRuntimeState::TERMINAL;
  return true;
}

} // namespace KODI::RENDERING::VULKAN

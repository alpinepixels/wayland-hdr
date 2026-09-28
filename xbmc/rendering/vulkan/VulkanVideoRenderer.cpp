#include "VulkanVideoRenderer.h"
#include "utils/VulkanDiagnosticControl.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoOutputShadow.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "utils/log.h"

#include <atomic>
#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr std::string_view RENDERER_ID{"vulkan-native"};

const char* OperationStatusName(
    KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus status) noexcept
{
  using enum KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;
  switch (status)
  {
    case SUCCESS: return "SUCCESS";
    case RETRY_LATER: return "RETRY_LATER";
    case UNSUPPORTED: return "UNSUPPORTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case STALE_TARGET: return "STALE_TARGET";
    case STALE_LAYOUT: return "STALE_LAYOUT";
    case STALE_SURFACE: return "STALE_SURFACE";
    case PRESENTATION_REVOKED: return "PRESENTATION_REVOKED";
    case BACKEND_OR_DEVICE_LOST: return "BACKEND_OR_DEVICE_LOST";
    case BACKEND_ERROR: return "BACKEND_ERROR";
    case UNSUPPORTED_SOURCE_RESOURCE: return "UNSUPPORTED_SOURCE_RESOURCE";
    case MALFORMED_EXTERNAL_DESCRIPTOR: return "MALFORMED_EXTERNAL_DESCRIPTOR";
    case UNSUPPORTED_EXTERNAL_FOURCC: return "UNSUPPORTED_EXTERNAL_FOURCC";
    case UNSUPPORTED_EXTERNAL_MODIFIER: return "UNSUPPORTED_EXTERNAL_MODIFIER";
    case UNSUPPORTED_EXTERNAL_TOPOLOGY: return "UNSUPPORTED_EXTERNAL_TOPOLOGY";
    case INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN: return "INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN";
    case EXTERNAL_IMPORT_UNAVAILABLE: return "EXTERNAL_IMPORT_UNAVAILABLE";
    case EXTERNAL_EXPORT_FAILED: return "EXTERNAL_EXPORT_FAILED";
    case EXTERNAL_SYNC_FAILED: return "EXTERNAL_SYNC_FAILED";
    case EXTERNAL_TEXTURE_IMPORT_FAILED: return "EXTERNAL_TEXTURE_IMPORT_FAILED";
  }
  return "UNKNOWN";
}

bool SameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool SameOutputState(const KODI::VIDEO::VideoOutputColorState& left,
                     const KODI::VIDEO::VideoOutputColorState& right)
{
  return KODI::VIDEO::HasSameQualifiedPhysicalOutput(left, right) &&
         left.renderTarget.mode == right.renderTarget.mode;
}

const char* OutputSignalSupportFailure(
    const KODI::VIDEO::VideoOutputColorState& output,
    VulkanRuntimeVideoGraph* graph,
    const std::shared_ptr<std::atomic_bool>& runtimeValidity,
    uint64_t rendererExecutionGeneration) noexcept
{
  using namespace KODI::VIDEO;
  if (!IsVideoColorOutputStateValid(output))
    return "INVALID_OUTPUT_STATE";
  if (!graph || !runtimeValidity || !runtimeValidity->load(std::memory_order_acquire) ||
      graph->RuntimeValidityToken() != runtimeValidity)
    return "RUNTIME_UNAVAILABLE";
  if (graph->RuntimeGeneration() == 0)
    return "RUNTIME_GENERATION_UNAVAILABLE";
  if (graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
      !graph->IsAcceptingNewWork())
    return "VIDEO_GRAPH_NOT_ACTIVE";
  if (rendererExecutionGeneration == 0)
    return "RENDERER_EXECUTION_GENERATION_UNAVAILABLE";
  const auto& policy = graph->OutputPolicy();
  if (!policy || !policy->IsValid())
    return "OUTPUT_POLICY_UNAVAILABLE";
  if (output.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      output.renderTarget.mode != graph->Producer().ColorMode())
    return "RENDER_TARGET_MODE_UNSUPPORTED";

  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (output.mode != VideoOutputMode::SDR ||
          policy->encoding != OutputSurfaceEncoding::SDR ||
          policy->outputPrimaries != OutputColorPrimaries::BT709)
        return "SDR_POLICY_MISMATCH";
      return nullptr;
    case OutputEncoding::PQ_BT2020:
      if (output.mode != VideoOutputMode::HDR_PQ ||
          policy->encoding != OutputSurfaceEncoding::PQ ||
          policy->outputPrimaries != OutputColorPrimaries::BT2020)
        return "PQ_POLICY_MISMATCH";
      if (!graph->SupportsHdr10SignalContainment())
        return "HDR10_CONTAINMENT_UNAVAILABLE";
      if (output.outputSignal.decision != OutputStaticMetadataDecision::OMIT ||
          output.outputSignal.equivalence != OutputMetadataEquivalence::NOT_PROVEN ||
          output.outputSignal.staticMetadata.masteringDisplay ||
          output.outputSignal.staticMetadata.contentLight)
        return "PQ_SIGNAL_METADATA_UNSUPPORTED";
      return nullptr;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return "OUTPUT_ENCODING_UNSUPPORTED";
  }
  return "OUTPUT_ENCODING_UNSUPPORTED";
}

}

VulkanVideoRenderer::ConfigurationKey VulkanVideoRenderer::ConfigurationKey::FromPicture(
    const VideoPicture& picture) noexcept
{
  const auto& layout = picture.sourceColorState.layout;
  return {picture.iWidth, picture.iHeight, layout.kind,
          layout.codedWidth, layout.codedHeight, layout.pixelFormat, layout.planeCount,
          layout.storageDepth, picture.executionScanState.scan,
          picture.executionScanState.scanOrigin};
}

bool VulkanVideoRenderer::ConfigurationKey::IsValid() const noexcept
{
  return width > 0 && height > 0 && layoutKind != KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN &&
         codedWidth != 0 && codedHeight != 0 && pixelFormat != AV_PIX_FMT_NONE && planeCount != 0 &&
         storageDepth != 0 && executionScan != KODI::VIDEO::VideoSourceScanType::UNKNOWN &&
         executionScanOrigin != KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED;
}

CBaseRenderer* VulkanVideoRenderer::Create(
    CVideoBuffer*, const VIDEOPLAYER::RendererCreationContext& context)
{
  if (!context.vulkanVideoGraph || !context.vulkanVideoRuntimeValid ||
      !context.vulkanVideoRuntimeValid->load(std::memory_order_acquire))
    return nullptr;
  return new VulkanVideoRenderer(*context.vulkanVideoGraph, context.vulkanVideoRuntimeValid);
}

void VulkanVideoRenderer::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRendererWithContext(
      std::string{RENDERER_ID}, &VulkanVideoRenderer::Create);
}

bool VulkanVideoRenderer::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  m_configured = m_graph != nullptr && m_runtimeValid &&
                 m_runtimeValid->load(std::memory_order_acquire) &&
                 picture.sourceColorState.layout.IsStructurallyValid();
  if (m_configured)
  {
    const auto key = ConfigurationKey::FromPicture(picture);
    m_configured = key.IsValid();
    if (m_configured)
      m_configurationKey = key;
  }
  if (m_configured)
  {
    // Native Vulkan uses the same RenderManager/CBaseRenderer geometry
    // authority as the established video renderers.  Without initializing
    // these inherited fields, GetVideoRect() remains empty and the native
    // VIDEO_GUI bridge cannot form a destination placement.
    m_fps = fps;
    if (CServiceBroker::GetWinSystem())
    {
      m_sourceWidth = picture.iWidth;
      m_sourceHeight = picture.iHeight;
      m_renderOrientation = orientation;
      m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
                 GetFlagsStereoMode(picture.stereoMode);
      CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
      SetViewMode(m_videoSettings.m_ViewMode);
      ManageRenderArea();
    }
  }
  if (!m_configured)
    m_configurationKey.reset();
  return m_configured;
}

unsigned int VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(
    uint32_t producerCapacity) noexcept
{
  // RenderManager reserves index zero for its presentation sentinel. Do not
  // invent capacity here: expose exactly the producer's bounded capacity plus
  // that reserved index, and fail closed on an unrepresentable value.
  if (producerCapacity == 0 ||
      producerCapacity >= std::numeric_limits<unsigned int>::max())
    return 0;
  return static_cast<unsigned int>(producerCapacity + 1);
}

CRenderInfo VulkanVideoRenderer::GetRenderInfo()
{
  CRenderInfo info;
  if (!m_graph)
    return info;

  info.max_buffer_size = RenderManagerBufferCountForProducerCapacity(
      m_graph->PresentationBufferCapacity());
  info.max_past_frames = 0;
  info.max_future_frames = 0;
  return info;
}

KODI::VIDEO::RendererQualifiedExecutionClass
VulkanVideoRenderer::GetQualifiedExecutionClass() const
{
  return KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR;
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus VulkanVideoRenderer::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  using KODI::VIDEO::ColorOutputSignalSubmissionStatus;
  m_outputSignalAcknowledgement.reset();
  const uint64_t rendererExecutionGeneration = GetRendererExecutionGeneration();
  const char* failure = OutputSignalSupportFailure(
      output, m_graph, m_runtimeValid, rendererExecutionGeneration);
  if (failure)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO OUTPUT_SIGNAL_ACK result=REJECTED reason={} encoding={} mode={} "
        "runtimeGeneration={} rendererExecutionGeneration={} physicalActivation=UNCHANGED",
        failure, static_cast<int>(output.encoding), static_cast<int>(output.mode),
        m_graph ? m_graph->RuntimeGeneration() : 0, rendererExecutionGeneration);
    return ColorOutputSignalSubmissionStatus::REJECTED;
  }

  m_outputSignalAcknowledgement = OutputSignalAcknowledgement{
      output, m_graph, m_runtimeValid, m_graph->OutputPolicy(), m_graph->RuntimeGeneration(),
      rendererExecutionGeneration};
  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO OUTPUT_SIGNAL_ACK result=ACCEPTED encoding={} mode={} "
      "policyGeneration={} runtimeGeneration={} rendererExecutionGeneration={} "
      "physicalActivation=UNCHANGED",
      static_cast<int>(output.encoding), static_cast<int>(output.mode),
      m_graph->OutputPolicy()->generation, m_graph->RuntimeGeneration(),
      rendererExecutionGeneration);
  return ColorOutputSignalSubmissionStatus::ACCEPTED;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission
VulkanVideoRenderer::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& request) const
{
  using namespace KODI::VIDEO;
  const auto reject = [&](RendererQualifiedExecutionRejection reason, const char* reasonName) {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO QUALIFIED_EXECUTION_ADMISSION result=REJECTED reason={} "
        "identity={}:{}:{} handle={} rendererGeneration={} rendererExecutionGeneration={}",
        reasonName, request.identity.epoch, request.identity.sequence,
        request.identity.timelineGeneration, request.handle.ToString(),
        request.rendererGeneration, request.rendererExecutionGeneration);
    return RejectRendererQualifiedExecution(request, reason);
  };

  if (!request.IsGenerationQualified() ||
      !ValidateVideoColorRenderRequestTransport(request, request.handle, request.identity))
    return reject(RendererQualifiedExecutionRejection::INVALID_REQUEST, "INVALID_REQUEST");
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      m_graph->RuntimeValidityToken() != m_runtimeValid ||
      m_graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
      !m_graph->IsAcceptingNewWork() || m_graph->RuntimeGeneration() == 0)
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "RUNTIME_OR_GRAPH_UNAVAILABLE");
  if (request.rendererExecutionGeneration == 0 ||
      request.rendererExecutionGeneration != GetRendererExecutionGeneration())
    return reject(RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION,
                  "STALE_RENDERER_EXECUTION_GENERATION");
  if (!m_outputSignalAcknowledgement)
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "OUTPUT_SIGNAL_NOT_ACKNOWLEDGED");

  const auto& acknowledgement = *m_outputSignalAcknowledgement;
  if (acknowledgement.graph != m_graph ||
      acknowledgement.runtimeValidity != m_runtimeValid ||
      !acknowledgement.runtimeValidity ||
      !acknowledgement.runtimeValidity->load(std::memory_order_acquire) ||
      acknowledgement.runtimeGeneration != m_graph->RuntimeGeneration() ||
      acknowledgement.outputPolicy != m_graph->OutputPolicy() ||
      acknowledgement.rendererExecutionGeneration != GetRendererExecutionGeneration())
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "STALE_OUTPUT_SIGNAL_ACKNOWLEDGEMENT");
  if (!SameOutputState(request.desiredOutput, acknowledgement.output))
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "OUTPUT_SIGNAL_MISMATCH");
  if (request.disposition != PolicyDisposition::SUPPORTED ||
      request.execution != ColorExecutionDisposition::QUALIFIED ||
      request.safeFallbackExecution != SafeFallbackExecution::NONE ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR)
    return reject(RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING,
                  "QUALIFIED_PROCESSING_UNSUPPORTED");
  if (request.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
      request.source.classification != VideoSourceClassification::HDR10 ||
      request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::NONE ||
      request.processing.toneMap != ToneMapMode::NONE ||
      request.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
      request.processing.colorMap.mode != VideoColorMapMode::DISPLAY_PEAK_ADAPTATION ||
      request.processing.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED ||
      !m_graph->SupportsHdr10SignalContainment())
    return reject(RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING,
                  "HDR10_PQ_ROUTE_UNSUPPORTED");

  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO QUALIFIED_EXECUTION_ADMISSION result=ACCEPTED reason=EXACT_OUTPUT_ACK "
      "identity={}:{}:{} handle={} rendererGeneration={} rendererExecutionGeneration={} "
      "runtimeGeneration={} policyGeneration={}",
      request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
      request.handle.ToString(), request.rendererGeneration,
      request.rendererExecutionGeneration, acknowledgement.runtimeGeneration,
      acknowledgement.outputPolicy ? acknowledgement.outputPolicy->generation : 0);
  return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
          request.rendererGeneration, request.rendererExecutionGeneration};
}

RendererSubmissionCapacity VulkanVideoRenderer::GetSubmissionCapacity() const
{
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !m_graph->IsAcceptingNewWork() ||
      m_graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return RendererSubmissionCapacity::BLOCKED;
  return RendererSubmissionCapacity::UNKNOWN;
}

KODI::VIDEO::RendererColorCapabilities VulkanVideoRenderer::GetColorCapabilities() const
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return capabilities;

  capabilities.sourceImport = VulkanRuntimeVideoGraph::ResolveSourceImportCapability(
      m_graph->SupportsSoftwareImport(), m_graph->SupportsHardwareImport(),
      m_graph->SupportsFieldAwareExecution());
  capabilities.renderTargetMode = m_graph->Producer().ColorMode();
  capabilities.hdr10SignalContainment = m_graph->SupportsHdr10SignalContainment();
  return capabilities;
}

bool VulkanVideoRenderer::ConfigChanged(const VideoPicture& picture)
{
  if (!m_configured || !m_configurationKey)
    return true;
  return ConfigurationKey::FromPicture(picture) != *m_configurationKey;
}

RendererSubmissionResult VulkanVideoRenderer::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  auto acknowledgement = std::exchange(m_outputSignalAcknowledgement, std::nullopt);
  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO SUBMIT_VIDEO_PICTURE called=true ackPresent={} identity={}:{}:{} "
      "handle={} rendererExecutionGeneration={}",
      acknowledgement.has_value(), picture.identity.epoch, picture.identity.sequence,
      picture.identity.timelineGeneration, handle.ToString(),
      execution.RendererExecutionGeneration());
  const auto* processRequest = execution.ProcessRequest();
  const auto* directAuthorization = execution.DirectAuthorization();
  const auto* desiredOutput = processRequest ? &processRequest->desiredOutput
                              : directAuthorization ? &directAuthorization->desiredOutput
                                                    : nullptr;
  if (!acknowledgement || !desiredOutput || acknowledgement->graph != m_graph ||
      acknowledgement->runtimeValidity != m_runtimeValid || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) || !m_graph ||
      acknowledgement->runtimeGeneration != m_graph->RuntimeGeneration() ||
      acknowledgement->outputPolicy != m_graph->OutputPolicy() ||
      acknowledgement->rendererExecutionGeneration != GetRendererExecutionGeneration() ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration() ||
      !SameOutputState(*desiredOutput, acknowledgement->output))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO SUBMIT_VIDEO_PICTURE result=REJECTED "
        "reason=ACKNOWLEDGEMENT_MISMATCH");
    return {RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !m_configured || !handle.HasGeneration() || !picture.identity.IsValid() ||
      !execution.IsGenerationQualified() || execution.Handle() == nullptr ||
      *execution.Handle() != handle || execution.Identity() == nullptr ||
      !SameIdentity(*execution.Identity(), picture.identity) ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration())
  {
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  // RenderManager supplies a generation-qualified current source here. Make
  // that authority available before reconciling older pending work, so seek
  // invalidation cannot be replaced by the old transaction's stored identity.
  m_graph->SetPublicationSourceAuthority(picture.identity);

  if (m_graph->HasPendingSubmission() || m_graph->Producer().HasActiveTransaction())
  {
    const auto completion = m_graph->ReconcilePendingSubmission();
    const bool terminal =
        completion.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
        completion.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED;
    if (!terminal || m_graph->HasOutstandingOwnership())
    {
      return {completion.status ==
                      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING
                  ? RendererSubmissionStatus::RETRY_LATER
                  : RendererSubmissionStatus::BACKEND_ERROR,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }
  }

  KODI::VIDEO::VideoColorRenderRequest color;
  if (const auto* request = execution.ProcessRequest())
  {
    color = *request;
  }
  else if (const auto* direct = execution.DirectAuthorization())
  {
    color = direct->ToRenderRequest();
  }
  else
  {
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const auto& layout = picture.sourceColorState.layout;
  const uint32_t width = layout.visibleWidth != 0 ? layout.visibleWidth : layout.decodedWidth;
  const uint32_t height = layout.visibleHeight != 0 ? layout.visibleHeight : layout.decodedHeight;
  const auto render = m_graph->Submit(picture, execution, {}, color, width, height);
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=GRAPH_RESULT status={}({}) sourceLayout={} "
             "pixelFormat={} width={} height={} rendererExecutionGeneration={} "
             "graphExecutionContextGeneration={}",
             OperationStatusName(render.status), static_cast<int>(render.status),
             static_cast<int>(layout.kind), static_cast<int>(layout.pixelFormat), width, height,
             execution.RendererExecutionGeneration(), m_graph->ExecutionContext().contextGeneration);
  if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    return {render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER
                ? RendererSubmissionStatus::RETRY_LATER
                : RendererSubmissionStatus::BACKEND_ERROR,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-COMPLETION SUBMISSION_ACCEPTED source={}:{}:{} handle={} "
                     "owner=runtime_graph",
             picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
             handle.ToString());
  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

void VulkanVideoRenderer::RenderUpdate(const RenderFrameHandle& handle,
                                       const RenderFrameHandle&, bool, unsigned int, unsigned int)
{
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return;
  // Refresh the shared presentation geometry authority for resize, view-mode,
  // calibration, and fractional-scale changes before the bridge samples it.
  if (CServiceBroker::GetWinSystem())
    ManageRenderArea();
  static_cast<void>(m_graph->ReconcilePendingSubmission());
}

RendererRetirementNotificationStatus VulkanVideoRenderer::RetireFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  if (!m_graph)
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;
  return m_graph->RetireFrame(handle, reason);
}

RendererReleaseStatus VulkanVideoRenderer::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!m_graph)
    return RendererReleaseStatus::BACKEND_ERROR;
  return m_graph->TryReleaseBuffer(handle);
}

void VulkanVideoRenderer::UnInit()
{
  m_outputSignalAcknowledgement.reset();
  m_configured = false;
  m_configurationKey.reset();
  m_graph = nullptr;
  m_runtimeValid.reset();
}

bool VulkanVideoRenderer::Flush(bool)
{
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return false;
  m_graph->SetPublicationSourceAuthority(std::nullopt);
  static_cast<void>(m_graph->ReconcilePendingSubmission());
  return !m_graph->Producer().HasActiveTransaction();
}
} // namespace KODI::RENDERING::VULKAN

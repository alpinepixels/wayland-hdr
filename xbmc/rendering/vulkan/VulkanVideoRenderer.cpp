#include "VulkanVideoRenderer.h"

#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "utils/log.h"

#include <atomic>
#include <limits>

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

bool VulkanVideoRenderer::Configure(const VideoPicture& picture, float, unsigned int)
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

KODI::VIDEO::RendererColorCapabilities VulkanVideoRenderer::GetColorCapabilities() const
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return capabilities;

  capabilities.sourceImport = VulkanRuntimeVideoGraph::ResolveSourceImportCapability(
      m_graph->SupportsSoftwareImport(), m_graph->SupportsHardwareImport(),
      m_graph->SupportsFieldAwareExecution());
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
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !m_configured || !handle.HasGeneration() || !picture.identity.IsValid() ||
      !execution.IsGenerationQualified() || execution.Handle() == nullptr ||
      *execution.Handle() != handle || execution.Identity() == nullptr ||
      !SameIdentity(*execution.Identity(), picture.identity) ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration())
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};

  if (m_graph->HasPendingSubmission() || m_graph->Producer().HasActiveTransaction())
  {
    const auto completion = m_graph->ReconcilePendingSubmission();
    if (completion.status != KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
        m_graph->HasOutstandingOwnership())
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
    color.identity = direct->identity;
    color.handle = direct->handle;
    color.source = direct->source;
    color.desiredOutput = direct->desiredOutput;
    color.disposition = direct->disposition;
    color.execution = direct->execution;
    color.safeFallbackExecution = direct->safeFallbackExecution;
    color.reason = direct->reason;
    color.rendererGeneration = direct->rendererGeneration;
    color.rendererExecutionGeneration = direct->rendererExecutionGeneration;
    color.displayGeneration = direct->displayGeneration;
    color.settingsGeneration = direct->settingsGeneration;
    color.scanMode = direct->scanMode;
    color.visibleCrop = direct->visibleCrop;
    color.displayPeakLuminanceNits = direct->displayPeakLuminanceNits;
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
  CLog::LogF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=GRAPH_RESULT status={}({}) sourceLayout={} "
             "pixelFormat={} width={} height={} rendererExecutionGeneration={} "
             "graphExecutionContextGeneration={}",
             OperationStatusName(render.status), static_cast<int>(render.status),
             static_cast<int>(layout.kind), static_cast<int>(layout.pixelFormat), width, height,
             execution.RendererExecutionGeneration(), m_graph->ExecutionContext().contextGeneration);
  if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    return {render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER
                ? RendererSubmissionStatus::RETRY_LATER
                : RendererSubmissionStatus::BACKEND_ERROR,
            RendererSubmissionDisposition::CALLER_RETAINED};

  CLog::LogF(LOGINFO, "VULKAN-VIDEO-COMPLETION SUBMISSION_ACCEPTED source={}:{}:{} handle={} "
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
  m_configured = false;
  m_configurationKey.reset();
  m_graph = nullptr;
  m_runtimeValid.reset();
}

bool VulkanVideoRenderer::Flush(bool)
{
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return false;
  static_cast<void>(m_graph->ReconcilePendingSubmission());
  return !m_graph->Producer().HasActiveTransaction();
}
} // namespace KODI::RENDERING::VULKAN

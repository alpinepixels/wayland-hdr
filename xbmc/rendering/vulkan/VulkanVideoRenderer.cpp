#include "VulkanVideoRenderer.h"

#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"

#include <atomic>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr std::string_view RENDERER_ID{"vulkan-native"};

bool SameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}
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
  return m_configured;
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
      !SameIdentity(*execution.Identity(), picture.identity))
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};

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
  if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    return {render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER
                ? RendererSubmissionStatus::RETRY_LATER
                : RendererSubmissionStatus::BACKEND_ERROR,
            RendererSubmissionDisposition::CALLER_RETAINED};

  m_submissionIdentity = picture.identity;
  m_submissionHandle = handle;
  m_submissionPending = true;
  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

void VulkanVideoRenderer::RenderUpdate(const RenderFrameHandle& handle,
                                       const RenderFrameHandle&, bool, unsigned int, unsigned int)
{
  if (!m_graph || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !m_submissionPending || handle != m_submissionHandle)
    return;
  const auto result = m_graph->Producer().Reconcile(
      m_submissionIdentity, KODI::VIDEO::GuiCompositionColorDomain::Unknown());
  if (result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS)
    m_submissionPending = false;
}

void VulkanVideoRenderer::UnInit()
{
  m_submissionPending = false;
  m_configured = false;
  m_graph = nullptr;
  m_runtimeValid.reset();
}

bool VulkanVideoRenderer::Flush(bool)
{
  m_submissionPending = false;
  return true;
}
} // namespace KODI::RENDERING::VULKAN

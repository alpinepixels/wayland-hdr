#include "VulkanGuiConsumer.h"

#include "VulkanGuiTargetPool.h"

#include "guilib/Texture.h"
#include <cmath>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiConsumer::VulkanGuiConsumer(
    VulkanGuiTextureResolver& resolver, std::unique_ptr<VulkanOffscreenTarget> target,
    std::unique_ptr<VulkanGuiPipelineSet> pipelines, VkPhysicalDevice physicalDevice, VkDevice device,
    VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity identity, VulkanGuiGeometryNativeApi geometryApi,
    VulkanGuiOffscreenDrawNativeApi api, VulkanDeferredRetirement* retirement)
  : m_association(resolver),
    m_frame(std::move(target), std::move(pipelines), physicalDevice, device, commandPool, completion,
            identity, geometryApi, api, retirement)
{
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame() noexcept
{
  m_transaction = {};
  m_frameEnded = false;
  m_materializationComplete = true;
  return m_frame.BeginFrame();
}

VulkanGuiFrameStatus VulkanGuiConsumer::BeginFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto acquire = pool.AcquireForGui(m_frame);
  if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  return BeginFrame();
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ResolveStatus(VulkanGuiTextureResolveStatus status) const noexcept
{
  switch (status)
  {
    case VulkanGuiTextureResolveStatus::PENDING:
      return VulkanGuiConsumerStatus::PENDING;
    case VulkanGuiTextureResolveStatus::INVALID_SOURCE:
      return VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE;
    case VulkanGuiTextureResolveStatus::UNSUPPORTED:
      return VulkanGuiConsumerStatus::UNSUPPORTED;
    case VulkanGuiTextureResolveStatus::CONTAINED:
      return VulkanGuiConsumerStatus::CONTAINED;
    case VulkanGuiTextureResolveStatus::READY:
      return VulkanGuiConsumerStatus::RECORDED;
    case VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE:
      return VulkanGuiConsumerStatus::FAILED;
  }
  return VulkanGuiConsumerStatus::FAILED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::ConsumeDrawItem(const GUITextureDrawItem& item) noexcept
{
  auto finish = [this](VulkanGuiConsumerStatus status) {
    if (status != VulkanGuiConsumerStatus::RECORDED)
      m_materializationComplete = false;
    return status;
  };
  if (m_frame.State() != VulkanGuiFrameExecutorState::RECORDING)
    return finish(VulkanGuiConsumerStatus::FAILED);
  // An item with no geometry is explicitly a legitimate no-op. A non-empty
  // item without a source texture is not materialized and must invalidate this
  // frame even though no draw command can be recorded for it.
  if (item.quads.empty())
    return finish(VulkanGuiConsumerStatus::RECORDED);
  if (item.diffuse)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED);
  if (!item.texture)
    return finish(VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE);
  if (item.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER)
    return finish(VulkanGuiConsumerStatus::UNSUPPORTED);

  for (const auto& quad : item.quads)
  {
    for (const auto& vertex : quad.vertices)
    {
      if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z) ||
        !std::isfinite(vertex.u) || !std::isfinite(vertex.v))
        return finish(VulkanGuiConsumerStatus::FAILED);
    }
  }

  const auto resolved = m_association.Resolve(*item.texture);
  if (resolved.status != VulkanGuiTextureResolveStatus::READY)
  {
    const auto status = ResolveStatus(resolved.status);
    return finish(status);
  }
  if (!resolved.lease.IsValid())
    return finish(VulkanGuiConsumerStatus::FAILED);

  VulkanGuiDrawRequest request;
  request.color = item.color;
  request.depth = item.depth;
  request.hasClip = item.hasClip;
  request.clip = item.clip;
  request.blendPolicy = item.blendPolicy;
  for (const auto& quad : item.quads)
  {
    for (size_t i = 0; i < request.vertices.size(); ++i)
    {
      request.vertices[i] = {quad.vertices[i].x, quad.vertices[i].y, quad.vertices[i].u,
                             quad.vertices[i].v};
    }
    auto lease = resolved.lease.Clone();
    if (m_frame.RecordDraw(request, std::move(lease)) != VulkanGuiFrameStatus::SUCCESS)
      return finish(VulkanGuiConsumerStatus::FAILED);
  }
  return finish(VulkanGuiConsumerStatus::RECORDED);
}

VulkanGuiFrameStatus VulkanGuiConsumer::EndFrame() noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  const auto status = m_frame.EndFrame(m_transaction);
  if (status == VulkanGuiFrameStatus::SUCCESS || status == VulkanGuiFrameStatus::NO_WORK)
    m_frameEnded = true;
  return status;
}

VulkanGuiFrameStatus VulkanGuiConsumer::EndFrame(VulkanGuiTargetPool& pool) noexcept
{
  const auto status = EndFrame();
  if (status == VulkanGuiFrameStatus::NO_WORK)
  {
    const auto poolStatus = pool.CancelGuiFrame(m_frame, !m_materializationComplete);
    return poolStatus == VulkanGuiTargetPoolStatus::ACQUIRED
               ? status
               : VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (status != VulkanGuiFrameStatus::SUCCESS)
    return status;
  if (pool.MarkGuiPending(m_transaction) != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::INVALID_STATE;
  return status;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame() noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (!m_frame.CancelFrame())
    return VulkanGuiFrameStatus::INVALID_STATE;
  m_transaction = {};
  m_frameEnded = true;
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiConsumer::CancelFrame(VulkanGuiTargetPool& pool) noexcept
{
  if (m_frameEnded)
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (!m_frame.CancelFrame())
    return VulkanGuiFrameStatus::INVALID_STATE;
  const auto status = pool.CancelGuiFrame(m_frame);
  if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiFrameStatus::INVALID_STATE;
  m_transaction = {};
  m_frameEnded = true;
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll() noexcept
{
  const auto resolverStatus = m_association.Poll();
  if (m_frame.State() == VulkanGuiFrameExecutorState::FRAME_PENDING)
  {
    const auto status = m_frame.Poll(m_transaction);
    if (status == VulkanGuiOffscreenPollStatus::PENDING)
      return VulkanGuiConsumerStatus::PENDING;
    if (status == VulkanGuiOffscreenPollStatus::COMPLETE)
      return m_materializationComplete ? VulkanGuiConsumerStatus::RECORDED
                                       : VulkanGuiConsumerStatus::INCOMPLETE;
    return status == VulkanGuiOffscreenPollStatus::CONTAINED
               ? VulkanGuiConsumerStatus::CONTAINED
               : VulkanGuiConsumerStatus::FAILED;
  }
  if (m_frameEnded && !m_materializationComplete)
    return VulkanGuiConsumerStatus::INCOMPLETE;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::PENDING)
    return VulkanGuiConsumerStatus::PENDING;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::CONTAINED)
    return VulkanGuiConsumerStatus::CONTAINED;
  if (resolverStatus == VulkanGuiTextureResolverPollStatus::FAILED)
    return VulkanGuiConsumerStatus::FAILED;
  return VulkanGuiConsumerStatus::RECORDED;
}

VulkanGuiConsumerStatus VulkanGuiConsumer::Poll(
    VulkanGuiTargetPool& pool, std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept
{
  const auto status = Poll();
  if (m_frame.State() != VulkanGuiFrameExecutorState::COMPLETED)
    return status;
  const auto poolStatus = pool.CompleteGuiFrame(m_frame, m_transaction,
                                                 m_materializationComplete, lease);
  if (poolStatus == VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE)
    return VulkanGuiConsumerStatus::INCOMPLETE;
  if (poolStatus != VulkanGuiTargetPoolStatus::ACQUIRED)
    return VulkanGuiConsumerStatus::CONTAINED;
  return status;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiConsumer::TakeCompletedTarget() noexcept
{
  if (!m_materializationComplete)
  {
    // Consume and retire the completed GPU target without exposing it as
    // authoritative GUI content.
    static_cast<void>(m_frame.TakeCompletedTarget());
    return std::nullopt;
  }
  return m_frame.TakeCompletedTarget();
}
} // namespace KODI::RENDERING::VULKAN

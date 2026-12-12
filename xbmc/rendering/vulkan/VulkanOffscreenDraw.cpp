#include "VulkanOffscreenDraw.h"

namespace KODI::RENDERING::VULKAN
{
VulkanOffscreenDraw::VulkanOffscreenDraw(
    std::unique_ptr<VulkanOffscreenTarget> target,
    std::unique_ptr<VulkanGraphicsPipeline> pipeline,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VulkanOffscreenDrawNativeApi api)
  : m_target(std::move(target)),
    m_pipeline(std::move(pipeline)),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_executionContext(executionContext),
    m_api(api)
{
  if (m_target && m_pipeline && m_commandPool && m_completion &&
      m_executionContext.IsValid() && m_target->ExecutionContext() == m_executionContext &&
      m_pipeline->ExecutionContext() == m_executionContext &&
      m_completion->ExecutionContext() == m_executionContext)
    m_state = VulkanOffscreenDrawState::READY;
}

VulkanOffscreenDraw::~VulkanOffscreenDraw()
{
  if (m_state != VulkanOffscreenDrawState::READY)
    Contain();
}

VulkanOffscreenDrawStatus VulkanOffscreenDraw::Draw(
    VulkanOffscreenDrawTransaction& transaction) noexcept
{
  transaction = {};
  if (!m_target || !m_pipeline || !m_commandPool || !m_completion)
    return VulkanOffscreenDrawStatus::INVALID_DRAWER;
  if (m_state != VulkanOffscreenDrawState::READY ||
      m_target->State() != VulkanOffscreenTargetState::READY)
    return VulkanOffscreenDrawStatus::TARGET_NOT_READY;
  if (m_target->ExecutionContext() != m_executionContext ||
      m_pipeline->ExecutionContext() != m_executionContext ||
      m_completion->ExecutionContext() != m_executionContext)
    return VulkanOffscreenDrawStatus::INVALID_EXECUTION_DOMAIN;
  if (m_target->Image() == nullptr ||
      m_target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
    return VulkanOffscreenDrawStatus::TARGET_NOT_READY;
  if (m_pipeline->ColorFormat() != m_target->Image()->Format())
    return VulkanOffscreenDrawStatus::FORMAT_MISMATCH;
  if (!m_api.beginRendering || !m_api.endRendering || !m_api.bindPipeline ||
      !m_api.setViewport || !m_api.setScissor || !m_api.draw)
    return VulkanOffscreenDrawStatus::INVALID_DRAWER;

  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_executionContext, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::OFFSCREEN_DRAW) !=
      VulkanCommandBeginStatus::SUCCESS)
    return VulkanOffscreenDrawStatus::COMMAND_BEGIN_FAILED;

  const auto extent = m_target->Image()->Extent();
  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = m_target->Image()->View();
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.clearValue.color = {{0.02F, 0.02F, 0.02F, 1.0F}};
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_api.beginRendering(recording.commandBuffer, &rendering);
  m_api.bindPipeline(recording.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     m_pipeline->Pipeline());
  VkViewport viewport{0.0F, static_cast<float>(extent.height), static_cast<float>(extent.width),
                      -static_cast<float>(extent.height), 0.0F, 1.0F};
  m_api.setViewport(recording.commandBuffer, 0, 1, &viewport);
  VkRect2D scissor{{0, 0}, extent};
  m_api.setScissor(recording.commandBuffer, 0, 1, &scissor);
  m_api.draw(recording.commandBuffer, 3, 1, 0, 0);
  m_api.endRendering(recording.commandBuffer);
  if (m_commandPool->End(recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
    return VulkanOffscreenDrawStatus::COMMAND_END_FAILED;
  if (m_commandPool->Submit(recording, m_executionContext, *m_completion) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain();
    return VulkanOffscreenDrawStatus::SUBMISSION_FAILED;
  }
  ++m_sequence;
  m_pending = {m_target->ImageGeneration(), m_executionContext, m_sequence, recording};
  transaction = m_pending;
  m_state = VulkanOffscreenDrawState::DRAW_PENDING;
  return VulkanOffscreenDrawStatus::SUCCESS;
}

VulkanOffscreenDrawPollStatus VulkanOffscreenDraw::Poll(
    const VulkanOffscreenDrawTransaction& transaction) noexcept
{
  if (m_state != VulkanOffscreenDrawState::DRAW_PENDING ||
      transaction.targetGeneration != m_pending.targetGeneration ||
      transaction.executionContext != m_pending.executionContext ||
      transaction.sequence != m_pending.sequence ||
      transaction.recording.slot != m_pending.recording.slot ||
      transaction.recording.commandBuffer != m_pending.recording.commandBuffer)
    return VulkanOffscreenDrawPollStatus::INVALID_TRANSACTION;
  const auto status = m_commandPool->Poll(m_pending.recording, m_executionContext);
  if (status == VulkanCommandPollStatus::PENDING)
    return VulkanOffscreenDrawPollStatus::PENDING;
  if (status == VulkanCommandPollStatus::COMPLETE)
  {
    m_pending = {};
    m_state = VulkanOffscreenDrawState::READY;
    return VulkanOffscreenDrawPollStatus::COMPLETE;
  }
  Contain();
  return VulkanOffscreenDrawPollStatus::CONTAINED;
}

std::optional<VulkanCompletedDrawTarget> VulkanOffscreenDraw::TakeCompletedTarget() noexcept
{
  if (m_state != VulkanOffscreenDrawState::READY || !m_target || !m_target->Image() ||
      m_target->State() != VulkanOffscreenTargetState::READY ||
      m_target->ExecutionContext() != m_executionContext ||
      m_target->ImageGeneration() == 0 ||
      m_target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
    return std::nullopt;

  const auto targetGeneration = m_target->ImageGeneration();
  VulkanCompletedDrawTarget result{std::move(m_target), m_executionContext, targetGeneration,
                                   m_sequence};
  m_pending = {};
  m_state = VulkanOffscreenDrawState::TARGET_UNAVAILABLE;
  return result;
}

bool VulkanOffscreenDraw::InstallTarget(std::unique_ptr<VulkanOffscreenTarget>& target) noexcept
{
  if (m_state != VulkanOffscreenDrawState::TARGET_UNAVAILABLE || !m_pipeline || !target ||
      target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
      target->ExecutionContext() != m_executionContext || target->ImageGeneration() == 0 ||
      target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      target->Image()->Format() != m_pipeline->ColorFormat())
    return false;
  m_target = std::move(target);
  m_state = VulkanOffscreenDrawState::READY;
  return true;
}

void VulkanOffscreenDraw::Contain() noexcept
{
  if (m_target)
  {
    if (m_target->Image())
      m_target->Image()->AbandonForDeviceTeardown();
  }
  if (m_pipeline)
    m_pipeline->AbandonForDeviceTeardown();
  m_state = VulkanOffscreenDrawState::CONTAINED;
}
} // namespace KODI::RENDERING::VULKAN

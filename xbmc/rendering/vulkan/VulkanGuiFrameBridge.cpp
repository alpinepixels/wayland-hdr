#include "VulkanGuiFrameBridge.h"

namespace KODI::RENDERING::VULKAN
{

VulkanGuiFrameStatus VulkanGuiFrameBridge::BeginFrame() noexcept
{
  if (!m_consumer)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  return m_pool ? m_consumer->BeginFrame(*m_pool) : m_consumer->BeginFrame();
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::ConsumeDrawItem(
    const GUITextureDrawItem& item) noexcept
{
  return m_consumer ? m_consumer->ConsumeDrawItem(item) : VulkanGuiConsumerStatus::FAILED;
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::EndFrame() noexcept
{
  if (!m_consumer)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  return m_pool ? m_consumer->EndFrame(*m_pool) : m_consumer->EndFrame();
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::Poll() noexcept
{
  if (!m_consumer)
    return VulkanGuiConsumerStatus::FAILED;
  return m_pool ? m_consumer->Poll(*m_pool, m_completedLease) : m_consumer->Poll();
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiFrameBridge::TakeCompletedLease() noexcept
{
  if (!m_completedLease)
    return std::nullopt;
  auto result = std::move(m_completedLease);
  m_completedLease.reset();
  return result;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiFrameBridge::TakeCompletedTarget() noexcept
{
  return m_consumer ? m_consumer->TakeCompletedTarget() : std::nullopt;
}

VulkanGuiFrameExecutorState VulkanGuiFrameBridge::State() const noexcept
{
  return m_consumer ? m_consumer->State() : VulkanGuiFrameExecutorState::CONTAINED;
}

} // namespace KODI::RENDERING::VULKAN

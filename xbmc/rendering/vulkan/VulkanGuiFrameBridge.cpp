#include "VulkanGuiFrameBridge.h"

namespace KODI::RENDERING::VULKAN
{

VulkanGuiFrameStatus VulkanGuiFrameBridge::BeginFrame() noexcept
{
  return m_consumer ? m_consumer->BeginFrame() : VulkanGuiFrameStatus::INVALID_EXECUTOR;
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::ConsumeDrawItem(
    const GUITextureDrawItem& item) noexcept
{
  return m_consumer ? m_consumer->ConsumeDrawItem(item) : VulkanGuiConsumerStatus::FAILED;
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::EndFrame() noexcept
{
  return m_consumer ? m_consumer->EndFrame() : VulkanGuiFrameStatus::INVALID_EXECUTOR;
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::Poll() noexcept
{
  return m_consumer ? m_consumer->Poll() : VulkanGuiConsumerStatus::FAILED;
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

#include "VulkanGuiFrameBridge.h"


namespace KODI::RENDERING::VULKAN
{
VulkanGuiFrameStatus VulkanGuiFrameBridge::BeginFrame() noexcept
{
  if (!m_consumer)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  return m_pool ? m_consumer->BeginFrame(*m_pool) : m_consumer->BeginFrame();
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::MaterializeInitialContent() noexcept
{
  if (!m_consumer || !m_pool)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  if (HasDefinedContent())
    return VulkanGuiFrameStatus::NO_WORK;
  const auto state = m_consumer->State();
  if (state != VulkanGuiFrameExecutorState::READY &&
      state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
    return VulkanGuiFrameStatus::TARGET_NOT_READY;

  const auto begin = m_consumer->BeginInitialMaterializationFrame(*m_pool);
  if (begin != VulkanGuiFrameStatus::SUCCESS)
    return begin;
  return m_consumer->EndFrame(*m_pool);
}

void VulkanGuiFrameBridge::SetAbortEmptyFrame(bool enabled) noexcept
{
  if (m_consumer)
    m_consumer->SetAbortEmptyFrame(enabled);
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

VulkanGuiFrameStatus VulkanGuiFrameBridge::CancelFrame() noexcept
{
  if (!m_consumer)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  return m_pool ? m_consumer->CancelFrame(*m_pool) : m_consumer->CancelFrame();
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::Poll() noexcept
{
  if (!m_consumer)
    return VulkanGuiConsumerStatus::FAILED;
  if (!m_pool)
    return m_consumer->Poll();

  const auto status = m_consumer->Poll(*m_pool, m_completedLease);
  // A completed GUI lease can be in consumer-pending state independently of
  // the executor's next frame. Poll the pool on every progress step so a
  // full pool does not prevent the application from making progress.
  static_cast<void>(m_pool->Poll());
  return status;
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiFrameBridge::TakeCompletedLease() noexcept
{
  if (!m_completedLease)
    return std::nullopt;
  auto result = std::move(m_completedLease);
  m_completedLease.reset();
  return result;
}

VulkanGuiTargetPoolStatus VulkanGuiFrameBridge::ReleaseUnpresentedContentLease(
    VulkanGuiTargetSlotIdentity& releasedIdentity) noexcept
{
  releasedIdentity = {};
  if (!m_pool)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  if (m_completedLease && m_completedLease->IsValid())
  {
    releasedIdentity = m_completedLease->Identity();
    const auto status = m_pool->ReleaseUnconsumed(*m_completedLease);
    if (status == VulkanGuiTargetPoolStatus::ACQUIRED)
      m_completedLease.reset();
    return status;
  }
  m_completedLease.reset();

  auto currentContent = m_pool->AcquireCurrentContentLease();
  if (!currentContent)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  releasedIdentity = currentContent->Identity();
  return m_pool->ReleaseUnconsumed(*currentContent);
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiFrameBridge::AcquireCurrentLease() noexcept
{
  if (m_completedLease)
    return TakeCompletedLease();
  return m_pool ? m_pool->AcquireCurrentContentLease() : std::nullopt;
}

bool VulkanGuiFrameBridge::ConsumeFullReconstructionRequest() noexcept
{
  return m_pool && m_pool->ConsumeFullReconstructionRequest();
}

bool VulkanGuiFrameBridge::HasCurrentContent() const noexcept
{
  return (m_completedLease && m_completedLease->IsValid()) ||
         (m_pool && m_pool->HasCurrentContent());
}

bool VulkanGuiFrameBridge::HasDefinedContent() const noexcept
{
  return (m_completedLease && m_completedLease->IsValid()) ||
         (m_pool && m_pool->HasDefinedContent());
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

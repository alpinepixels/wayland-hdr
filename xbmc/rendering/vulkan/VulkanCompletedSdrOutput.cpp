#include "VulkanCompletedSdrOutput.h"

#include "VulkanImageLayout.h"
#include "utils/FlightRecorder.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanCompletedSdrOutputReadLease::VulkanCompletedSdrOutputReadLease(
    VulkanCompletedSdrOutputPublication* owner,
    VulkanOutputTargetHandle handle,
    VulkanOutputTargetView view) noexcept
  : m_owner(owner), m_handle(handle), m_view(view), m_active(true)
{
}

VulkanCompletedSdrOutputReadLease::~VulkanCompletedSdrOutputReadLease()
{
  Release();
}

VulkanCompletedSdrOutputReadLease::VulkanCompletedSdrOutputReadLease(
    VulkanCompletedSdrOutputReadLease&& other) noexcept
  : m_owner(std::exchange(other.m_owner, nullptr)),
    m_handle(other.m_handle),
    m_view(other.m_view),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanCompletedSdrOutputReadLease& VulkanCompletedSdrOutputReadLease::operator=(
    VulkanCompletedSdrOutputReadLease&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_owner = std::exchange(other.m_owner, nullptr);
    m_handle = other.m_handle;
    m_view = other.m_view;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

void VulkanCompletedSdrOutputReadLease::Release() noexcept
{
  if (m_owner && m_active)
    m_owner->ReleaseRead(*this);
}

bool VulkanCompletedSdrOutputPublication::Publish(VulkanCompletedSdrOutput output) noexcept
{
  return TryPublish(output) == PublishResult::PUBLISHED;
}

VulkanCompletedSdrOutputPublication::PublishResult
VulkanCompletedSdrOutputPublication::TryPublish(VulkanCompletedSdrOutput& output) noexcept
{
  const bool outputValid = output.IsValid();
  if (!outputValid || m_current || m_readers != 0)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::REJECT,
          !outputValid ? 1 : m_current ? 2 : 3, 312,
          {KODI::UTILS::CurrentFlightApplicationIteration(), outputValid,
           static_cast<uint64_t>(m_current.has_value()), m_readers,
           output.view.handle.poolGeneration, output.view.handle.slot,
           output.view.handle.slotGeneration, output.view.handle.targetGeneration,
           output.view.handle.imageGeneration, output.outputTransformGeneration,
           output.realizationGeneration, output.completion.timelineValue});
    return outputValid ? PublishResult::OCCUPIED : PublishResult::INVALID_OUTPUT;
  }
  m_current.emplace(std::move(output));
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto& current = *m_current;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE, 1, 312,
        {KODI::UTILS::CurrentFlightApplicationIteration(), 1, 0, m_readers,
         current.view.handle.poolGeneration, current.view.handle.slot,
         current.view.handle.slotGeneration, current.view.handle.targetGeneration,
         current.view.handle.imageGeneration, current.outputTransformGeneration,
         current.realizationGeneration, current.completion.timelineValue});
  }
  return PublishResult::PUBLISHED;
}

bool VulkanCompletedSdrOutputPublication::TransferCurrentTo(
    VulkanCompletedSdrOutputPublication& destination) noexcept
{
  if (&destination == this || !m_current || m_readers != 0 || destination.m_current ||
      destination.m_readers != 0 || !m_current->IsValid())
    return false;
  destination.m_current.emplace(std::move(*m_current));
  m_current.reset();
  return true;
}

bool VulkanCompletedSdrOutputPublication::AcquireRead(
    VulkanCompletedSdrOutputReadLease& lease) noexcept
{
  lease = {};
  if (!m_current || !m_current->IsValid())
    return false;
  ++m_readers;
  lease = VulkanCompletedSdrOutputReadLease{this, m_current->view.handle, m_current->view};
  return true;
}

bool VulkanCompletedSdrOutputPublication::RecordReadLayoutBarrier(
    const VulkanCompletedSdrOutputReadLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  if (!lease.IsValid() || lease.m_owner != this || !m_current ||
      lease.Handle() != m_current->lease.Handle() || commandBuffer == VK_NULL_HANDLE)
    return false;
  return m_current->lease.View().layout == oldLayout &&
         m_current->lease.RecordLayoutBarrier(commandBuffer, oldLayout, newLayout);
}

bool VulkanCompletedSdrOutputPublication::CommitReadLayout(
    const VulkanCompletedSdrOutputReadLease& lease,
    VkImageLayout expectedOld,
    VkImageLayout newLayout) noexcept
{
  if (!lease.IsValid() || lease.m_owner != this || !m_current ||
      lease.Handle() != m_current->lease.Handle())
    return false;
  if (!m_current->lease.CommitLayout(expectedOld, newLayout))
    return false;
  m_current->view.layout = newLayout;
  return true;
}

bool VulkanCompletedSdrOutputPublication::Retire() noexcept
{
  if (!m_current || m_readers != 0)
    return false;
  return m_current->lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED
             ? (m_current.reset(), true)
             : false;
}

void VulkanCompletedSdrOutputPublication::ReleaseRead(
    VulkanCompletedSdrOutputReadLease& lease) noexcept
{
  if (lease.m_owner != this || !lease.m_active)
    return;
  if (m_readers != 0)
    --m_readers;
  lease.m_active = false;
  lease.m_owner = nullptr;
}
} // namespace KODI::RENDERING::VULKAN

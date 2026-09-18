#include "VulkanCompletedSdrOutput.h"

#include "VulkanImageLayout.h"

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
  if (!output.IsValid() || m_current || m_readers != 0)
    return false;
  m_current.emplace(std::move(output));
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

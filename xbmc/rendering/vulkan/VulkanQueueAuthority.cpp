#include "VulkanQueueAuthority.h"

#include <cassert>
#include <exception>

namespace KODI::RENDERING::VULKAN
{

VulkanQueueAuthority::VulkanQueueAuthority(GraphicsExecutionContextIdentity identity,
                                           std::vector<QueueBinding> bindings)
  : m_identity(identity)
{
  for (const auto& binding : bindings)
  {
    if (binding.queue != VK_NULL_HANDLE && !Contains(binding.coordinate))
      m_records.push_back(std::make_unique<QueueRecord>(binding.coordinate, binding.queue));
  }
}

VulkanQueueAuthority::QueueRecord* VulkanQueueAuthority::Find(
    VulkanQueueCoordinate coordinate) noexcept
{
  for (auto& record : m_records)
  {
    if (record->coordinate == coordinate)
      return record.get();
  }
  return nullptr;
}

const VulkanQueueAuthority::QueueRecord* VulkanQueueAuthority::Find(
    VulkanQueueCoordinate coordinate) const noexcept
{
  for (const auto& record : m_records)
  {
    if (record->coordinate == coordinate)
      return record.get();
  }
  return nullptr;
}

bool VulkanQueueAuthority::Contains(VulkanQueueCoordinate coordinate) const noexcept
{
  return Find(coordinate) != nullptr;
}

std::optional<VkQueue> VulkanQueueAuthority::Queue(VulkanQueueCoordinate coordinate) const noexcept
{
  {
    std::lock_guard admissionLock(m_admissionMutex);
    if (m_closedForTerminalTeardown)
      return std::nullopt;
  }
  const auto* record = Find(coordinate);
  return record ? std::optional<VkQueue>{record->queue} : std::nullopt;
}

std::optional<VulkanQueueLock> VulkanQueueAuthority::Acquire(
    VulkanQueueCoordinate coordinate) noexcept
{
  auto* record = Find(coordinate);
  if (!record)
    return std::nullopt;
  {
    std::lock_guard admissionLock(m_admissionMutex);
    if (m_closedForTerminalTeardown)
      return std::nullopt;
  }

  VulkanQueueLock lock{record->mutex};
  {
    std::lock_guard admissionLock(m_admissionMutex);
    if (m_closedForTerminalTeardown)
      return std::nullopt;
  }
  return lock;
}

bool VulkanQueueAuthority::IsClosedForTerminalTeardown() const noexcept
{
  std::lock_guard admissionLock(m_admissionMutex);
  return m_closedForTerminalTeardown;
}

std::optional<std::vector<VulkanQueueLock>> VulkanQueueAuthority::CloseAndAcquireAll() noexcept
{
  {
    std::lock_guard admissionLock(m_admissionMutex);
    m_closedForTerminalTeardown = true;
  }

  try
  {
    std::vector<VulkanQueueLock> locks;
    locks.reserve(m_records.size());
    for (const auto& record : m_records)
      locks.emplace_back(VulkanQueueLock{record->mutex});
    return locks;
  }
  catch (...)
  {
    // Admission remains closed. The device owner may retry after this
    // allocation failure; no new queue operation can enter in the meantime.
    return std::nullopt;
  }
}

void VulkanQueueAuthority::LockCallback(void* context, uint32_t family, uint32_t index) noexcept
{
  auto* authority = static_cast<VulkanQueueAuthority*>(context);
  assert(authority);
  auto lock = authority->Acquire({family, index});
  assert(lock && "libplacebo requested an unregistered Vulkan queue");
  if (!lock)
    std::terminate();
  lock->m_lock.release();
}

void VulkanQueueAuthority::UnlockCallback(void* context, uint32_t family, uint32_t index) noexcept
{
  auto* authority = static_cast<VulkanQueueAuthority*>(context);
  assert(authority);
  auto* record = authority ? authority->Find({family, index}) : nullptr;
  assert(record && "libplacebo unlocked an unregistered Vulkan queue");
  if (record)
    record->mutex.unlock();
}

} // namespace KODI::RENDERING::VULKAN

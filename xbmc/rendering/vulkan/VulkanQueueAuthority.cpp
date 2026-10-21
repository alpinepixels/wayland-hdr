#include "VulkanQueueAuthority.h"
#include "utils/FlightRecorder.h"

#include <cassert>
#include <exception>

namespace KODI::RENDERING::VULKAN
{

VulkanQueueAuthority::VulkanQueueAuthority(GraphicsExecutionContextIdentity identity,
                                           std::vector<QueueBinding> bindings,
                                           float timestampPeriod)
  : m_identity(identity), m_timestampPeriod(timestampPeriod)
{
  for (const auto& binding : bindings)
  {
    if (binding.queue != VK_NULL_HANDLE && !Contains(binding.coordinate))
      m_records.push_back(std::make_unique<QueueRecord>(binding.coordinate, binding.queue,
                                                        binding.timestampValidBits));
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

  const bool traceQueueWait = KODI::UTILS::FlightRecorderIsEnabled();
  const auto queueFacts = [this, coordinate]()
  {
    return std::array<uint64_t, 12>{m_identity.contextGeneration, coordinate.family,
                                    coordinate.index};
  };
  if (traceQueueWait)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::VULKAN_QUEUE_MUTEX_WAIT_BEGIN),
        queueFacts());
  VulkanQueueLock lock{record->mutex};
  if (traceQueueWait)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::VULKAN_QUEUE_MUTEX_WAIT_END),
        queueFacts());
  {
    std::lock_guard admissionLock(m_admissionMutex);
    if (m_closedForTerminalTeardown)
      return std::nullopt;
  }
  return lock;
}

uint64_t VulkanQueueAuthority::NextSubmissionSequence(
    VulkanQueueCoordinate coordinate) noexcept
{
  auto* record = Find(coordinate);
  if (!record)
    return 0;
  return record->submissionSequence.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint32_t VulkanQueueAuthority::TimestampValidBits(
    VulkanQueueCoordinate coordinate) const noexcept
{
  const auto* record = Find(coordinate);
  return record ? record->timestampValidBits : 0;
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
  const bool traceQueue = KODI::UTILS::FlightRecorderIsEnabled();
  const auto queueFacts = [authority, family, index]()
  { return std::array<uint64_t, 12>{authority->m_identity.contextGeneration, family, index}; };
  if (traceQueue)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::VULKAN_QUEUE_LOCK_ATTEMPT),
        queueFacts());
  auto lock = authority->Acquire({family, index});
  assert(lock && "libplacebo requested an unregistered Vulkan queue");
  if (!lock)
    std::terminate();
  if (traceQueue)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::VULKAN_QUEUE_LOCK_ACQUIRED),
        queueFacts());
  lock->m_lock.release();
}

void VulkanQueueAuthority::UnlockCallback(void* context, uint32_t family, uint32_t index) noexcept
{
  auto* authority = static_cast<VulkanQueueAuthority*>(context);
  assert(authority);
  auto* record = authority ? authority->Find({family, index}) : nullptr;
  assert(record && "libplacebo unlocked an unregistered Vulkan queue");
  if (record)
  {
    record->mutex.unlock();
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::VULKAN_QUEUE_LOCK_RELEASED),
          {authority->m_identity.contextGeneration, family, index});
  }
}

} // namespace KODI::RENDERING::VULKAN

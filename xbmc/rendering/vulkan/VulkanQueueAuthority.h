#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{

struct VulkanQueueCoordinate
{
  uint32_t family{};
  uint32_t index{};

  bool operator==(const VulkanQueueCoordinate&) const = default;
};

class VulkanQueueAuthority;

class VulkanQueueLock
{
public:
  VulkanQueueLock() = default;
  VulkanQueueLock(const VulkanQueueLock&) = delete;
  VulkanQueueLock& operator=(const VulkanQueueLock&) = delete;
  VulkanQueueLock(VulkanQueueLock&&) noexcept = default;
  VulkanQueueLock& operator=(VulkanQueueLock&&) noexcept = default;
  ~VulkanQueueLock() = default;

  [[nodiscard]] bool IsHeld() const noexcept { return m_lock.owns_lock(); }

private:
  friend class VulkanQueueAuthority;
  explicit VulkanQueueLock(std::mutex& mutex) : m_lock(mutex) {}
  std::unique_lock<std::mutex> m_lock;
};

class VulkanQueueAuthority
{
public:
  struct QueueBinding
  {
    VulkanQueueCoordinate coordinate;
    VkQueue queue{};
  };

  VulkanQueueAuthority(GraphicsExecutionContextIdentity identity,
                       std::vector<QueueBinding> bindings);
  ~VulkanQueueAuthority() = default;
  VulkanQueueAuthority(const VulkanQueueAuthority&) = delete;
  VulkanQueueAuthority& operator=(const VulkanQueueAuthority&) = delete;

  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool Contains(VulkanQueueCoordinate coordinate) const noexcept;
  [[nodiscard]] std::optional<VkQueue> Queue(VulkanQueueCoordinate coordinate) const noexcept;
  [[nodiscard]] std::optional<VulkanQueueLock> Acquire(VulkanQueueCoordinate coordinate) noexcept;
  [[nodiscard]] std::size_t RecordCount() const noexcept { return m_records.size(); }
  [[nodiscard]] bool IsClosedForTerminalTeardown() const noexcept;

  // These are the exact callback signatures required by pl_vulkan_import_params
  // in libplacebo 7.371. The context is this heap-owned, move-stable object.
  static void LockCallback(void* context, uint32_t family, uint32_t index) noexcept;
  static void UnlockCallback(void* context, uint32_t family, uint32_t index) noexcept;

  [[nodiscard]] void* CallbackContext() noexcept { return this; }
  [[nodiscard]] void* CallbackContext() const noexcept
  {
    return const_cast<VulkanQueueAuthority*>(this);
  }

private:
  friend class VulkanDevice;

  [[nodiscard]] std::optional<std::vector<VulkanQueueLock>> CloseAndAcquireAll() noexcept;

  struct QueueRecord
  {
    QueueRecord(VulkanQueueCoordinate coordinateIn, VkQueue queueIn)
      : coordinate(coordinateIn), queue(queueIn)
    {
    }
    QueueRecord(const QueueRecord&) = delete;
    QueueRecord& operator=(const QueueRecord&) = delete;
    VulkanQueueCoordinate coordinate;
    VkQueue queue{};
    std::mutex mutex;
  };

  [[nodiscard]] QueueRecord* Find(VulkanQueueCoordinate coordinate) noexcept;
  [[nodiscard]] const QueueRecord* Find(VulkanQueueCoordinate coordinate) const noexcept;

  GraphicsExecutionContextIdentity m_identity;
  std::vector<std::unique_ptr<QueueRecord>> m_records;
  mutable std::mutex m_admissionMutex;
  bool m_closedForTerminalTeardown{};
};

struct VulkanLibplaceboQueueCallbacks
{
  void (*lock_queue)(void*, uint32_t, uint32_t){};
  void (*unlock_queue)(void*, uint32_t, uint32_t){};
  void* queue_context{};
};

[[nodiscard]] inline VulkanLibplaceboQueueCallbacks MakeLibplaceboQueueCallbacks(
    VulkanQueueAuthority& authority) noexcept
{
  return {VulkanQueueAuthority::LockCallback, VulkanQueueAuthority::UnlockCallback,
          authority.CallbackContext()};
}

[[nodiscard]] inline VulkanLibplaceboQueueCallbacks MakeLibplaceboQueueCallbacks(
    const VulkanQueueAuthority& authority) noexcept
{
  return {VulkanQueueAuthority::LockCallback, VulkanQueueAuthority::UnlockCallback,
          authority.CallbackContext()};
}

} // namespace KODI::RENDERING::VULKAN

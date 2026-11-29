#pragma once

#include "VulkanGuiGeometryBuffer.h"
#include "VulkanCompletionAuthority.h"
#include "VulkanDeferredRetirement.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiGeometryArenaStatus
{
  SUCCESS,
  INVALID_REQUEST,
  BUFFER_CREATION_FAILED,
  INVALID_MEMORY_REQUIREMENTS,
  NO_COMPATIBLE_MEMORY_TYPE,
  MEMORY_ALLOCATION_FAILED,
  MEMORY_BIND_FAILED,
  MAP_FAILED,
  FLUSH_FAILED,
  CAPACITY_EXHAUSTED,
  INVALID_STATE,
};

struct VulkanGuiGeometryAllocation
{
  VkBuffer buffer{};
  VkDeviceSize vertexOffset{};
  VkDeviceSize indexOffset{};
  uint64_t arenaGeneration{};
  uint32_t indexCount{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return buffer != VK_NULL_HANDLE && arenaGeneration != 0 && indexCount != 0;
  }
};

class VulkanGuiGeometryArena final : public VulkanDeferredRetirementItem
{
public:
  ~VulkanGuiGeometryArena() override;
  VulkanGuiGeometryArena(const VulkanGuiGeometryArena&) = delete;
  VulkanGuiGeometryArena& operator=(const VulkanGuiGeometryArena&) = delete;

  [[nodiscard]] static VulkanGuiGeometryArenaStatus Create(
      VkPhysicalDevice physicalDevice,
      VkDevice device,
      GraphicsExecutionContextIdentity identity,
      uint64_t generation,
      VkDeviceSize capacity,
      const VulkanGuiGeometryNativeApi& api,
      std::unique_ptr<VulkanGuiGeometryArena>& result) noexcept;

  [[nodiscard]] VulkanGuiGeometryArenaStatus Reserve(
      const VulkanGuiGeometryRequest& request,
      VulkanGuiGeometryAllocation& allocation) noexcept;
  void CommitSubmission(const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] bool Complete(const VulkanCompletionToken& token) noexcept;
  void CancelUnsubmitted() noexcept;
  [[nodiscard]] bool HasFrameAllocations() const noexcept { return m_used != 0; }
  [[nodiscard]] bool IsPending() const noexcept { return m_pending.IsValid(); }
  [[nodiscard]] VkBuffer Buffer() const noexcept { return m_buffer; }
  [[nodiscard]] VkDeviceSize Capacity() const noexcept { return m_capacity; }
  [[nodiscard]] VkDeviceSize Used() const noexcept { return m_used; }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  void AbandonForDeviceTeardown() noexcept override;

private:
  VulkanGuiGeometryArena(VkDevice device,
                         GraphicsExecutionContextIdentity identity,
                         uint64_t generation,
                         VkBuffer buffer,
                         VkDeviceMemory memory,
                         VkDeviceSize allocationSize,
                         VkDeviceSize capacity,
                         void* mapped,
                         bool coherent,
                         VkDeviceSize atomSize,
                         VulkanGuiGeometryNativeApi api) noexcept;
  void Reset() noexcept;

  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_identity;
  uint64_t m_generation{};
  VkBuffer m_buffer{};
  VkDeviceMemory m_memory{};
  VkDeviceSize m_allocationSize{};
  VkDeviceSize m_capacity{};
  VkDeviceSize m_used{};
  void* m_mapped{};
  bool m_coherent{};
  VkDeviceSize m_atomSize{1};
  VulkanCompletionToken m_pending;
  VulkanGuiGeometryNativeApi m_api;
};
} // namespace KODI::RENDERING::VULKAN

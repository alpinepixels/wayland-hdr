#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiVertex
{
  float x{};
  float y{};
  float u{};
  float v{};
  //! Diffuse (mask) texture coordinates. Read only by the diffuse pipelines;
  //! the primary pipelines bind the same stride and ignore these.
  float diffuseU{};
  float diffuseV{};
};

// Bound each batch well below the uint16 index limit and initial arena capacity.
inline constexpr std::size_t MAX_GUI_GLYPH_BATCH_QUADS = 256;

struct VulkanGuiGeometryRequest
{
  GraphicsExecutionContextIdentity executionContext;
  std::array<VulkanGuiVertex, 4> vertices{};
  std::array<uint16_t, 6> indices{0, 1, 2, 2, 3, 0};
  VkDeviceSize nonCoherentAtomSize{1};
  //! Synchronously borrowed contiguous vertices, four per quad, for arena draws only.
  std::span<const VulkanGuiVertex> batchVertices{};
};

enum class VulkanGuiGeometryStatus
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
};

struct VulkanGuiGeometryNativeApi
{
  PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties{vkGetPhysicalDeviceMemoryProperties};
  PFN_vkCreateBuffer createBuffer{vkCreateBuffer};
  PFN_vkDestroyBuffer destroyBuffer{vkDestroyBuffer};
  PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements{vkGetBufferMemoryRequirements};
  PFN_vkAllocateMemory allocateMemory{vkAllocateMemory};
  PFN_vkFreeMemory freeMemory{vkFreeMemory};
  PFN_vkBindBufferMemory bindBufferMemory{vkBindBufferMemory};
  PFN_vkMapMemory mapMemory{vkMapMemory};
  PFN_vkUnmapMemory unmapMemory{vkUnmapMemory};
  PFN_vkFlushMappedMemoryRanges flushMappedMemoryRanges{vkFlushMappedMemoryRanges};
  PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties{vkGetPhysicalDeviceProperties};
};

class VulkanGuiGeometryBuffer
{
public:
  ~VulkanGuiGeometryBuffer();
  VulkanGuiGeometryBuffer(const VulkanGuiGeometryBuffer&) = delete;
  VulkanGuiGeometryBuffer& operator=(const VulkanGuiGeometryBuffer&) = delete;
  VulkanGuiGeometryBuffer(VulkanGuiGeometryBuffer&&) noexcept;
  VulkanGuiGeometryBuffer& operator=(VulkanGuiGeometryBuffer&&) noexcept;

  [[nodiscard]] VkBuffer Buffer() const noexcept { return m_buffer; }
  [[nodiscard]] VkDeviceSize IndexOffset() const noexcept { return sizeof(VulkanGuiVertex) * 4; }
  [[nodiscard]] GraphicsExecutionContextIdentity ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] bool IsValid() const noexcept { return m_buffer != VK_NULL_HANDLE && m_memory != VK_NULL_HANDLE; }
  void AbandonForDeviceTeardown() noexcept;

private:
  friend VulkanGuiGeometryStatus CreateVulkanGuiGeometryBuffer(
      VkPhysicalDevice, VkDevice, const VulkanGuiGeometryRequest&, const VulkanGuiGeometryNativeApi&,
      std::unique_ptr<VulkanGuiGeometryBuffer>&) noexcept;
  VulkanGuiGeometryBuffer(VkDevice device, GraphicsExecutionContextIdentity identity,
                          VkBuffer buffer, VkDeviceMemory memory, VulkanGuiGeometryNativeApi api) noexcept
    : m_device(device), m_identity(identity), m_buffer(buffer), m_memory(memory), m_api(api) {}
  void Reset() noexcept;

  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_identity;
  VkBuffer m_buffer{};
  VkDeviceMemory m_memory{};
  VulkanGuiGeometryNativeApi m_api;
};

VulkanGuiGeometryStatus CreateVulkanGuiGeometryBuffer(
    VkPhysicalDevice physicalDevice, VkDevice device, const VulkanGuiGeometryRequest& request,
    const VulkanGuiGeometryNativeApi& api,
    std::unique_ptr<VulkanGuiGeometryBuffer>& result) noexcept;
} // namespace KODI::RENDERING::VULKAN

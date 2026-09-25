#include "VulkanGuiGeometryArena.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
VkDeviceSize AlignUp(VkDeviceSize value, VkDeviceSize alignment) noexcept
{
  if (alignment <= 1)
    return value;
  const VkDeviceSize remainder = value % alignment;
  if (remainder == 0)
    return value;
  const VkDeviceSize addition = alignment - remainder;
  return value > std::numeric_limits<VkDeviceSize>::max() - addition
             ? std::numeric_limits<VkDeviceSize>::max()
             : value + addition;
}

uint32_t SelectMemoryType(const VkPhysicalDeviceMemoryProperties& properties,
                          uint32_t bits,
                          VkMemoryPropertyFlags& flags) noexcept
{
  uint32_t fallback = VK_MAX_MEMORY_TYPES;
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((bits & (uint32_t{1} << i)) == 0 ||
        (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
      continue;
    if (fallback == VK_MAX_MEMORY_TYPES)
      fallback = i;
    if (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
    {
      flags = properties.memoryTypes[i].propertyFlags;
      return i;
    }
  }
  if (fallback != VK_MAX_MEMORY_TYPES)
    flags = properties.memoryTypes[fallback].propertyFlags;
  return fallback;
}
} // namespace

VulkanGuiGeometryArena::VulkanGuiGeometryArena(VkDevice device,
                                               GraphicsExecutionContextIdentity identity,
                                               uint64_t generation,
                                               VkBuffer buffer,
                                               VkDeviceMemory memory,
                                               VkDeviceSize allocationSize,
                                               VkDeviceSize capacity,
                                               void* mapped,
                                               bool coherent,
                                               VkDeviceSize atomSize,
                                               VulkanGuiGeometryNativeApi api) noexcept
  : m_device(device),
    m_identity(identity),
    m_generation(generation),
    m_buffer(buffer),
    m_memory(memory),
    m_allocationSize(allocationSize),
    m_capacity(capacity),
    m_mapped(mapped),
    m_coherent(coherent),
    m_atomSize(std::max<VkDeviceSize>(atomSize, 1)),
    m_api(api)
{
}

VulkanGuiGeometryArena::~VulkanGuiGeometryArena()
{
  Reset();
}

void VulkanGuiGeometryArena::Reset() noexcept
{
  if (m_mapped && m_device && m_memory && m_api.unmapMemory)
    m_api.unmapMemory(m_device, m_memory);
  if (m_device && m_buffer && m_api.destroyBuffer)
    m_api.destroyBuffer(m_device, m_buffer, nullptr);
  if (m_device && m_memory && m_api.freeMemory)
    m_api.freeMemory(m_device, m_memory, nullptr);
  m_device = VK_NULL_HANDLE;
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_mapped = nullptr;
  m_allocationSize = 0;
  m_capacity = 0;
  m_used = 0;
  m_pending = {};
}

void VulkanGuiGeometryArena::AbandonForDeviceTeardown() noexcept
{
  m_device = VK_NULL_HANDLE;
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_mapped = nullptr;
  m_allocationSize = 0;
  m_capacity = 0;
  m_used = 0;
  m_pending = {};
  m_identity = {};
}

VulkanGuiGeometryArenaStatus VulkanGuiGeometryArena::Create(
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    GraphicsExecutionContextIdentity identity,
    uint64_t generation,
    VkDeviceSize capacity,
    const VulkanGuiGeometryNativeApi& api,
    std::unique_ptr<VulkanGuiGeometryArena>& result) noexcept
{
  result.reset();
  if (!physicalDevice || !device || !identity.IsValid() ||
      identity.backendType != GraphicsBackendType::VULKAN || generation == 0 || capacity == 0 ||
      !api.getMemoryProperties || !api.getPhysicalDeviceProperties || !api.createBuffer ||
      !api.destroyBuffer || !api.getBufferMemoryRequirements || !api.allocateMemory ||
      !api.freeMemory || !api.bindBufferMemory || !api.mapMemory || !api.unmapMemory ||
      !api.flushMappedMemoryRanges)
    return VulkanGuiGeometryArenaStatus::INVALID_REQUEST;

  VkBufferCreateInfo bufferInfo{};
  bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufferInfo.size = capacity;
  bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkBuffer buffer{};
  if (api.createBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS || !buffer)
    return VulkanGuiGeometryArenaStatus::BUFFER_CREATION_FAILED;

  VkMemoryRequirements requirements{};
  api.getBufferMemoryRequirements(device, buffer, &requirements);
  if (requirements.size < capacity || requirements.memoryTypeBits == 0)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::INVALID_MEMORY_REQUIREMENTS;
  }
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  api.getMemoryProperties(physicalDevice, &memoryProperties);
  VkMemoryPropertyFlags flags{};
  const uint32_t memoryType = SelectMemoryType(memoryProperties, requirements.memoryTypeBits, flags);
  if (memoryType == VK_MAX_MEMORY_TYPES)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::NO_COMPATIBLE_MEMORY_TYPE;
  }
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memoryType;
  VkDeviceMemory memory{};
  if (api.allocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS || !memory)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
  }
  if (api.bindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::MEMORY_BIND_FAILED;
  }
  void* mapped{};
  if (api.mapMemory(device, memory, 0, requirements.size, 0, &mapped) != VK_SUCCESS || !mapped)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::MAP_FAILED;
  }
  VkPhysicalDeviceProperties properties{};
  api.getPhysicalDeviceProperties(physicalDevice, &properties);
  try
  {
    result.reset(new VulkanGuiGeometryArena(
        device, identity, generation, buffer, memory, requirements.size, capacity, mapped,
        (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0,
        properties.limits.nonCoherentAtomSize, api));
  }
  catch (...)
  {
    api.unmapMemory(device, memory);
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
  }
  return VulkanGuiGeometryArenaStatus::SUCCESS;
}

VulkanGuiGeometryArenaStatus VulkanGuiGeometryArena::Reserve(
    const VulkanGuiGeometryRequest& request,
    VulkanGuiGeometryAllocation& allocation) noexcept
{
  allocation = {};
  if (!m_device || !m_buffer || !m_memory || !m_mapped || request.executionContext != m_identity)
    return VulkanGuiGeometryArenaStatus::INVALID_REQUEST;
  if (m_pending.IsValid())
    return VulkanGuiGeometryArenaStatus::INVALID_STATE;

  constexpr VkDeviceSize vertexBytes = sizeof(VulkanGuiVertex) * 4;
  constexpr VkDeviceSize indexOffset = (vertexBytes + alignof(uint16_t) - 1) &
                                       ~(static_cast<VkDeviceSize>(alignof(uint16_t)) - 1);
  constexpr VkDeviceSize indexBytes = sizeof(uint16_t) * 6;
  constexpr VkDeviceSize allocationBytes = indexOffset + indexBytes;
  const VkDeviceSize start = AlignUp(m_used, alignof(VulkanGuiVertex));
  if (start == std::numeric_limits<VkDeviceSize>::max() || start > m_capacity ||
      allocationBytes > m_capacity - start)
    return VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED;

  auto* destination = static_cast<std::byte*>(m_mapped) + start;
  std::memcpy(destination, request.vertices.data(), vertexBytes);
  std::memcpy(destination + indexOffset, request.indices.data(), indexBytes);
  if (!m_coherent)
  {
    const VkDeviceSize flushStart = (start / m_atomSize) * m_atomSize;
    const VkDeviceSize usedEnd = start + allocationBytes;
    const VkDeviceSize flushEnd = std::min(m_allocationSize, AlignUp(usedEnd, m_atomSize));
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = m_memory;
    range.offset = flushStart;
    range.size = flushEnd == m_allocationSize ? VK_WHOLE_SIZE : flushEnd - flushStart;
    if (m_api.flushMappedMemoryRanges(m_device, 1, &range) != VK_SUCCESS)
      return VulkanGuiGeometryArenaStatus::FLUSH_FAILED;
  }
  m_used = start + allocationBytes;
  allocation = {m_buffer, start, start + indexOffset, m_generation};
  return VulkanGuiGeometryArenaStatus::SUCCESS;
}

void VulkanGuiGeometryArena::CommitSubmission(const VulkanCompletionToken& token) noexcept
{
  if (!m_used || !token.IsValid() || token.executionContext != m_identity)
    return;
  m_pending = token;
}

bool VulkanGuiGeometryArena::Complete(const VulkanCompletionToken& token) noexcept
{
  if (!m_pending.IsValid() || !token.IsValid() || token.executionContext != m_pending.executionContext ||
      token.queue != m_pending.queue || token.semaphore != m_pending.semaphore ||
      token.timelineValue != m_pending.timelineValue ||
      token.presentationGeneration != m_pending.presentationGeneration)
    return false;
  m_pending = {};
  m_used = 0;
  return true;
}

void VulkanGuiGeometryArena::CancelUnsubmitted() noexcept
{
  if (!m_pending.IsValid())
    m_used = 0;
}
} // namespace KODI::RENDERING::VULKAN

#include "VulkanGuiGeometryBuffer.h"

#include <cstring>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
uint32_t SelectMemoryType(const VkPhysicalDeviceMemoryProperties& properties, uint32_t bits,
                          VkMemoryPropertyFlags& flags)
{
  uint32_t fallback = VK_MAX_MEMORY_TYPES;
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((bits & (uint32_t{1} << i)) == 0)
      continue;
    if ((properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
      continue;
    if (fallback == VK_MAX_MEMORY_TYPES)
      fallback = i;
    if ((properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0 &&
        (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0)
    {
      flags = properties.memoryTypes[i].propertyFlags;
      return i;
    }
  }
  if (fallback != VK_MAX_MEMORY_TYPES)
    flags = properties.memoryTypes[fallback].propertyFlags;
  return fallback;
}
}

VulkanGuiGeometryBuffer::~VulkanGuiGeometryBuffer() { Reset(); }

VulkanGuiGeometryBuffer::VulkanGuiGeometryBuffer(VulkanGuiGeometryBuffer&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_identity(other.m_identity),
    m_buffer(std::exchange(other.m_buffer, VK_NULL_HANDLE)),
    m_memory(std::exchange(other.m_memory, VK_NULL_HANDLE)),
    m_api(other.m_api)
{
  other.m_identity = {};
}

VulkanGuiGeometryBuffer& VulkanGuiGeometryBuffer::operator=(VulkanGuiGeometryBuffer&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_identity = other.m_identity;
    m_buffer = std::exchange(other.m_buffer, VK_NULL_HANDLE);
    m_memory = std::exchange(other.m_memory, VK_NULL_HANDLE);
    m_api = other.m_api;
    other.m_identity = {};
  }
  return *this;
}

void VulkanGuiGeometryBuffer::Reset() noexcept
{
  if (m_buffer != VK_NULL_HANDLE && m_api.destroyBuffer)
    m_api.destroyBuffer(m_device, m_buffer, nullptr);
  if (m_memory != VK_NULL_HANDLE && m_api.freeMemory)
    m_api.freeMemory(m_device, m_memory, nullptr);
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
}

void VulkanGuiGeometryBuffer::AbandonForDeviceTeardown() noexcept
{
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_identity = {};
}

VulkanGuiGeometryStatus CreateVulkanGuiGeometryBuffer(
    VkPhysicalDevice physicalDevice, VkDevice device, const VulkanGuiGeometryRequest& request,
    const VulkanGuiGeometryNativeApi& api,
    std::unique_ptr<VulkanGuiGeometryBuffer>& result) noexcept
{
  result.reset();
  if (physicalDevice == VK_NULL_HANDLE || device == VK_NULL_HANDLE || !request.executionContext.IsValid() ||
      request.executionContext.backendType != GraphicsBackendType::VULKAN ||
      !api.getMemoryProperties || !api.createBuffer || !api.destroyBuffer ||
      !api.getBufferMemoryRequirements || !api.allocateMemory || !api.freeMemory ||
      !api.bindBufferMemory || !api.mapMemory || !api.unmapMemory || !api.flushMappedMemoryRanges)
    return VulkanGuiGeometryStatus::INVALID_REQUEST;

  constexpr VkDeviceSize vertexBytes = sizeof(VulkanGuiVertex) * 4;
  constexpr VkDeviceSize indexBytes = sizeof(uint16_t) * 6;
  constexpr VkDeviceSize totalBytes = vertexBytes + indexBytes;
  if (request.nonCoherentAtomSize == 0 || !request.batchVertices.empty())
    return VulkanGuiGeometryStatus::INVALID_REQUEST;
  VkBufferCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  info.size = totalBytes;
  info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkBuffer buffer{};
  if (api.createBuffer(device, &info, nullptr, &buffer) != VK_SUCCESS || buffer == VK_NULL_HANDLE)
    return VulkanGuiGeometryStatus::BUFFER_CREATION_FAILED;

  VkMemoryRequirements requirements{};
  api.getBufferMemoryRequirements(device, buffer, &requirements);
  if (requirements.size < totalBytes || requirements.memoryTypeBits == 0)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::INVALID_MEMORY_REQUIREMENTS;
  }
  VkPhysicalDeviceMemoryProperties properties{};
  api.getMemoryProperties(physicalDevice, &properties);
  VkMemoryPropertyFlags memoryFlags{};
  const uint32_t type = SelectMemoryType(properties, requirements.memoryTypeBits, memoryFlags);
  if (type == VK_MAX_MEMORY_TYPES)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::NO_COMPATIBLE_MEMORY_TYPE;
  }
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = type;
  VkDeviceMemory memory{};
  if (api.allocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS)
  {
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::MEMORY_ALLOCATION_FAILED;
  }
  if (api.bindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::MEMORY_BIND_FAILED;
  }
  void* mapped{};
  if (api.mapMemory(device, memory, 0, totalBytes, 0, &mapped) != VK_SUCCESS || mapped == nullptr)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::MAP_FAILED;
  }
  std::memcpy(mapped, request.vertices.data(), vertexBytes);
  std::memcpy(static_cast<std::byte*>(mapped) + vertexBytes, request.indices.data(), indexBytes);
  VkResult flush = VK_SUCCESS;
  if ((memoryFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
  {
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = memory;
    range.offset = 0;
    const VkDeviceSize atom = request.nonCoherentAtomSize;
    range.size = ((totalBytes + atom - 1) / atom) * atom;
    if (range.size > requirements.size)
      range.size = requirements.size;
    flush = api.flushMappedMemoryRanges(device, 1, &range);
  }
  api.unmapMemory(device, memory);
  if (flush != VK_SUCCESS)
  {
    api.freeMemory(device, memory, nullptr);
    api.destroyBuffer(device, buffer, nullptr);
    return VulkanGuiGeometryStatus::FLUSH_FAILED;
  }
  result = std::unique_ptr<VulkanGuiGeometryBuffer>(
      new VulkanGuiGeometryBuffer(device, request.executionContext, buffer, memory, api));
  return VulkanGuiGeometryStatus::SUCCESS;
}
} // namespace KODI::RENDERING::VULKAN

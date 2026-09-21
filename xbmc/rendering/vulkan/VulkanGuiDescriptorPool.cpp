#include "VulkanGuiDescriptorPool.h"

#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
} // namespace

VulkanGuiDescriptorPool::VulkanGuiDescriptorPool(VkDevice device,
                                                 GraphicsExecutionContextIdentity identity,
                                                 std::size_t capacity,
                                                 VulkanGuiDescriptorNativeApi api)
  : m_device(device), m_identity(identity), m_capacity(capacity), m_api(api)
{
}

VulkanGuiDescriptorPool::~VulkanGuiDescriptorPool()
{
  Reset();
}

VulkanGuiDescriptorPool::VulkanGuiDescriptorPool(VulkanGuiDescriptorPool&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_identity(other.m_identity),
    m_capacity(std::exchange(other.m_capacity, 0)),
    m_outstanding(std::exchange(other.m_outstanding, 0)),
    m_api(other.m_api),
    m_layout(std::exchange(other.m_layout, VK_NULL_HANDLE)),
    m_pool(std::exchange(other.m_pool, VK_NULL_HANDLE))
{
  other.m_identity = {};
}

VulkanGuiDescriptorPool& VulkanGuiDescriptorPool::operator=(VulkanGuiDescriptorPool&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_identity = other.m_identity;
    m_capacity = std::exchange(other.m_capacity, 0);
    m_outstanding = std::exchange(other.m_outstanding, 0);
    m_api = other.m_api;
    m_layout = std::exchange(other.m_layout, VK_NULL_HANDLE);
    m_pool = std::exchange(other.m_pool, VK_NULL_HANDLE);
    other.m_identity = {};
  }
  return *this;
}

VulkanGuiDescriptorPoolStatus VulkanGuiDescriptorPool::Initialize() noexcept
{
  if (m_device == VK_NULL_HANDLE || !m_identity.IsValid() ||
      m_identity.backendType != GraphicsBackendType::VULKAN || m_capacity == 0 ||
      m_capacity > std::numeric_limits<uint32_t>::max() ||
      m_api.createDescriptorSetLayout == nullptr || m_api.destroyDescriptorSetLayout == nullptr ||
      m_api.createDescriptorPool == nullptr || m_api.destroyDescriptorPool == nullptr ||
      m_api.allocateDescriptorSets == nullptr || m_api.freeDescriptorSets == nullptr ||
      m_api.updateDescriptorSets == nullptr)
    return VulkanGuiDescriptorPoolStatus::INVALID_REQUEST;

  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo layoutInfo{};
  layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layoutInfo.bindingCount = 1;
  layoutInfo.pBindings = &binding;
  if (m_api.createDescriptorSetLayout(m_device, &layoutInfo, nullptr, &m_layout) != VK_SUCCESS)
    return VulkanGuiDescriptorPoolStatus::LAYOUT_CREATION_FAILED;

  VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                static_cast<uint32_t>(m_capacity)};
  VkDescriptorPoolCreateInfo poolInfo{};
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
  poolInfo.maxSets = static_cast<uint32_t>(m_capacity);
  poolInfo.poolSizeCount = 1;
  poolInfo.pPoolSizes = &poolSize;
  if (m_api.createDescriptorPool(m_device, &poolInfo, nullptr, &m_pool) != VK_SUCCESS)
  {
    m_api.destroyDescriptorSetLayout(m_device, m_layout, nullptr);
    m_layout = VK_NULL_HANDLE;
    return VulkanGuiDescriptorPoolStatus::POOL_CREATION_FAILED;
  }
  return VulkanGuiDescriptorPoolStatus::SUCCESS;
}

VulkanGuiDescriptorAllocateResult VulkanGuiDescriptorPool::Allocate(VkDescriptorSet& set) noexcept
{
  set = VK_NULL_HANDLE;
  if (!IsValid())
    return {VulkanGuiDescriptorAllocateStatus::INVALID_POOL};
  if (m_outstanding >= m_capacity)
    return {VulkanGuiDescriptorAllocateStatus::EXHAUSTED};
  VkDescriptorSetAllocateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  info.descriptorPool = m_pool;
  info.descriptorSetCount = 1;
  info.pSetLayouts = &m_layout;
  const VkResult nativeResult = m_api.allocateDescriptorSets(m_device, &info, &set);
  if (nativeResult != VK_SUCCESS)
    return {VulkanGuiDescriptorAllocateStatus::ALLOCATION_FAILED, nativeResult, true};
  ++m_outstanding;
  return {VulkanGuiDescriptorAllocateStatus::SUCCESS, nativeResult, true};
}

void VulkanGuiDescriptorPool::Update(const VkWriteDescriptorSet& write) noexcept
{
  if (IsValid() && m_api.updateDescriptorSets)
    m_api.updateDescriptorSets(m_device, 1, &write, 0, nullptr);
}

bool VulkanGuiDescriptorPool::Free(VkDescriptorSet set) noexcept
{
  if (!IsValid() || set == VK_NULL_HANDLE || m_outstanding == 0 ||
      m_api.freeDescriptorSets(m_device, m_pool, 1, &set) != VK_SUCCESS)
    return false;
  --m_outstanding;
  return true;
}

bool VulkanGuiDescriptorPool::IsValid() const noexcept
{
  return m_device != VK_NULL_HANDLE && m_identity.IsValid() && m_layout != VK_NULL_HANDLE &&
         m_pool != VK_NULL_HANDLE;
}

void VulkanGuiDescriptorPool::Reset() noexcept
{
  if (m_outstanding != 0)
    return;
  if (m_pool != VK_NULL_HANDLE && m_api.destroyDescriptorPool)
    m_api.destroyDescriptorPool(m_device, m_pool, nullptr);
  if (m_layout != VK_NULL_HANDLE && m_api.destroyDescriptorSetLayout)
    m_api.destroyDescriptorSetLayout(m_device, m_layout, nullptr);
  m_pool = VK_NULL_HANDLE;
  m_layout = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_identity = {};
}
} // namespace KODI::RENDERING::VULKAN

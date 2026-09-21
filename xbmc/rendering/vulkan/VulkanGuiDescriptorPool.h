#pragma once

#include "VulkanGuiSamplerBank.h"

#include <cstddef>
#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiDescriptorPoolStatus
{
  SUCCESS,
  INVALID_REQUEST,
  LAYOUT_CREATION_FAILED,
  POOL_CREATION_FAILED,
};

enum class VulkanGuiDescriptorAllocateStatus
{
  SUCCESS,
  INVALID_POOL,
  EXHAUSTED,
  ALLOCATION_FAILED,
};

struct VulkanGuiDescriptorAllocateResult
{
  VulkanGuiDescriptorAllocateStatus status{VulkanGuiDescriptorAllocateStatus::INVALID_POOL};
  VkResult nativeResult{VK_SUCCESS};
  bool nativeCallMade{};
};

struct VulkanGuiDescriptorNativeApi
{
  PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout{vkCreateDescriptorSetLayout};
  PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout{vkDestroyDescriptorSetLayout};
  PFN_vkCreateDescriptorPool createDescriptorPool{vkCreateDescriptorPool};
  PFN_vkDestroyDescriptorPool destroyDescriptorPool{vkDestroyDescriptorPool};
  PFN_vkAllocateDescriptorSets allocateDescriptorSets{vkAllocateDescriptorSets};
  PFN_vkFreeDescriptorSets freeDescriptorSets{vkFreeDescriptorSets};
  PFN_vkUpdateDescriptorSets updateDescriptorSets{vkUpdateDescriptorSets};
};

class VulkanGuiDescriptorPool
{
public:
  VulkanGuiDescriptorPool(VkDevice device,
                          GraphicsExecutionContextIdentity identity,
                          std::size_t capacity,
                          VulkanGuiDescriptorNativeApi api = {});
  ~VulkanGuiDescriptorPool();

  VulkanGuiDescriptorPool(const VulkanGuiDescriptorPool&) = delete;
  VulkanGuiDescriptorPool& operator=(const VulkanGuiDescriptorPool&) = delete;
  VulkanGuiDescriptorPool(VulkanGuiDescriptorPool&& other) noexcept;
  VulkanGuiDescriptorPool& operator=(VulkanGuiDescriptorPool&& other) noexcept;

  [[nodiscard]] VulkanGuiDescriptorPoolStatus Initialize() noexcept;
  [[nodiscard]] VulkanGuiDescriptorAllocateResult Allocate(VkDescriptorSet& set) noexcept;
  void Update(const VkWriteDescriptorSet& write) noexcept;
  [[nodiscard]] bool Free(VkDescriptorSet set) noexcept;
  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] VkDescriptorSetLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VkDescriptorPool Pool() const noexcept { return m_pool; }
  [[nodiscard]] std::size_t Capacity() const noexcept { return m_capacity; }
  [[nodiscard]] std::size_t Outstanding() const noexcept { return m_outstanding; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }

private:
  void Reset() noexcept;

  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_identity;
  std::size_t m_capacity{};
  std::size_t m_outstanding{};
  VulkanGuiDescriptorNativeApi m_api;
  VkDescriptorSetLayout m_layout{};
  VkDescriptorPool m_pool{};
};
} // namespace KODI::RENDERING::VULKAN

#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiSamplingPolicy
{
  NEAREST_CLAMP,
  LINEAR_CLAMP,
};

enum class VulkanGuiSamplerBankStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  SAMPLER_CREATION_FAILED,
};

struct VulkanGuiSamplerNativeApi
{
  PFN_vkCreateSampler createSampler{vkCreateSampler};
  PFN_vkDestroySampler destroySampler{vkDestroySampler};
};

class VulkanGuiSamplerBank
{
public:
  VulkanGuiSamplerBank(VkDevice device,
                       GraphicsExecutionContextIdentity identity,
                       VulkanGuiSamplerNativeApi api = {});
  ~VulkanGuiSamplerBank();

  VulkanGuiSamplerBank(const VulkanGuiSamplerBank&) = delete;
  VulkanGuiSamplerBank& operator=(const VulkanGuiSamplerBank&) = delete;
  VulkanGuiSamplerBank(VulkanGuiSamplerBank&& other) noexcept;
  VulkanGuiSamplerBank& operator=(VulkanGuiSamplerBank&& other) noexcept;

  [[nodiscard]] VulkanGuiSamplerBankStatus Initialize() noexcept;
  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] VkSampler Sampler(VulkanGuiSamplingPolicy policy) const noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }

private:
  void Reset() noexcept;

  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanGuiSamplerNativeApi m_api;
  VkSampler m_nearest{};
  VkSampler m_linear{};
};
} // namespace KODI::RENDERING::VULKAN

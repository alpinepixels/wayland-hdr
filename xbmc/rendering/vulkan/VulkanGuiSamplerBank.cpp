#include "VulkanGuiSamplerBank.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiSamplerBank::VulkanGuiSamplerBank(VkDevice device,
                                           GraphicsExecutionContextIdentity identity,
                                           VulkanGuiSamplerNativeApi api)
  : m_device(device), m_identity(identity), m_api(api)
{
}

VulkanGuiSamplerBank::~VulkanGuiSamplerBank()
{
  Reset();
}

VulkanGuiSamplerBank::VulkanGuiSamplerBank(VulkanGuiSamplerBank&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_identity(other.m_identity),
    m_api(other.m_api),
    m_nearest(std::exchange(other.m_nearest, VK_NULL_HANDLE)),
    m_linear(std::exchange(other.m_linear, VK_NULL_HANDLE))
{
  other.m_identity = {};
}

VulkanGuiSamplerBank& VulkanGuiSamplerBank::operator=(VulkanGuiSamplerBank&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_identity = other.m_identity;
    m_api = other.m_api;
    m_nearest = std::exchange(other.m_nearest, VK_NULL_HANDLE);
    m_linear = std::exchange(other.m_linear, VK_NULL_HANDLE);
    other.m_identity = {};
  }
  return *this;
}

VulkanGuiSamplerBankStatus VulkanGuiSamplerBank::Initialize() noexcept
{
  if (m_device == VK_NULL_HANDLE || !m_identity.IsValid() ||
      m_identity.backendType != GraphicsBackendType::VULKAN ||
      m_api.createSampler == nullptr || m_api.destroySampler == nullptr)
    return VulkanGuiSamplerBankStatus::INVALID_EXECUTION_DOMAIN;

  VkSamplerCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = VK_FILTER_NEAREST;
  info.minFilter = VK_FILTER_NEAREST;
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.mipLodBias = 0.0f;
  info.anisotropyEnable = VK_FALSE;
  info.maxAnisotropy = 1.0f;
  info.compareEnable = VK_FALSE;
  info.compareOp = VK_COMPARE_OP_ALWAYS;
  info.minLod = 0.0f;
  info.maxLod = 0.0f;
  info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  info.unnormalizedCoordinates = VK_FALSE;
  if (m_api.createSampler(m_device, &info, nullptr, &m_nearest) != VK_SUCCESS)
    return VulkanGuiSamplerBankStatus::SAMPLER_CREATION_FAILED;

  info.magFilter = VK_FILTER_LINEAR;
  info.minFilter = VK_FILTER_LINEAR;
  if (m_api.createSampler(m_device, &info, nullptr, &m_linear) != VK_SUCCESS)
  {
    m_api.destroySampler(m_device, m_nearest, nullptr);
    m_nearest = VK_NULL_HANDLE;
    return VulkanGuiSamplerBankStatus::SAMPLER_CREATION_FAILED;
  }
  return VulkanGuiSamplerBankStatus::SUCCESS;
}

bool VulkanGuiSamplerBank::IsValid() const noexcept
{
  return m_device != VK_NULL_HANDLE && m_identity.IsValid() &&
         m_nearest != VK_NULL_HANDLE && m_linear != VK_NULL_HANDLE;
}

VkSampler VulkanGuiSamplerBank::Sampler(VulkanGuiSamplingPolicy policy) const noexcept
{
  if (!IsValid())
    return VK_NULL_HANDLE;
  return policy == VulkanGuiSamplingPolicy::NEAREST_CLAMP ? m_nearest : m_linear;
}

void VulkanGuiSamplerBank::Reset() noexcept
{
  if (m_api.destroySampler != nullptr)
  {
    if (m_nearest != VK_NULL_HANDLE)
      m_api.destroySampler(m_device, m_nearest, nullptr);
    if (m_linear != VK_NULL_HANDLE)
      m_api.destroySampler(m_device, m_linear, nullptr);
  }
  m_nearest = VK_NULL_HANDLE;
  m_linear = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_identity = {};
}
} // namespace KODI::RENDERING::VULKAN

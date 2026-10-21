#pragma once

#include "VulkanGuiTextureBinding.h"

#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiTextureBindingLease
{
public:
  VulkanGuiTextureBindingLease() = default;
  explicit VulkanGuiTextureBindingLease(std::shared_ptr<const VulkanGuiTextureBinding> binding) noexcept
    : m_binding(std::move(binding))
  {
  }
  VulkanGuiTextureBindingLease(const VulkanGuiTextureBindingLease&) = delete;
  VulkanGuiTextureBindingLease& operator=(const VulkanGuiTextureBindingLease&) = delete;
  VulkanGuiTextureBindingLease(VulkanGuiTextureBindingLease&&) noexcept = default;
  VulkanGuiTextureBindingLease& operator=(VulkanGuiTextureBindingLease&&) noexcept = default;
  ~VulkanGuiTextureBindingLease() = default;

  [[nodiscard]] bool IsValid() const noexcept { return m_binding && m_binding->IsValid(); }
  [[nodiscard]] VulkanGuiTextureBindingLease Clone() const noexcept
  {
    return VulkanGuiTextureBindingLease(m_binding);
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_binding->ExecutionContext(); }
  [[nodiscard]] uint64_t GuiResourceGeneration() const noexcept { return m_binding->GuiResourceGeneration(); }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept { return m_binding->ImageGeneration(); }
  [[nodiscard]] VkFormat Format() const noexcept { return m_binding->Format(); }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_binding->Extent(); }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept { return m_binding->SamplingPolicy(); }
  [[nodiscard]] VkDescriptorSet DescriptorSet() const noexcept { return m_binding->DescriptorSet(); }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_binding->ImageView(); }
  [[nodiscard]] VkImageLayout ImageLayout() const noexcept { return m_binding->ImageLayout(); }
  void AbandonForDeviceTeardown() const noexcept
  {
    if (m_binding)
      m_binding->AbandonForDeviceTeardown();
  }

private:
  std::shared_ptr<const VulkanGuiTextureBinding> m_binding;
};
} // namespace KODI::RENDERING::VULKAN

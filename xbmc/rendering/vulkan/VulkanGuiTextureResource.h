#pragma once

#include "VulkanOwnedImage.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiTextureUpload;

[[nodiscard]] constexpr bool IsVulkanGuiTextureFormat(VkFormat format) noexcept
{
  return format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM;
}

class VulkanGuiTextureResource
{
public:
  VulkanGuiTextureResource() = default;
  ~VulkanGuiTextureResource() = default;

  VulkanGuiTextureResource(const VulkanGuiTextureResource&) = delete;
  VulkanGuiTextureResource& operator=(const VulkanGuiTextureResource&) = delete;
  VulkanGuiTextureResource(VulkanGuiTextureResource&&) noexcept = default;
  VulkanGuiTextureResource& operator=(VulkanGuiTextureResource&&) noexcept = default;

  [[nodiscard]] VkDeviceSize AllocationBytes() const noexcept
  {
    return m_image ? m_image->AllocationBytes() : 0;
  }
  [[nodiscard]] VkImageView ImageView() const noexcept
  {
    return m_image ? m_image->View() : VK_NULL_HANDLE;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] uint64_t GuiResourceGeneration() const noexcept { return m_guiGeneration; }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept
  {
    return m_image ? m_image->Generation() : 0;
  }
  [[nodiscard]] VkFormat Format() const noexcept { return m_image ? m_image->Format() : VK_FORMAT_UNDEFINED; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_image ? m_image->Extent() : VkExtent2D{}; }
  [[nodiscard]] VkImageLayout Layout() const noexcept
  {
    return m_image ? m_image->Layout() : VK_IMAGE_LAYOUT_UNDEFINED;
  }
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_image && m_image->IsValid() && m_image->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
           m_guiGeneration != 0 && m_executionContext.IsValid();
  }
  void AbandonForDeviceTeardown() noexcept
  {
    if (m_image)
      m_image->AbandonForDeviceTeardown();
  }

private:
  friend class VulkanGuiTextureUpload;
  friend class VulkanGuiTextureBinding;
  VulkanGuiTextureResource(std::shared_ptr<VulkanOwnedImage> image,
                           GraphicsExecutionContextIdentity executionContext,
                           uint64_t guiGeneration) noexcept
    : m_image(std::move(image)), m_executionContext(executionContext), m_guiGeneration(guiGeneration)
  {
  }

  // A submitted-but-not-yet-host-observed GUI upload lease may outlive upload
  // reconciliation. Sharing the exact image object lets those GPU consumers
  // retain it without claiming the upload is READY.
  std::shared_ptr<VulkanOwnedImage> m_image;
  GraphicsExecutionContextIdentity m_executionContext;
  uint64_t m_guiGeneration{};
};
} // namespace KODI::RENDERING::VULKAN

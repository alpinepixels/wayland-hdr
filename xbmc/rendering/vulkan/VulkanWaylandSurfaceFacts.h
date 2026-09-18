#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanSurfaceFormatClass
{
  UNORM8,
  SRGB8,
  PACKED10,
  FP16,
  OTHER,
};

[[nodiscard]] VulkanSurfaceFormatClass ClassifyVulkanSurfaceFormat(VkFormat format) noexcept;
[[nodiscard]] bool HasVulkanSurfaceUsage(const VkSurfaceCapabilitiesKHR& capabilities,
                                         VkImageUsageFlags usage) noexcept;
[[nodiscard]] bool IsFixedVulkanSurfaceExtent(const VkSurfaceCapabilitiesKHR& capabilities) noexcept;
[[nodiscard]] bool IsValidVulkanSurfaceImageCount(const VkSurfaceCapabilitiesKHR& capabilities,
                                                  uint32_t count) noexcept;
[[nodiscard]] bool IsPqVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept;
[[nodiscard]] bool IsHlgVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept;
[[nodiscard]] bool IsSrgbNonlinearVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept;
[[nodiscard]] std::string_view VulkanSurfaceColorSpaceName(VkColorSpaceKHR colorSpace) noexcept;
[[nodiscard]] bool HasDuplicateVulkanSurfaceFormats(
    const std::vector<VkSurfaceFormatKHR>& formats) noexcept;
[[nodiscard]] bool IsSplitVulkanPresentQueue(uint32_t graphicsFamily,
                                             uint32_t presentFamily) noexcept;
[[nodiscard]] bool IsVulkanSurfacePresentSupported(VkBool32 supported) noexcept;
} // namespace KODI::RENDERING::VULKAN

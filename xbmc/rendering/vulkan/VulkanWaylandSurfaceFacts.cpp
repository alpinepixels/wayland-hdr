#include "VulkanWaylandSurfaceFacts.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanSurfaceFormatClass ClassifyVulkanSurfaceFormat(VkFormat format) noexcept
{
  switch (format)
  {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
      return VulkanSurfaceFormatClass::UNORM8;
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
      return VulkanSurfaceFormatClass::SRGB8;
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      return VulkanSurfaceFormatClass::PACKED10;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
      return VulkanSurfaceFormatClass::FP16;
    default:
      return VulkanSurfaceFormatClass::OTHER;
  }
}

bool HasVulkanSurfaceUsage(const VkSurfaceCapabilitiesKHR& capabilities,
                           VkImageUsageFlags usage) noexcept
{
  return (capabilities.supportedUsageFlags & usage) == usage;
}

bool IsFixedVulkanSurfaceExtent(const VkSurfaceCapabilitiesKHR& capabilities) noexcept
{
  return capabilities.currentExtent.width != UINT32_MAX &&
         capabilities.currentExtent.height != UINT32_MAX;
}

bool IsValidVulkanSurfaceImageCount(const VkSurfaceCapabilitiesKHR& capabilities,
                                    uint32_t count) noexcept
{
  return count >= capabilities.minImageCount &&
         (capabilities.maxImageCount == 0 || count <= capabilities.maxImageCount);
}

bool IsPqVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept
{
  return colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
}

bool IsHlgVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept
{
  return colorSpace == VK_COLOR_SPACE_HDR10_HLG_EXT;
}

bool IsSrgbNonlinearVulkanColorSpace(VkColorSpaceKHR colorSpace) noexcept
{
  return colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
}

std::string_view VulkanSurfaceColorSpaceName(VkColorSpaceKHR colorSpace) noexcept
{
  switch (colorSpace)
  {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:
      return "VK_COLOR_SPACE_SRGB_NONLINEAR_KHR";
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:
      return "VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT";
    case VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT:
      return "VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT";
    case VK_COLOR_SPACE_BT709_LINEAR_EXT:
      return "VK_COLOR_SPACE_BT709_LINEAR_EXT";
    case VK_COLOR_SPACE_BT709_NONLINEAR_EXT:
      return "VK_COLOR_SPACE_BT709_NONLINEAR_EXT";
    case VK_COLOR_SPACE_BT2020_LINEAR_EXT:
      return "VK_COLOR_SPACE_BT2020_LINEAR_EXT";
    case VK_COLOR_SPACE_HDR10_ST2084_EXT:
      return "VK_COLOR_SPACE_HDR10_ST2084_EXT";
    case VK_COLOR_SPACE_ADOBERGB_LINEAR_EXT:
      return "VK_COLOR_SPACE_ADOBERGB_LINEAR_EXT";
    case VK_COLOR_SPACE_PASS_THROUGH_EXT:
      return "VK_COLOR_SPACE_PASS_THROUGH_EXT";
    case VK_COLOR_SPACE_HDR10_HLG_EXT:
      return "VK_COLOR_SPACE_HDR10_HLG_EXT";
    case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT:
      return "VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT";
    default:
      return "VK_COLOR_SPACE_OTHER";
  }
}

bool HasDuplicateVulkanSurfaceFormats(const std::vector<VkSurfaceFormatKHR>& formats) noexcept
{
  for (size_t i = 0; i < formats.size(); ++i)
  {
    if (std::any_of(formats.begin(), formats.begin() + i,
                    [&formats, i](const VkSurfaceFormatKHR& prior)
                    {
                      return prior.format == formats[i].format &&
                             prior.colorSpace == formats[i].colorSpace;
                    }))
      return true;
  }
  return false;
}

bool IsSplitVulkanPresentQueue(uint32_t graphicsFamily, uint32_t presentFamily) noexcept
{
  return graphicsFamily != presentFamily;
}

bool IsVulkanSurfacePresentSupported(VkBool32 supported) noexcept
{
  return supported == VK_TRUE;
}
} // namespace KODI::RENDERING::VULKAN

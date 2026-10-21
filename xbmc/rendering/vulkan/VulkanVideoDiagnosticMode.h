#pragma once

#include <cstdlib>
#include <string_view>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanVideoDiagnosticMode
{
  NORMAL,
  VIDEO_ONLY,
};

[[nodiscard]] constexpr VulkanVideoDiagnosticMode ParseVulkanVideoDiagnosticMode(
    std::string_view value) noexcept
{
  return value == "VIDEO_ONLY" ? VulkanVideoDiagnosticMode::VIDEO_ONLY
                                : VulkanVideoDiagnosticMode::NORMAL;
}

//! Immutable for the process: changing the environment during playback cannot switch the
//! composition contract underneath an already-issued frame transaction.
[[nodiscard]] inline VulkanVideoDiagnosticMode GetVulkanVideoDiagnosticMode() noexcept
{
  static const auto mode = [] {
    const char* value = std::getenv("KODI_VULKAN_VIDEO_MODE");
    return ParseVulkanVideoDiagnosticMode(value ? std::string_view{value} : std::string_view{});
  }();
  return mode;
}
} // namespace KODI::RENDERING::VULKAN

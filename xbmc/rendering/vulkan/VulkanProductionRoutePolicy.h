#pragma once

#include <cstdlib>
#include <string_view>

namespace KODI::RENDERING::VULKAN
{
// Production routes are preferred by default. Explicit diagnostic overrides
// retain their existing exact-value semantics. Admission remains independent.
[[nodiscard]] constexpr bool VulkanProductionRouteEnabled(const char* value) noexcept
{
  return !value || std::string_view{value} == "1";
}

struct VulkanProductionRoutePreferences
{
  bool joined;
  bool joinedHdr;
  bool direct;
  bool renderable;
};

[[nodiscard]] inline const VulkanProductionRoutePreferences&
GetVulkanProductionRoutePreferences() noexcept
{
  static const VulkanProductionRoutePreferences preferences{
      VulkanProductionRouteEnabled(std::getenv("KODI_VULKAN_G3")),
      VulkanProductionRouteEnabled(std::getenv("KODI_VULKAN_G3_PQ")),
      VulkanProductionRouteEnabled(std::getenv("KODI_VULKAN_F15_DIRECT")),
      VulkanProductionRouteEnabled(std::getenv("KODI_VULKAN_F15_RENDERABLE"))};
  return preferences;
}
} // namespace KODI::RENDERING::VULKAN

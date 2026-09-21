#pragma once

#include "windowing/wayland/WinSystemWaylandVulkan.h"

namespace KODI::WINDOWING::WAYLAND::TEST
{
class WaylandVulkanOutputRealizationTestAccess
{
public:
  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput>
  BuildOutputRealizationInput(CWinSystemWaylandVulkan& system,
                              KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
                              const WaylandNativeSurfaceSnapshot& snapshot)
  {
    return system.BuildOutputRealizationInput(runtime, snapshot);
  }
};
} // namespace KODI::WINDOWING::WAYLAND::TEST

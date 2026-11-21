/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/vulkan/VulkanWaylandOutputRealization.h"
#include "utils/DisplayInfo.h"
#include "utils/HDRCapabilities.h"

#include <optional>

namespace KODI::WINDOWING::WAYLAND
{
// Stage 2D-C2.1: policy capability is a *derived observation*, never a
// presentation permit. The native WSI candidate already proved a live Gamescope
// control report, exact output/surface/runtime identities and the HDR10 PQ pair.
// A mere gamescope_control advertisement cannot satisfy this predicate.
[[nodiscard]] inline bool HasQualifiedGamescopeHdrPolicyRoute(
    const std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>& authority)
    noexcept
{
  return authority && authority->IsValid();
}

// Do not change KWin/Wayland colour-management facts when there is no
// independently qualified Gamescope WSI authority. Gamescope's native WSI
// can expose HDR10 even though wp_color_manager_v1 is entirely absent.
[[nodiscard]] inline DisplayCapabilityQuery MergeQualifiedGamescopeHdrPolicyQuery(
    DisplayCapabilityQuery wayland,
    const std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>& authority)
    noexcept
{
  if (!HasQualifiedGamescopeHdrPolicyRoute(authority))
    return wayland;
  wayland.status = DisplayCapabilityQueryStatus::AVAILABLE;
  wayland.capabilities.SetHDR10();
  return wayland;
}
} // namespace KODI::WINDOWING::WAYLAND

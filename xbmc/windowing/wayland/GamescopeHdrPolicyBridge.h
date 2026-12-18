/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GamescopeHdrControlState.h"
#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"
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
// Source-independent luminance merge. The Gamescope protocol is only an
// observer. The already-qualified presentation candidate grants authority.
[[nodiscard]] inline DisplayCapabilityQuery MergeQualifiedOutputTargetLuminance(
    DisplayCapabilityQuery query,
    const std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>& authority,
    const std::optional<GamescopeHdrOutputObservation>& observation,
    const std::optional<GamescopeHdrControlReport>& currentControl) noexcept
{
  if (!HasQualifiedGamescopeHdrPolicyRoute(authority) ||
      !observation || !currentControl ||
      !observation->outputAuthoritative ||
      !observation->control.IsCurrentReport() ||
      !observation->control.SameDisplayIdentity(*currentControl) ||
      observation->outputGeneration == 0 ||
      observation->outputGeneration != authority->target.outputGeneration)
    return query;

  const auto& report = *currentControl;

  if (!report.hdrSupported || !report.luminanceReceived ||
      !report.targetLuminanceValid || report.protocolVersion < 8)
    return query;

  query.status = DisplayCapabilityQueryStatus::AVAILABLE;
  query.minimumLuminanceNits =
      static_cast<float>(report.targetMinimumTimes10000) / 10000.0f;
  query.peakLuminanceNits =
      static_cast<float>(report.targetMaximumNits);
  return query;
}

} // namespace KODI::WINDOWING::WAYLAND

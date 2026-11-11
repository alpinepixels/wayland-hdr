/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace KODI::UTILS
{
enum class VulkanBackgroundVideoTraceSite : std::size_t
{
  APPLICATION,
  WINDOW_MANAGER,
  VIDEO_CONTROL,
  RENDER_MANAGER,
  VULKAN_RENDERER,
  RUNTIME_INPUT,
  COMPOSITION,
  COUNT,
};

//! Permit a small diagnostic sample after an active-window/fullscreen transition.
//! This state only controls logging and is independent at each observation site.
inline bool ShouldTraceVulkanBackgroundVideo(VulkanBackgroundVideoTraceSite site,
                                             int activeWindow,
                                             bool fullscreenVideo) noexcept
{
  struct SiteState
  {
    int activeWindow{-1};
    bool fullscreenVideo{};
    uint8_t remaining{};
  };
  static thread_local std::array<SiteState,
                                 static_cast<std::size_t>(VulkanBackgroundVideoTraceSite::COUNT)>
      states{};

  const auto index = static_cast<std::size_t>(site);
  if (index >= states.size())
    return false;

  auto& state = states[index];
  if (state.activeWindow != activeWindow || state.fullscreenVideo != fullscreenVideo)
  {
    state.activeWindow = activeWindow;
    state.fullscreenVideo = fullscreenVideo;
    state.remaining = 4;
  }
  if (state.remaining == 0)
    return false;
  --state.remaining;
  return true;
}
} // namespace KODI::UTILS

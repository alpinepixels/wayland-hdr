/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/AppParams.h"
#include "rendering/RenderSystemTypes.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct RendererWindowSystemSelection
{
  std::optional<std::string> windowing;
  std::string error;
};

enum class RendererBackendValidation
{
  NOT_FORCED,
  VALIDATION_DEFERRED,
  ACCEPTED,
  BACKEND_TYPE_MISMATCH,
  IDENTITY_UNAVAILABLE,
};

enum class RendererBackendIdentityPhase
{
  BEFORE_WINDOW_INIT,
  WINDOW_SYSTEM_INITIALIZED,
  RENDER_SYSTEM_INITIALIZED,
};

inline RendererBackendValidation ValidateRendererBackend(
    StartupRendererOverride requested,
    RenderBackend actual,
    RendererBackendIdentityPhase phase)
{
  if (requested == StartupRendererOverride::AUTO)
    return RendererBackendValidation::NOT_FORCED;

  if (actual == RenderBackend::UNKNOWN)
    return phase == RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED
               ? RendererBackendValidation::IDENTITY_UNAVAILABLE
               : RendererBackendValidation::VALIDATION_DEFERRED;

  const RenderBackend expected = requested == StartupRendererOverride::VULKAN
                                     ? RenderBackend::VULKAN
                                     : RenderBackend::OPENGL;
  return actual == expected ? RendererBackendValidation::ACCEPTED
                            : RendererBackendValidation::BACKEND_TYPE_MISMATCH;
}

inline RendererWindowSystemSelection ResolveRendererWindowSystem(
    StartupRendererOverride renderer,
    const std::vector<std::string>& available,
    std::string_view explicitWindowing)
{
  if (renderer == StartupRendererOverride::AUTO)
  {
    if (explicitWindowing.empty())
      return {};
    for (const auto& name : available)
      if (name == explicitWindowing)
        return {name, {}};
    return {{}, "explicit windowing system is unavailable"};
  }

  const bool wantVulkan = renderer == StartupRendererOverride::VULKAN;
  const auto matches = [wantVulkan](const std::string& name) {
    return (name.find("vulkan") != std::string::npos) == wantVulkan;
  };
  for (const auto& name : available)
  {
    if (name == explicitWindowing && !explicitWindowing.empty())
      return matches(name) ? RendererWindowSystemSelection{name, {}}
                           : RendererWindowSystemSelection{{},
                                                           "renderer conflicts with --windowing"};
  }
  if (!explicitWindowing.empty())
    return {{}, "explicit windowing system is unavailable"};
  for (const auto& name : available)
    if (matches(name))
      return {name, {}};
  return {{}, wantVulkan ? "native Vulkan windowing system is unavailable"
                         : "OpenGL windowing system is unavailable"};
}

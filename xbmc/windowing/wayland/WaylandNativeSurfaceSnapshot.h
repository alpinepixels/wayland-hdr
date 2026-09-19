#pragma once

#include "windowing/PresentationGeometry.h"
#include "windowing/PresentationSurfaceIdentity.h"
#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <cstdint>
#include <optional>

#include <wayland-client.hpp>

namespace KODI::WINDOWING::WAYLAND
{

//! Immutable borrowed native handles for a single Kodi presentation surface.
//! The owner remains CWinSystemWayland; consumers must not destroy either handle.
struct WaylandNativeSurfaceSnapshot
{
  wl_display* display{};
  wl_surface* surface{};
  PresentationSurfaceIdentity surfaceIdentity;
  PresentationGeometry geometry;
  std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> graphicsDeviceIdentity;
  uint64_t graphicsDeviceGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return display != nullptr && surface != nullptr && surfaceIdentity.IsValid() &&
           geometry.IsValid() && geometry.generation && geometry.generation->IsValid() &&
           geometry.drawableGeneration && geometry.drawableGeneration->IsValid();
  }
};

} // namespace KODI::WINDOWING::WAYLAND

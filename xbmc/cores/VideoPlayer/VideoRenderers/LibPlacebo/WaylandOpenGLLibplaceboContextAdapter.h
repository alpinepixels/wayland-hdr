/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "OpenGLLibplaceboBackend.h"

#include <optional>

namespace KODI::WINDOWING::WAYLAND
{
class CWinSystemWaylandEGLContextGL;
}

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * OpenGL/window-system boundary. The returned backend context is created only
 * after the window system has issued and admitted its exact context lease.
 */
class CWaylandOpenGLLibplaceboContextAdapter
{
public:
  [[nodiscard]] static std::optional<OpenGLLibplaceboContext> AcquireCurrent(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
      uint64_t expectedGeneration);
};

} // namespace KODI::VIDEO::LIBPLACEBO

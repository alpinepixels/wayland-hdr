/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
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
class CWaylandOpenGLLibplaceboContextAdapter final : public IGraphicsExecutionContextObserver
{
public:
  CWaylandOpenGLLibplaceboContextAdapter(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
      GraphicsExecutionContextIdentity identity);

  [[nodiscard]] GraphicsExecutionContextObservation Observe() const override;

  [[nodiscard]] static std::optional<OpenGLLibplaceboContext> AcquireCurrent(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
      uint64_t expectedGeneration);

private:
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& m_windowSystem;
  GraphicsExecutionContextIdentity m_identity;
};

} // namespace KODI::VIDEO::LIBPLACEBO

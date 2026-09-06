/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "WaylandOpenGLLibplaceboContextAdapter.h"

#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"

#include <EGL/egl.h>

namespace KODI::VIDEO::LIBPLACEBO
{

CWaylandOpenGLLibplaceboContextAdapter::CWaylandOpenGLLibplaceboContextAdapter(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
    GraphicsExecutionContextIdentity identity)
  : m_windowSystem(windowSystem), m_identity(identity)
{
}

GraphicsExecutionContextObservation CWaylandOpenGLLibplaceboContextAdapter::Observe() const
{
  const auto lifetime = m_windowSystem.GetOpenGLContextLifetimeSnapshot();
  if (!lifetime.IsCurrent() || lifetime.generation != m_identity.contextGeneration)
    return {};
  return {m_identity, true};
}

std::optional<OpenGLLibplaceboContext> CWaylandOpenGLLibplaceboContextAdapter::AcquireCurrent(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
    uint64_t expectedGeneration)
{
  auto lease = windowSystem.AcquireOpenGLContextLease(expectedGeneration);
  if (!lease || !lease->IsValid() || lease->Generation() != expectedGeneration)
    return std::nullopt;

  // EGL handles remain at this OpenGL/window-system boundary. They are not
  // copied into generic ownership, resource, completion, or color contracts.
  OpenGLLibplaceboContext context{
      windowSystem.GetEGLDisplay(), windowSystem.GetEGLContext(),
      reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress), lease->Generation()};
  return context.IsValid() ? std::optional<OpenGLLibplaceboContext>{context} : std::nullopt;
}

} // namespace KODI::VIDEO::LIBPLACEBO

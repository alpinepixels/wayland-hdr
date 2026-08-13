/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboBackend.h"

#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

COpenGLLibplaceboBackend::COpenGLLibplaceboBackend(OpenGLLibplaceboContext context,
                                                   OpenGLLibplaceboApi api)
  : m_context(context),
    m_api(api)
{
}

COpenGLLibplaceboBackend::~COpenGLLibplaceboBackend()
{
  Shutdown();
}

bool COpenGLLibplaceboBackend::Initialize()
{
  if (m_opengl != nullptr)
    return Snapshot().IsReady();

  if (!m_context.IsValid() || m_api.createLog == nullptr || m_api.destroyLog == nullptr ||
      m_api.createOpenGL == nullptr || m_api.destroyOpenGL == nullptr)
    return false;

  pl_log log = m_api.createLog(PL_API_VER, nullptr);
  if (log == nullptr)
    return false;

  pl_opengl_params params{};
  params.get_proc_addr = m_context.getProc;
  params.egl_display = m_context.display;
  params.egl_context = m_context.context;

  pl_opengl opengl = m_api.createOpenGL(log, &params);
  if (opengl == nullptr || opengl->gpu == nullptr)
  {
    if (opengl != nullptr)
      m_api.destroyOpenGL(&opengl);
    m_api.destroyLog(&log);
    return false;
  }

  m_log = log;
  m_opengl = opengl;
  m_gpu = opengl->gpu;
  return true;
}

LibplaceboBackendSnapshot COpenGLLibplaceboBackend::Snapshot() const
{
  if (m_log == nullptr || m_opengl == nullptr || m_gpu == nullptr || !m_context.IsValid())
    return {};

  return {
      m_log,
      m_gpu,
      {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, m_context.generation},
      {false, false, true, 0},
      true,
      {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, m_context.generation}};
}

LibplaceboBackendExecutionLease COpenGLLibplaceboBackend::AcquireExecutionLease(
    const GraphicsExecutionContextIdentity& expectedContext,
    const LibplaceboExecutionDomain& expectedDomain) const
{
  const auto snapshot = Snapshot();
  if (!snapshot.IsReady())
    return {{}, {}, LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST};
  if (snapshot.executionContext != expectedContext || snapshot.executionDomain != expectedDomain)
    return {snapshot.executionContext, snapshot.executionDomain,
            LibplaceboExecutionLeaseStatus::STALE_CONTEXT};

  // OpenGL's current-context rule stays private to this provider.  The
  // backend-neutral lease remains valid for the complete render invocation.
  if (eglGetCurrentDisplay() != m_context.display || eglGetCurrentContext() != m_context.context)
    return {snapshot.executionContext, snapshot.executionDomain,
            LibplaceboExecutionLeaseStatus::RETRY_LATER};
  return {snapshot.executionContext, snapshot.executionDomain,
          LibplaceboExecutionLeaseStatus::ACCEPTED};
}

void COpenGLLibplaceboBackend::Shutdown()
{
  pl_opengl opengl = std::exchange(m_opengl, nullptr);
  pl_log log = std::exchange(m_log, nullptr);
  m_gpu = nullptr;

  if (opengl != nullptr)
    m_api.destroyOpenGL(&opengl);
  if (log != nullptr)
    m_api.destroyLog(&log);
}

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboBackend.h"

#include "system_gl.h"
#include "utils/log.h"

#include <cstdlib>
#include <cstring>
#include <utility>

#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <EGL/eglext.h>

namespace KODI::VIDEO::LIBPLACEBO
{

namespace
{
bool FrozenOutputStopRenderDiagnosticEnabled()
{
  return std::getenv("KODI_STAGE5_DIAGNOSTIC_FROZEN_OUTPUT_STOP_RENDER") != nullptr;
}

void LogAndDrainGlErrors(const char* boundary)
{
  if (!FrozenOutputStopRenderDiagnosticEnabled())
    return;
  unsigned int count{};
  GLenum error{};
  while ((error = glGetError()) != GL_NO_ERROR)
  {
    ++count;
    CLog::LogF(LOGDEBUG,
               "STAGE5-FROZEN-OUTPUT gl-error boundary={} ordinal={} error=0x{:x}", boundary,
               count, static_cast<unsigned int>(error));
  }
  if (count == 0)
  {
    CLog::LogF(LOGDEBUG, "STAGE5-FROZEN-OUTPUT gl-error boundary={} error=0x0", boundary);
  }
}

void StandaloneLibplaceboLog(void* /*priv*/, enum pl_log_level level, const char* msg)
{
  int kodiLevel = LOGDEBUG;

  switch (level)
  {
    case PL_LOG_FATAL:
    case PL_LOG_ERR:
      kodiLevel = LOGERROR;
      break;
    case PL_LOG_WARN:
      kodiLevel = LOGWARNING;
      break;
    case PL_LOG_INFO:
      kodiLevel = LOGINFO;
      break;
    default:
      kodiLevel = LOGDEBUG;
      break;
  }

  CLog::Log(kodiLevel, "standalone-libplacebo: {}", msg);
}
} // namespace

LibplaceboBackendCapabilities DefaultOpenGLLibplaceboCapabilities(pl_gpu gpu)
{
  if (gpu == nullptr || !(gpu->import_caps.tex & PL_HANDLE_DMA_BUF))
    return {false, false, true, 0, false, false};

  // v7 exposes modifier support through pl_fmt_has_modifier() for the exact
  // selected fourcc. This broad fact therefore says only that the query path
  // exists; each resource remains subject to exact per-format admission.
  return {true, false, true, PL_MAX_PLANES, true, true};
}

bool DefaultOpenGLExplicitCompletionEvidence(pl_voidfunc_t (*getProc)(const char*))
{
  // Loaded core/ARB_sync entry points prove the active context's completion
  // capability without inferring it from platform, vendor, or version text.
  return getProc != nullptr && getProc("glFenceSync") != nullptr &&
         getProc("glClientWaitSync") != nullptr && getProc("glDeleteSync") != nullptr;
}

ExternalImageDeviceDomainIdentity DefaultOpenGLImportDeviceDomain(EGLDisplay display)
{
  if (display == EGL_NO_DISPLAY)
    return {};

  using QueryDisplayAttrib = EGLBoolean (*)(EGLDisplay, EGLint, EGLAttrib*);
  using QueryDeviceString = const char* (*)(EGLDeviceEXT, EGLint);
  const auto queryDisplayAttrib =
      reinterpret_cast<QueryDisplayAttrib>(eglGetProcAddress("eglQueryDisplayAttribEXT"));
  const auto queryDeviceString =
      reinterpret_cast<QueryDeviceString>(eglGetProcAddress("eglQueryDeviceStringEXT"));
  if (queryDisplayAttrib == nullptr || queryDeviceString == nullptr)
    return {};

  EGLAttrib deviceAttribute{};
  if (queryDisplayAttrib(display, EGL_DEVICE_EXT, &deviceAttribute) != EGL_TRUE ||
      deviceAttribute == 0)
    return {};

  const auto device = reinterpret_cast<EGLDeviceEXT>(deviceAttribute);
  const char* renderNode = queryDeviceString(device, EGL_DRM_RENDER_NODE_FILE_EXT);
  if (renderNode == nullptr || renderNode[0] == '\0')
    return {};

  struct stat nodeStat{};
  if (stat(renderNode, &nodeStat) != 0 || !S_ISCHR(nodeStat.st_mode))
    return {};

  // The render-node major/minor pair is a stable kernel device identity for
  // this process lifetime. The path and EGLDevice pointer stay backend-private.
  const uint64_t majorValue = static_cast<uint64_t>(major(nodeStat.st_rdev));
  const uint64_t minorValue = static_cast<uint64_t>(minor(nodeStat.st_rdev));
  if (majorValue > UINT32_MAX || minorValue > UINT32_MAX)
    return {};
  return {((majorValue + 1U) << 32U) | (minorValue + 1U)};
}

COpenGLLibplaceboBackend::COpenGLLibplaceboBackend(OpenGLLibplaceboContext context,
                                                   OpenGLLibplaceboApi api)
  : m_context(context),
    m_api(api)
{
  if (m_api.hasOpenGLExtension == nullptr)
    m_api.hasOpenGLExtension = pl_opengl_has_ext;
  if (m_api.queryCapabilities == nullptr)
    m_api.queryCapabilities = DefaultOpenGLLibplaceboCapabilities;
  if (m_api.queryExplicitCompletionEvidence == nullptr)
    m_api.queryExplicitCompletionEvidence = DefaultOpenGLExplicitCompletionEvidence;
  if (m_api.queryImportDeviceDomain == nullptr)
    m_api.queryImportDeviceDomain = DefaultOpenGLImportDeviceDomain;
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

  pl_log_params logParams{};
  logParams.log_cb = StandaloneLibplaceboLog;
  logParams.log_level = PL_LOG_DEBUG;

  pl_log log = m_api.createLog(PL_API_VER, &logParams);
  if (log == nullptr)
    return false;

  pl_opengl_params params{};
  params.get_proc_addr = m_context.getProc;
  params.egl_display = m_context.display;
  params.egl_context = m_context.context;

  // libplacebo reports capability-probing failures only at the end of its
  // aggregate probe. In the diagnostic run, prove whether an older Kodi GL
  // error was already pending before that probe without changing normal state.
  LogAndDrainGlErrors("standalone-libplacebo-create-before");
  pl_opengl opengl = m_api.createOpenGL(log, &params);
  LogAndDrainGlErrors("standalone-libplacebo-create-after");
  if (opengl == nullptr || opengl->gpu == nullptr)
  {
    if (opengl != nullptr)
      m_api.destroyOpenGL(&opengl);
    m_api.destroyLog(&log);
    return false;
  }

  const bool hasEglImageStorage =
      m_api.hasOpenGLExtension(opengl, "GL_EXT_EGL_image_storage");
  CLog::Log(LOGDEBUG,
            "standalone-libplacebo: EGL image texture attachment branch={} "
            "extension=GL_EXT_EGL_image_storage present={}",
            hasEglImageStorage ? "EGLImageTargetTexStorageEXT"
                               : "EGLImageTargetTexture2DOES",
            hasEglImageStorage);

  m_log = log;
  m_opengl = opengl;
  m_gpu = opengl->gpu;
  m_importDeviceDomain = m_api.queryImportDeviceDomain(m_context.display);
  return true;
}

LibplaceboBackendSnapshot COpenGLLibplaceboBackend::Snapshot() const
{
  if (m_log == nullptr || m_opengl == nullptr || m_gpu == nullptr || !m_context.IsValid())
    return {};

  auto capabilities = m_api.queryCapabilities(m_gpu);
  capabilities.explicitCompletionEvidence =
      m_api.queryExplicitCompletionEvidence(m_context.getProc);
  return {
      m_log,
      m_gpu,
      {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, m_context.generation},
      capabilities,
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
  m_importDeviceDomain = {};

  if (opengl != nullptr)
    m_api.destroyOpenGL(&opengl);
  if (log != nullptr)
    m_api.destroyLog(&log);
}

} // namespace KODI::VIDEO::LIBPLACEBO

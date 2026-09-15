/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageDeviceDomain.h"
#include "LibplaceboBackend.h"

#include <libplacebo/opengl.h>

#include <EGL/egl.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Generic facts for one current OpenGL/EGL context lifetime. */
struct OpenGLLibplaceboContext
{
  EGLDisplay display{EGL_NO_DISPLAY};
  EGLContext context{EGL_NO_CONTEXT};
  pl_voidfunc_t (*getProc)(const char*){};
  uint64_t generation{};

  [[nodiscard]] bool IsValid() const
  {
    return display != EGL_NO_DISPLAY && context != EGL_NO_CONTEXT && getProc != nullptr &&
           generation != 0;
  }
};

/*!\brief Narrow OpenGL/libplacebo lifetime seam for deterministic backend tests. */
struct OpenGLLibplaceboApi
{
  pl_log (*createLog)(int apiVersion, const pl_log_params* params){pl_log_create};
  void (*destroyLog)(pl_log* log){pl_log_destroy};
  pl_opengl (*createOpenGL)(pl_log log, const pl_opengl_params* params){pl_opengl_create};
  void (*destroyOpenGL)(pl_opengl* opengl){pl_opengl_destroy};
  bool (*hasOpenGLExtension)(pl_opengl opengl, const char* extension){pl_opengl_has_ext};
  LibplaceboBackendCapabilities (*queryCapabilities)(pl_gpu gpu);
  bool (*queryExplicitCompletionEvidence)(pl_voidfunc_t (*getProc)(const char*));
  ExternalImageDeviceDomainIdentity (*queryImportDeviceDomain)(EGLDisplay display);
};

[[nodiscard]] LibplaceboBackendCapabilities DefaultOpenGLLibplaceboCapabilities(pl_gpu gpu);
[[nodiscard]] bool DefaultOpenGLExplicitCompletionEvidence(pl_voidfunc_t (*getProc)(const char*));
[[nodiscard]] ExternalImageDeviceDomainIdentity DefaultOpenGLImportDeviceDomain(EGLDisplay display);

/*!\brief Owns a libplacebo OpenGL wrapper for one exact context lifetime. */
class COpenGLLibplaceboBackend final : public ILibplaceboBackend,
                                       public IExternalImageDeviceDomainProvider
{
public:
  explicit COpenGLLibplaceboBackend(OpenGLLibplaceboContext context, OpenGLLibplaceboApi api = {});
  ~COpenGLLibplaceboBackend() override;

  COpenGLLibplaceboBackend(const COpenGLLibplaceboBackend&) = delete;
  COpenGLLibplaceboBackend& operator=(const COpenGLLibplaceboBackend&) = delete;

  [[nodiscard]] bool Initialize();
  [[nodiscard]] bool BindExecutionDomain(const LibplaceboExecutionDomain& domain);
  [[nodiscard]] LibplaceboBackendSnapshot Snapshot() const override;
  [[nodiscard]] LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& expectedContext,
      const LibplaceboExecutionDomain& expectedDomain) const override;
  [[nodiscard]] ExternalImageDeviceDomainIdentity DeviceDomain() const override
  {
    return m_importDeviceDomain;
  }
  void Shutdown() override;

private:
  OpenGLLibplaceboContext m_context;
  OpenGLLibplaceboApi m_api;
  pl_log m_log{};
  pl_opengl m_opengl{};
  pl_gpu m_gpu{};
  ExternalImageDeviceDomainIdentity m_importDeviceDomain;
  LibplaceboExecutionDomain m_executionDomain;
};

} // namespace KODI::VIDEO::LIBPLACEBO

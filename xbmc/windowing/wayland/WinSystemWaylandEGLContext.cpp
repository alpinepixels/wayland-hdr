/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemWaylandEGLContext.h"

#include "Connection.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <EGL/eglext.h>

extern "C" {
#include <libavutil/pixfmt.h>
}

#ifdef HAVE_LIBPLACEBO
#include <libplacebo/opengl.h>
#include <libplacebo/log.h>
#endif

using namespace KODI::WINDOWING::WAYLAND;
using namespace KODI::WINDOWING::LINUX;

CWinSystemWaylandEGLContext::CWinSystemWaylandEGLContext()
  : CWinSystemEGL{EGL_PLATFORM_WAYLAND_EXT, "EGL_EXT_platform_wayland"}
{}

bool CWinSystemWaylandEGLContext::InitWindowSystemEGL(EGLint renderableType, EGLint apiType)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  CDVDFactoryCodec::ClearHWAccels();
  if (!CWinSystemWaylandImpl::InitWindowSystem())
  {
    return false;
  }

  if (!m_eglContext.CreatePlatformDisplay(GetConnection()->GetDisplay(), GetConnection()->GetDisplay()))
  {
    return false;
  }

  if (!m_eglContext.InitializeDisplay(apiType))
  {
    return false;
  }

  if (!m_eglContext.ChooseConfig(renderableType))
  {
    return false;
  }

  return true;
}

bool CWinSystemWaylandEGLContext::CreateNewWindow(const std::string& name,
                                                  bool fullScreen,
                                                  RESOLUTION_INFO& res)
{
  if (!CWinSystemWaylandImpl::CreateNewWindow(name, fullScreen, res))
  {
    return false;
  }

  if (!CreateContext())
  {
    return false;
  }

  m_nativeWindow = wayland::egl_window_t{GetMainSurface(), GetBufferSize().Width(), GetBufferSize().Height()};

  // CWinSystemWayland::CreateNewWindow sets internal m_bufferSize
  // to the resolution that should be used for the initial surface size
  // - the compositor might want something other than the resolution given
  if (!m_eglContext.CreatePlatformSurface(
          m_nativeWindow.c_ptr(), reinterpret_cast<khronos_uintptr_t>(m_nativeWindow.c_ptr())))
  {
    return false;
  }

  if (!m_eglContext.BindContext())
  {
    return false;
  }

 if (!m_eglContext.BindContext())
  {
    return false;
  }

  OnContextCreated();

  // Never enable the vsync of the EGL implementation, we handle that ourselves
  // in WinSystemWayland
  m_eglContext.SetVSync(false);

  return true;
}

bool CWinSystemWaylandEGLContext::DestroyWindow()
{
  m_eglContext.DestroySurface();
  m_nativeWindow = {};

  return CWinSystemWaylandImpl::DestroyWindow();
}

bool CWinSystemWaylandEGLContext::DestroyWindowSystem()
{
  OnContextDestroying();

  m_eglContext.Destroy();

  return CWinSystemWaylandImpl::DestroyWindowSystem();
}

bool CWinSystemWaylandEGLContext::BindTextureUploadContext()
{
  return m_eglContext.BindTextureUploadContext();
}

bool CWinSystemWaylandEGLContext::UnbindTextureUploadContext()
{
  return m_eglContext.UnbindTextureUploadContext();
}

bool CWinSystemWaylandEGLContext::HasContext()
{
  return m_eglContext.HasContext();
}

bool CWinSystemWaylandEGLContext::SetVideoOutput(const VideoPicture* videoPicture)
{
  const int bitDepth = videoPicture ? videoPicture->colorBits : 8;
  const int transfer = videoPicture ? videoPicture->color_transfer : AVCOL_TRC_UNSPECIFIED;
  const bool hdr = transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67;

  CLog::Log(LOGINFO, "WAYLAND EGL: SetVideoOutput called, bitDepth={}, transfer={}, hdr={}",
            bitDepth, transfer, hdr ? "true" : "false");

  const bool ok =
      hdr ? m_eglContext.ChooseConfig(EGL_OPENGL_BIT, 0, true, 8)
          : m_eglContext.ChooseConfig(EGL_OPENGL_BIT, 0, false, 8);

  CLog::Log(LOGINFO, "WAYLAND EGL: {} ChooseConfig result={}", hdr ? "HDR" : "SDR",
            ok ? "true" : "false");

  if (!ok)
    return true;

  CLog::Log(LOGINFO, "WAYLAND EGL: recreating platform surface for {}", hdr ? "HDR" : "SDR");

  m_eglContext.DestroySurface();

  if (!m_eglContext.CreatePlatformSurface(
          m_nativeWindow.c_ptr(),
          reinterpret_cast<khronos_uintptr_t>(m_nativeWindow.c_ptr()),
          hdr ? EGL_GL_COLORSPACE_BT2020_PQ_EXT : EGL_NONE))
  {
    CLog::Log(LOGERROR, "WAYLAND EGL: failed to create {} platform surface", hdr ? "HDR" : "SDR");
    return false;
  }

  CLog::Log(LOGINFO, "WAYLAND EGL: recreated {} platform surface", hdr ? "HDR" : "SDR");

  if (!m_eglContext.BindContext())
  {
    CLog::Log(LOGERROR, "WAYLAND EGL: failed to bind {} context", hdr ? "HDR" : "SDR");
    return false;
  }

  return true;
}

CSizeInt CWinSystemWaylandEGLContext::GetNativeWindowAttachedSize()
{
  int width, height;
  m_nativeWindow.get_attached_size(width, height);
  return {width, height};
}

void CWinSystemWaylandEGLContext::SetContextSize(CSizeInt size)
{
  // Change EGL surface size if necessary
  if (GetNativeWindowAttachedSize() != size)
  {
    CLog::LogF(LOGDEBUG, "Updating egl_window size to {}x{}", size.Width(), size.Height());
    m_nativeWindow.resize(size.Width(), size.Height(), 0, 0);
  }
}

void CWinSystemWaylandEGLContext::PresentFrame(bool rendered)
{
  PrepareFramePresentation();

  if (rendered)
  {
    if (!m_eglContext.TrySwapBuffers())
    {
      // For now we just hard fail if this fails
      // Theoretically, EGL_CONTEXT_LOST could be handled, but it needs to be checked
      // whether egl implementations actually use it (mesa does not)
      CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
      throw std::runtime_error("eglSwapBuffers failed");
    }
    // eglSwapBuffers() (hopefully) calls commit on the surface and flushes
    // ... well mesa does anyway
  }
  else
  {
    // For presentation feedback: Get notification of the next vblank even
    // when contents did not change
    GetMainSurface().commit();
    // Make sure it reaches the compositor
    GetConnection()->GetDisplay().flush();
  }

  FinishFramePresentation();
}

/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemWaylandEGLContextGL.h"

#include "OptionalsReg.h"
#include "ServiceBroker.h"
#include "cores/RetroPlayer/process/RPProcessInfo.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererDMAOpenGL.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererOpenGL.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"
#include "rendering/gl/GuiCompositeShaderGL.h"
#include "rendering/gl/ScreenshotSurfaceGL.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/BufferObjectFactory.h"
#include "utils/DMAHeapBufferObject.h"
#include "utils/UDMABufferObject.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

#include <chrono>

#include <EGL/eglext.h>

using namespace KODI::WINDOWING::WAYLAND;

void CWinSystemWaylandEGLContextGL::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandEGLContextGL::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandEGLContextGL>();
}

bool CWinSystemWaylandEGLContextGL::InitWindowSystem()
{
  if (!CWinSystemWaylandEGLContext::InitWindowSystemEGL(EGL_OPENGL_BIT, EGL_OPENGL_API))
  {
    return false;
  }

  CLinuxRendererGL::Register();
  RETRO::CRPProcessInfo::RegisterRendererFactory(new RETRO::CRendererFactoryDMAOpenGL);
  RETRO::CRPProcessInfo::RegisterRendererFactory(new RETRO::CRendererFactoryOpenGL);

  bool general, deepColor;
  m_vaapiProxy.reset(WAYLAND::VaapiProxyCreate());
  WAYLAND::VaapiProxyConfig(m_vaapiProxy.get(), GetConnection()->GetDisplay(),
                            m_eglContext.GetEGLDisplay());
  WAYLAND::VAAPIRegisterRenderGL(m_vaapiProxy.get(), general, deepColor);
  if (general)
  {
    WAYLAND::VAAPIRegister(m_vaapiProxy.get(), deepColor);
  }

  CBufferObjectFactory::ClearBufferObjects();
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
  CUDMABufferObject::Register();
#endif
#if defined(HAVE_LINUX_DMA_HEAP)
  CDMAHeapBufferObject::Register();
#endif

  CScreenshotSurfaceGL::Register();

  return true;
}

bool CWinSystemWaylandEGLContextGL::CreateContext()
{
  const EGLint glMajor = 3;
  const EGLint glMinor = 2;

  CEGLAttributesVec contextAttribs;
  contextAttribs.Add({{EGL_CONTEXT_MAJOR_VERSION_KHR, glMajor},
                      {EGL_CONTEXT_MINOR_VERSION_KHR, glMinor},
                      {EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR}});

  if (!m_eglContext.CreateContext(contextAttribs))
  {
    CEGLAttributesVec fallbackContextAttribs;
    fallbackContextAttribs.Add({{EGL_CONTEXT_CLIENT_VERSION, 2}});

    if (!m_eglContext.CreateContext(fallbackContextAttribs))
    {
      CLog::Log(LOGERROR, "EGL context creation failed");
      return false;
    }
    else
    {
      CLog::Log(LOGWARNING, "Your OpenGL drivers do not support OpenGL {}.{} core profile. Kodi will run in compatibility mode, but performance may suffer.", glMajor, glMinor);
    }
  }

  return true;
}

void CWinSystemWaylandEGLContextGL::SetContextSize(CSizeInt size)
{
  CWinSystemWaylandEGLContext::SetContextSize(size);

  // Propagate changed dimensions to render system if necessary
  if (CRenderSystemGL::m_width != size.Width() || CRenderSystemGL::m_height != size.Height())
  {
    CLog::LogF(LOGDEBUG, "Resetting render system to {}x{}", size.Width(), size.Height());
    CRenderSystemGL::ResetRenderSystem(size.Width(), size.Height());
  }
}

void CWinSystemWaylandEGLContextGL::SetVSyncImpl(bool enable)
{
  // Unsupported
}

void CWinSystemWaylandEGLContextGL::PresentRenderImpl(bool rendered)
{
  PresentFrame(rendered);
}

void CWinSystemWaylandEGLContextGL::delete_CVaapiProxy::operator()(CVaapiProxy *p) const
{
  WAYLAND::VaapiProxyDelete(p);
}

static void LibplaceboLog(void* /*priv*/, enum pl_log_level level, const char* msg)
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

  CLog::Log(kodiLevel, "libplacebo: {}", msg);
}

#ifdef HAVE_LIBPLACEBO
void CWinSystemWaylandEGLContextGL::OnContextCreated()
{
  pl_log_params logParams = {};
  logParams.log_cb = LibplaceboLog;
  logParams.log_level = PL_LOG_DEBUG;

  m_placeboLog = pl_log_create(PL_API_VER, &logParams);
  if (!m_placeboLog)
    return;

  pl_opengl_params params = {};
  params.debug = false;
  params.allow_software = true;
  params.get_proc_addr =
      reinterpret_cast<__typeof__(params.get_proc_addr)>(eglGetProcAddress);
  params.egl_display = GetEGLDisplay();
  params.egl_context = GetEGLContext();

  m_placeboGL = pl_opengl_create(m_placeboLog, &params);

  CLog::Log(LOGINFO,
            "LIBPLACEBO: pl_opengl_create {} gpu={}",
            m_placeboGL ? "success" : "failed",
            m_placeboGL ? fmt::ptr(m_placeboGL->gpu) : nullptr);

  if (!m_placeboGL)
    return;

  m_placeboRenderer = pl_renderer_create(m_placeboLog, m_placeboGL->gpu);

  CLog::Log(LOGINFO,
            "LIBPLACEBO: pl_renderer_create {}",
            m_placeboRenderer ? "success" : "failed");
}

void CWinSystemWaylandEGLContextGL::OnContextDestroying()
{
  if (m_placeboRenderer)
    pl_renderer_destroy(&m_placeboRenderer);

  if (m_placeboGL)
    pl_opengl_destroy(&m_placeboGL);

  if (m_placeboLog)
    pl_log_destroy(&m_placeboLog);
}
#endif

bool CWinSystemWaylandEGLContextGL::SetGuiCompositing(int colorTransfer)
{
  m_guiCompositing = (colorTransfer != 0);

  CLog::Log(LOGINFO, "WAYLAND EGL GL: SetGuiCompositing colorTransfer={} enabled={}",
            colorTransfer, m_guiCompositing ? "true" : "false");

  if (m_guiCompositing)
  {
    if (!m_compositeShader)
    {
      std::string defines;
      if (UseLimitedColor())
        defines += "#define KODI_LIMITED_RANGE 1\n";

      m_compositeShader = std::make_unique<CGuiCompositeShaderGL>(defines);
      if (!m_compositeShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "CWinSystemWaylandEGLContextGL: failed to compile GUI composite shader");
        m_compositeShader.reset();
        m_guiCompositing = false;
      }
    }
  }
  else
  {
    m_guiFbo.Cleanup();
    m_guiFboWidth = 0;
    m_guiFboHeight = 0;
    m_compositeShader.reset();
  }

  return m_guiCompositing;
}
bool CWinSystemWaylandEGLContextGL::BeginGuiComposite(bool guiWillRender)
{
  if (!m_guiCompositing)
    return false;

  m_guiWillRender = guiWillRender;

  const CSizeInt size = GetNativeWindowAttachedSize();
  int width = size.Width();
  int height = size.Height();

  if (width <= 0 || height <= 0)
{
  CLog::Log(LOGERROR,
            "CWinSystemWaylandEGLContextGL: invalid GUI FBO size {}x{}",
            width,
            height);
  return false;
}

 if (!m_guiFbo.IsValid() || m_guiFboWidth != width || m_guiFboHeight != height)
{
  m_guiFbo.Cleanup();

  if (!m_guiFbo.Initialize())
  {
    CLog::Log(LOGERROR,
              "CWinSystemWaylandEGLContextGL: failed to create GUI FBO");
    return false;
  }

  if (!m_guiFbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA))
  {
    CLog::Log(LOGERROR,
              "CWinSystemWaylandEGLContextGL: failed to bind GUI FBO texture");
    m_guiFbo.Cleanup();
    return false;
  }

  m_guiFboWidth = width;
  m_guiFboHeight = height;
  m_guiFboClean = false;
}

  if (!guiWillRender)
    return true;

  if (!m_guiFbo.BeginRender())
  {
    CLog::Log(LOGINFO, "WAYLAND EGL GL: GUI FBO BeginRender FAILED");
    return false;
  }

  glViewport(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glScissor(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glDisable(GL_SCISSOR_TEST);

  if (!m_guiFboClean)
  {
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    m_guiFboClean = true;
  }

  return true;
}

void CWinSystemWaylandEGLContextGL::EndGuiComposite()
{
  if (!m_guiCompositing)
    return;

  if (m_guiWillRender)
    m_guiFbo.EndRender();

  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

void CWinSystemWaylandEGLContextGL::CompositeGui()
{
  if (!m_guiFbo.IsValid() || !m_compositeShader)
    return;

  if (m_guiWillRender)
  {
    const bool guiEmpty = (GetGUIElementCount() == 0);

    m_guiFboClean = guiEmpty;

    if (guiEmpty)
      return;
  }
  else if (m_guiFboClean)
  {
    return;
  }

  GLint previousViewport[4] = {};
  glGetIntegerv(GL_VIEWPORT, previousViewport);

  GLint previousScissorBox[4] = {};
  glGetIntegerv(GL_SCISSOR_BOX, previousScissorBox);
  const GLboolean previousScissorEnabled = glIsEnabled(GL_SCISSOR_TEST);

  glViewport(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glScissor(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glDisable(GL_SCISSOR_TEST);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());

  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  // set up orthographic projection (screen coords, Y-down)
  float w = static_cast<float>(m_guiFboWidth);
  float h = static_cast<float>(m_guiFboHeight);

  GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, 1.0f, 0, 1};

  m_compositeShader->SetProjection(proj);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto guiSdrPeak = KODI::WINDOWING::ResolveGuiSdrPeakLuminance(
      settings->GetBool(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE), std::nullopt,
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE));
  if (!m_guiSdrPeakDiagnostic || *m_guiSdrPeakDiagnostic != guiSdrPeak)
  {
    const char* source = guiSdrPeak.source == KODI::WINDOWING::GuiSdrPeakSource::SYSTEM ? "system"
                         : guiSdrPeak.source == KODI::WINDOWING::GuiSdrPeakSource::USER_SETTING
                             ? "user-setting"
                             : "fallback";
    CLog::Log(LOGDEBUG, "WAYLAND-HDR-GUI-PEAK nits={} normalizedPq={} source={}", guiSdrPeak.nits,
              guiSdrPeak.normalizedPq, source);
    m_guiSdrPeakDiagnostic = guiSdrPeak;
  }
  m_compositeShader->SetSdrPeak(guiSdrPeak.normalizedPq);
  m_compositeShader->Enable();

  GLint posLoc = m_compositeShader->GetPosLoc();
  GLint texLoc = m_compositeShader->GetTexLoc();

  GLfloat vert[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};

  GLfloat tex[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};

  GLubyte idx[4] = {0, 1, 3, 2};

  GLuint vbo[3];
  glGenBuffers(3, vbo);

  glBindBuffer(GL_ARRAY_BUFFER, vbo[0]);
  glBufferData(GL_ARRAY_BUFFER, sizeof(vert), vert, GL_STREAM_DRAW);
  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, 0, 0);
  glEnableVertexAttribArray(posLoc);

  glBindBuffer(GL_ARRAY_BUFFER, vbo[1]);
  glBufferData(GL_ARRAY_BUFFER, sizeof(tex), tex, GL_STREAM_DRAW);
  glVertexAttribPointer(texLoc, 2, GL_FLOAT, GL_FALSE, 0, 0);
  glEnableVertexAttribArray(texLoc);

  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, vbo[2]);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STREAM_DRAW);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, 0);

  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(texLoc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

  glDeleteBuffers(3, vbo);

  m_compositeShader->Disable();

  glDisable(GL_BLEND);
  glBindTexture(GL_TEXTURE_2D, 0);

  if (previousScissorEnabled == GL_TRUE)
  {
    glEnable(GL_SCISSOR_TEST);
    glScissor(previousScissorBox[0], previousScissorBox[1], previousScissorBox[2],
              previousScissorBox[3]);
  }
else
{
  glDisable(GL_SCISSOR_TEST);
}

glViewport(previousViewport[0],
           previousViewport[1],
           previousViewport[2],
           previousViewport[3]);
}

/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemWaylandEGLContext.h"

#include <algorithm>
#include <limits>

#include "Connection.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <vector>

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

namespace
{
class CNativeWaylandEglInventoryApi final : public IWaylandEglInventoryApi
{
public:
  explicit CNativeWaylandEglInventoryApi(EGLDisplay display) : m_display(display) {}

  uint32_t GetError() override { return eglGetError(); }

  const char* QueryString(uint32_t name) override
  {
    return eglQueryString(m_display, static_cast<EGLint>(name));
  }

  bool GetConfigs(ConfigHandle* configs, int capacity, int& count) override
  {
    EGLint eglCount{count};
    if (!configs)
    {
      const bool success = eglGetConfigs(m_display, nullptr, 0, &eglCount) == EGL_TRUE;
      count = eglCount;
      return success;
    }

    std::vector<EGLConfig> eglConfigs(static_cast<std::size_t>(capacity));
    const bool success =
        eglGetConfigs(m_display, eglConfigs.data(), capacity, &eglCount) == EGL_TRUE;
    count = eglCount;
    if (success)
    {
      for (int index = 0; index < eglCount && index < capacity; ++index)
        configs[index] = reinterpret_cast<ConfigHandle>(eglConfigs[index]);
    }
    return success;
  }

  bool GetConfigAttrib(ConfigHandle config, uint32_t attribute, int& value) override
  {
    EGLint eglValue{0};
    const bool success = eglGetConfigAttrib(m_display, reinterpret_cast<EGLConfig>(config),
                                            static_cast<EGLint>(attribute), &eglValue) == EGL_TRUE;
    value = eglValue;
    return success;
  }

private:
  EGLDisplay m_display{EGL_NO_DISPLAY};
};
} // namespace

CWinSystemWaylandEGLContext::CWinSystemWaylandEGLContext()
  : CWinSystemEGL{EGL_PLATFORM_WAYLAND_EXT, "EGL_EXT_platform_wayland"}
{}

std::optional<uint8_t>
CWinSystemWaylandEGLContext::ResolveOutputPreparationSurfaceChannelDepth(
    const std::function<bool(EGLint attribute, EGLint& value)>& query)
{
  EGLint red = 0;
  EGLint green = 0;
  EGLint blue = 0;
  if (!query(EGL_RED_SIZE, red) || !query(EGL_GREEN_SIZE, green) ||
      !query(EGL_BLUE_SIZE, blue))
  {
    return std::nullopt;
  }

  constexpr EGLint maxDepth = std::numeric_limits<uint8_t>::max();
  if (red <= 0 || green <= 0 || blue <= 0 || red > maxDepth ||
      green > maxDepth || blue > maxDepth)
  {
    return std::nullopt;
  }

  return static_cast<uint8_t>(std::min({red, green, blue}));
}


KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
CWinSystemWaylandEGLContext::GetOutputPreparationSurfaceSnapshot() const
{
  return m_outputPreparationSurfaceOwner.GetSnapshot();
}

void CWinSystemWaylandEGLContext::BeginOutputPreparationSurfaceLifetime(
    KODI::VIDEO::OutputSurfaceEncoding encoding)
{
  const auto result = m_outputPreparationSurfaceOwner.BeginPhysicalLifetime(encoding);
  if (result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
      result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL: failed to begin output-preparation surface lifetime");
  }
}

void CWinSystemWaylandEGLContext::PublishOutputPreparationSurfaceAvailable(
    KODI::VIDEO::OutputSurfaceEncoding encoding,
    bool hdr)
{
  const EGLDisplay display = m_eglContext.GetEGLDisplay();
  const EGLConfig config = m_eglContext.GetEGLConfig(hdr);
  const auto channelDepth = ResolveOutputPreparationSurfaceChannelDepth(
      [display, config](EGLint attribute, EGLint& value)
      {
        return display != EGL_NO_DISPLAY && config != EGLConfig{} &&
               eglGetConfigAttrib(display, config, attribute, &value) == EGL_TRUE;
      });
  if (!channelDepth)
  {
    CLog::Log(LOGWARNING,
              "WAYLAND EGL: active surface exists but selected config depth is unavailable");
    return;
  }

  const auto range = UseLimitedColor() ? KODI::VIDEO::OutputColorRange::LIMITED
                                       : KODI::VIDEO::OutputColorRange::FULL;
  const auto result = m_outputPreparationSurfaceOwner.PublishAvailable(
      encoding,
      *channelDepth,
      range,
      KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED);
  if (result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
      result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL: failed to publish active output-preparation surface");
  }
}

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

  const auto displayLifetime = m_eglContext.GetDisplayLifetimeSnapshot();
  const auto lifetime = m_eglSurfaceCapabilities.BeginDisplayLifetime(displayLifetime.generation);
  if (displayLifetime.status == CEGLContextUtils::DisplayLifetimeStatus::ACTIVE &&
      lifetime.status == WaylandEglSurfaceCapabilityUpdateStatus::UPDATED)
  {
    m_eglDisplayGeneration = lifetime.displayGeneration;
    WaylandEglSurfaceCapabilityUpdateStatus probeStatus{
        WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY};
    const auto inventory = m_eglContext.QueryDisplay<WaylandEglSurfaceInventory>(
        m_eglDisplayGeneration,
        [renderableType](EGLDisplay display)
        {
          CNativeWaylandEglInventoryApi api{display};
          const CWaylandEglInventoryQuery query{api, static_cast<uint32_t>(renderableType),
                                                EGL_SUCCESS};
          return query.Query();
        });
    if (inventory)
    {
      probeStatus = m_eglSurfaceCapabilities.PublishInventory(m_eglDisplayGeneration, *inventory);
    }
    if (probeStatus != WaylandEglSurfaceCapabilityUpdateStatus::UPDATED &&
        probeStatus != WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED)
    {
      const auto publication = m_eglSurfaceCapabilities.GetPublication();
      CLog::Log(LOGWARNING,
                "WAYLAND EGL capability inventory failed: status={} operation={} eglError={:#x}",
                static_cast<int>(probeStatus), static_cast<int>(publication.queryFailure.operation),
                publication.queryFailure.eglError);
    }
  }
  else if (lifetime.status == WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD)
    return false;

  if (!m_eglContext.ChooseConfig(renderableType))
  {
    ResetEglSurfaceCapabilities();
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

  BeginOutputPreparationSurfaceLifetime(
      KODI::VIDEO::OutputSurfaceEncoding::SDR);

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
  PublishOutputPreparationSurfaceAvailable(
      KODI::VIDEO::OutputSurfaceEncoding::SDR, false);

  // Never enable the vsync of the EGL implementation, we handle that ourselves
  // in WinSystemWayland
  m_eglContext.SetVSync(false);

  return true;
}

bool CWinSystemWaylandEGLContext::DestroyWindow()
{
  // Revoke output authority and retire exact current-context GUI resources
  // before unbinding the EGL surface or closing Wayland owner admission.
  if (!PrepareWaylandWindowDestruction())
    return false;
  if (!m_eglContext.DestroySurface())
    return false;
  static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());
  m_nativeWindow = {};

  CompleteWaylandWindowDestruction();
  return true;
}

bool CWinSystemWaylandEGLContext::DestroyWindowSystem()
{
  if (m_eglContext.GetEGLDisplay() != EGL_NO_DISPLAY && !m_eglSurfaceCapabilities.IsOwnerThread())
  {
    CLog::Log(LOGERROR, "WAYLAND-QUIESCENCE destruction=FAILED stage=EGL_OWNER_THREAD");
    return false;
  }

  OnContextDestroying();
  static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());

  ResetEglSurfaceCapabilities();
  const auto destroyStatus = m_eglContext.Destroy();
  if (!CEGLContextUtils::IsCompleteDestroyResult(destroyStatus))
  {
    CLog::Log(LOGERROR, "WAYLAND-QUIESCENCE destruction=FAILED stage=EGL_DESTROY status={}",
              static_cast<int>(destroyStatus));
    return false;
  }

  return CWinSystemWaylandImpl::DestroyWindowSystem();
}

WaylandEglSurfaceCapabilityPublication CWinSystemWaylandEGLContext::GetEglSurfaceCapabilities()
    const
{
  auto publication = m_eglSurfaceCapabilities.GetPublication();
  const auto lifetime = m_eglContext.GetDisplayLifetimeSnapshot();
  if (lifetime.status != CEGLContextUtils::DisplayLifetimeStatus::ACTIVE)
    publication.fault = WaylandEglSurfaceCapabilityFault::DISPLAY_UNAVAILABLE;
  else if (publication.activeDisplayGeneration != lifetime.generation)
    publication.fault = WaylandEglSurfaceCapabilityFault::STALE_DISPLAY_LIFETIME;
  return publication;
}

WaylandEglSurfaceCapabilityUpdateStatus CWinSystemWaylandEGLContext::ResetEglSurfaceCapabilities()
{
  if (m_eglDisplayGeneration != 0)
  {
    const auto status = m_eglSurfaceCapabilities.ResetDisplay(m_eglDisplayGeneration);
    if (status == WaylandEglSurfaceCapabilityUpdateStatus::UPDATED ||
        status == WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED)
      m_eglDisplayGeneration = 0;
    return status;
  }
  return WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED;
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
  const auto surfaceEncoding = hdr ? KODI::VIDEO::OutputSurfaceEncoding::PQ
                                   : KODI::VIDEO::OutputSurfaceEncoding::SDR;

  CLog::Log(LOGINFO, "WAYLAND EGL: SetVideoOutput called, bitDepth={}, transfer={}, hdr={}",
            bitDepth, transfer, hdr ? "true" : "false");

  const bool ok =
      hdr ? m_eglContext.ChooseConfig(EGL_OPENGL_BIT, 0, true, 8)
          : m_eglContext.ChooseConfig(EGL_OPENGL_BIT, 0, false, 8);

  CLog::Log(LOGINFO, "WAYLAND EGL: {} ChooseConfig result={}", hdr ? "HDR" : "SDR",
            ok ? "true" : "false");

  if (!ok)
    return false;

  CLog::Log(LOGINFO, "WAYLAND EGL: recreating platform surface for {}", hdr ? "HDR" : "SDR");

  if (!m_eglContext.DestroySurface())
    return false;

  BeginOutputPreparationSurfaceLifetime(surfaceEncoding);
  QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);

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

  PublishOutputPreparationSurfaceAvailable(surfaceEncoding, hdr);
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

/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "EGLUtils.h"

#include "ServiceBroker.h"
#include "StringUtils.h"
#include "guilib/IDirtyRegionSolver.h"
#include "log.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/Geometry.h"
#include "utils/Map.h"

#include <limits>
#include <mutex>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglplatform.h>

namespace
{

#define X(VAL) std::make_pair(VAL, #VAL)
constexpr auto eglAttributes = make_map<EGLint, std::string_view>({
    // please keep attributes in accordance to:
    // https://www.khronos.org/registry/EGL/sdk/docs/man/html/eglGetConfigAttrib.xhtml
    X(EGL_ALPHA_SIZE),
    X(EGL_ALPHA_MASK_SIZE),
    X(EGL_BIND_TO_TEXTURE_RGB),
    X(EGL_BIND_TO_TEXTURE_RGBA),
    X(EGL_BLUE_SIZE),
    X(EGL_BUFFER_SIZE),
    X(EGL_COLOR_BUFFER_TYPE),
    X(EGL_CONFIG_CAVEAT),
    X(EGL_CONFIG_ID),
    X(EGL_CONFORMANT),
    X(EGL_DEPTH_SIZE),
    X(EGL_GREEN_SIZE),
    X(EGL_LEVEL),
    X(EGL_LUMINANCE_SIZE),
    X(EGL_MAX_PBUFFER_WIDTH),
    X(EGL_MAX_PBUFFER_HEIGHT),
    X(EGL_MAX_PBUFFER_PIXELS),
    X(EGL_MAX_SWAP_INTERVAL),
    X(EGL_MIN_SWAP_INTERVAL),
    X(EGL_NATIVE_RENDERABLE),
    X(EGL_NATIVE_VISUAL_ID),
    X(EGL_NATIVE_VISUAL_TYPE),
    X(EGL_RED_SIZE),
    X(EGL_RENDERABLE_TYPE),
    X(EGL_SAMPLE_BUFFERS),
    X(EGL_SAMPLES),
    X(EGL_STENCIL_SIZE),
    X(EGL_SURFACE_TYPE),
    X(EGL_TRANSPARENT_TYPE),
    X(EGL_TRANSPARENT_RED_VALUE),
    X(EGL_TRANSPARENT_GREEN_VALUE),
    X(EGL_TRANSPARENT_BLUE_VALUE),
});

constexpr auto eglErrors = make_map<EGLenum, std::string_view>({
    // please keep errors in accordance to:
    // https://www.khronos.org/registry/EGL/sdk/docs/man/html/eglGetError.xhtml
    X(EGL_SUCCESS),
    X(EGL_NOT_INITIALIZED),
    X(EGL_BAD_ACCESS),
    X(EGL_BAD_ALLOC),
    X(EGL_BAD_ATTRIBUTE),
    X(EGL_BAD_CONFIG),
    X(EGL_BAD_CONTEXT),
    X(EGL_BAD_CURRENT_SURFACE),
    X(EGL_BAD_DISPLAY),
    X(EGL_BAD_MATCH),
    X(EGL_BAD_NATIVE_PIXMAP),
    X(EGL_BAD_NATIVE_WINDOW),
    X(EGL_BAD_PARAMETER),
    X(EGL_BAD_SURFACE),
    X(EGL_CONTEXT_LOST),
});

constexpr auto eglErrorType = make_map<EGLint, std::string_view>({
    X(EGL_DEBUG_MSG_CRITICAL_KHR),
    X(EGL_DEBUG_MSG_ERROR_KHR),
    X(EGL_DEBUG_MSG_WARN_KHR),
    X(EGL_DEBUG_MSG_INFO_KHR),
});
#undef X

} // namespace

EGLPlatformSurfaceAttributes BuildEGLPlatformSurfaceAttributes(
    EGLint colorSpace,
    bool hasKhrGlColorspace,
    bool hasExtBt2020PqColorspace)
{
  if (colorSpace == EGL_NONE)
    return {EGLPlatformSurfaceAttributeStatus::SUPPORTED, {EGL_NONE, EGL_NONE, EGL_NONE}};

  // EGL_GL_COLORSPACE_KHR is a create-window-surface attribute key, not an
  // EGLConfig attribute. The PQ value is legal only when both extensions are
  // advertised by this EGLDisplay.
  if (colorSpace != EGL_GL_COLORSPACE_BT2020_PQ_EXT || !hasKhrGlColorspace ||
      !hasExtBt2020PqColorspace)
  {
    return {};
  }

  return {EGLPlatformSurfaceAttributeStatus::SUPPORTED,
          {EGL_GL_COLORSPACE_KHR, EGL_GL_COLORSPACE_BT2020_PQ_EXT, EGL_NONE}};
}

void EglErrorCallback(EGLenum error,
                      const char* command,
                      EGLint messageType,
                      EGLLabelKHR threadLabel,
                      EGLLabelKHR objectLabel,
                      const char* message)
{
  const std::string_view errorStr = eglErrors.get(error).value_or("");
  const std::string_view typeStr = eglErrorType.get(messageType).value_or("");

  CLog::Log(LOGDEBUG, "EGL Debugging:\nError: {}\nCommand: {}\nType: {}\nMessage: {}", errorStr,
            command, typeStr, message ? message : "");
}

std::set<std::string> CEGLUtils::GetClientExtensions()
{
  const char* extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
  if (!extensions)
  {
    return {};
  }
  std::set<std::string> result;
  StringUtils::SplitTo(std::inserter(result, result.begin()), extensions, " ");
  return result;
}

std::set<std::string> CEGLUtils::GetExtensions(EGLDisplay eglDisplay)
{
  const char* extensions = eglQueryString(eglDisplay, EGL_EXTENSIONS);
  if (!extensions)
  {
    throw std::runtime_error("Could not query EGL for extensions");
  }
  std::set<std::string> result;
  StringUtils::SplitTo(std::inserter(result, result.begin()), extensions, " ");
  return result;
}

bool CEGLUtils::HasExtension(EGLDisplay eglDisplay, const std::string& name)
{
  auto exts = GetExtensions(eglDisplay);
  return (exts.contains(name));
}

bool CEGLUtils::HasClientExtension(const std::string& name)
{
  auto exts = GetClientExtensions();
  return (exts.contains(name));
}

void CEGLUtils::Log(int logLevel, const std::string& what)
{
  EGLenum error = eglGetError();
  std::string errorStr = StringUtils::Format("{:#04X}", error);

  auto eglError = eglErrors.find(error);
  if (eglError != eglErrors.end())
  {
    errorStr = eglError->second;
  }

  CLog::Log(logLevel, "{} ({})", what, errorStr);
}

CEGLContextUtils::CEGLContextUtils(EGLenum platform, std::string const& platformExtension)
: m_platform{platform}
{
  if (CEGLUtils::HasClientExtension("EGL_KHR_debug"))
  {
    auto eglDebugMessageControl = CEGLUtils::GetRequiredProcAddress<PFNEGLDEBUGMESSAGECONTROLKHRPROC>("eglDebugMessageControlKHR");

    EGLAttrib eglDebugAttribs[] = {EGL_DEBUG_MSG_CRITICAL_KHR, EGL_TRUE,
                                   EGL_DEBUG_MSG_ERROR_KHR, EGL_TRUE,
                                   EGL_DEBUG_MSG_WARN_KHR, EGL_TRUE,
                                   EGL_DEBUG_MSG_INFO_KHR, EGL_TRUE,
                                   EGL_NONE};

    eglDebugMessageControl(EglErrorCallback, eglDebugAttribs);
  }

  m_platformSupported = CEGLUtils::HasClientExtension("EGL_EXT_platform_base") &&
                        CEGLUtils::HasClientExtension(platformExtension);
}

bool CEGLContextUtils::IsPlatformSupported() const
{
  return m_platformSupported;
}

CEGLContextUtils::~CEGLContextUtils()
{
  const auto status = Destroy();
  if (!IsCompleteDestroyResult(status))
  {
    CLog::Log(LOGERROR, "EGL cleanup deferred after owner destruction, status={}",
              static_cast<int>(status));
    TransferCleanupOwnership();
    // Retry once on the EGL owner thread. Persistent driver failures remain explicitly owned by
    // the process-lifetime registry instead of being cleared or terminating Kodi.
    RetryDeferredCleanup();
  }
}

namespace
{
struct DeferredEglCleanup
{
  EGLDisplay display{EGL_NO_DISPLAY};
  EGLSurface surface{EGL_NO_SURFACE};
  EGLContext context{EGL_NO_CONTEXT};
  EGLContext uploadContext{EGL_NO_CONTEXT};
  std::function<EGLBoolean(EGLDisplay)> terminate;
  std::function<EGLBoolean(EGLDisplay, EGLSurface, EGLSurface, EGLContext)> makeCurrent;
  std::function<EGLBoolean(EGLDisplay, EGLContext)> destroyContext;
  std::function<EGLBoolean(EGLDisplay, EGLSurface)> destroySurface;
  std::function<bool()> canCleanup;
};

std::mutex& DeferredEglCleanupMutex()
{
  static auto* mutex = new std::mutex;
  return *mutex;
}

std::vector<DeferredEglCleanup>& DeferredEglCleanups()
{
  // The registry deliberately outlives window-system owners. Entries retain exact EGL ownership
  // after a driver refuses cleanup; they are never converted into apparent successful teardown.
  static auto* cleanups = new std::vector<DeferredEglCleanup>;
  return *cleanups;
}
} // namespace

void CEGLContextUtils::TransferCleanupOwnership()
{
  if (m_eglDisplay == EGL_NO_DISPLAY && m_eglSurface == EGL_NO_SURFACE &&
      m_eglContext == EGL_NO_CONTEXT && m_eglUploadContext == EGL_NO_CONTEXT)
    return;

  std::scoped_lock lock(DeferredEglCleanupMutex());
  const std::weak_ptr lifetime{m_displayLifetimeState};
  DeferredEglCleanups().push_back({m_eglDisplay, m_eglSurface, m_eglContext, m_eglUploadContext,
                                   std::move(m_terminateDisplay), std::move(m_makeCurrent),
                                   std::move(m_destroyContext), std::move(m_destroySurface),
                                   [lifetime]
                                   {
                                     const auto state = lifetime.lock();
                                     if (!state)
                                       return true;
                                     std::scoped_lock stateLock(state->mutex);
                                     return state->activeQueries == 0;
                                   }});
  m_eglDisplay = EGL_NO_DISPLAY;
  m_eglSurface = EGL_NO_SURFACE;
  m_eglContext = EGL_NO_CONTEXT;
  m_eglUploadContext = EGL_NO_CONTEXT;
}

void CEGLContextUtils::RetryDeferredCleanup()
{
  std::scoped_lock lock(DeferredEglCleanupMutex());
  auto& cleanups = DeferredEglCleanups();
  for (auto cleanup = cleanups.begin(); cleanup != cleanups.end();)
  {
    if (!cleanup->canCleanup())
    {
      ++cleanup;
      continue;
    }

    if (cleanup->context != EGL_NO_CONTEXT)
    {
      if (cleanup->makeCurrent(cleanup->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) !=
              EGL_TRUE ||
          cleanup->destroyContext(cleanup->display, cleanup->context) != EGL_TRUE)
      {
        ++cleanup;
        continue;
      }
      cleanup->context = EGL_NO_CONTEXT;
    }
    if (cleanup->uploadContext != EGL_NO_CONTEXT)
    {
      if (cleanup->destroyContext(cleanup->display, cleanup->uploadContext) != EGL_TRUE)
      {
        ++cleanup;
        continue;
      }
      cleanup->uploadContext = EGL_NO_CONTEXT;
    }
    if (cleanup->surface != EGL_NO_SURFACE)
    {
      if (cleanup->makeCurrent(cleanup->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) !=
              EGL_TRUE ||
          cleanup->destroySurface(cleanup->display, cleanup->surface) != EGL_TRUE)
      {
        ++cleanup;
        continue;
      }
      cleanup->surface = EGL_NO_SURFACE;
    }
    if (cleanup->display != EGL_NO_DISPLAY && cleanup->terminate(cleanup->display) != EGL_TRUE)
    {
      ++cleanup;
      continue;
    }
    cleanup = cleanups.erase(cleanup);
  }
}

std::size_t CEGLContextUtils::DeferredCleanupCountForTest()
{
  std::scoped_lock lock(DeferredEglCleanupMutex());
  return DeferredEglCleanups().size();
}

void CEGLContextUtils::RecordCleanupFailure(DisplayLifetimeOperationStatus status)
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  m_displayLifetimeState->status = DisplayLifetimeStatus::TERMINAL_FAULT;
  m_displayLifetimeState->activeGeneration = 0;
  m_displayLifetimeState->lastFailure = status;
}

bool CEGLContextUtils::CreateDisplay(EGLNativeDisplayType nativeDisplay)
{
  {
    std::scoped_lock lock(m_displayLifetimeState->mutex);
    if (m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINATING ||
        m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINAL_FAULT)
      return false;
  }
  if (m_eglDisplay != EGL_NO_DISPLAY)
  {
    throw std::logic_error("Do not call CreateDisplay when display has already been created");
  }

  m_eglDisplay = eglGetDisplay(nativeDisplay);
  if (m_eglDisplay == EGL_NO_DISPLAY)
  {
    CEGLUtils::Log(LOGERROR, "failed to get EGL display");
    return false;
  }

  return true;
}

bool CEGLContextUtils::CreatePlatformDisplay(void* nativeDisplay, EGLNativeDisplayType nativeDisplayLegacy)
{
  {
    std::scoped_lock lock(m_displayLifetimeState->mutex);
    if (m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINATING ||
        m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINAL_FAULT)
      return false;
  }
  if (m_eglDisplay != EGL_NO_DISPLAY)
  {
    throw std::logic_error("Do not call CreateDisplay when display has already been created");
  }

#if defined(EGL_EXT_platform_base)
  if (IsPlatformSupported())
  {
    // Theoretically it is possible to use eglGetDisplay() and eglCreateWindowSurface,
    // but then the EGL library basically has to guess which platform we want
    // if it supports multiple which is usually the case -
    // it's better and safer to make it explicit

    auto getPlatformDisplayEXT = CEGLUtils::GetRequiredProcAddress<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
    m_eglDisplay = getPlatformDisplayEXT(m_platform, nativeDisplay, nullptr);

    if (m_eglDisplay == EGL_NO_DISPLAY && m_eglSurface == EGL_NO_SURFACE &&
        m_eglContext == EGL_NO_CONTEXT && m_eglUploadContext == EGL_NO_CONTEXT)
    {
      CEGLUtils::Log(LOGERROR, "failed to get platform display");
      return false;
    }
  }
#endif

  if (m_eglDisplay == EGL_NO_DISPLAY)
  {
    return CreateDisplay(nativeDisplayLegacy);
  }

  return true;
}

bool CEGLContextUtils::InitializeDisplay(EGLint renderingApi)
{
  {
    std::scoped_lock lock(m_displayLifetimeState->mutex);
    if (m_displayLifetimeState->status == DisplayLifetimeStatus::ACTIVE ||
        m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINATING ||
        m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINAL_FAULT)
      return false;
  }
  if (!eglInitialize(m_eglDisplay, nullptr, nullptr))
  {
    CEGLUtils::Log(LOGERROR, "failed to initialize EGL display");
    const auto cleanup = Destroy();
    if (!IsCompleteDestroyResult(cleanup))
      CLog::Log(LOGERROR, "EGL initialization cleanup failed, status={}",
                static_cast<int>(cleanup));
    return false;
  }

  const char* value;
  value = eglQueryString(m_eglDisplay, EGL_VERSION);
  CLog::Log(LOGINFO, "EGL_VERSION = {}", value ? value : "NULL");

  value = eglQueryString(m_eglDisplay, EGL_VENDOR);
  CLog::Log(LOGINFO, "EGL_VENDOR = {}", value ? value : "NULL");

  value = eglQueryString(m_eglDisplay, EGL_EXTENSIONS);
  CLog::Log(LOGINFO, "EGL_EXTENSIONS = {}", value ? value : "NULL");

  value = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
  CLog::Log(LOGINFO, "EGL_CLIENT_EXTENSIONS = {}", value ? value : "NULL");

  if (eglBindAPI(renderingApi) != EGL_TRUE)
  {
    CEGLUtils::Log(LOGERROR, "failed to bind EGL API");
    const auto cleanup = Destroy();
    if (!IsCompleteDestroyResult(cleanup))
      CLog::Log(LOGERROR, "EGL API binding cleanup failed, status={}", static_cast<int>(cleanup));
    return false;
  }

  if (!ActivateDisplayLifetime())
  {
    CEGLUtils::Log(LOGERROR, "failed to allocate EGL display lifetime generation");
    const auto cleanup = Destroy();
    if (!IsCompleteDestroyResult(cleanup))
      CLog::Log(LOGERROR, "EGL lifetime cleanup failed, status={}", static_cast<int>(cleanup));
    return false;
  }

  return true;
}

bool CEGLContextUtils::ActivateDisplayLifetime()
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  if (m_eglDisplay == EGL_NO_DISPLAY ||
      m_displayLifetimeState->status == DisplayLifetimeStatus::ACTIVE ||
      m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINATING)
    return false;
  if (m_displayLifetimeState->lastGeneration == std::numeric_limits<uint64_t>::max())
  {
    m_displayLifetimeState->status = DisplayLifetimeStatus::GENERATION_EXHAUSTED;
    m_displayLifetimeState->lastFailure = DisplayLifetimeOperationStatus::GENERATION_EXHAUSTED;
    return false;
  }

  m_displayLifetimeState->activeGeneration = ++m_displayLifetimeState->lastGeneration;
  m_displayLifetimeState->status = DisplayLifetimeStatus::ACTIVE;
  m_displayLifetimeState->lastFailure = DisplayLifetimeOperationStatus::SUCCESS;
  return true;
}

CEGLContextUtils::DisplayLifetimeSnapshot CEGLContextUtils::GetDisplayLifetimeSnapshot() const
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  return {m_displayLifetimeState->status, m_displayLifetimeState->activeGeneration};
}

CEGLContextUtils::DisplayLifetimeOperationStatus CEGLContextUtils::GetLastDestroyStatus() const
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  return m_displayLifetimeState->lastFailure;
}

bool CEGLContextUtils::IsDisplayOperational() const
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  return m_displayLifetimeState->status == DisplayLifetimeStatus::ACTIVE &&
         m_eglDisplay != EGL_NO_DISPLAY;
}

CEGLContextUtils::DisplayReadLease CEGLContextUtils::AcquireDisplayReadLease(
    uint64_t expectedGeneration) const
{
  std::scoped_lock lock(m_displayLifetimeState->mutex);
  if (m_displayLifetimeState->status != DisplayLifetimeStatus::ACTIVE ||
      m_eglDisplay == EGL_NO_DISPLAY)
  {
    return {m_displayLifetimeState, EGL_NO_DISPLAY, 0, m_displayLifetimeState->status};
  }
  if (expectedGeneration == 0 || expectedGeneration != m_displayLifetimeState->activeGeneration)
  {
    return {m_displayLifetimeState, EGL_NO_DISPLAY, m_displayLifetimeState->activeGeneration,
            DisplayLifetimeStatus::STALE_GENERATION};
  }
  ++m_displayLifetimeState->activeQueries;
  ++m_displayLifetimeState->threadQueries[std::this_thread::get_id()];
  return {m_displayLifetimeState, m_eglDisplay, m_displayLifetimeState->activeGeneration,
          DisplayLifetimeStatus::ACTIVE};
}

CEGLContextUtils::DisplayReadLease::DisplayReadLease(DisplayReadLease&& other) noexcept
  : m_state(std::move(other.m_state)),
    m_display(other.m_display),
    m_generation(other.m_generation),
    m_status(other.m_status),
    m_ownerThread(other.m_ownerThread)
{
  other.m_display = EGL_NO_DISPLAY;
  other.m_generation = 0;
  other.m_status = DisplayLifetimeStatus::INACTIVE;
  other.m_ownerThread = {};
}

CEGLContextUtils::DisplayReadLease& CEGLContextUtils::DisplayReadLease::operator=(
    DisplayReadLease&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_state = std::move(other.m_state);
    m_display = other.m_display;
    m_generation = other.m_generation;
    m_status = other.m_status;
    m_ownerThread = other.m_ownerThread;
    other.m_display = EGL_NO_DISPLAY;
    other.m_generation = 0;
    other.m_status = DisplayLifetimeStatus::INACTIVE;
    other.m_ownerThread = {};
  }
  return *this;
}

CEGLContextUtils::DisplayReadLease::~DisplayReadLease()
{
  Release();
}

void CEGLContextUtils::DisplayReadLease::Release()
{
  if (!m_state || m_display == EGL_NO_DISPLAY)
    return;

  std::scoped_lock lock(m_state->mutex);
  auto owner = m_state->threadQueries.find(m_ownerThread);
  if (owner != m_state->threadQueries.end())
  {
    if (--owner->second == 0)
      m_state->threadQueries.erase(owner);
  }
  if (m_state->activeQueries > 0 && --m_state->activeQueries == 0)
    m_state->drained.notify_all();
  m_display = EGL_NO_DISPLAY;
  m_generation = 0;
}

bool CEGLContextUtils::ChooseConfig(EGLint renderableType, EGLint visualId, bool hdr, int alpha)
{
  if (!IsDisplayOperational())
    return false;
  EGLint numMatched{0};

  if (m_eglDisplay == EGL_NO_DISPLAY)
  {
    throw std::logic_error("Choosing an EGLConfig requires an EGL display");
  }

  EGLint surfaceType = EGL_WINDOW_BIT;

  CEGLAttributesVec attribs;
  attribs.Add({{EGL_RED_SIZE, 8},
               {EGL_GREEN_SIZE, 8},
               {EGL_BLUE_SIZE, 8},
               {EGL_ALPHA_SIZE, alpha},
               {EGL_DEPTH_SIZE, 16},
               {EGL_STENCIL_SIZE, 0},
               {EGL_SAMPLE_BUFFERS, 0},
               {EGL_SAMPLES, 0},
               {EGL_SURFACE_TYPE, surfaceType},
               {EGL_RENDERABLE_TYPE, renderableType}});

  EGLConfig* currentConfig(hdr ? &m_eglHDRConfig : &m_eglConfig);

  if (hdr)
#if EGL_EXT_pixel_format_float
    attribs.Add({{EGL_COLOR_COMPONENT_TYPE_EXT, EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT}});
#else
    return false;
#endif

  const char* errorMsg = nullptr;

  if (m_chooseConfig(m_eglDisplay, attribs.Get(), nullptr, 0, &numMatched) != EGL_TRUE)
    errorMsg = "failed to query number of EGL configs";

  std::vector<EGLConfig> eglConfigs(numMatched);
  if (m_chooseConfig(m_eglDisplay, attribs.Get(), eglConfigs.data(), numMatched, &numMatched) !=
      EGL_TRUE)
    errorMsg = "failed to find EGL configs with appropriate attributes";

  if (errorMsg)
  {
    if (!hdr)
    {
      CEGLUtils::Log(LOGERROR, errorMsg);
      const auto cleanup = Destroy();
      if (!IsCompleteDestroyResult(cleanup))
        CLog::Log(LOGERROR, "EGL config failure cleanup failed, status={}",
                  static_cast<int>(cleanup));
    }
    else
      CEGLUtils::Log(LOGINFO, errorMsg);
    return false;
  }

  EGLint id{0};
  for (const auto &eglConfig: eglConfigs)
  {
    *currentConfig = eglConfig;

    if (visualId == 0)
      break;

    if (eglGetConfigAttrib(m_eglDisplay, *currentConfig, EGL_NATIVE_VISUAL_ID, &id) != EGL_TRUE)
      CEGLUtils::Log(LOGERROR, "failed to query EGL attribute EGL_NATIVE_VISUAL_ID");

    if (visualId == id)
      break;
  }

  if (visualId != 0 && visualId != id)
  {
    CLog::Log(LOGDEBUG, "failed to find EGL config with EGL_NATIVE_VISUAL_ID={}", visualId);
    return false;
  }

  CLog::Log(LOGDEBUG, "EGL {}Config Attributes:", hdr ? "HDR " : "");

  for (const auto &eglAttribute : eglAttributes)
  {
    EGLint value{0};
    if (eglGetConfigAttrib(m_eglDisplay, *currentConfig, eglAttribute.first, &value) != EGL_TRUE)
      CEGLUtils::Log(LOGERROR,
                     StringUtils::Format("failed to query EGL attribute {}", eglAttribute.second));

    // we only need to print the hex value if it's an actual EGL define
    CLog::Log(LOGDEBUG, "  {}: {}", eglAttribute.second,
              (value >= 0x3000 && value <= 0x3200) ? StringUtils::Format("{:#04x}", value)
                                                   : std::to_string(value));
  }

  return true;
}

EGLint CEGLContextUtils::GetConfigAttrib(EGLint attribute) const
{
  EGLint value{0};
  if (eglGetConfigAttrib(m_eglDisplay, m_eglConfig, attribute, &value) != EGL_TRUE)
    CEGLUtils::Log(LOGERROR, "failed to query EGL attribute");
  return value;
}

bool CEGLContextUtils::CreateContext(CEGLAttributesVec contextAttribs)
{
  if (!IsDisplayOperational())
    return false;
  if (m_eglContext != EGL_NO_CONTEXT)
  {
    throw std::logic_error("Do not call CreateContext when context has already been created");
  }

  EGLConfig eglConfig{m_eglConfig};

  if (CEGLUtils::HasExtension(m_eglDisplay, "EGL_KHR_no_config_context"))
    eglConfig = EGL_NO_CONFIG_KHR;

  if (CEGLUtils::HasExtension(m_eglDisplay, "EGL_IMG_context_priority"))
    contextAttribs.Add({{EGL_CONTEXT_PRIORITY_LEVEL_IMG, EGL_CONTEXT_PRIORITY_HIGH_IMG}});

  if (CEGLUtils::HasExtension(m_eglDisplay, "EGL_KHR_create_context") &&
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_openGlDebugging)
  {
    contextAttribs.Add({{EGL_CONTEXT_FLAGS_KHR, EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR}});
  }

  m_eglContext = eglCreateContext(m_eglDisplay, eglConfig,
                                  EGL_NO_CONTEXT, contextAttribs.Get());

  if (CEGLUtils::HasExtension(m_eglDisplay, "EGL_IMG_context_priority"))
  {
    EGLint value{EGL_CONTEXT_PRIORITY_MEDIUM_IMG};

    if (eglQueryContext(m_eglDisplay, m_eglContext, EGL_CONTEXT_PRIORITY_LEVEL_IMG, &value) != EGL_TRUE)
      CEGLUtils::Log(LOGERROR, "failed to query EGL context attribute EGL_CONTEXT_PRIORITY_LEVEL_IMG");

    if (value != EGL_CONTEXT_PRIORITY_HIGH_IMG)
      CLog::Log(LOGDEBUG, "Failed to obtain a high priority EGL context");
  }

  if (m_eglContext == EGL_NO_CONTEXT)
  {
    // This is expected to fail under some circumstances, so log as debug
    CLog::Log(LOGDEBUG, "Failed to create EGL context (EGL error {})", eglGetError());
    return false;
  }

  m_eglUploadContext =
      eglCreateContext(m_eglDisplay, m_eglConfig, m_eglContext, contextAttribs.Get());

  if (m_eglUploadContext == EGL_NO_CONTEXT)
    CLog::Log(LOGWARNING, "Failed to create EGL upload context");

  m_bufferAgeSupport = CEGLUtils::HasExtension(m_eglDisplay, "EGL_EXT_buffer_age");

  if (CEGLUtils::HasExtension(m_eglDisplay, "EGL_KHR_partial_update"))
  {
    m_partialUpdateSupport = true;
    m_eglSetDamageRegionKHR =
        reinterpret_cast<PFNEGLSETDAMAGEREGIONKHRPROC>(eglGetProcAddress("eglSetDamageRegionKHR"));
  }

  return true;
}

bool CEGLContextUtils::BindContext()
{
  if (!IsDisplayOperational())
    return false;
  if (m_eglDisplay == EGL_NO_DISPLAY || m_eglSurface == EGL_NO_SURFACE || m_eglContext == EGL_NO_CONTEXT)
  {
    throw std::logic_error("Activating an EGLContext requires display, surface, and context");
  }

  if (m_makeCurrent(m_eglDisplay, m_eglSurface, m_eglSurface, m_eglContext) != EGL_TRUE)
  {
    CLog::Log(LOGERROR, "Failed to make context current {} {} {}", fmt::ptr(m_eglDisplay),
              fmt::ptr(m_eglSurface), fmt::ptr(m_eglContext));
    return false;
  }

  return true;
}

void CEGLContextUtils::SurfaceAttrib()
{
  if (m_eglDisplay == EGL_NO_DISPLAY || m_eglSurface == EGL_NO_SURFACE)
  {
    throw std::logic_error("Setting surface attributes requires a surface");
  }
}

void CEGLContextUtils::SurfaceAttrib(EGLint attribute, EGLint value)
{
  if (!IsDisplayOperational())
    return;
  if (eglSurfaceAttrib(m_eglDisplay, m_eglSurface, attribute, value) != EGL_TRUE)
  {
    CEGLUtils::Log(LOGERROR, "failed to set EGL_BUFFER_PRESERVED swap behavior");
  }
}

bool CEGLContextUtils::CreateSurface(EGLNativeWindowType nativeWindow,
                                     EGLint HDRcolorSpace /* = EGL_NONE */,
                                     bool useHdrConfig /* = false */)
{
  if (!IsDisplayOperational())
    return false;
  if (m_eglDisplay == EGL_NO_DISPLAY)
  {
    throw std::logic_error("Creating a surface requires a display");
  }
  if (m_eglSurface != EGL_NO_SURFACE)
  {
    throw std::logic_error("Do not call CreateSurface when surface has already been created");
  }

  const auto attribs = GetPlatformSurfaceAttributes(HDRcolorSpace);
  if (attribs.status != EGLPlatformSurfaceAttributeStatus::SUPPORTED)
  {
    CEGLUtils::Log(LOGERROR, "requested EGL surface colorspace is not supported by this display");
    return false;
  }
  EGLConfig config = m_eglConfig;

  if (HDRcolorSpace != EGL_NONE)
    config = m_eglHDRConfig;
  if (useHdrConfig)
    config = m_eglHDRConfig;

  m_eglSurface = eglCreateWindowSurface(m_eglDisplay, config, nativeWindow, attribs.values.data());

  if (m_eglSurface == EGL_NO_SURFACE)
  {
    CEGLUtils::Log(LOGERROR, "failed to create window surface");
    return false;
  }

  SurfaceAttrib();

  return true;
}

EGLPlatformSurfaceAttributes CEGLContextUtils::GetPlatformSurfaceAttributes(EGLint colorSpace) const
{
  if (colorSpace == EGL_NONE)
    return BuildEGLPlatformSurfaceAttributes(EGL_NONE, false, false);

  return BuildEGLPlatformSurfaceAttributes(
      colorSpace, CEGLUtils::HasExtension(m_eglDisplay, "EGL_KHR_gl_colorspace"),
      CEGLUtils::HasExtension(m_eglDisplay, "EGL_EXT_gl_colorspace_bt2020_pq"));
}

bool CEGLContextUtils::SupportsPlatformSurfaceColorSpace(EGLint colorSpace) const
{
  return GetPlatformSurfaceAttributes(colorSpace).status ==
         EGLPlatformSurfaceAttributeStatus::SUPPORTED;
}

EGLSurface CEGLContextUtils::CreatePlatformSurfaceCandidate(void* nativeWindow,
                                                            EGLNativeWindowType nativeWindowLegacy,
                                                            EGLConfig config,
                                                            const EGLint* attributes)
{
  // Tests inject the native create boundary directly; production keeps the
  // platform-extension selection below.
  if (m_createPlatformWindowSurface)
    return m_createPlatformWindowSurface(m_eglDisplay, config, nativeWindow, attributes);

#if defined(EGL_EXT_platform_base)
  if (IsPlatformSupported())
  {
    const auto createPlatformWindowSurfaceEXT =
        CEGLUtils::GetRequiredProcAddress<PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC>(
            "eglCreatePlatformWindowSurfaceEXT");
    return createPlatformWindowSurfaceEXT(m_eglDisplay, config, nativeWindow, attributes);
  }
#endif

  return eglCreateWindowSurface(m_eglDisplay, config, nativeWindowLegacy, attributes);
}

bool CEGLContextUtils::CreatePlatformSurface(void* nativeWindow,
                                             EGLNativeWindowType nativeWindowLegacy,
                                             EGLint HDRcolorSpace,
                                             bool useHdrConfig)
{
  if (!IsDisplayOperational())
    return false;
  if (m_eglDisplay == EGL_NO_DISPLAY)
  {
    throw std::logic_error("Creating a surface requires a display");
  }
  if (m_eglSurface != EGL_NO_SURFACE)
  {
    throw std::logic_error("Do not call CreateSurface when surface has already been created"); 
  }

  const auto attribs = GetPlatformSurfaceAttributes(HDRcolorSpace);
  if (attribs.status != EGLPlatformSurfaceAttributeStatus::SUPPORTED)
  {
    CEGLUtils::Log(LOGERROR, "requested EGL platform-surface colorspace is not supported by this display");
    return false;
  }

  m_eglSurface = CreatePlatformSurfaceCandidate(
      nativeWindow, nativeWindowLegacy, useHdrConfig ? m_eglHDRConfig : m_eglConfig,
      attribs.values.data());
  if (m_eglSurface == EGL_NO_SURFACE)
  {
    CEGLUtils::Log(LOGERROR, "failed to create platform window surface");
    return false;
  }

  CLog::Log(LOGINFO,
            "EGL platform surface created: HDRcolorSpace={:#x} config={} attributes=[{:#x}, {:#x}, "
            "EGL_NONE]",
            HDRcolorSpace, useHdrConfig ? "HDR" : "SDR", attribs.values[0], attribs.values[1]);

  SurfaceAttrib();

  return true;
}

EGLPlatformSurfaceReplacementStatus CEGLContextUtils::ReplacePlatformSurface(
    void* nativeWindow,
    EGLNativeWindowType nativeWindowLegacy,
    EGLint replacementColorSpace,
    bool replacementUsesHdrConfig,
    EGLint previousColorSpace,
    bool previousUsesHdrConfig)
{
  if (!IsDisplayOperational() || m_eglDisplay == EGL_NO_DISPLAY)
    return EGLPlatformSurfaceReplacementStatus::FAILED;
  if (m_eglSurface == EGL_NO_SURFACE)
  {
    return CreatePlatformSurface(nativeWindow, nativeWindowLegacy, replacementColorSpace,
                                 replacementUsesHdrConfig)
               ? EGLPlatformSurfaceReplacementStatus::REPLACED
               : EGLPlatformSurfaceReplacementStatus::FAILED;
  }

  // Validate both paths before retiring the current surface. The previous
  // surface's encoding is the only restoration authority; it is not inferred
  // from the source frame.
  if (GetPlatformSurfaceAttributes(replacementColorSpace).status !=
          EGLPlatformSurfaceAttributeStatus::SUPPORTED ||
      GetPlatformSurfaceAttributes(previousColorSpace).status !=
          EGLPlatformSurfaceAttributeStatus::SUPPORTED)
  {
    CEGLUtils::Log(LOGERROR, "requested EGL platform-surface colorspace is not supported by this display");
    return EGLPlatformSurfaceReplacementStatus::FAILED;
  }

  // Mesa's Wayland platform stores its surface in wl_egl_window::driver_private
  // and returns EGL_BAD_ALLOC while it is occupied. There can be no live
  // same-window candidate, so presentation admission is closed by the caller
  // for this whole retire/create/restore transaction.
  if (!DestroySurface())
    return EGLPlatformSurfaceReplacementStatus::FAILED;

  if (CreatePlatformSurface(nativeWindow, nativeWindowLegacy, replacementColorSpace,
                            replacementUsesHdrConfig) &&
      BindContext())
  {
    CLog::Log(LOGINFO, "EGL platform surface replaced destructively: HDRcolorSpace={:#x}",
              replacementColorSpace);
    return EGLPlatformSurfaceReplacementStatus::REPLACED;
  }

  // The replacement may have been allocated before its bind failed. Retire it
  // before restoring the exact previous physical encoding.
  if (m_eglSurface != EGL_NO_SURFACE && !DestroySurface())
    return EGLPlatformSurfaceReplacementStatus::FAILED;

  if (CreatePlatformSurface(nativeWindow, nativeWindowLegacy, previousColorSpace,
                            previousUsesHdrConfig) &&
      BindContext())
  {
    CLog::Log(LOGWARNING,
              "EGL platform surface replacement failed; restored previous HDRcolorSpace={:#x}",
              previousColorSpace);
    return EGLPlatformSurfaceReplacementStatus::RESTORED;
  }

  if (m_eglSurface != EGL_NO_SURFACE)
    static_cast<void>(DestroySurface());
  CEGLUtils::Log(LOGERROR, "failed to restore previous platform window surface");
  return EGLPlatformSurfaceReplacementStatus::FAILED;
}

CEGLContextUtils::DisplayLifetimeOperationStatus CEGLContextUtils::Destroy()
{
  bool preserveGenerationExhaustion{false};
  {
    std::unique_lock lock(m_displayLifetimeState->mutex);
    if (m_displayLifetimeState->status == DisplayLifetimeStatus::TERMINATING)
      return DisplayLifetimeOperationStatus::ALREADY_TERMINATING;
    if (m_displayLifetimeState->threadQueries.contains(std::this_thread::get_id()))
      return DisplayLifetimeOperationStatus::LEASE_HELD_BY_CALLER;
    if (m_eglDisplay == EGL_NO_DISPLAY)
    {
      if (m_displayLifetimeState->status != DisplayLifetimeStatus::GENERATION_EXHAUSTED)
        m_displayLifetimeState->status = DisplayLifetimeStatus::INACTIVE;
      m_displayLifetimeState->activeGeneration = 0;
      return DisplayLifetimeOperationStatus::ALREADY_INACTIVE;
    }

    preserveGenerationExhaustion =
        m_displayLifetimeState->status == DisplayLifetimeStatus::GENERATION_EXHAUSTED;

    // This transition is the invalidation linearization point. New leases are rejected before
    // waiting for queries admitted by the preceding ACTIVE generation.
    m_displayLifetimeState->status = DisplayLifetimeStatus::TERMINATING;
    m_displayLifetimeState->activeGeneration = 0;
    m_displayLifetimeState->drained.wait(lock, [state = m_displayLifetimeState]
                                         { return state->activeQueries == 0; });
  }

  if (!DestroyContext())
  {
    std::scoped_lock lock(m_displayLifetimeState->mutex);
    m_displayLifetimeState->status = DisplayLifetimeStatus::TERMINAL_FAULT;
    m_displayLifetimeState->lastFailure = DisplayLifetimeOperationStatus::CONTEXT_CLEANUP_FAILED;
    return m_displayLifetimeState->lastFailure;
  }
  if (!DestroySurface())
  {
    std::scoped_lock lock(m_displayLifetimeState->mutex);
    m_displayLifetimeState->status = DisplayLifetimeStatus::TERMINAL_FAULT;
    m_displayLifetimeState->lastFailure = DisplayLifetimeOperationStatus::SURFACE_CLEANUP_FAILED;
    return m_displayLifetimeState->lastFailure;
  }

  bool terminated{true};
  if (m_eglDisplay != EGL_NO_DISPLAY)
  {
    terminated = m_terminateDisplay(m_eglDisplay) == EGL_TRUE;
    if (terminated)
      m_eglDisplay = EGL_NO_DISPLAY;
  }

  std::scoped_lock lock(m_displayLifetimeState->mutex);
  m_displayLifetimeState->status = !terminated ? DisplayLifetimeStatus::TERMINAL_FAULT
                                   : preserveGenerationExhaustion
                                       ? DisplayLifetimeStatus::GENERATION_EXHAUSTED
                                       : DisplayLifetimeStatus::INACTIVE;
  m_displayLifetimeState->lastFailure =
      !terminated                    ? DisplayLifetimeOperationStatus::TERMINATION_FAILED
      : preserveGenerationExhaustion ? DisplayLifetimeOperationStatus::GENERATION_EXHAUSTED
                                     : DisplayLifetimeOperationStatus::SUCCESS;
  return m_displayLifetimeState->lastFailure;
}

bool CEGLContextUtils::DestroyContext()
{
  if (m_eglContext != EGL_NO_CONTEXT)
  {
    if (m_makeCurrent(m_eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE ||
        m_destroyContext(m_eglDisplay, m_eglContext) != EGL_TRUE)
    {
      RecordCleanupFailure(DisplayLifetimeOperationStatus::CONTEXT_CLEANUP_FAILED);
      return false;
    }
    m_eglContext = EGL_NO_CONTEXT;
  }

  if (m_eglUploadContext)
  {
    if (m_destroyContext(m_eglDisplay, m_eglUploadContext) != EGL_TRUE)
    {
      RecordCleanupFailure(DisplayLifetimeOperationStatus::CONTEXT_CLEANUP_FAILED);
      return false;
    }
    m_eglUploadContext = EGL_NO_CONTEXT;
  }
  return true;
}

bool CEGLContextUtils::DestroySurface()
{
  if (m_eglSurface != EGL_NO_SURFACE)
  {
    if (m_makeCurrent(m_eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE ||
        m_destroySurface(m_eglDisplay, m_eglSurface) != EGL_TRUE)
    {
      RecordCleanupFailure(DisplayLifetimeOperationStatus::SURFACE_CLEANUP_FAILED);
      return false;
    }
    m_eglSurface = EGL_NO_SURFACE;
  }
  return true;
}


bool CEGLContextUtils::SetVSync(bool enable)
{
  if (!IsDisplayOperational())
  {
    return false;
  }

  return (eglSwapInterval(m_eglDisplay, enable) == EGL_TRUE);
}

bool CEGLContextUtils::TrySwapBuffers()
{
  // Non-Wayland EGL callers still use this as their complete presentation
  // entry point. Wayland submits explicitly from PresentFrame(), where all
  // GUI and video producers have finished; the pending transaction is empty
  // by the time this fallback is reached there.
  SubmitPendingDamageRegions();
  if (!IsDisplayOperational() || m_eglSurface == EGL_NO_SURFACE)
  {
    return false;
  }

  return (eglSwapBuffers(m_eglDisplay, m_eglSurface) == EGL_TRUE);
}

bool CEGLContextUtils::BindTextureUploadContext()
{
  if (!IsDisplayOperational() || m_eglUploadContext == EGL_NO_CONTEXT)
  {
    CLog::LogF(LOGERROR, "No texture upload context found.");
    return false;
  }

  m_textureUploadLock.lock();

  if (!eglMakeCurrent(m_eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, m_eglUploadContext))
  {
    m_textureUploadLock.unlock();
    CLog::LogF(LOGERROR, "Couldn't bind texture upload context.");
    return false;
  }

  return true;
}

bool CEGLContextUtils::UnbindTextureUploadContext()
{
  if (m_eglDisplay == EGL_NO_DISPLAY || m_eglUploadContext == EGL_NO_CONTEXT)
  {
    CLog::LogF(LOGERROR, "No texture upload context found.");
    m_textureUploadLock.unlock();
    return false;
  }

  if (!eglMakeCurrent(m_eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
  {
    CLog::LogF(LOGERROR, "Couldn't release texture upload context");
    m_textureUploadLock.unlock();
    return false;
  }

  m_textureUploadLock.unlock();

  return true;
}

bool CEGLContextUtils::HasContext()
{
  return eglGetCurrentContext() != EGL_NO_CONTEXT;
}

void CEGLContextUtils::SetDamagedRegions(const CDirtyRegionList& dirtyRegions)
{
  if (!IsDisplayOperational() || !m_partialUpdateSupport)
    return;

  m_pendingGuiDamage = true;
  m_pendingGuiRects.clear();
  m_pendingGuiRects.reserve(dirtyRegions.size());
  for (const auto& region : dirtyRegions)
  {
    m_pendingGuiRects.push_back({region.x1, region.y1, region.x2, region.y2});
  }
}

void CEGLContextUtils::SetVideoPresentationDamage(const EGLVideoDamageRegion& damage)
{
  if (damage.drawableGeneration == 0 || damage.width <= 0 || damage.height <= 0)
    return;

  m_pendingVideoDamage = damage;
}

void CEGLContextUtils::ClearVideoPresentationDamage()
{
  m_pendingVideoDamage.reset();
}

void CEGLContextUtils::SubmitPendingDamageRegions(uint64_t currentDrawableGeneration)
{
  const bool displayOperational = IsDisplayOperational();
  const bool eglSurfaceAvailable = m_eglSurface != EGL_NO_SURFACE;
  const bool damageFunctionAvailable = m_eglSetDamageRegionKHR != nullptr;
  const bool partialUpdateAvailable = m_partialUpdateSupport;
  const bool hasPendingDamage = m_pendingGuiDamage || m_pendingVideoDamage.has_value();
  const bool staleVideoGeneration =
      m_pendingVideoDamage && currentDrawableGeneration != 0 &&
      m_pendingVideoDamage->drawableGeneration != currentDrawableGeneration;

  if (!hasPendingDamage)
    return;

  if (staleVideoGeneration)
  {
    m_pendingGuiDamage = false;
    m_pendingGuiRects.clear();
    m_pendingVideoDamage.reset();
    return;
  }

  if (!displayOperational || !eglSurfaceAvailable || !partialUpdateAvailable ||
      !damageFunctionAvailable)
  {
    // The pending transaction is intentionally covered by the ordinary full
    // eglSwapBuffers() that follows. No explicit partial-damage call is
    // possible on this path, so this is a defined fallback rather than a
    // deferred or silently discarded damage submission.
    m_pendingGuiDamage = false;
    m_pendingGuiRects.clear();
    m_pendingVideoDamage.reset();
    return;
  }

  EGLint height = 1080;
  if (eglQuerySurface(m_eglDisplay, m_eglSurface, EGL_HEIGHT, &height) != EGL_TRUE &&
      !m_damageRegionError)
  {
    CLog::LogF(LOGERROR, "eglQuerySurface failed ({:#x})", eglGetError());
    m_damageRegionError = true;
  }

  using Rect = std::array<EGLint, 4>;
  std::vector<Rect> rects;
  rects.reserve(m_pendingGuiRects.size() + (m_pendingVideoDamage ? 1 : 0));
  for (const auto& region : m_pendingGuiRects)
  {
    rects.push_back({static_cast<EGLint>(std::round(region[0])),
                     static_cast<EGLint>(std::round(height - region[3])),
                     static_cast<EGLint>(std::round(region[2] - region[0])),
                     static_cast<EGLint>(std::round(region[3] - region[1]))});
  }
  if (m_pendingVideoDamage)
  {
    const auto& video = *m_pendingVideoDamage;
    rects.push_back(
        {video.x, static_cast<EGLint>(height - video.y - video.height), video.width, video.height});
  }

  EGLBoolean damageRegionsResult = EGL_FALSE;
  if (rects.empty())
  {
    // Preserve the existing empty-GUI contract when no video was published.
    static Rect zeroRect{};
    damageRegionsResult = m_eglSetDamageRegionKHR(m_eglDisplay, m_eglSurface, zeroRect.data(), 1);
  }
  else
  {
    damageRegionsResult = m_eglSetDamageRegionKHR(
        m_eglDisplay, m_eglSurface, reinterpret_cast<EGLint*>(rects.data()), rects.size());
  }

  if (damageRegionsResult != EGL_TRUE && !m_damageRegionError)
  {
    CLog::LogF(LOGERROR, "Setting damaged region failed ({:#x})", eglGetError());
    m_damageRegionError = true;
  }

  m_pendingGuiDamage = false;
  m_pendingGuiRects.clear();
  m_pendingVideoDamage.reset();
}

int CEGLContextUtils::GetBufferAge()
{
  if (!IsDisplayOperational())
    return 0;
#ifdef EGL_BUFFER_AGE_KHR
  if (m_partialUpdateSupport)
  {
    EGLint age;
    eglQuerySurface(m_eglDisplay, m_eglSurface, EGL_BUFFER_AGE_KHR, &age);
    return static_cast<int>(age);
  }
#endif
#ifdef EGL_BUFFER_AGE_EXT
  if (m_bufferAgeSupport)
  {
    EGLint age;
    eglQuerySurface(m_eglDisplay, m_eglSurface, EGL_BUFFER_AGE_EXT, &age);
    return static_cast<int>(age);
  }
#endif
  return 2;
}

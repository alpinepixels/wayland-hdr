/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/DirtyRegion.h"
#include "threads/CriticalSection.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "system_egl.h"

#include <EGL/eglext.h>

class CEGLUtils
{
public:
  static std::set<std::string> GetClientExtensions();
  static std::set<std::string> GetExtensions(EGLDisplay eglDisplay);
  static bool HasExtension(EGLDisplay eglDisplay, std::string const & name);
  static bool HasClientExtension(std::string const& name);
  static void Log(int logLevel, std::string const& what);
  template<typename T>
  static T GetRequiredProcAddress(const char * procname)
  {
    T p = reinterpret_cast<T>(eglGetProcAddress(procname));
    if (!p)
    {
      throw std::runtime_error(std::string("Could not get EGL function \"") + procname + "\" - maybe a required extension is not supported?");
    }
    return p;
  }

private:
  CEGLUtils();
};

// EGL_KHR_gl_colorspace supplies the surface-attribute key. The BT.2020 PQ
// value is separately defined by EGL_EXT_gl_colorspace_bt2020_pq, so header
// availability is not runtime capability.
enum class EGLPlatformSurfaceAttributeStatus
{
  SUPPORTED,
  UNSUPPORTED,
};

// Wayland EGL associates driver-private state with a wl_egl_window, so a
// second live EGLSurface for the same native window is rejected by Mesa.
enum class EGLPlatformSurfaceReplacementStatus
{
  REPLACED,
  RESTORED,
  FAILED,
};

struct EGLPlatformSurfaceAttributes
{
  EGLPlatformSurfaceAttributeStatus status{EGLPlatformSurfaceAttributeStatus::UNSUPPORTED};
  std::array<EGLint, 3> values{EGL_NONE, EGL_NONE, EGL_NONE};
};

struct EGLVideoDamageRegion
{
  uint64_t drawableGeneration{};
  EGLint x{};
  EGLint y{};
  EGLint width{};
  EGLint height{};
};

[[nodiscard]] EGLPlatformSurfaceAttributes BuildEGLPlatformSurfaceAttributes(
    EGLint colorSpace,
    bool hasKhrGlColorspace,
    bool hasExtBt2020PqColorspace);

/**
 * Convenience wrapper for heap-allocated EGL attribute arrays
 *
 * The wrapper makes sure that the key/value pairs are always written in actual
 * pairs and  that the array is always terminated with EGL_NONE.
 */
class CEGLAttributesVec
{
public:
  struct EGLAttribute
  {
    EGLint key;
    EGLint value;
  };

  /**
   * Add multiple attributes
   *
   * The array is automatically terminated with EGL_NONE
   */
  void Add(std::initializer_list<EGLAttribute> const& attributes)
  {
    for (auto const& attribute : attributes)
    {
      m_attributes.insert(m_attributes.begin(), attribute.value);
      m_attributes.insert(m_attributes.begin(), attribute.key);
    }
  }

  /**
   * Add one attribute
   *
   * The array is automatically terminated with EGL_NONE
   */
  void Add(EGLAttribute const& attribute)
  {
    Add({attribute});
  }

  EGLint const * Get() const
  {
    return m_attributes.data();
  }

private:
  std::vector<EGLint> m_attributes{EGL_NONE};
};

/**
 * Convenience wrapper for stack-allocated EGL attribute arrays
 *
 * The wrapper makes sure that the key/value pairs are always written in actual
 * pairs, that the array is always terminated with EGL_NONE, and that the bounds
 * of the array are not exceeded (checked on runtime).
 *
 * \tparam AttributeCount maximum number of attributes that can be added.
 *                        Determines the size of the storage array.
 */
template<std::size_t AttributeCount>
class CEGLAttributes
{
public:
  struct EGLAttribute
  {
    EGLint key;
    EGLint value;
  };

  CEGLAttributes()
  {
    m_attributes[0] = EGL_NONE;
  }

  /**
   * Add multiple attributes
   *
   * The array is automatically terminated with EGL_NONE
   *
   * \throws std::out_of_range if more than AttributeCount attributes are added
   *                           in total
   */
  void Add(std::initializer_list<EGLAttribute> const& attributes)
  {
    if (m_writePosition + attributes.size() * 2 + 1 > m_attributes.size())
    {
      throw std::out_of_range("CEGLAttributes::Add");
    }

    for (auto const& attribute : attributes)
    {
      m_attributes[m_writePosition++] = attribute.key;
      m_attributes[m_writePosition++] = attribute.value;
    }
    m_attributes[m_writePosition] = EGL_NONE;
  }

  /**
   * Add one attribute
   *
   * The array is automatically terminated with EGL_NONE
   *
   * \throws std::out_of_range if more than AttributeCount attributes are added
   *                           in total
   */
  void Add(EGLAttribute const& attribute)
  {
    Add({attribute});
  }

  EGLint const * Get() const
  {
    return m_attributes.data();
  }

  int Size() const
  {
    return m_writePosition;
  }

private:
  std::array<EGLint, AttributeCount * 2 + 1> m_attributes;
  int m_writePosition{};
};

class CEGLContextUtils final
{
  struct DisplayLifetimeState;

public:
  enum class DisplayLifetimeStatus
  {
    INACTIVE,
    ACTIVE,
    TERMINATING,
    TERMINAL_FAULT,
    STALE_GENERATION,
    GENERATION_EXHAUSTED,
  };

  enum class DisplayLifetimeOperationStatus
  {
    // Teardown completed and all EGL handles were released.
    SUCCESS,
    // No EGL handles were owned. This is a complete, idempotent teardown result.
    ALREADY_INACTIVE,
    DISPLAY_UNAVAILABLE,
    STALE_GENERATION,
    // The caller owns a query lease. No handles or lifetime state were changed; retry is allowed
    // after releasing the lease.
    LEASE_HELD_BY_CALLER,
    // Another caller owns teardown. No handles were changed by this call.
    ALREADY_TERMINATING,
    // The display was terminated, but no later nonzero lifetime can be allocated.
    GENERATION_EXHAUSTED,
    // The named EGL operation failed. The failed handle and every later-order handle remain owned
    // in TERMINAL_FAULT; Destroy() is the sole permitted explicit retry.
    TERMINATION_FAILED,
    CONTEXT_CLEANUP_FAILED,
    SURFACE_CLEANUP_FAILED,
    TERMINAL_FAULT,
  };

  [[nodiscard]] static constexpr bool IsCompleteDestroyResult(DisplayLifetimeOperationStatus status)
  {
    return status == DisplayLifetimeOperationStatus::SUCCESS ||
           status == DisplayLifetimeOperationStatus::ALREADY_INACTIVE ||
           status == DisplayLifetimeOperationStatus::GENERATION_EXHAUSTED;
  }

  struct DisplayLifetimeSnapshot
  {
    DisplayLifetimeStatus status{DisplayLifetimeStatus::INACTIVE};
    uint64_t generation{0};

    auto operator<=>(const DisplayLifetimeSnapshot&) const = default;
  };

  class DisplayReadLease
  {
  public:
    DisplayReadLease() = default;
    DisplayReadLease(DisplayReadLease&& other) noexcept;
    DisplayReadLease& operator=(DisplayReadLease&& other) noexcept;
    ~DisplayReadLease();
    DisplayReadLease(const DisplayReadLease&) = delete;
    DisplayReadLease& operator=(const DisplayReadLease&) = delete;

    [[nodiscard]] explicit operator bool() const { return m_display != EGL_NO_DISPLAY; }
    [[nodiscard]] EGLDisplay GetDisplay() const { return m_display; }
    [[nodiscard]] uint64_t GetGeneration() const { return m_generation; }
    [[nodiscard]] DisplayLifetimeStatus GetStatus() const { return m_status; }

  private:
    friend class CEGLContextUtils;
    DisplayReadLease(std::shared_ptr<DisplayLifetimeState> state,
                     EGLDisplay display,
                     uint64_t generation,
                     DisplayLifetimeStatus status)
      : m_state(std::move(state)),
        m_display(display),
        m_generation(generation),
        m_status(status),
        m_ownerThread(std::this_thread::get_id())
    {
    }

    void Release();

    std::shared_ptr<DisplayLifetimeState> m_state;
    EGLDisplay m_display{EGL_NO_DISPLAY};
    uint64_t m_generation{0};
    DisplayLifetimeStatus m_status{DisplayLifetimeStatus::INACTIVE};
    std::thread::id m_ownerThread;
  };

  CEGLContextUtils() = default;
  /**
   * \param platform platform as constant from an extension building on EGL_EXT_platform_base
   */
  CEGLContextUtils(EGLenum platform, std::string const& platformExtension);
  ~CEGLContextUtils();

  bool CreateDisplay(EGLNativeDisplayType nativeDisplay);
  /**
   * Create EGLDisplay with EGL_EXT_platform_base
   *
   * Falls back to \ref CreateDisplay (with nativeDisplayLegacy) on failure.
   * The native displays to use with the platform-based and the legacy approach
   * may be defined to have different types and/or semantics, so this function takes
   * both as separate parameters.
   *
   * \param nativeDisplay native display to use with eglGetPlatformDisplayEXT
   * \param nativeDisplayLegacy native display to use with eglGetDisplay
   */
  bool CreatePlatformDisplay(void* nativeDisplay, EGLNativeDisplayType nativeDisplayLegacy);

  void SurfaceAttrib(EGLint attribute, EGLint value);
  bool CreateSurface(EGLNativeWindowType nativeWindow,
                     EGLint HDRcolorSpace = EGL_NONE,
                     bool useHdrConfig = false);
  bool CreatePlatformSurface(void* nativeWindow,
                             EGLNativeWindowType nativeWindowLegacy,
                             EGLint HDRcolorSpace = EGL_NONE,
                             bool useHdrConfig = false);
  // Wayland's native window permits one live EGLSurface. This is therefore a
  // serialized destructive transaction: retire, create/bind replacement, and
  // recreate/bind the exact previous encoding if the replacement fails.
  [[nodiscard]] EGLPlatformSurfaceReplacementStatus ReplacePlatformSurface(
      void* nativeWindow,
      EGLNativeWindowType nativeWindowLegacy,
      EGLint replacementColorSpace,
      bool replacementUsesHdrConfig,
      EGLint previousColorSpace,
      bool previousUsesHdrConfig);
  [[nodiscard]] bool SupportsPlatformSurfaceColorSpace(EGLint colorSpace) const;
  bool InitializeDisplay(EGLint renderingApi);
  bool ChooseConfig(EGLint renderableType, EGLint visualId = 0, bool hdr = false, int alpha = 8);
  bool CreateContext(CEGLAttributesVec contextAttribs);
  bool BindContext();
  [[nodiscard]] DisplayLifetimeOperationStatus Destroy();
  [[nodiscard]] bool DestroySurface();
  [[nodiscard]] bool DestroyContext();
  bool SetVSync(bool enable);
  bool TrySwapBuffers();
  void SetDamagedRegions(const CDirtyRegionList& dirtyRegions);
  void SetVideoPresentationDamage(const EGLVideoDamageRegion& damage);
  void ClearVideoPresentationDamage();
  void SubmitPendingDamageRegions(uint64_t currentDrawableGeneration = 0);
  int GetBufferAge();
  bool IsPlatformSupported() const;
  EGLint GetConfigAttrib(EGLint attribute) const;

  EGLDisplay GetEGLDisplay() const
  {
    return m_eglDisplay;
  }
  EGLSurface GetEGLSurface() const
  {
    return m_eglSurface;
  }
  EGLContext GetEGLContext() const
  {
    return m_eglContext;
  }
  EGLConfig GetEGLConfig() const
  {
    return m_eglConfig;
  }
  EGLConfig GetEGLConfig(bool hdr) const
  {
    return hdr ? m_eglHDRConfig : m_eglConfig;
  }

  bool BindTextureUploadContext();
  bool UnbindTextureUploadContext();
  bool HasContext();

  [[nodiscard]] DisplayLifetimeSnapshot GetDisplayLifetimeSnapshot() const;
  [[nodiscard]] DisplayLifetimeOperationStatus GetLastDestroyStatus() const;

  template<typename Result, typename Query>
  [[nodiscard]] std::optional<Result> QueryDisplay(uint64_t expectedGeneration, Query&& query) const
  {
    auto lease = AcquireDisplayReadLease(expectedGeneration);
    if (!lease)
      return std::nullopt;
    return std::invoke(std::forward<Query>(query), lease.GetDisplay());
  }

private:
  friend struct CEGLContextUtilsTestAccess;
  bool ActivateDisplayLifetime();
  [[nodiscard]] DisplayReadLease AcquireDisplayReadLease(uint64_t expectedGeneration) const;
  [[nodiscard]] bool IsDisplayOperational() const;
  void RecordCleanupFailure(DisplayLifetimeOperationStatus status);
  void TransferCleanupOwnership();
  [[nodiscard]] static std::size_t DeferredCleanupCountForTest();
  static void RetryDeferredCleanup();
  void SurfaceAttrib();
  [[nodiscard]] EGLPlatformSurfaceAttributes GetPlatformSurfaceAttributes(
      EGLint colorSpace) const;
  [[nodiscard]] EGLSurface CreatePlatformSurfaceCandidate(
      void* nativeWindow,
      EGLNativeWindowType nativeWindowLegacy,
      EGLConfig config,
      const EGLint* attributes);

  EGLenum m_platform{EGL_NONE};
  bool m_platformSupported{false};

  EGLDisplay m_eglDisplay{EGL_NO_DISPLAY};
  EGLSurface m_eglSurface{EGL_NO_SURFACE};
  EGLContext m_eglContext{EGL_NO_CONTEXT};
  EGLConfig m_eglConfig{}, m_eglHDRConfig{};
  EGLContext m_eglUploadContext{EGL_NO_CONTEXT};
  mutable CCriticalSection m_textureUploadLock;

  PFNEGLSETDAMAGEREGIONKHRPROC m_eglSetDamageRegionKHR{nullptr};
  bool m_partialUpdateSupport{false};
  bool m_bufferAgeSupport{false};
  bool m_damageRegionError{false};
  bool m_pendingGuiDamage{false};
  std::vector<std::array<float, 4>> m_pendingGuiRects;
  std::optional<EGLVideoDamageRegion> m_pendingVideoDamage;

  struct DisplayLifetimeState
  {
    mutable std::mutex mutex;
    std::condition_variable drained;
    DisplayLifetimeStatus status{DisplayLifetimeStatus::INACTIVE};
    uint64_t activeGeneration{0};
    uint64_t lastGeneration{0};
    std::size_t activeQueries{0};
    std::map<std::thread::id, std::size_t> threadQueries;
    DisplayLifetimeOperationStatus lastFailure{DisplayLifetimeOperationStatus::SUCCESS};
  };

  // Lock order: lifetime state before any caller-owned capability publication lock. The lifetime
  // mutex is released during native EGL work and while termination dispatch executes.
  std::shared_ptr<DisplayLifetimeState> m_displayLifetimeState{
      std::make_shared<DisplayLifetimeState>()};
  std::function<EGLBoolean(EGLDisplay)> m_terminateDisplay{eglTerminate};
  std::function<EGLBoolean(EGLDisplay, EGLSurface, EGLSurface, EGLContext)> m_makeCurrent{
      eglMakeCurrent};
  std::function<EGLBoolean(EGLDisplay, EGLContext)> m_destroyContext{eglDestroyContext};
  std::function<EGLBoolean(EGLDisplay, EGLSurface)> m_destroySurface{eglDestroySurface};
  std::function<EGLSurface(EGLDisplay, EGLConfig, void*, const EGLint*)>
      m_createPlatformWindowSurface;
  std::function<EGLBoolean(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*)> m_chooseConfig{
      eglChooseConfig};
};

/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "EglSurfaceCapabilities.h"
#include "QualifiedOutputSurfaceTransition.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include "WinSystemWayland.h"
#ifdef TARGET_WEBOS
#include "WinSystemWaylandWebOS.h"
#endif
#include "utils/EGLUtils.h"
#include "windowing/linux/WinSystemEGL.h"

#include <wayland-egl.hpp>

namespace KODI::VIDEO
{
struct ExternalOutputActivationEvidence;
}

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

#ifdef TARGET_WEBOS
using CWinSystemWaylandImpl = CWinSystemWaylandWebOS;
#else
using CWinSystemWaylandImpl = CWinSystemWayland;
#endif

class CWinSystemWaylandEGLContext : public KODI::WINDOWING::LINUX::CWinSystemEGL,
                                    public CWinSystemWaylandImpl
{
public:
  CWinSystemWaylandEGLContext();
  ~CWinSystemWaylandEGLContext() override = default;

  bool CreateNewWindow(const std::string& name,
                       bool fullScreen,
                       RESOLUTION_INFO& res) override;
  bool PrepareWindowSystemDestruction() override;
  bool DestroyWindow() override;
  bool DestroyWindowSystem() override;
  void SetDirtyRegions(const CDirtyRegionList& dirtyRegions) override
  {
    m_eglContext.SetDamagedRegions(dirtyRegions);
  }
  int GetBufferAge() override { return m_eglContext.GetBufferAge(); }

  bool BindTextureUploadContext() override;
  bool UnbindTextureUploadContext() override;
  bool HasContext() override;
  bool SetVideoOutput(const VideoPicture* videoPicture) override;
  void CompleteQualifiedVideoOutputActivation(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization);
  bool IsVideoOutputPresentationBlocked() const override
  {
    return !AllowsQualifiedVideoPresentation(
        m_outputPresentationAdmission.load(std::memory_order_acquire));
  }

  [[nodiscard]] WaylandEglSurfaceCapabilityPublication GetEglSurfaceCapabilities() const;
  [[nodiscard]] KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
  GetOutputPreparationSurfaceSnapshot() const override;
  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot>
  GetQualifiedActiveOutputSnapshot() const;
  [[nodiscard]] KODI::VIDEO::QualifiedOutputPresentationReadiness
  ObserveQualifiedOutputPresentationReadiness(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const override;
  [[nodiscard]] bool StageQualifiedVideoDrawForNextPresent(
      const KODI::VIDEO::QualifiedVideoDrawToken& token) override;
  KODI::CSignalRegistration RegisterOnQualifiedNativePresentationSubmission(
      const QualifiedNativePresentationSubmissionHandler& handler) override;
  [[nodiscard]] static std::optional<uint8_t>
  ResolveOutputPreparationSurfaceChannelDepth(
      const std::function<bool(EGLint attribute, EGLint& value)>& query);

protected:
  /**
   * Inheriting classes should override InitWindowSystem() without parameters
   * and call this function there with appropriate parameters
   */
  bool InitWindowSystemEGL(EGLint renderableType, EGLint apiType);

  CSizeInt GetNativeWindowAttachedSize();
  void PresentFrame(bool rendered);
  void SetContextSize(CSizeInt size) override;

  virtual bool CreateContext() = 0;
  virtual void OnContextCreated() {}
  [[nodiscard]] virtual bool OnContextDestroying() { return true; }
  // Narrow native-destruction seam. Production uses CEGLContextUtils::Destroy();
  // kodi-test may override only to prove fail-closed ordering without a real EGL display.
  [[nodiscard]] virtual CEGLContextUtils::DisplayLifetimeOperationStatus
  DestroyEglContextForWindowSystem();
  virtual void OnVideoOutputSurfaceRecreated(KODI::VIDEO::OutputSurfaceEncoding encoding) {}
  virtual void OnVideoOutputTransitionRejected(KODI::VIDEO::OutputSurfaceEncoding recoveredEncoding)
  {
  }
  [[nodiscard]] QualifiedOutputSurfaceTransitionStatus TransitionQualifiedOutputSurface(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);

  // Read a command-qualified physical EGL snapshot under the surface authority's lock.
  // The caller separately supplies its backend owner and GUI resource evidence.
  [[nodiscard]] bool ObserveExternalOutputSurfaceEvidence(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      KODI::VIDEO::ExternalOutputActivationEvidence& evidence) const;

  wayland::egl_window_t m_nativeWindow;

private:
  //! Video FPS on the EGL route: the picture a swap carried, matched to that swap's
  //! compositor feedback. (The Vulkan route reports through the RenderManager permit.)
  struct PresentedVideoRateSubmission
  {
    uint64_t feedbackId{};
    VideoPictureIdentity picture;
    uint64_t observationInterval{};
  };
  void TrackPresentedVideoRate(uint64_t feedbackId, const VideoPictureIdentity& picture);
  void ObservePresentedVideoRate(const NativePresentationFeedback& feedback);
  std::mutex m_presentedVideoRateMutex;
  std::deque<PresentedVideoRateSubmission> m_presentedVideoRateSubmissions;
  KODI::CSignalRegistration m_presentedVideoRateRegistration;

  // Terminal teardown has two ordered, independently retryable phases.
  // Wayland authority/GUI retirement must complete before context-loss
  // semantics are allowed to destroy current-context physical resources.
  bool m_waylandPreparedForWindowSystemDestruction{false};
  bool m_contextPreparedForWindowSystemDestruction{false};
  enum class PhysicalSurfaceTransitionResult
  {
    ADOPTED,
    REPLACED,
    RESTORED,
    // No EGL surface lifetime was retired or replaced. The predecessor, if
    // any, remains the only physical fact.
    FAILED_BEFORE_REPLACEMENT,
    // The destructive Wayland EGL transaction has retired or replaced a
    // surface, but no qualified successor lifetime could be published.
    // The old output authority must therefore be revoked after the EGL mutex
    // is released.
    FAILED_AFTER_REPLACEMENT,
  };

  [[nodiscard]] PhysicalSurfaceTransitionResult RecreateVideoOutputSurface(
      KODI::VIDEO::OutputSurfaceEncoding encoding, const char* reason);
  [[nodiscard]] static bool IsHdrSurfaceEncoding(KODI::VIDEO::OutputSurfaceEncoding encoding);
  [[nodiscard]] EGLint ResolveEglColorSpace(KODI::VIDEO::OutputSurfaceEncoding encoding) const;
  WaylandEglSurfaceCapabilityUpdateStatus ResetEglSurfaceCapabilities();
  [[nodiscard]] bool BeginOutputPreparationSurfaceLifetime(
      KODI::VIDEO::OutputSurfaceEncoding encoding);
  [[nodiscard]] bool PublishOutputPreparationSurfaceAvailable(
      KODI::VIDEO::OutputSurfaceEncoding encoding, bool hdr);

  KODI::VIDEO::OutputSurfacePreparationProducerOwner
      m_outputPreparationSurfaceOwner;
  CWaylandEglSurfaceCapabilityState m_eglSurfaceCapabilities;
  uint64_t m_eglDisplayGeneration{0};
  uint64_t m_lastDestroyedOutputSurfaceGeneration{0};
  // Serializes the physical EGL mutation itself. Command admission owns the
  // semantic ordering; this also keeps legacy bootstrap recreation from
  // interleaving an admitted contract transition.
  mutable std::mutex m_videoOutputSurfaceMutex;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
      m_lastQualifiedSurfaceCommand;
  std::optional<KODI::VIDEO::QualifiedVideoDrawToken> m_pendingQualifiedVideoDraw;
  uint64_t m_qualifiedNativePresentationSubmissionGeneration{0};
  CSignalHandlerList<QualifiedNativePresentationSubmissionHandler>
      m_qualifiedNativePresentationSubmissionHandlers;
  // Set only after a destructive replacement has published an AVAILABLE
  // surface lifetime. The reissued command must adopt this exact record; it
  // may not infer physical authority from matching PQ/HLG encoding alone.
  std::optional<QualifiedOutputSurfaceLifetime> m_qualifiedPhysicalSurfaceLifetime;
  // A rejected contract transition may restore SDR for GUI/control rendering,
  // but it must never authorize the rejected PQ/HLG video target there.
  std::atomic<OutputPresentationAdmission> m_outputPresentationAdmission{
      OutputPresentationAdmission::NONE};
};

}
}
}

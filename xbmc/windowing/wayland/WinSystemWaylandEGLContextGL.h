/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "OpenGLContextLifetime.h"
#include "WinSystemWaylandEGLContext.h"
#include "cores/VideoPlayer/VideoRenderers/FrameBufferObject.h"
#include "rendering/gl/GuiCompositeShaderGL.h"
#include "rendering/gl/RenderSystemGL.h"
#include "utils/EGLUtils.h"
#include "windowing/GuiSdrPeakLuminance.h"
#include "windowing/PresentationGeometry.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>
#ifdef HAVE_LIBPLACEBO
#include <libplacebo/log.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>
#endif

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

class CVaapiProxy;

/*!\brief Window-system-owned lifetime of Kodi's committed default GL drawable.
 *
 * This authority is deliberately distinct from EGL display, EGL surface and
 * OpenGL-context lifetimes.  A new generation is published only by the window
 * system at a committed drawable realization/replacement boundary; consumers
 * must never derive it from dimensions or native handles.
 */
struct OpenGLRenderSurfaceLifetimeSnapshot
{
  uint64_t contextGeneration{};
  uint64_t surfaceGeneration{};
  uint32_t pixelWidth{};
  uint32_t pixelHeight{};

  [[nodiscard]] bool IsCurrent() const
  {
    return contextGeneration != 0 && surfaceGeneration != 0 && pixelWidth != 0 &&
           pixelHeight != 0;
  }
};

struct OpenGLVideoPresentationDamage
{
  uint64_t drawableGeneration{};
  int x{};
  int y{};
  int width{};
  int height{};

  [[nodiscard]] bool IsValid() const
  {
    return drawableGeneration != 0 && x >= 0 && y >= 0 && width > 0 && height > 0;
  }
};

// This table is intentionally local to the Wayland GUI composite boundary.
// It permits the state guard to be tested without requiring a live EGL
// drawable; production supplies direct OpenGL calls.
struct WaylandGuiCompositeGlApi
{
  std::function<void(GLenum, GLint*)> getInteger;
  std::function<GLboolean(GLenum)> isEnabled;
  std::function<void(GLenum)> activeTexture;
  std::function<void(GLsizei, GLuint*)> genVertexArrays;
  std::function<void(GLuint)> bindVertexArray;
  std::function<void(GLuint)> useProgram;
  std::function<void(GLenum, GLuint)> bindBuffer;
  std::function<void(GLenum, GLuint)> bindTexture;
  std::function<void(GLenum, GLenum, GLenum, GLenum)> blendFuncSeparate;
  std::function<void(GLenum)> enable;
  std::function<void(GLenum)> disable;
  std::function<void(GLint, GLint, GLsizei, GLsizei)> scissor;
  std::function<void(GLint, GLint, GLsizei, GLsizei)> viewport;
  std::function<void(GLsizei, const GLuint*)> deleteVertexArrays;
};

// The GUI shader emits straight RGB and coverage alpha. Keep the backend
// realization of SOURCE_OVER explicit, including accumulated destination
// coverage, rather than relying on glBlendFunc's shared alpha factors.
struct WaylandGuiCompositeBlendFactors
{
  GLenum sourceRgb{GL_SRC_ALPHA};
  GLenum destinationRgb{GL_ONE_MINUS_SRC_ALPHA};
  GLenum sourceAlpha{GL_ONE};
  GLenum destinationAlpha{GL_ONE_MINUS_SRC_ALPHA};

  constexpr bool operator==(const WaylandGuiCompositeBlendFactors&) const = default;
};

[[nodiscard]] constexpr WaylandGuiCompositeBlendFactors GetWaylandGuiCompositeBlendFactors()
{
  return {};
}

class CWaylandGuiCompositeInvocationStateGuard
{
public:
  explicit CWaylandGuiCompositeInvocationStateGuard(const WaylandGuiCompositeGlApi& api);
  CWaylandGuiCompositeInvocationStateGuard(
      const CWaylandGuiCompositeInvocationStateGuard&) = delete;
  CWaylandGuiCompositeInvocationStateGuard& operator=(
      const CWaylandGuiCompositeInvocationStateGuard&) = delete;
  ~CWaylandGuiCompositeInvocationStateGuard();

  [[nodiscard]] bool IsValid() const { return m_privateVertexArray != 0; }

private:
  const WaylandGuiCompositeGlApi& m_api;
  GLint m_program{};
  GLint m_vertexArray{};
  GLint m_arrayBuffer{};
  GLint m_activeTexture{GL_TEXTURE0};
  GLint m_texture0{};
  GLint m_blendSrcRgb{};
  GLint m_blendDstRgb{};
  GLint m_blendSrcAlpha{};
  GLint m_blendDstAlpha{};
  GLboolean m_blendEnabled{GL_FALSE};
  GLint m_viewport[4]{};
  GLboolean m_scissorEnabled{GL_FALSE};
  GLint m_scissorBox[4]{};
  GLuint m_privateVertexArray{};
};

[[nodiscard]] inline bool IsCurrentOpenGLVideoPresentationDamage(
    const std::optional<KODI::WINDOWING::PresentationGeometry>& geometry,
    const OpenGLVideoPresentationDamage& damage)
{
  return geometry && geometry->IsValid() && geometry->drawableGeneration &&
         geometry->drawableGeneration->IsValid() && damage.IsValid() &&
         damage.drawableGeneration == geometry->drawableGeneration->value;
}

class CWinSystemWaylandEGLContextGL : public CWinSystemWaylandEGLContext, public CRenderSystemGL
{
public:
  using CWinSystemWaylandEGLContext::Register;
  static void Register();
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();
  bool InitRenderSystem() override;
  [[nodiscard]] static std::optional<CSizeInt> ResolveCommittedDrawableExtentForRenderSystem(
      const std::optional<KODI::WINDOWING::PresentationGeometry>& presentation);

  // Implementation of CWinSystemBase via CWinSystemWaylandEGLContext
  CRenderSystemBase *GetRenderSystem() override { return this; }
  [[nodiscard]] bool UsesCompositorManagedHdrOutput() const noexcept override { return true; }
  // A retained composition does not swap every refresh. Subtracting the age of the
  // last swap from media time would pin picture selection until another swap occurs.
  // Use the existing display-latency estimate without a pass-age adjustment. Do not
  // claim a refresh anchor: this backend has not qualified an independent vblank grid.
  float GetFrameLatencyAdjustment() override { return 0.0f; }
  bool InitWindowSystem() override;
  KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override;
  bool SubmitCurrentOutputAuthorizationCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override;
  bool SetVideoOutput(const VideoPicture* videoPicture) override;
  KODI::VIDEO::PresentationTargetCoordinatorResult PublishGuiPresentationTarget(
      const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
      const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable) override;
  [[nodiscard]] bool PreservesPresentationTargetOnVideoDetach() const noexcept override
  {
    return true;
  }
  bool SetGuiCompositing(int colorTransfer) override;
  KODI::VIDEO::GuiCompositePreparationProducerSnapshot
  GetOutputPreparationGuiSnapshot() const override;
  [[nodiscard]] static KODI::VIDEO::GuiCompositeEncoding
  ResolveOutputPreparationGuiEncoding(bool hdrComposite);
  GuiCompositeRenderDisposition BeginGuiComposite(bool guiWillRender) override;
  bool CanRetainGuiForVideo() const override;
  bool TryBeginRetainedGuiComposite() override;
  int GetBufferAge() override;
  void EndGuiComposite() override;
  void CompositeGui() override;
  void ObserveGuiRenderExecution(bool executed) override;
  [[nodiscard]] GuiCompositeRenderDisposition GetGuiCompositeRenderDisposition() const
  {
    return m_guiCompositeRenderDisposition.load(std::memory_order_acquire);
  }
  bool IsHdrComposite() const override
  {
    return m_guiCompositingRequested.load(std::memory_order_acquire);
  }
  // Observed size of the last wl_egl_window buffer attachment. This may lag
  // the requested physical render extent across a fractional-scale resize.
  // It remains useful observation of the current attachment, but must not be
  // republished as authority for a newly requested render lifetime.
  CSizeInt GetAttachedBufferSize() { return GetNativeWindowAttachedSize(); }
  [[nodiscard]] OpenGLContextLifetimeSnapshot GetOpenGLContextLifetimeSnapshot() const
  {
    return m_openGLContextLifetime.Snapshot();
  }
  [[nodiscard]] std::optional<OpenGLContextLifetimeLease> AcquireOpenGLContextLease(
      uint64_t expectedGeneration) const
  {
    return m_openGLContextLifetime.AcquireCurrentLease(expectedGeneration);
  }
  [[nodiscard]] OpenGLRenderSurfaceLifetimeSnapshot GetOpenGLRenderSurfaceLifetimeSnapshot() const
  {
    return m_openGLRenderSurfaceLifetime;
  }
  bool SetVideoPresentationDamage(const OpenGLVideoPresentationDamage& damage)
  {
    if (!IsCurrentOpenGLVideoPresentationDamage(GetPresentationGeometry(), damage))
      return false;
    m_eglContext.SetVideoPresentationDamage(
        {damage.drawableGeneration, damage.x, damage.y, damage.width, damage.height});
    return true;
  }
  void ClearVideoPresentationDamage() { m_eglContext.ClearVideoPresentationDamage(); }
  [[nodiscard]] OpenGLContextRetirementObserverRegistration
  RegisterOpenGLContextRetirementObserver(
      std::weak_ptr<IOpenGLContextRetirementObserver> observer)
  {
    return m_openGLContextLifetime.RegisterRetirementObserver(std::move(observer));
  }
  [[nodiscard]] OpenGLContextObserverRetentionResult RetainOpenGLContextRetirementObserver(
      uint64_t expectedGeneration,
      std::shared_ptr<IOpenGLContextRetirementObserver> observer)
  {
    return m_openGLContextLifetime.RetainRetirementObserver(expectedGeneration,
                                                            std::move(observer));
  }
  pl_gpu GetPlaceboGpu() const { return m_placeboGL ? m_placeboGL->gpu : nullptr; }
  pl_renderer GetPlaceboRenderer() const { return m_placeboRenderer; }

protected:
  bool CreateContext() override;
  void OnContextCreated() override;
  [[nodiscard]] bool OnContextDestroying() override;
  void OnVideoOutputSurfaceRecreated(KODI::VIDEO::OutputSurfaceEncoding encoding) override;
  void OnVideoOutputTransitionRejected(
      KODI::VIDEO::OutputSurfaceEncoding recoveredEncoding) override;
  bool RetireGuiCompositeResourcesForWindowDestruction() override;
  void SetContextSize(CSizeInt size) override;
  void SetVSyncImpl(bool enable) override;
  void PresentRenderImpl(bool rendered) override;
  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy* p) const;
  };

  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;

 private:
   // This authority is distinct from EGL display and surface lifetimes. It is
   // published only after the GL context is bound, and retired before EGL
   // destroys that exact context.
   COpenGLContextLifetime m_openGLContextLifetime;
   const std::optional<KODI::VIDEO::OutputOwnerInstanceIdentity> m_externalOutputSurfaceOwner{
       KODI::VIDEO::AllocateOutputOwnerInstanceIdentity()};
   void ReconcileExternalVideoOutput();
   // This is the sole producer of the default-drawable lifetime used by the
   // standalone renderer presentation adapter.  It is not an output-policy
   // generation and owns no EGL/GL object.
   OpenGLRenderSurfaceLifetimeSnapshot m_openGLRenderSurfaceLifetime;
   uint64_t m_nextOpenGLRenderSurfaceGeneration{};
   void PublishOpenGLRenderSurfaceLifetime();
   void PublishOpenGLRenderSurfaceLifetime(CSizeInt physicalExtent,
                                           bool replacement = true);
   void UpdateOpenGLRenderSurfaceLifetime(const OpenGLContextLifetimeSnapshot& context,
                                          CSizeInt physicalExtent,
                                          bool replacement);

   // GL-only physical bundle. This remains below VideoGuiCompositeParticipant:
   // the common model sees only its backend-issued generation and typed
   // READY/retirement results, never a GL object.
   struct GuiCompositeGlResource
   {
     KODI::VIDEO::GuiCompositePreparationRequest request;
     KODI::VIDEO::GuiCompositeResourceIdentity identity;
     std::unique_ptr<CFrameBufferObject> fbo;
     std::unique_ptr<CGuiCompositeShaderGL> shader;
     int width{0};
     int height{0};
     bool clean{false};
     bool guiWillRender{true};
     bool retainContentThisPass{false};
     KODI::VIDEO::GuiSemanticState semantics;
     std::optional<KODI::VIDEO::GuiContentValidity> contentValidity;
     std::optional<KODI::VIDEO::GuiProducerCompletion> producerCompletion;
     std::function<void()> cleanupObserver;
   };

   struct GuiCompositeGlCandidateBuildResult
   {
     enum class Status
     {
       READY,
       SHADER_FAILED,
       FBO_FAILED,
     };

     Status status{Status::SHADER_FAILED};
     std::unique_ptr<GuiCompositeGlResource> resource;
   };

   struct HdrSurfaceIsolationGeometry
   {
     CSizeInt logicalSurface;
     CSizeInt attachedBuffer;
   };

   struct GuiRenderPassGlStateSnapshot
   {
     GLfloat clearColor[4]{};
     GLboolean colorWriteMask[4]{};
     GLint viewport[4]{};
     GLboolean scissorEnabled{GL_FALSE};
     GLint scissorBox[4]{};
   };

   // Backend-local deterministic seam for kodi-test. Production leaves this
   // unset and uses the real shader/FBO construction below.
   struct GuiCompositeBackendTestHooks
   {
     std::function<GuiCompositeGlCandidateBuildResult(
         const KODI::VIDEO::GuiCompositePreparationRequest&, CSizeInt)> build;
     std::function<KODI::VIDEO::GuiCompositeParticipantStatus(
         const KODI::VIDEO::GuiCompositePreparationRequest&,
         KODI::VIDEO::GuiCompositeBackendPreparationResult,
         std::optional<KODI::VIDEO::GuiCompositeResourceIdentity>)>
         report;
     std::function<std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>()> snapshot;
     std::function<KODI::VIDEO::GuiCompositeParticipantStatus(
         const KODI::VIDEO::GuiCompositeResourceIdentity&,
         KODI::VIDEO::GuiCompositeRetirementCompletion)>
         complete;
     std::function<KODI::VIDEO::GuiCompositeParticipantStatus(
         const KODI::VIDEO::GuiCompositeResourceIdentity&)>
         markUnavailable;
     std::function<KODI::VIDEO::GuiCompositeParticipantStatus(
         const KODI::VIDEO::GuiCompositeParticipantCandidate&)>
         revoke;
     // This narrow GL-only hook permits deterministic validation of the same
     // final-default-framebuffer isolation path when kodi-test has no EGL
     // drawable. Production leaves it unset and issues the real GL clear.
     std::function<void(CSizeInt)> initializeOpaqueDefaultFramebuffer;
     std::function<void(CSizeInt)> establishDefaultFramebufferPresentationState;
     std::function<bool(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)>
         beginGuiTarget;
     std::function<void(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)>
         clearGuiTarget;
     // Deterministic state-boundary seam for kodi-test. Production leaves
     // these unset and captures/restores the real current GL state.
     std::function<GuiRenderPassGlStateSnapshot()> captureGuiRenderPassState;
     std::function<void(const GuiRenderPassGlStateSnapshot&)> restoreGuiRenderPassState;
     std::optional<WaylandGuiCompositeGlApi> invocationGlApi;
   };

   [[nodiscard]] bool BeginModernGuiComposite(
       const KODI::VIDEO::GuiCompositePreparationRequest& request,
       bool guiWillRender, bool retainContent = false);
   void EndModernGuiComposite();
   [[nodiscard]] bool CaptureGuiRenderPassGlState();
   void RestoreGuiRenderPassGlState();
   void EstablishDefaultFramebufferPresentationState(CSizeInt extent);
   void PublishFullModernGuiValidity();
   [[nodiscard]] std::optional<KODI::VIDEO::GuiSemanticState>
   GetModernGuiSemanticState() const;
   void InitializeDefaultFramebufferOpaque(CSizeInt attachedBuffer, bool hdr);
   [[nodiscard]] static HdrSurfaceIsolationGeometry GetHdrSurfaceIsolationGeometry(
       CSizeInt logicalSurface, CSizeInt attachedBuffer);
   void LogSurfaceIsolation(const char* state,
                            bool hdr,
                            CSizeInt logicalSurface,
                            CSizeInt attachedBuffer,
                            int eglAlphaSize,
                            bool fullOpaqueFramebufferInit) const;
   void CompositeModernGui();
   [[nodiscard]] bool PrepareModernGuiCandidate(
       const KODI::VIDEO::GuiCompositePreparationRequest& request);
   [[nodiscard]] bool PrepareModernGuiCandidate(
       const KODI::VIDEO::GuiCompositePreparationRequest& request, CSizeInt size);
   [[nodiscard]] GuiCompositeGlCandidateBuildResult BuildModernGuiCandidate(
       const KODI::VIDEO::GuiCompositePreparationRequest& request, CSizeInt size);
   [[nodiscard]] static bool ShouldProduceModernGuiCandidate(
      const std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>& participant,
      const KODI::VIDEO::GuiCompositePreparationRequest& request);
  void SynchronizeModernGuiActivation();
   void DestroyModernGuiResourcesForContext();
   void RetireModernGuiResourcesForOutputTeardown();
   void RequestModernGuiOutputTeardown();
   void AdoptDirectGuiOutputContract();
   void DestroyModernGuiResource(GuiCompositeGlResource& resource);
   void RetireModernGuiResource(GuiCompositeGlResource& resource);
   [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositeResourceIdentity>
   AllocateGuiResourceIdentity();
   bool BeginOutputPreparationGuiLifetime(
       KODI::VIDEO::GuiCompositeEncoding encoding);
   bool PublishOutputPreparationGuiAvailable(
       KODI::VIDEO::GuiCompositeEncoding encoding,
       KODI::VIDEO::OutputColorRange range,
       float sdrReferenceWhiteNits,
       uint64_t preparedResourceGeneration = 0);
   void RetireOutputPreparationGuiLifetime();
   KODI::WINDOWING::GuiSdrPeakLuminance ResolveCurrentGuiSdrPeakLuminance();
   [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositePreparationRequest>
   GetModernGuiPreparationRequest() const;

   friend class CTestWaylandGuiCompositeGlLifecycleAccess;
   void SetGuiCompositeBackendTestHooks(GuiCompositeBackendTestHooks hooks)
   {
     m_guiCompositeBackendTestHooks = std::move(hooks);
   }

   // SetGuiCompositing may be called by the video thread. It publishes only
   // the requested contract state; all GL-backed state is applied by the
   // process/render thread in BeginGuiComposite.
   std::atomic_bool m_guiCompositingRequested{false};
   mutable std::mutex m_modernGuiPreparationMutex;
   // This carries immutable modern facts only. It is deliberately not a
   // backend resource owner and therefore has no GUI resource generation.
   std::optional<KODI::VIDEO::GuiCompositePreparationRequest> m_modernGuiPreparation;
   // Set only for the explicit no-video-output teardown route. It is consumed
   // on the process/render thread with the GL context current, after the
   // surface-replacement revocation has made the HDR GUI participant retire.
   std::atomic_bool m_modernGuiOutputTeardownRequested{false};

   // Process/render-thread-owned modern physical resources. Candidate is
   // never rendered until its exact participant resource is ACTIVE.
   std::unique_ptr<GuiCompositeGlResource> m_activeModernGuiResource;
   std::unique_ptr<GuiCompositeGlResource> m_candidateModernGuiResource;
   uint64_t m_nextGuiResourceGeneration{0};
   bool m_modernGuiRendering{false};
   bool m_hdrPresentationSurface{false};
   bool m_hdrFramebufferIsolationLogged{false};
   int m_hdrEglAlphaSize{0};
   std::optional<GuiCompositeBackendTestHooks> m_guiCompositeBackendTestHooks;
   std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> m_boundModernGuiResource;
   std::optional<GuiRenderPassGlStateSnapshot> m_guiRenderPassGlState;

   // Process/render-thread-owned applied state.
   // Published at BeginGuiComposite so renderer-layer routing can use the
   // exact disposition for this frame without reading process-thread-owned GL
   // members from another thread.
   std::atomic<GuiCompositeRenderDisposition> m_guiCompositeRenderDisposition{
       GuiCompositeRenderDisposition::DIRECT};
   bool m_guiCompositing{false};
   bool m_compositeShaderAttempted{false};
   std::optional<KODI::VIDEO::OutputColorRange> m_guiCompositeRange;
   KODI::VIDEO::GuiCompositePreparationProducerOwner m_outputPreparationGuiOwner;

   CFrameBufferObject m_guiFbo;
   int m_guiFboWidth{0};
   int m_guiFboHeight{0};
   bool m_guiFboClean{false};
   bool m_guiWillRender{true};
   std::unique_ptr<CGuiCompositeShaderGL> m_compositeShader;
   std::optional<KODI::WINDOWING::GuiSdrPeakLuminance> m_guiSdrPeakDiagnostic;
   pl_log m_placeboLog{nullptr};
   pl_opengl m_placeboGL{nullptr};
   pl_renderer m_placeboRenderer{nullptr};
};

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI

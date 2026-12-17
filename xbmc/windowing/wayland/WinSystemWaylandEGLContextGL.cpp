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
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererFBO.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererOpenGL.h"
#ifdef HAVE_LIBPLACEBO
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.h"
#endif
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
#include <cmath>
#include <cstdlib>
#include <limits>

#include <EGL/eglext.h>

namespace
{
KODI::WINDOWING::WAYLAND::WaylandGuiCompositeGlApi MakeRealWaylandGuiCompositeGlApi()
{
  KODI::WINDOWING::WAYLAND::WaylandGuiCompositeGlApi api;
  api.getInteger = [](GLenum name, GLint* value) { glGetIntegerv(name, value); };
  api.isEnabled = [](GLenum capability) { return glIsEnabled(capability); };
  api.activeTexture = [](GLenum texture) { glActiveTexture(texture); };
  api.genVertexArrays = [](GLsizei count, GLuint* arrays) { glGenVertexArrays(count, arrays); };
  api.bindVertexArray = [](GLuint array) { glBindVertexArray(array); };
  api.useProgram = [](GLuint program) { glUseProgram(program); };
  api.bindBuffer = [](GLenum target, GLuint buffer) { glBindBuffer(target, buffer); };
  api.bindTexture = [](GLenum target, GLuint texture) { glBindTexture(target, texture); };
  api.blendFuncSeparate = [](GLenum srcRgb, GLenum dstRgb, GLenum srcAlpha, GLenum dstAlpha)
  { glBlendFuncSeparate(srcRgb, dstRgb, srcAlpha, dstAlpha); };
  api.enable = [](GLenum capability) { glEnable(capability); };
  api.disable = [](GLenum capability) { glDisable(capability); };
  api.scissor = [](GLint x, GLint y, GLsizei width, GLsizei height)
  { glScissor(x, y, width, height); };
  api.viewport = [](GLint x, GLint y, GLsizei width, GLsizei height)
  { glViewport(x, y, width, height); };
  api.deleteVertexArrays = [](GLsizei count, const GLuint* arrays)
  { glDeleteVertexArrays(count, arrays); };
  return api;
}
} // namespace

using namespace KODI::WINDOWING::WAYLAND;

CWaylandGuiCompositeInvocationStateGuard::CWaylandGuiCompositeInvocationStateGuard(
    const WaylandGuiCompositeGlApi& api)
  : m_api(api)
{
  m_api.getInteger(GL_CURRENT_PROGRAM, &m_program);
  m_api.getInteger(GL_VERTEX_ARRAY_BINDING, &m_vertexArray);
  m_api.getInteger(GL_ARRAY_BUFFER_BINDING, &m_arrayBuffer);
  m_api.getInteger(GL_ACTIVE_TEXTURE, &m_activeTexture);
  m_api.activeTexture(GL_TEXTURE0);
  m_api.getInteger(GL_TEXTURE_BINDING_2D, &m_texture0);
  m_api.getInteger(GL_BLEND_SRC_RGB, &m_blendSrcRgb);
  m_api.getInteger(GL_BLEND_DST_RGB, &m_blendDstRgb);
  m_api.getInteger(GL_BLEND_SRC_ALPHA, &m_blendSrcAlpha);
  m_api.getInteger(GL_BLEND_DST_ALPHA, &m_blendDstAlpha);
  m_blendEnabled = m_api.isEnabled(GL_BLEND);
  m_api.getInteger(GL_VIEWPORT, m_viewport);
  m_scissorEnabled = m_api.isEnabled(GL_SCISSOR_TEST);
  m_api.getInteger(GL_SCISSOR_BOX, m_scissorBox);

  m_api.genVertexArrays(1, &m_privateVertexArray);
  if (m_privateVertexArray != 0)
    m_api.bindVertexArray(m_privateVertexArray);
}

CWaylandGuiCompositeInvocationStateGuard::~CWaylandGuiCompositeInvocationStateGuard()
{
  m_api.useProgram(static_cast<GLuint>(m_program));
  m_api.bindVertexArray(static_cast<GLuint>(m_vertexArray));
  m_api.bindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_arrayBuffer));

  m_api.activeTexture(GL_TEXTURE0);
  m_api.bindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_texture0));
  m_api.activeTexture(static_cast<GLenum>(m_activeTexture));

  m_api.blendFuncSeparate(static_cast<GLenum>(m_blendSrcRgb),
                          static_cast<GLenum>(m_blendDstRgb),
                          static_cast<GLenum>(m_blendSrcAlpha),
                          static_cast<GLenum>(m_blendDstAlpha));
  if (m_blendEnabled == GL_TRUE)
    m_api.enable(GL_BLEND);
  else
    m_api.disable(GL_BLEND);

  if (m_scissorEnabled == GL_TRUE)
    m_api.enable(GL_SCISSOR_TEST);
  else
    m_api.disable(GL_SCISSOR_TEST);
  m_api.scissor(m_scissorBox[0], m_scissorBox[1], m_scissorBox[2], m_scissorBox[3]);
  m_api.viewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);

  if (m_privateVertexArray != 0)
    m_api.deleteVertexArrays(1, &m_privateVertexArray);
}

void CWinSystemWaylandEGLContextGL::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandEGLContextGL::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandEGLContextGL>();
}

bool CWinSystemWaylandEGLContextGL::InitRenderSystem()
{
  if (!CRenderSystemGL::InitRenderSystem())
    return false;

  const auto drawableExtent = ResolveCommittedDrawableExtentForRenderSystem(
      GetPresentationGeometry());
  if (!drawableExtent)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL GL: committed drawable extent unavailable during render-system init");
    return false;
  }

  return CRenderSystemGL::ResetRenderSystem(drawableExtent->Width(), drawableExtent->Height());
}

std::optional<CSizeInt>
CWinSystemWaylandEGLContextGL::ResolveCommittedDrawableExtentForRenderSystem(
    const std::optional<KODI::WINDOWING::PresentationGeometry>& presentation)
{
  if (!presentation || !presentation->IsValid())
    return std::nullopt;

  return presentation->drawableExtent;
}

bool CWinSystemWaylandEGLContextGL::InitWindowSystem()
{
  if (!CWinSystemWaylandEGLContext::InitWindowSystemEGL(EGL_OPENGL_BIT, EGL_OPENGL_API))
  {
    return false;
  }

#ifdef HAVE_LIBPLACEBO
  CRendererLibplacebo::Register();
#endif
  RETRO::CRPProcessInfo::RegisterRendererFactory(new RETRO::CRendererFactoryDMAOpenGL);
  RETRO::CRPProcessInfo::RegisterRendererFactory(new RETRO::CRendererFactoryOpenGL);
  RETRO::CRPProcessInfo::RegisterRendererFactory(new RETRO::CRendererFactoryFBO);

  bool general, deepColor;
  m_vaapiProxy.reset(WAYLAND::VaapiProxyCreate());
  WAYLAND::VaapiProxyConfig(m_vaapiProxy.get(), GetConnection()->GetDisplay(),
                            m_eglContext.GetEGLDisplay());
  WAYLAND::VAAPIRegisterRenderGL(m_vaapiProxy.get(), general, deepColor);
  if (general)
  {
    WAYLAND::VAAPIRegisterIntegrated(m_vaapiProxy.get(), deepColor);
  }

  CBufferObjectFactory::ClearBufferObjects();
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
  CUDMABufferObject::Register();
#endif
#if defined(HAVE_LINUX_DMA_HEAP)
  CDMAHeapBufferObject::Register();
#endif

  CScreenshotSurfaceGL::Register();

  SetQualifiedOutputSurfaceTransitionHandler(
      [this](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
      { return TransitionQualifiedOutputSurface(command); });
  SetActiveOutputCommitHandler(
      [this](const KODI::VIDEO::OutputPresentationAuthorization& authorization)
      { CompleteQualifiedVideoOutputActivation(authorization); });

  return true;
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CWinSystemWaylandEGLContextGL::SubmitCurrentOutputAuthorizationCommandWithStatus(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  // RenderManager constructed this request from the same immutable output
  // environment and contract as the video command. Validate before handing
  // the command to the sole Phase-8 coordinator; no bridge-local settings or
  // display query can make an already-authorized command mean something else.
  if (command.guiPreparation && !command.guiPreparation->IsValid())
    return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::INVALID;
  const auto delivery = SubmitCurrentOutputAuthorizationCommandWithGuiParticipant(
      command, command.RequiresGuiParticipant());
  if (delivery != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED &&
      delivery != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE &&
      delivery != KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING)
    return delivery;

  // A contract-induced surface replacement revoked the old preparation
  // lifetime before this command became a coordinator successor. Do not let
  // its GUI request masquerade as physical preparation; the exact reissued
  // command owns that later work.
  if (delivery == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING)
    return delivery;

  if (!command.guiPreparation)
  {
    // An accepted output contract with no modern GUI participant is an
    // explicit return to direct GUI rendering (normally SDR_DIRECT). Revoke
    // the render-thread request as well as the logical preparation snapshot;
    // otherwise an ACTIVE HDR GUI FBO can survive the surface replacement and
    // keep the process in composited mode after video stops or switches to SDR.
    AdoptDirectGuiOutputContract();
    return delivery;
  }

  const bool requested = command.guiPreparation->contract.encoding !=
                         KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT;
  {
    std::scoped_lock lock(m_modernGuiPreparationMutex);
    m_modernGuiPreparation = *command.guiPreparation;
  }
  m_guiCompositingRequested.store(requested, std::memory_order_release);
  return delivery;
}

bool CWinSystemWaylandEGLContextGL::SubmitCurrentOutputAuthorizationCommand(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  const auto status = SubmitCurrentOutputAuthorizationCommandWithStatus(command);
  return status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED ||
         status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE ||
         status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING;
}

bool CWinSystemWaylandEGLContextGL::SetVideoOutput(const VideoPicture* videoPicture)
{
  if (!CWinSystemWaylandEGLContext::SetVideoOutput(videoPicture))
    return false;

  // nullptr is the renderer's explicit end-of-video-output transition. It is
  // distinct from an SDR frame transition, which remains qualified by its
  // current output command. Do not let an invalidated HDR GUI request survive
  // into the newly-created SDR surface.
  if (!videoPicture)
    RequestModernGuiOutputTeardown();

  return true;
}

void CWinSystemWaylandEGLContextGL::OnVideoOutputSurfaceRecreated(
    KODI::VIDEO::OutputSurfaceEncoding encoding)
{
  const bool hdr = encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR;
  m_hdrPresentationSurface = hdr;
  m_hdrFramebufferIsolationLogged = false;

  // The EGL surface changed but the main wl_surface did not. Reassert the
  // compositor contract before its first replacement buffer is committed.
  ReassertMainSurfaceOpaqueRegion();
  EGLint alphaSize{0};
  if (eglGetConfigAttrib(m_eglContext.GetEGLDisplay(), m_eglContext.GetEGLConfig(hdr),
                         EGL_ALPHA_SIZE, &alphaSize) != EGL_TRUE)
    alphaSize = -1;
  m_hdrEglAlphaSize = alphaSize;
  const CSizeInt observedAttachedBuffer = GetNativeWindowAttachedSize();
  const CSizeInt physicalExtent = GetBufferSize();
  const auto geometry =
      GetHdrSurfaceIsolationGeometry(GetSurfaceSize(), observedAttachedBuffer);
  LogSurfaceIsolation("SURFACE_RECREATED", hdr, geometry.logicalSurface,
                      geometry.attachedBuffer, alphaSize, false);

  // The replacement surface is already current at this boundary. The observed
  // attachment may still describe its predecessor until a subsequent Wayland
  // commit. GetBufferSize() is the physical extent already requested for this
  // replacement lifetime, so do not republish the predecessor attachment as
  // the new drawable geometry.
  //
  // This is physical surface initialization only; it neither creates nor
  // promotes video-output authority.
  InitializeDefaultFramebufferOpaque(physicalExtent, hdr);
  PublishOpenGLRenderSurfaceLifetime(physicalExtent);
}

void CWinSystemWaylandEGLContextGL::OnVideoOutputTransitionRejected(
    KODI::VIDEO::OutputSurfaceEncoding recoveredEncoding)
{
  // The base transition has restored and published this exact SDR surface
  // lifetime. Revoke only the failed video's HDR GUI participant; the next
  // GUI frame consumes this request and returns to the direct SDR control
  // path. A stale rejected command never reaches this callback.
  if (recoveredEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
    return;

  CLog::Log(LOGWARNING,
            "WAYLAND EGL GL: qualified video transition rejected; recovering GUI control on SDR surface");
  RequestModernGuiOutputTeardown();
}

std::optional<KODI::VIDEO::GuiCompositePreparationRequest>
CWinSystemWaylandEGLContextGL::GetModernGuiPreparationRequest() const
{
  std::scoped_lock lock(m_modernGuiPreparationMutex);
  return m_modernGuiPreparation;
}

std::optional<KODI::VIDEO::GuiSemanticState>
CWinSystemWaylandEGLContextGL::GetModernGuiSemanticState() const
{
  if (!m_activeModernGuiResource)
    return std::nullopt;
  return m_activeModernGuiResource->semantics;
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

void CWinSystemWaylandEGLContextGL::PublishOpenGLRenderSurfaceLifetime()
{
  // Ordinary publication observes the buffer that is actually attached now.
  // Resize/replacement boundaries that own a newer requested physical extent
  // use the explicit overload below.
  PublishOpenGLRenderSurfaceLifetime(GetNativeWindowAttachedSize());
}

void CWinSystemWaylandEGLContextGL::PublishOpenGLRenderSurfaceLifetime(
    CSizeInt physicalExtent, bool replacement)
{
  UpdateOpenGLRenderSurfaceLifetime(m_openGLContextLifetime.Snapshot(), physicalExtent,
                                    replacement);
}

void CWinSystemWaylandEGLContextGL::UpdateOpenGLRenderSurfaceLifetime(
    const OpenGLContextLifetimeSnapshot& context, CSizeInt physicalExtent, bool replacement)
{
  if (!context.IsCurrent() || physicalExtent.Width() <= 0 || physicalExtent.Height() <= 0)
  {
    // A missing drawable is not an old drawable. Consumers fail closed until
    // the window system publishes a new committed lifetime.
    m_openGLRenderSurfaceLifetime = {};
    return;
  }

  // Shell activation/configure notifications can repeat the same committed size.
  // Only the owner of an actual replacement may advance a same-size lifetime.
  if (!replacement && m_openGLRenderSurfaceLifetime.IsCurrent() &&
      m_openGLRenderSurfaceLifetime.contextGeneration == context.generation &&
      m_openGLRenderSurfaceLifetime.pixelWidth == static_cast<uint32_t>(physicalExtent.Width()) &&
      m_openGLRenderSurfaceLifetime.pixelHeight == static_cast<uint32_t>(physicalExtent.Height()))
    return;

  if (m_nextOpenGLRenderSurfaceGeneration == std::numeric_limits<uint64_t>::max())
  {
    m_openGLRenderSurfaceLifetime = {};
    return;
  }

  m_openGLRenderSurfaceLifetime = {context.generation, ++m_nextOpenGLRenderSurfaceGeneration,
                                   static_cast<uint32_t>(physicalExtent.Width()),
                                   static_cast<uint32_t>(physicalExtent.Height())};
  CLog::LogF(LOGDEBUG,
             "WAYLAND EGL GL: committed default drawable contextGeneration={} surfaceGeneration={} extent={}x{}",
             context.generation, m_openGLRenderSurfaceLifetime.surfaceGeneration,
             m_openGLRenderSurfaceLifetime.pixelWidth, m_openGLRenderSurfaceLifetime.pixelHeight);
}

KODI::VIDEO::PresentationTargetCoordinatorResult
CWinSystemWaylandEGLContextGL::PublishGuiPresentationTarget(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable)
{
  using namespace KODI::VIDEO;
  // This hook observes geometry, not output intent. A repeated configure must
  // not nominate an SDR compatibility target over an already active/preparing
  // HDR target for the exact same drawable. RenderManager's correlated output
  // reconciliation remains responsible for real encoding transitions.
  if (surface && drawable && surface->IsValid() && drawable->IsValid())
  {
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    const auto matchesHdrDrawable = [&](const auto& target) {
      return target && target->identity.surface == *surface &&
             target->identity.drawable == *drawable &&
             target->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR;
    };
    if (matchesHdrDrawable(targets.active) || matchesHdrDrawable(targets.preparing))
      return PresentationTargetCoordinatorResult::ACCEPTED;
  }
  return CWinSystemBase::PublishGuiPresentationTarget(surface, drawable);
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

  // This is a size observation, not an explicit EGL surface replacement.
  PublishOpenGLRenderSurfaceLifetime(size, false);
}

void CWinSystemWaylandEGLContextGL::SetVSyncImpl(bool enable)
{
  // Unsupported
}

void CWinSystemWaylandEGLContextGL::PresentRenderImpl(bool rendered)
{
  if (std::getenv("KODI_WAYLAND_FINAL_FRAME_OBSERVER") != nullptr)
  {
    static uint64_t observationSequence{0};
    if (observationSequence < 512)
    {
      ++observationSequence;
      GLint drawFramebuffer{0};
      GLint readFramebuffer{0};
      GLint viewport[4]{};
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
      glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
      glGetIntegerv(GL_VIEWPORT, viewport);

      const bool framebufferSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB) == GL_TRUE;
      const bool blend = glIsEnabled(GL_BLEND) == GL_TRUE;
      const auto disposition =
          m_guiCompositeRenderDisposition.load(std::memory_order_acquire);
      const auto activeGeneration =
          m_activeModernGuiResource ? m_activeModernGuiResource->identity.generation : 0;
      const bool guiWillRender =
          m_activeModernGuiResource ? m_activeModernGuiResource->guiWillRender : false;
      const bool guiClean =
          m_activeModernGuiResource ? m_activeModernGuiResource->clean : true;

      GLfloat center[4]{};
      bool centerValid{false};
      if (readFramebuffer == 0 && viewport[2] > 0 && viewport[3] > 0)
      {
        while (glGetError() != GL_NO_ERROR)
        {
        }
        glReadPixels(viewport[0] + viewport[2] / 2, viewport[1] + viewport[3] / 2, 1, 1,
                     GL_RGBA, GL_FLOAT, center);
        centerValid = glGetError() == GL_NO_ERROR;
      }

      CLog::Log(
          LOGWARNING,
          "WAYLAND-FINAL-FRAME sequence={} rendered={} disposition={} activeGui={} "
          "guiWillRender={} guiClean={} drawFbo={} readFbo={} viewport={},{},{},{} "
          "framebufferSrgb={} blend={} centerValid={} rgba={:.6f},{:.6f},{:.6f},{:.6f}",
          observationSequence, rendered ? "true" : "false", static_cast<int>(disposition),
          activeGeneration, guiWillRender ? "true" : "false", guiClean ? "true" : "false",
          drawFramebuffer, readFramebuffer, viewport[0], viewport[1], viewport[2], viewport[3],
          framebufferSrgb ? "true" : "false", blend ? "true" : "false",
          centerValid ? "true" : "false", center[0], center[1], center[2], center[3]);
    }
  }

  if (!m_guiCompositing)
  {
    if (const auto request = GetModernGuiPreparationRequest())
    {
      // A modern READY/ACTIVE physical resource is the only authority that
      // may publish a non-zero GUI resource generation. Never overwrite that
      // identity with the legacy zero-generation bridge on each presentation.
      uint64_t resourceGeneration{0};
      if (const auto participant = GetGuiCompositeParticipantSnapshot())
      {
        if (participant->active &&
            KODI::VIDEO::SameGuiCompositePreparationRequest(participant->active->request, *request))
        {
          resourceGeneration = participant->active->resource.generation;
        }
        else if (participant->ready &&
                 KODI::VIDEO::SameGuiCompositePreparationRequest(participant->ready->request, *request))
        {
          resourceGeneration = participant->ready->resource.generation;
        }
      }
      if (resourceGeneration != 0)
      {
        static_cast<void>(PublishOutputPreparationGuiAvailable(
            request->contract.encoding, request->contract.range,
            request->contract.sdrReferenceWhiteNits, resourceGeneration));
      }
    }
    else
    {
      const auto range = UseLimitedColor() ? KODI::VIDEO::OutputColorRange::LIMITED
                                           : KODI::VIDEO::OutputColorRange::FULL;
      const auto referenceWhite = ResolveCurrentGuiSdrPeakLuminance();
      static_cast<void>(PublishOutputPreparationGuiAvailable(
          ResolveOutputPreparationGuiEncoding(false), range, referenceWhite.nits));
    }
  }

  PresentFrame(rendered);
  ReconcileExternalVideoOutput();
}

void CWinSystemWaylandEGLContextGL::ReconcileExternalVideoOutput()
{
  using namespace KODI::VIDEO;
  auto& service = GetVideoOutputTransitionService();
  std::optional<CurrentOutputAuthorizationCommand> command;
  std::optional<OutputTransitionCorrelation> correlation;
  std::vector<OutputOwnerResourceBinding> retiring;
  {
    std::lock_guard lock(service.Mutex());
    auto& observer = service.Authority();
    const auto& pending = observer.Coordinator().GetPending();
    if (pending && service.Mailbox().Empty() && !service.Mailbox().ActivationDeferred())
    {
      command = observer.CurrentCommand();
      correlation = observer.Coordinator().Correlate(pending->transitionGeneration);
    }
    if (!observer.Coordinator().GetRetiring().empty())
    {
      for (const auto& binding : observer.OwnerBindings())
      {
        if (binding.lifecycle == OutputOwnerBindingLifecycle::RETIRING &&
          binding.requirement.HasToken() && binding.ownerResourceGeneration &&
          !binding.ownerInstanceIdentity &&
          (binding.kind == OutputResourceKind::METADATA || binding.kind == OutputResourceKind::GUI_COMPOSITE))
          retiring.push_back(binding);
      }
    }
  }
  // Query platform lifetime authorities without holding the output authority mutex. Only report terminal
  // evidence for the exact resource, not the fact that a newer generation is active.
  for (const auto& binding : retiring)
  {
    const bool terminal = binding.kind == OutputResourceKind::METADATA
        ? IsImageDescriptionResourceTerminal(*binding.ownerResourceGeneration)
        : IsGuiCompositeResourceTerminal(GuiCompositeResourceIdentity{*binding.ownerResourceGeneration});
    if (!terminal)
      continue;
    if (binding.currentOwner.IsValid())
      static_cast<void>(service.CompleteOwnerResourceRetirement(binding.currentOwner, binding.kind,
          *binding.requirement.token, OutputResourceCompletion::TERMINAL_SUCCESS));
    else if (binding.correlation)
      static_cast<void>(service.CompleteOwnerResourceRetirement(*binding.correlation, binding.kind,
          *binding.requirement.token, OutputResourceCompletion::TERMINAL_SUCCESS));
  }
  if (!command || !correlation || !command->preparation || !m_externalOutputSurfaceOwner)
    return;

  ExternalOutputActivationEvidence evidence;
  evidence.surfaceOwner = *m_externalOutputSurfaceOwner;
  if (!ObserveExternalOutputSurfaceEvidence(*command, evidence))
    return;
  if (command->preparation->gui.preparedResourceGeneration != 0)
  {
    const auto gui = GetGuiCompositeParticipantSnapshot();
    if (!gui || !gui->active || !gui->activePhysicalResourceAvailable || !command->guiPreparation ||
        !SameGuiCompositePreparationRequest(gui->active->request, *command->guiPreparation) ||
        !m_activeModernGuiResource || m_activeModernGuiResource->identity != gui->active->resource)
      return;
    evidence.gui = gui->active->resource;
  }
  // Platform execution is on the GL owner thread. Recheck the mailbox and exact authority
  // correlation after querying the physical owners, so a newer command cannot inherit this proof.
  std::lock_guard lock(service.Mutex());
  if (!service.Mailbox().Empty() || service.Mailbox().ActivationDeferred() ||
      service.Mailbox().QualificationGeneration() != command->qualificationGeneration)
    return;
  const auto result = service.Authority().ReconcileExternalOutputActivation(*correlation, *command, evidence);
  if (result == OutputOwnerBindingStatus::BOUND)
    CLog::Log(LOGINFO, "GL-OUTPUT-ACTIVATION correlation={}:{} surface={} metadata={} gui={} result=ACTIVE",
              correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration,
              evidence.surfaceGeneration, evidence.metadataGeneration,
              evidence.gui ? evidence.gui->generation : 0);
}

KODI::VIDEO::GuiCompositePreparationProducerSnapshot
CWinSystemWaylandEGLContextGL::GetOutputPreparationGuiSnapshot() const
{
  return m_outputPreparationGuiOwner.GetSnapshot();
}

KODI::VIDEO::GuiCompositeEncoding
CWinSystemWaylandEGLContextGL::ResolveOutputPreparationGuiEncoding(bool hdrComposite)
{
  // The OpenGL composite shader is the sRGB -> PQ path. HLG is not claimed.
  return hdrComposite ? KODI::VIDEO::GuiCompositeEncoding::SDR_IN_PQ
                      : KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT;
}

KODI::WINDOWING::GuiSdrPeakLuminance
CWinSystemWaylandEGLContextGL::ResolveCurrentGuiSdrPeakLuminance()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto guiSdrPeak = KODI::WINDOWING::ResolveGuiSdrPeakLuminance(
      settings->GetBool(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE),
      std::nullopt,
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE));

  if (!m_guiSdrPeakDiagnostic || *m_guiSdrPeakDiagnostic != guiSdrPeak)
  {
    const char* source =
        guiSdrPeak.source == KODI::WINDOWING::GuiSdrPeakSource::SYSTEM
            ? "system"
            : guiSdrPeak.source == KODI::WINDOWING::GuiSdrPeakSource::USER_SETTING
                  ? "user-setting"
                  : "fallback";
    CLog::Log(LOGDEBUG,
              "WAYLAND-HDR-GUI-PEAK nits={} normalizedPq={} source={}",
              guiSdrPeak.nits, guiSdrPeak.normalizedPq, source);
    m_guiSdrPeakDiagnostic = guiSdrPeak;
  }

  return guiSdrPeak;
}

bool CWinSystemWaylandEGLContextGL::BeginOutputPreparationGuiLifetime(
    KODI::VIDEO::GuiCompositeEncoding encoding)
{
  const auto result = m_outputPreparationGuiOwner.BeginPhysicalLifetime(
      encoding, KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED);
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED ||
      result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
  {
    return true;
  }

  CLog::Log(LOGERROR,
            "WAYLAND EGL GL: GUI producer begin failed status={} "
            "publicationGeneration={} encoding={}",
            static_cast<int>(result.status), result.publicationGeneration,
            static_cast<int>(encoding));
  return false;
}

bool CWinSystemWaylandEGLContextGL::PublishOutputPreparationGuiAvailable(
    KODI::VIDEO::GuiCompositeEncoding encoding,
    KODI::VIDEO::OutputColorRange range,
    float sdrReferenceWhiteNits,
    uint64_t preparedResourceGeneration)
{
  if (!std::isfinite(sdrReferenceWhiteNits) || sdrReferenceWhiteNits <= 0.0F)
    return false;

  if (encoding == KODI::VIDEO::GuiCompositeEncoding::SDR_IN_PQ && m_compositeShader)
    m_compositeShader->SetSdrPeak(sdrReferenceWhiteNits / 10000.0F);

  const auto result = m_outputPreparationGuiOwner.PublishAvailable(
      encoding, sdrReferenceWhiteNits, range,
      KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED, preparedResourceGeneration);
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED ||
      result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
  {
    return true;
  }

  CLog::Log(LOGERROR,
            "WAYLAND EGL GL: GUI producer commit failed status={} "
            "publicationGeneration={} encoding={} referenceWhite={} range={}",
            static_cast<int>(result.status), result.publicationGeneration,
            static_cast<int>(encoding), sdrReferenceWhiteNits, static_cast<int>(range));
  return false;
}

void CWinSystemWaylandEGLContextGL::RetireOutputPreparationGuiLifetime()
{
  const auto result = m_outputPreparationGuiOwner.RetirePhysicalLifetime();
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
      result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL GL: GUI producer retirement failed status={} "
              "publicationGeneration={}",
              static_cast<int>(result.status), result.publicationGeneration);
  }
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

void CWinSystemWaylandEGLContextGL::OnContextCreated()
{
  m_guiCompositeRenderDisposition.store(GuiCompositeRenderDisposition::DIRECT,
                                        std::memory_order_release);
  if (!m_openGLContextLifetime.PublishCurrent())
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL GL: failed to publish exact OpenGL context lifetime");
  }
  PublishOpenGLRenderSurfaceLifetime();

  // The requested compositing contract survives context recreation, but all
  // applied state belongs to the newly current GL context. Force the render
  // thread to apply that request again and permit one fresh shader attempt.
  m_guiCompositing = false;
  m_compositeShaderAttempted = false;
  m_guiFboWidth = 0;
  m_guiFboHeight = 0;
  m_guiFboClean = false;
  m_guiWillRender = true;
  m_guiSdrPeakDiagnostic.reset();
  m_guiCompositeRange.reset();
  const auto modernRequest = GetModernGuiPreparationRequest();
  static_cast<void>(BeginOutputPreparationGuiLifetime(
      modernRequest ? modernRequest->contract.encoding : ResolveOutputPreparationGuiEncoding(false)));

#ifdef HAVE_LIBPLACEBO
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
#endif
}

bool CWinSystemWaylandEGLContextGL::OnContextDestroying()
{
  const auto retiringContext = m_openGLContextLifetime.Snapshot();
  const auto retirement = m_openGLContextLifetime.RetireCurrent();
  for (const auto& result : retirement.results)
  {
    CLog::Log(LOGINFO,
              "WAYLAND EGL GL: OpenGL context retirement generation={} disposition={}",
              result.contextGeneration, static_cast<int>(result.disposition));
  }

  if (retirement.status != OpenGLContextRetirementStatus::QUIESCENT)
  {
    CLog::Log(LOGWARNING,
              "WAYLAND EGL GL: OpenGL context retirement unresolved generation={} status={} "
              "observerResults={}",
              retirement.contextGeneration, static_cast<int>(retirement.status),
              retirement.results.size());
    return false;
  }

  if (retiringContext.IsCurrent() && retirement.results.empty())
  {
    CLog::Log(LOGDEBUG,
              "WAYLAND EGL GL: OpenGL context retirement generation={} has no observers",
              retiringContext.generation);
  }

  // The common participant retains the semantic active contract, while these
  // GL bundles are terminally deleted with their owning context current.
  DestroyModernGuiResourcesForContext();

  // Retire every compositor object while the old context is still current.
  // Keep m_guiCompositingRequested unchanged: it is the cross-thread contract
  // and will be reapplied by BeginGuiComposite after context creation.
  RetireOutputPreparationGuiLifetime();
  m_guiFbo.Cleanup();
  m_guiFboWidth = 0;
  m_guiFboHeight = 0;
  m_guiFboClean = false;
  m_guiWillRender = true;
  m_compositeShader.reset();
  m_compositeShaderAttempted = false;
  m_guiCompositeRange.reset();
  m_guiCompositing = false;
  m_guiSdrPeakDiagnostic.reset();

#ifdef HAVE_LIBPLACEBO
  if (m_placeboRenderer)
    pl_renderer_destroy(&m_placeboRenderer);

  if (m_placeboGL)
    pl_opengl_destroy(&m_placeboGL);

  if (m_placeboLog)
    pl_log_destroy(&m_placeboLog);
#endif
  m_guiCompositeRenderDisposition.store(GuiCompositeRenderDisposition::DIRECT,
                                        std::memory_order_release);
  return true;
}

bool CWinSystemWaylandEGLContextGL::RetireGuiCompositeResourcesForWindowDestruction()
{
  m_guiRenderPassGlState.reset();

  // Application shutdown has already revoked the exact participant through
  // ColorManager. Unlike ordinary context loss, this terminal physical path
  // must report COMPLETE for each matching resource while the EGL context is
  // current.
  RetireModernGuiResourcesForOutputTeardown();
  return true;
}

bool CWinSystemWaylandEGLContextGL::SetGuiCompositing(int colorTransfer)
{
  // The modern qualified path has already supplied an immutable contract.
  // Keep this scalar entry point solely as the physical compatibility bridge;
  // it must not reinterpret a later renderer-local transfer value.
  const auto modernRequest = GetModernGuiPreparationRequest();
  const bool requested = modernRequest
                             ? modernRequest->contract.encoding !=
                                   KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT
                             : colorTransfer != 0;
  const bool previous =
      m_guiCompositingRequested.exchange(requested, std::memory_order_acq_rel);

  if (previous != requested)
  {
    CLog::Log(LOGINFO,
              "WAYLAND EGL GL: SetGuiCompositing colorTransfer={} requested={}",
              colorTransfer,
              requested ? "true" : "false");
  }

  // This method may execute on the video thread. Do not create, destroy, or
  // mutate GL-backed resources here. BeginGuiComposite applies the request on
  // the process/render thread while the GL context is current.
  return requested;
}

std::optional<KODI::VIDEO::GuiCompositeResourceIdentity>
CWinSystemWaylandEGLContextGL::AllocateGuiResourceIdentity()
{
  if (m_nextGuiResourceGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  return KODI::VIDEO::GuiCompositeResourceIdentity{++m_nextGuiResourceGeneration};
}

void CWinSystemWaylandEGLContextGL::DestroyModernGuiResource(GuiCompositeGlResource& resource)
{
  // Called only by the process/render thread while this EGL context is current.
  // GL deletion transfers any deferred command-stream reference to the driver;
  // Kodi retains no physical GUI ownership after these named deletes return.
  if (resource.fbo)
    resource.fbo->Cleanup();
  resource.shader.reset();
  resource.fbo.reset();
  if (resource.cleanupObserver)
    resource.cleanupObserver();
}

void CWinSystemWaylandEGLContextGL::RetireModernGuiResource(GuiCompositeGlResource& resource)
{
  const auto identity = resource.identity;
  DestroyModernGuiResource(resource);
  if (m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->complete)
  {
    static_cast<void>(m_guiCompositeBackendTestHooks->complete(
        identity, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE));
  }
  else
  {
    static_cast<void>(CompleteGuiCompositeRetirement(
        identity, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE));
  }
  CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=RETIREMENT_COMPLETE resource={}",
            identity.generation);
}

bool CWinSystemWaylandEGLContextGL::PrepareModernGuiCandidate(
    const KODI::VIDEO::GuiCompositePreparationRequest& request)
{
  // GUI skin coordinates are transformed by CGraphicContext into Kodi's
  // physical render resolution. The backing FBO therefore follows the
  // requested Wayland buffer extent rather than attachment timing.
  return PrepareModernGuiCandidate(request, GetBufferSize());
}

bool CWinSystemWaylandEGLContextGL::PrepareModernGuiCandidate(
    const KODI::VIDEO::GuiCompositePreparationRequest& request, CSizeInt size)
{
  if (m_candidateModernGuiResource &&
      KODI::VIDEO::SameGuiCompositePreparationRequest(m_candidateModernGuiResource->request, request))
  {
    return true;
  }

  if (m_candidateModernGuiResource &&
      KODI::VIDEO::HasSameGuiCompositePhysicalPreparation(
          m_candidateModernGuiResource->request, request))
  {
    // A new frame authorization requalifies the one owned candidate bundle.
    // It must not manufacture a second FBO/shader lifetime before the first
    // exact READY candidate has a chance to join the Phase-8 commit.
    m_candidateModernGuiResource->request = request;
    return true;
  }

  if (m_candidateModernGuiResource)
  {
    // A replacement request can only arrive after coordinator invalidation.
    // Complete exactly that stale candidate's retirement after deleting it.
    RetireModernGuiResource(*m_candidateModernGuiResource);
    m_candidateModernGuiResource.reset();
  }

  if (size.Width() <= 0 || size.Height() <= 0)
    return false;

  CLog::Log(LOGDEBUG,
            "WAYLAND-GUI-COMPOSITE state=PREPARING authorization={} encoding={} range={} "
            "referenceWhite={}",
            request.authorization.identity.sequence, static_cast<int>(request.contract.encoding),
            static_cast<int>(request.contract.range), request.contract.sdrReferenceWhiteNits);
  auto built = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->build
                   ? m_guiCompositeBackendTestHooks->build(request, size)
                   : BuildModernGuiCandidate(request, size);
  if (built.status != GuiCompositeGlCandidateBuildResult::Status::READY || !built.resource)
  {
    if (built.resource)
      DestroyModernGuiResource(*built.resource);
    const auto report = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->report
                            ? m_guiCompositeBackendTestHooks->report(
                                  request, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED,
                                  std::nullopt)
                            : ReportGuiCompositePreparation(
                                  request, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED);
    (void)report;
    CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=FAILED authorization={} resource=absent",
              request.authorization.identity.sequence);
    return false;
  }

  // Generation assignment happens only after the complete backend bundle is
  // owned locally. A failed shader/FBO construction therefore never creates a
  // physical GUI identity.
  const auto identity = AllocateGuiResourceIdentity();
  if (!identity)
  {
    DestroyModernGuiResource(*built.resource);
    if (m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->report)
    {
      static_cast<void>(m_guiCompositeBackendTestHooks->report(
          request, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED, std::nullopt));
    }
    else
    {
      static_cast<void>(ReportGuiCompositePreparation(
          request, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED));
    }
    CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=FAILED authorization={} resource=absent",
              request.authorization.identity.sequence);
    return false;
  }

  auto candidate = std::move(built.resource);
  candidate->request = request;
  candidate->identity = *identity;
  candidate->width = size.Width();
  candidate->height = size.Height();
  const auto status = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->report
                          ? m_guiCompositeBackendTestHooks->report(
                                request, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY,
                                candidate->identity)
                          : ReportGuiCompositePreparation(
                                request, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY,
                                candidate->identity);
  if (status != KODI::VIDEO::GuiCompositeParticipantStatus::READY)
  {
    DestroyModernGuiResource(*candidate);
    CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=STALE authorization={} resource={}",
              request.authorization.identity.sequence, candidate->identity.generation);
    return false;
  }

  const auto candidateGeneration = candidate->identity.generation;
  m_candidateModernGuiResource = std::move(candidate);
  CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=READY authorization={} resource={}",
            request.authorization.identity.sequence, candidateGeneration);
  // This legacy collector publication is only the existing output-preparation
  // wake-up mechanism. Its publication generation is not the GUI resource
  // identity; candidate.identity above is the sole physical GUI generation.
  static_cast<void>(BeginOutputPreparationGuiLifetime(request.contract.encoding));
  static_cast<void>(PublishOutputPreparationGuiAvailable(
      request.contract.encoding, request.contract.range, request.contract.sdrReferenceWhiteNits,
      candidateGeneration));
  return true;
}

CWinSystemWaylandEGLContextGL::GuiCompositeGlCandidateBuildResult
CWinSystemWaylandEGLContextGL::BuildModernGuiCandidate(
    const KODI::VIDEO::GuiCompositePreparationRequest& request, CSizeInt size)
{
  std::string defines;
  if (request.contract.range == KODI::VIDEO::OutputColorRange::LIMITED)
    defines += "#define KODI_LIMITED_RANGE 1\n";

  auto resource = std::make_unique<GuiCompositeGlResource>();
  resource->shader = std::make_unique<CGuiCompositeShaderGL>(defines);
  if (!resource->shader->CompileAndLink())
    return {GuiCompositeGlCandidateBuildResult::Status::SHADER_FAILED, std::move(resource)};
  resource->shader->SetSdrPeak(request.contract.sdrReferenceWhiteNits / 10000.0F);

  resource->fbo = std::make_unique<CFrameBufferObject>();
  if (!resource->fbo->Initialize() ||
      !resource->fbo->CreateAndBindToTexture(GL_TEXTURE_2D, size.Width(), size.Height(), GL_RGBA))
  {
    return {GuiCompositeGlCandidateBuildResult::Status::FBO_FAILED, std::move(resource)};
  }
  return {GuiCompositeGlCandidateBuildResult::Status::READY, std::move(resource)};
}

void CWinSystemWaylandEGLContextGL::SynchronizeModernGuiActivation()
{
  const auto participant = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->snapshot
                               ? m_guiCompositeBackendTestHooks->snapshot()
                               : GetGuiCompositeParticipantSnapshot();
  if (!participant || !participant->active)
    return;

  const auto activeIdentity = participant->active->resource;
  if (m_activeModernGuiResource && m_activeModernGuiResource->identity == activeIdentity)
    return;
  if (!m_candidateModernGuiResource || m_candidateModernGuiResource->identity != activeIdentity)
    return;

  if (m_activeModernGuiResource)
  {
    RetireModernGuiResource(*m_activeModernGuiResource);
    m_activeModernGuiResource.reset();
  }
  m_activeModernGuiResource = std::move(m_candidateModernGuiResource);
  m_candidateModernGuiResource.reset();
  m_activeModernGuiResource->semantics = {};
  CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=ACTIVE resource={}",
            activeIdentity.generation);
}

void CWinSystemWaylandEGLContextGL::DestroyModernGuiResourcesForContext()
{
  // Context retirement is a terminal boundary for captured GL pass state.
  // Never restore it into a successor context.
  m_guiRenderPassGlState.reset();

  if (m_candidateModernGuiResource)
  {
    const KODI::VIDEO::GuiCompositeParticipantCandidate candidate{
        m_candidateModernGuiResource->request, m_candidateModernGuiResource->identity};
    const auto status = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->revoke
                            ? m_guiCompositeBackendTestHooks->revoke(candidate)
                            : RevokeGuiCompositeCandidate(candidate);
    DestroyModernGuiResource(*m_candidateModernGuiResource);
    if (status == KODI::VIDEO::GuiCompositeParticipantStatus::RETIRING)
    {
      if (m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->complete)
      {
        static_cast<void>(m_guiCompositeBackendTestHooks->complete(
            candidate.resource, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE));
      }
      else
      {
        static_cast<void>(CompleteGuiCompositeRetirement(
            candidate.resource, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE));
      }
    }
    CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=PHYSICAL_UNAVAILABLE resource={}",
              candidate.resource.generation);
    m_candidateModernGuiResource.reset();
  }

  // A context loss can arrive after the coordinator accepted an exact
  // PREPARING request but before this backend has acquired a GL bundle. That
  // request has no physical cleanup obligation, but its old-context authority
  // must not be allowed to construct a resource after recreation. Report the
  // exact no-resource failure through the ordinary participant path; a fresh
  // output authorization must request any rebuilt candidate.
  if (const auto snapshot = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->snapshot
                                ? m_guiCompositeBackendTestHooks->snapshot()
                                : GetGuiCompositeParticipantSnapshot();
      snapshot && snapshot->preparing && !snapshot->ready)
  {
    if (m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->report)
    {
      static_cast<void>(m_guiCompositeBackendTestHooks->report(
          *snapshot->preparing, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED,
          std::nullopt));
    }
    else
    {
      static_cast<void>(ReportGuiCompositePreparation(
          *snapshot->preparing, KODI::VIDEO::GuiCompositeBackendPreparationResult::FAILED));
    }
  }
  if (m_activeModernGuiResource)
  {
    const auto identity = m_activeModernGuiResource->identity;
    const auto status = m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->markUnavailable
                            ? m_guiCompositeBackendTestHooks->markUnavailable(
                                  identity)
                            : MarkActiveGuiCompositePhysicalUnavailable(
                                  identity);
    (void)status;
    DestroyModernGuiResource(*m_activeModernGuiResource);
    CLog::Log(LOGDEBUG, "WAYLAND-GUI-COMPOSITE state=PHYSICAL_UNAVAILABLE resource={}",
              identity.generation);
    m_activeModernGuiResource.reset();
  }
  m_modernGuiRendering = false;
}

void CWinSystemWaylandEGLContextGL::RequestModernGuiOutputTeardown()
{
  // SetVideoOutput may run on the video side of the renderer. Resource
  // destruction and participant retirement completion remain render-thread
  // work, so publish only the exact teardown request here.
  m_modernGuiOutputTeardownRequested.store(true, std::memory_order_release);
}

void CWinSystemWaylandEGLContextGL::AdoptDirectGuiOutputContract()
{
  bool hadModernPreparation{false};
  {
    std::scoped_lock lock(m_modernGuiPreparationMutex);
    hadModernPreparation = m_modernGuiPreparation.has_value();
    m_modernGuiPreparation.reset();
  }

  // Do not leave the legacy compatibility latch claiming HDR compositing
  // after the modern participant has been omitted by the authoritative output
  // contract. Physical resource retirement is consumed by BeginGuiComposite
  // on the render thread with the GL context current.
  const bool wasRequested =
      m_guiCompositingRequested.exchange(false, std::memory_order_acq_rel);
  if (hadModernPreparation || wasRequested)
    RequestModernGuiOutputTeardown();
}

void CWinSystemWaylandEGLContextGL::RetireModernGuiResourcesForOutputTeardown()
{
  // The surface replacement has revoked the output tuple before this owner
  // thread consumes the request. Delete only these backend-owned bundles and
  // complete their matching participant retirement; no new GUI authority is
  // fabricated for idle SDR.
  if (m_candidateModernGuiResource)
  {
    RetireModernGuiResource(*m_candidateModernGuiResource);
    m_candidateModernGuiResource.reset();
  }
  if (m_activeModernGuiResource)
  {
    RetireModernGuiResource(*m_activeModernGuiResource);
    m_activeModernGuiResource.reset();
  }

  {
    std::scoped_lock lock(m_modernGuiPreparationMutex);
    m_modernGuiPreparation.reset();
  }
  m_guiCompositingRequested.store(false, std::memory_order_release);
  m_modernGuiRendering = false;
}

bool CWinSystemWaylandEGLContextGL::ShouldProduceModernGuiCandidate(
    const std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>& participant,
    const KODI::VIDEO::GuiCompositePreparationRequest& request)
{
  // PREPARING authority and ACTIVE rendering are independent concerns.
  // An existing LKG may remain renderable while a physically distinct
  // successor still requires an exact backend-produced READY candidate.
  return participant && participant->preparing && !participant->ready &&
         KODI::VIDEO::SameGuiCompositePreparationRequest(*participant->preparing, request);
}

bool CWinSystemWaylandEGLContextGL::CaptureGuiRenderPassGlState()
{
  if (m_guiRenderPassGlState)
  {
    CLog::Log(LOGERROR,
              "CWinSystemWaylandEGLContextGL: duplicate GUI render-pass GL-state capture");
    return false;
  }

  if (m_guiCompositeBackendTestHooks &&
      m_guiCompositeBackendTestHooks->captureGuiRenderPassState)
  {
    m_guiRenderPassGlState =
        m_guiCompositeBackendTestHooks->captureGuiRenderPassState();
    return true;
  }

  GuiRenderPassGlStateSnapshot state;
  glGetFloatv(GL_COLOR_CLEAR_VALUE, state.clearColor);
  glGetBooleanv(GL_COLOR_WRITEMASK, state.colorWriteMask);
  glGetIntegerv(GL_VIEWPORT, state.viewport);
  state.scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
  glGetIntegerv(GL_SCISSOR_BOX, state.scissorBox);
  m_guiRenderPassGlState = state;
  return true;
}

void CWinSystemWaylandEGLContextGL::RestoreGuiRenderPassGlState()
{
  if (!m_guiRenderPassGlState)
    return;

  const auto state = *m_guiRenderPassGlState;
  if (m_guiCompositeBackendTestHooks &&
      m_guiCompositeBackendTestHooks->restoreGuiRenderPassState)
  {
    m_guiCompositeBackendTestHooks->restoreGuiRenderPassState(state);
    m_guiRenderPassGlState.reset();
    return;
  }

  glColorMask(state.colorWriteMask[0], state.colorWriteMask[1], state.colorWriteMask[2],
              state.colorWriteMask[3]);
  glClearColor(state.clearColor[0], state.clearColor[1], state.clearColor[2],
               state.clearColor[3]);
  glViewport(state.viewport[0], state.viewport[1], state.viewport[2], state.viewport[3]);
  glScissor(state.scissorBox[0], state.scissorBox[1], state.scissorBox[2],
            state.scissorBox[3]);
  if (state.scissorEnabled == GL_TRUE)
    glEnable(GL_SCISSOR_TEST);
  else
    glDisable(GL_SCISSOR_TEST);
  m_guiRenderPassGlState.reset();
}

void CWinSystemWaylandEGLContextGL::EstablishDefaultFramebufferPresentationState(CSizeInt extent)
{
  if (extent.Width() <= 0 || extent.Height() <= 0)
    return;

  if (m_guiCompositeBackendTestHooks &&
      m_guiCompositeBackendTestHooks->establishDefaultFramebufferPresentationState)
  {
    m_guiCompositeBackendTestHooks->establishDefaultFramebufferPresentationState(extent);
    return;
  }

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, extent.Width(), extent.Height());
  glScissor(0, 0, extent.Width(), extent.Height());
  glDisable(GL_SCISSOR_TEST);
}

int CWinSystemWaylandEGLContextGL::GetBufferAge()
{
  // The modern producer clears its own FBO in BeginModernGuiComposite.
  // EGL's default-drawable age cannot qualify the contents of that FBO.
  if (m_modernGuiRendering && m_boundModernGuiResource)
    return 0;
  return CWinSystemWaylandEGLContext::GetBufferAge();
}

bool CWinSystemWaylandEGLContextGL::CanRetainGuiForVideo() const
{
  if (m_modernGuiOutputTeardownRequested.load(std::memory_order_acquire) ||
      !m_activeModernGuiResource)
    return false;

  const auto request = GetModernGuiPreparationRequest();
  const auto participant = GetGuiCompositeParticipantSnapshot();
  const auto& active = *m_activeModernGuiResource;
  const auto extent = GetBufferSize();
  if (!request || !participant || !participant->active ||
      !participant->activePhysicalResourceAvailable || participant->preparing ||
      participant->ready || participant->requalifying ||
      participant->active->resource != active.identity ||
      !KODI::VIDEO::HasSameGuiCompositePhysicalPreparation(active.request, *request) ||
      !KODI::VIDEO::HasSameGuiCompositePhysicalPreparation(participant->active->request,
                                                            *request) ||
      !active.fbo || !active.fbo->IsValid() || !active.shader ||
      active.width != extent.Width() || active.height != extent.Height() ||
      !active.contentValidity || !active.producerCompletion ||
      !active.contentValidity->validRegion.IsValidFor(extent) ||
      !active.contentValidity->validRegion.Covers(KODI::VIDEO::GuiRenderRegion::FullExtent(extent)))
    return false;

  return KODI::VIDEO::QualifyGuiConsumerUse(
             *active.contentValidity, *active.producerCompletion,
             KODI::VIDEO::GuiConsumerObservation{active.identity, true}) ==
         KODI::VIDEO::GuiConsumerReadinessResult::READY;
}

bool CWinSystemWaylandEGLContextGL::TryBeginRetainedGuiComposite()
{
  // Called only on the application/render owner. Recheck at the actual
  // admission boundary; a failed probe must fall back to ordinary production.
  if (!CanRetainGuiForVideo())
    return false;
  const auto request = GetModernGuiPreparationRequest();
  if (!request || !BeginModernGuiComposite(*request, false, true))
    return false;
  m_guiCompositeRenderDisposition.store(GuiCompositeRenderDisposition::COMPOSITED,
                                        std::memory_order_release);
  return true;
}

bool CWinSystemWaylandEGLContextGL::BeginModernGuiComposite(
    const KODI::VIDEO::GuiCompositePreparationRequest& request,
    bool guiWillRender, bool retainContent)
{
  m_boundModernGuiResource.reset();
  SynchronizeModernGuiActivation();

  // Candidate production is driven by the authoritative participant state,
  // not by whether the current LKG happens to have the same GUI contract.
  // A may remain renderable while B independently advances PREPARING -> READY.
  const auto participant = GetGuiCompositeParticipantSnapshot();
  if (ShouldProduceModernGuiCandidate(participant, request))
  {
    static_cast<void>(PrepareModernGuiCandidate(request));
    SynchronizeModernGuiActivation();
  }

  // A READY candidate is intentionally not rendered or composited. If A is
  // still active, retain it until B's exact Phase-8 commit. Initial output
  // waits fail-closed for the first committed physical GUI resource.
  if (!m_activeModernGuiResource ||
      !KODI::VIDEO::HasSameGuiCompositeContract(m_activeModernGuiResource->request.contract,
                                                request.contract))
  {
    if (m_activeModernGuiResource)
    {
      m_activeModernGuiResource->semantics.renderExecution = {};
      // The modern request establishes the semantic requirement before
      // physical admission is known. A blocked frame is therefore still
      // REQUIRED; BLOCKED is published separately by BeginGuiComposite.
      m_activeModernGuiResource->semantics.composition =
          KODI::VIDEO::GuiCompositionRequirement::REQUIRED;
    }
    m_modernGuiRendering = false;
    return false;
  }

  // Only the explicit retained-content admission may keep old producer evidence.
  if (retainContent && (guiWillRender || !CanRetainGuiForVideo()))
    return false;

  auto& active = *m_activeModernGuiResource;
  active.retainContentThisPass = retainContent;
  active.guiWillRender = guiWillRender;
  active.semantics.renderExecution = {};
  active.semantics.composition = KODI::VIDEO::GuiCompositionRequirement::REQUIRED;
  m_modernGuiRendering = true;
  if (!guiWillRender)
    return true;

  const CSizeInt targetExtent{active.width, active.height};
  const KODI::VIDEO::GuiRenderPassRequest clearRequest{
      active.identity,
      targetExtent,
      KODI::VIDEO::GuiContentKind::UNDEFINED,
      KODI::VIDEO::GuiRenderPassLoadOperation::CLEAR,
      {0.0F, 0.0F, 0.0F, 0.0F},
      KODI::VIDEO::GuiRenderRegion::FullExtent(targetExtent)};
  const KODI::VIDEO::GuiRenderPassTargetObservation targetObservation{
      active.identity, targetExtent, true};
  if (KODI::VIDEO::QualifyGuiRenderPass(clearRequest, targetObservation, {}) !=
      KODI::VIDEO::GuiRenderPassQualificationResult::QUALIFIED)
  {
    m_modernGuiRendering = false;
    return false;
  }

  const bool bound = m_guiCompositeBackendTestHooks &&
                             m_guiCompositeBackendTestHooks->beginGuiTarget
                         ? m_guiCompositeBackendTestHooks->beginGuiTarget(active.identity,
                                                                           targetExtent)
                         : active.fbo && active.fbo->BeginRender();
  if (!bound)
  {
    m_modernGuiRendering = false;
    return false;
  }

  m_boundModernGuiResource = active.identity;
  active.contentValidity.reset();
  active.producerCompletion.reset();
  if (m_guiCompositeBackendTestHooks &&
      m_guiCompositeBackendTestHooks->captureGuiRenderPassState)
  {
    if (!CaptureGuiRenderPassGlState())
    {
      if ((!m_guiCompositeBackendTestHooks ||
           !m_guiCompositeBackendTestHooks->beginGuiTarget) &&
          active.fbo)
        active.fbo->EndRender();
      m_boundModernGuiResource.reset();
      m_modernGuiRendering = false;
      return false;
    }
    if (m_guiCompositeBackendTestHooks->clearGuiTarget)
      m_guiCompositeBackendTestHooks->clearGuiTarget(active.identity, targetExtent);
  }
  else if (m_guiCompositeBackendTestHooks && m_guiCompositeBackendTestHooks->clearGuiTarget)
  {
    m_guiCompositeBackendTestHooks->clearGuiTarget(active.identity, targetExtent);
  }
  else
  {
    if (!CaptureGuiRenderPassGlState())
    {
      if (active.fbo)
        active.fbo->EndRender();
      m_boundModernGuiResource.reset();
      m_modernGuiRendering = false;
      return false;
    }

    glViewport(0, 0, static_cast<GLsizei>(active.width), static_cast<GLsizei>(active.height));
    glScissor(0, 0, static_cast<GLsizei>(active.width), static_cast<GLsizei>(active.height));
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    const auto& state = *m_guiRenderPassGlState;
    glColorMask(state.colorWriteMask[0], state.colorWriteMask[1], state.colorWriteMask[2],
                state.colorWriteMask[3]);
    glClearColor(state.clearColor[0], state.clearColor[1], state.clearColor[2],
                 state.clearColor[3]);
  }
  active.clean = true;
  active.semantics.content = KODI::VIDEO::GuiContentKind::TRANSPARENT;
  return true;
}

void CWinSystemWaylandEGLContextGL::ObserveGuiRenderExecution(bool executed)
{
  if (!m_modernGuiRendering || !m_activeModernGuiResource || !executed)
    return;

  auto& semantics = m_activeModernGuiResource->semantics;
  semantics.renderExecution.executed = true;
  if (GetGUIElementCount() > 0)
    semantics.content = KODI::VIDEO::GuiContentKind::VALID;
}

void CWinSystemWaylandEGLContextGL::EndModernGuiComposite()
{
  if (!m_modernGuiRendering || !m_activeModernGuiResource)
    return;
  const CSizeInt presentationExtent{m_activeModernGuiResource->width,
                                    m_activeModernGuiResource->height};
  const auto boundIdentity = m_boundModernGuiResource;
  if (m_activeModernGuiResource->guiWillRender &&
      (!m_guiCompositeBackendTestHooks || !m_guiCompositeBackendTestHooks->beginGuiTarget) &&
      m_activeModernGuiResource->fbo)
    m_activeModernGuiResource->fbo->EndRender();
  const bool retained = m_activeModernGuiResource->retainContentThisPass &&
                        !m_activeModernGuiResource->guiWillRender && !boundIdentity &&
                        !m_activeModernGuiResource->semantics.renderExecution.executed &&
                        CanRetainGuiForVideo();
  if (!retained)
  {
    if (boundIdentity && *boundIdentity == m_activeModernGuiResource->identity)
      PublishFullModernGuiValidity();
    else
      m_activeModernGuiResource->contentValidity.reset();
    if (boundIdentity && *boundIdentity == m_activeModernGuiResource->identity &&
        m_activeModernGuiResource->guiWillRender &&
        m_activeModernGuiResource->semantics.renderExecution.executed)
    {
      m_activeModernGuiResource->producerCompletion =
          KODI::VIDEO::GuiProducerCompletion{m_activeModernGuiResource->identity, true};
    }
    else
    {
      m_activeModernGuiResource->producerCompletion.reset();
    }
  }
  m_activeModernGuiResource->retainContentThisPass = false;
  m_boundModernGuiResource.reset();
  if (m_hdrPresentationSurface)
  {
    InitializeDefaultFramebufferOpaque(GetBufferSize(), true);
  }
  else
  {
    GLboolean previousColorMask[4] = {};
    GLfloat previousClearColor[4] = {};
    glGetBooleanv(GL_COLOR_WRITEMASK, previousColorMask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, previousClearColor);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(previousColorMask[0], previousColorMask[1], previousColorMask[2],
                previousColorMask[3]);
    glClearColor(previousClearColor[0], previousClearColor[1], previousClearColor[2],
                 previousClearColor[3]);
  }
  EstablishDefaultFramebufferPresentationState(presentationExtent);
  RestoreGuiRenderPassGlState();
}

void CWinSystemWaylandEGLContextGL::PublishFullModernGuiValidity()
{
  if (!m_activeModernGuiResource || !m_boundModernGuiResource ||
      *m_boundModernGuiResource != m_activeModernGuiResource->identity ||
      !m_activeModernGuiResource->guiWillRender ||
      !m_activeModernGuiResource->semantics.renderExecution.executed)
    return;

  const CSizeInt extent{m_activeModernGuiResource->width, m_activeModernGuiResource->height};
  if (extent.Width() <= 0 || extent.Height() <= 0 ||
      m_activeModernGuiResource->semantics.content == KODI::VIDEO::GuiContentKind::UNDEFINED)
    return;

  m_activeModernGuiResource->contentValidity = KODI::VIDEO::GuiContentValidity{
      m_activeModernGuiResource->identity,
      m_activeModernGuiResource->semantics.content,
      KODI::VIDEO::GuiRenderRegion::FullExtent(extent)};
}

CWinSystemWaylandEGLContextGL::HdrSurfaceIsolationGeometry
CWinSystemWaylandEGLContextGL::GetHdrSurfaceIsolationGeometry(CSizeInt logicalSurface,
                                                               CSizeInt attachedBuffer)
{
  return {logicalSurface, attachedBuffer};
}

void CWinSystemWaylandEGLContextGL::LogSurfaceIsolation(const char* state,
                                                        bool hdr,
                                                        CSizeInt logicalSurface,
                                                        CSizeInt attachedBuffer,
                                                        int eglAlphaSize,
                                                        bool fullOpaqueFramebufferInit) const
{
  CLog::Log(LOGINFO,
            "WAYLAND-SURFACE-ISOLATION state={} mode={} logicalSurface={}x{} "
            "attachedBuffer={}x{} opaqueRegion={}x{} eglAlphaSize={} "
            "fullOpaqueFramebufferInit={}",
            state, hdr ? "HDR" : "SDR", logicalSurface.Width(), logicalSurface.Height(),
            attachedBuffer.Width(), attachedBuffer.Height(), logicalSurface.Width(),
            logicalSurface.Height(), eglAlphaSize,
            fullOpaqueFramebufferInit ? "true" : "false");
}

void CWinSystemWaylandEGLContextGL::InitializeDefaultFramebufferOpaque(CSizeInt attachedBuffer,
                                                                         bool hdr)
{
  if (attachedBuffer.Width() <= 0 || attachedBuffer.Height() <= 0)
    return;

  if (m_guiCompositeBackendTestHooks &&
      m_guiCompositeBackendTestHooks->initializeOpaqueDefaultFramebuffer)
  {
    m_guiCompositeBackendTestHooks->initializeOpaqueDefaultFramebuffer(attachedBuffer);
  }
  else
  {
    // CFrameBufferObject::EndRender binds framebuffer zero. Explicitly use
    // the attached physical extent rather than the logical presentation size:
    // an alpha-capable HDR surface may contain fractional-scale rows that
    // GraphicsContext does not represent. The transparent GUI FBO remains
    // untouched; this initializes only the final presentation target.
    GLint previousViewport[4] = {};
    GLint previousScissorBox[4] = {};
    GLfloat previousClearColor[4] = {};
    GLboolean previousColorMask[4] = {};
    const GLboolean previousScissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    glGetIntegerv(GL_SCISSOR_BOX, previousScissorBox);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, previousClearColor);
    glGetBooleanv(GL_COLOR_WRITEMASK, previousColorMask);

    // EndModernGuiComposite is the return boundary to the final presentation
    // target. Keep framebuffer zero bound for the following video and GUI
    // passes rather than restoring an offscreen GUI target.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, attachedBuffer.Width(), attachedBuffer.Height());
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, attachedBuffer.Width(), attachedBuffer.Height());
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glColorMask(previousColorMask[0], previousColorMask[1], previousColorMask[2],
                previousColorMask[3]);
    glClearColor(previousClearColor[0], previousClearColor[1], previousClearColor[2],
                 previousClearColor[3]);
    if (previousScissorEnabled == GL_TRUE)
      glEnable(GL_SCISSOR_TEST);
    else
      glDisable(GL_SCISSOR_TEST);
    glScissor(previousScissorBox[0], previousScissorBox[1], previousScissorBox[2],
              previousScissorBox[3]);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2],
               previousViewport[3]);
  }

  if (!m_hdrFramebufferIsolationLogged)
  {
    const auto geometry =
        GetHdrSurfaceIsolationGeometry(GetSurfaceSize(), attachedBuffer);
    LogSurfaceIsolation("FRAMEBUFFER_INITIALIZED", hdr, geometry.logicalSurface,
                        geometry.attachedBuffer, m_hdrEglAlphaSize, true);
    m_hdrFramebufferIsolationLogged = true;
  }
}

void CWinSystemWaylandEGLContextGL::CompositeModernGui()
{
  if (!m_modernGuiRendering || !m_activeModernGuiResource ||
      !m_activeModernGuiResource->fbo || !m_activeModernGuiResource->shader)
    return;
  auto& active = *m_activeModernGuiResource;
  if (!active.contentValidity || !active.producerCompletion ||
      active.contentValidity->content == KODI::VIDEO::GuiContentKind::TRANSPARENT)
  {
    return;
  }

  const CSizeInt physicalExtent = GetBufferSize();
  if (physicalExtent.Width() <= 0 || physicalExtent.Height() <= 0)
    return;

  const auto readiness = KODI::VIDEO::QualifyGuiConsumerUse(
      *active.contentValidity, *active.producerCompletion,
      KODI::VIDEO::GuiConsumerObservation{active.identity, true});
  if (readiness != KODI::VIDEO::GuiConsumerReadinessResult::READY)
    return;

  const auto targetUse = active.request.authorization.targetUse;
  if (targetUse)
    static_cast<void>(BeginGuiConsumerUse(active.identity, *targetUse));

  const auto realGlApi = MakeRealWaylandGuiCompositeGlApi();
  const auto& glApi = m_guiCompositeBackendTestHooks &&
                              m_guiCompositeBackendTestHooks->invocationGlApi
                          ? *m_guiCompositeBackendTestHooks->invocationGlApi
                          : realGlApi;
  CWaylandGuiCompositeInvocationStateGuard stateGuard(glApi);
  if (!stateGuard.IsValid())
  {
    if (targetUse)
      static_cast<void>(EndGuiConsumerUse(active.identity, *targetUse));
    return;
  }

  glViewport(0, 0, static_cast<GLsizei>(physicalExtent.Width()),
             static_cast<GLsizei>(physicalExtent.Height()));
  glScissor(0, 0, static_cast<GLsizei>(physicalExtent.Width()),
            static_cast<GLsizei>(physicalExtent.Height()));
  glDisable(GL_SCISSOR_TEST);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, active.fbo->Texture());
  glEnable(GL_BLEND);
  const auto blend = GetWaylandGuiCompositeBlendFactors();
  glBlendFuncSeparate(blend.sourceRgb, blend.destinationRgb, blend.sourceAlpha,
                      blend.destinationAlpha);
  const float w = static_cast<float>(active.width);
  const float h = static_cast<float>(active.height);
  const GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, 1.0f, 0, 1};
  active.shader->SetProjection(proj);
  active.shader->Enable();
  const GLint posLoc = active.shader->GetPosLoc();
  const GLint texLoc = active.shader->GetTexLoc();
  const GLfloat vert[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  const GLfloat tex[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
  const GLubyte idx[4] = {0, 1, 3, 2};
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
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(texLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(3, vbo);
  active.shader->Disable();

  if (targetUse)
    static_cast<void>(EndGuiConsumerUse(active.identity, *targetUse));
}

GuiCompositeRenderDisposition CWinSystemWaylandEGLContextGL::BeginGuiComposite(bool guiWillRender)
{
  const auto publishDisposition = [this](GuiCompositeRenderDisposition disposition)
  {
    m_guiCompositeRenderDisposition.store(disposition, std::memory_order_release);
    return disposition;
  };

  if (m_modernGuiOutputTeardownRequested.exchange(false, std::memory_order_acq_rel))
    RetireModernGuiResourcesForOutputTeardown();

  const auto modernRequest = GetModernGuiPreparationRequest();
  if (modernRequest)
  {
    return publishDisposition(BeginModernGuiComposite(*modernRequest, guiWillRender)
                                  ? GuiCompositeRenderDisposition::COMPOSITED
                                  : GuiCompositeRenderDisposition::BLOCKED);
  }
  const bool requested =
      modernRequest ? modernRequest->contract.encoding != KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT
                    : m_guiCompositingRequested.load(std::memory_order_acquire);

  if (requested != m_guiCompositing)
  {
    RetireOutputPreparationGuiLifetime();

    if (!requested)
    {
      // All GL-backed compositor retirement occurs on the process/render
      // thread while its context is current.
      m_guiFbo.Cleanup();
      m_guiFboWidth = 0;
      m_guiFboHeight = 0;
      m_guiFboClean = false;
      m_compositeShader.reset();
      m_compositeShaderAttempted = false;
      m_guiCompositeRange.reset();
      m_guiCompositing = false;

      const auto encoding = modernRequest ? modernRequest->contract.encoding
                                          : ResolveOutputPreparationGuiEncoding(false);
      static_cast<void>(BeginOutputPreparationGuiLifetime(encoding));
      if (modernRequest)
      {
        static_cast<void>(PublishOutputPreparationGuiAvailable(
            encoding, modernRequest->contract.range, modernRequest->contract.sdrReferenceWhiteNits));
      }
      else
      {
        const auto range = UseLimitedColor() ? KODI::VIDEO::OutputColorRange::LIMITED
                                             : KODI::VIDEO::OutputColorRange::FULL;
        const auto referenceWhite = ResolveCurrentGuiSdrPeakLuminance();
        static_cast<void>(PublishOutputPreparationGuiAvailable(encoding, range, referenceWhite.nits));
      }
    }
    else
    {
      // A new activation receives one compilation attempt. A failed attempt
      // is latched until a later disable/re-enable or context recreation.
      m_compositeShaderAttempted = false;
      m_guiCompositeRange.reset();
      m_guiCompositing = true;
      static_cast<void>(BeginOutputPreparationGuiLifetime(
          modernRequest ? modernRequest->contract.encoding : ResolveOutputPreparationGuiEncoding(true)));
    }
  }

  if (!m_guiCompositing)
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);

  if (!m_compositeShader && !m_compositeShaderAttempted)
  {
    m_compositeShaderAttempted = true;

    const auto compositeRange = modernRequest
                                    ? modernRequest->contract.range
                                    : UseLimitedColor() ? KODI::VIDEO::OutputColorRange::LIMITED
                                                        : KODI::VIDEO::OutputColorRange::FULL;
    std::string defines;
    if (compositeRange == KODI::VIDEO::OutputColorRange::LIMITED)
      defines += "#define KODI_LIMITED_RANGE 1\n";

    auto shader = std::make_unique<CGuiCompositeShaderGL>(defines);
    if (!shader->CompileAndLink())
    {
      CLog::Log(LOGERROR,
                "CWinSystemWaylandEGLContextGL: failed to compile GUI composite shader");
    }
    else
    {
      m_compositeShader = std::move(shader);
      m_guiCompositeRange = compositeRange;
    }
  }

  if (!m_compositeShader)
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);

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
  return publishDisposition(GuiCompositeRenderDisposition::DIRECT);
}

 if (!m_guiFbo.IsValid() || m_guiFboWidth != width || m_guiFboHeight != height)
{
  const bool replacingPhysicalLifetime =
      m_guiFbo.IsValid() && (m_guiFboWidth != width || m_guiFboHeight != height);
  if (replacingPhysicalLifetime)
  {
    RetireOutputPreparationGuiLifetime();
    static_cast<void>(BeginOutputPreparationGuiLifetime(
        ResolveOutputPreparationGuiEncoding(true)));
  }

  m_guiFbo.Cleanup();

  if (!m_guiFbo.Initialize())
  {
    CLog::Log(LOGERROR,
              "CWinSystemWaylandEGLContextGL: failed to create GUI FBO");
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);
  }

  if (!m_guiFbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA))
  {
    CLog::Log(LOGERROR,
              "CWinSystemWaylandEGLContextGL: failed to bind GUI FBO texture");
    m_guiFbo.Cleanup();
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);
  }

  m_guiFboWidth = width;
  m_guiFboHeight = height;
  m_guiFboClean = false;
}

  if (!m_guiCompositeRange)
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);

  const auto compositeEncoding = modernRequest ? modernRequest->contract.encoding
                                                : ResolveOutputPreparationGuiEncoding(true);
  const auto referenceWhite = modernRequest
                                  ? modernRequest->contract.sdrReferenceWhiteNits
                                  : ResolveCurrentGuiSdrPeakLuminance().nits;
  if (!PublishOutputPreparationGuiAvailable(compositeEncoding, *m_guiCompositeRange, referenceWhite))
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);

  if (!guiWillRender)
    return publishDisposition(GuiCompositeRenderDisposition::COMPOSITED);

  if (!m_guiFbo.BeginRender())
  {
    CLog::Log(LOGINFO, "WAYLAND EGL GL: GUI FBO BeginRender FAILED");
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);
  }

  if (!CaptureGuiRenderPassGlState())
  {
    m_guiFbo.EndRender();
    m_guiCompositing = false;
    return publishDisposition(GuiCompositeRenderDisposition::DIRECT);
  }
  glViewport(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glScissor(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glDisable(GL_SCISSOR_TEST);

  if (!m_guiFboClean)
  {
    const auto& state = *m_guiRenderPassGlState;
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(state.colorWriteMask[0], state.colorWriteMask[1], state.colorWriteMask[2],
                state.colorWriteMask[3]);
    glClearColor(state.clearColor[0], state.clearColor[1], state.clearColor[2],
                 state.clearColor[3]);
    m_guiFboClean = true;
  }

  return publishDisposition(GuiCompositeRenderDisposition::COMPOSITED);
}

void CWinSystemWaylandEGLContextGL::EndGuiComposite()
{
  if (m_modernGuiRendering)
  {
    EndModernGuiComposite();
    return;
  }
  if (!m_guiCompositing)
    return;

  if (m_guiWillRender)
    m_guiFbo.EndRender();

  GLboolean previousColorMask[4] = {};
  GLfloat previousClearColor[4] = {};
  glGetBooleanv(GL_COLOR_WRITEMASK, previousColorMask);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, previousClearColor);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glColorMask(previousColorMask[0], previousColorMask[1], previousColorMask[2],
              previousColorMask[3]);
  glClearColor(previousClearColor[0], previousClearColor[1], previousClearColor[2],
               previousClearColor[3]);
  EstablishDefaultFramebufferPresentationState({m_guiFboWidth, m_guiFboHeight});
  RestoreGuiRenderPassGlState();
}

void CWinSystemWaylandEGLContextGL::CompositeGui()
{
  if (m_modernGuiRendering)
  {
    CompositeModernGui();
    return;
  }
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

  const auto realGlApi = MakeRealWaylandGuiCompositeGlApi();
  const auto& glApi = m_guiCompositeBackendTestHooks &&
                              m_guiCompositeBackendTestHooks->invocationGlApi
                          ? *m_guiCompositeBackendTestHooks->invocationGlApi
                          : realGlApi;
  CWaylandGuiCompositeInvocationStateGuard stateGuard(glApi);
  if (!stateGuard.IsValid())
    return;

  glViewport(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glScissor(0, 0, static_cast<GLsizei>(m_guiFboWidth), static_cast<GLsizei>(m_guiFboHeight));
  glDisable(GL_SCISSOR_TEST);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());

  glEnable(GL_BLEND);
  const auto blend = GetWaylandGuiCompositeBlendFactors();
  glBlendFuncSeparate(blend.sourceRgb, blend.destinationRgb, blend.sourceAlpha,
                      blend.destinationAlpha);
  // set up orthographic projection (screen coords, Y-down)
  float w = static_cast<float>(m_guiFboWidth);
  float h = static_cast<float>(m_guiFboHeight);

  GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, 1.0f, 0, 1};

  m_compositeShader->SetProjection(proj);
  const auto modernRequest = GetModernGuiPreparationRequest();
  const auto compositeEncoding = modernRequest ? modernRequest->contract.encoding
                                                : ResolveOutputPreparationGuiEncoding(true);
  const auto referenceWhite = modernRequest
                                  ? modernRequest->contract.sdrReferenceWhiteNits
                                  : ResolveCurrentGuiSdrPeakLuminance().nits;
  if (!m_guiCompositeRange ||
      !PublishOutputPreparationGuiAvailable(compositeEncoding, *m_guiCompositeRange, referenceWhite))
    return;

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
}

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
#include "cores/VideoPlayer/VideoRenderers/PresentationCadenceTrace.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"
#include "utils/FlightRecorder.h"
#include "utils/GpuTelemetryService.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <algorithm>
#include <limits>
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
{
  m_presentedVideoRateRegistration = RegisterOnNativePresentationFeedback(
      [this](const NativePresentationFeedback& feedback) { ObservePresentedVideoRate(feedback); });
}

void CWinSystemWaylandEGLContext::TrackPresentedVideoRate(uint64_t feedbackId,
                                                          const VideoPictureIdentity& picture)
{
  // The observation interval is captured before the commit, as the Vulkan permit does, so
  // feedback from before a pause, seek or session change never counts in the current one.
  constexpr std::size_t CAPACITY = 16;
  const uint64_t interval =
      KODI::UTILS::GpuTelemetrySamplingService::GetInstance().CaptureVideoPresentationObservation();
  if (interval == 0 || !AssociateNativePresentationFeedback(feedbackId))
    return;
  std::scoped_lock lock(m_presentedVideoRateMutex);
  m_presentedVideoRateSubmissions.push_back({feedbackId, picture, interval});
  while (m_presentedVideoRateSubmissions.size() > CAPACITY)
    m_presentedVideoRateSubmissions.pop_front();
}

void CWinSystemWaylandEGLContext::ObservePresentedVideoRate(
    const NativePresentationFeedback& feedback)
{
  std::optional<PresentedVideoRateSubmission> submission;
  {
    std::scoped_lock lock(m_presentedVideoRateMutex);
    const auto match = std::find_if(m_presentedVideoRateSubmissions.begin(),
                                    m_presentedVideoRateSubmissions.end(),
                                    [&](const PresentedVideoRateSubmission& candidate)
                                    { return candidate.feedbackId == feedback.feedbackId; });
    if (match == m_presentedVideoRateSubmissions.end())
      return;
    submission = *match;
    m_presentedVideoRateSubmissions.erase(match);
  }
  const uint64_t presentedNs = static_cast<uint64_t>(feedback.timestamp.tv_sec) * 1'000'000'000ULL +
                               static_cast<uint64_t>(feedback.timestamp.tv_nsec);
  if (feedback.result == NativePresentationFeedback::Result::PRESENTED && presentedNs != 0)
    KODI::UTILS::GpuTelemetrySamplingService::GetInstance().ObservePresentedVideo(
        submission->observationInterval, submission->picture, presentedNs);
}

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

std::optional<WaylandAuthoritativeActiveOutputSnapshot>
CWinSystemWaylandEGLContext::GetQualifiedActiveOutputSnapshot() const
{
  return GetActiveOutputSnapshot();
}

KODI::VIDEO::QualifiedOutputPresentationReadiness
CWinSystemWaylandEGLContext::ObserveQualifiedOutputPresentationReadiness(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
{
  std::scoped_lock lock(m_videoOutputSurfaceMutex);

  const auto admission = m_outputPresentationAdmission.load(std::memory_order_acquire);
  const auto currentCommand = m_lastQualifiedSurfaceCommand;
  const auto activeOutput = GetQualifiedActiveOutputSnapshot();
  const auto currentSurface = m_outputPreparationSurfaceOwner.GetSnapshot();
  const auto qualifiedLifetime = m_qualifiedPhysicalSurfaceLifetime;
  return QualifyQualifiedOutputPresentationReadiness(command, admission, currentCommand,
                                                     activeOutput, currentSurface,
                                                     qualifiedLifetime);
}

bool CWinSystemWaylandEGLContext::ObserveExternalOutputSurfaceEvidence(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    KODI::VIDEO::ExternalOutputActivationEvidence& evidence) const
{
  std::scoped_lock lock(m_videoOutputSurfaceMutex);
  const auto active = GetQualifiedActiveOutputSnapshot();
  const auto surface = m_outputPreparationSurfaceOwner.GetSnapshot();
  if (QualifyQualifiedOutputPresentationReadiness(
          command, m_outputPresentationAdmission.load(std::memory_order_acquire),
          m_lastQualifiedSurfaceCommand, active, surface, m_qualifiedPhysicalSurfaceLifetime) !=
          KODI::VIDEO::QualifiedOutputPresentationReadiness::READY ||
      !active || !surface.facts.range)
    return false;

  evidence.surfaceGeneration = surface.publicationGeneration;
  evidence.surface = {surface.facts.encoding, surface.facts.channelDepth, *surface.facts.range};
  evidence.destroyedSurfaceGeneration = m_lastDestroyedOutputSurfaceGeneration;
  evidence.metadataGeneration = active->identity.GetPreparedResourceGeneration();
  return true;
}

bool CWinSystemWaylandEGLContext::StageQualifiedVideoDrawForNextPresent(
    const KODI::VIDEO::QualifiedVideoDrawToken& token)
{
  if (!token.IsValid())
  {
    CLog::LogF(LOGDEBUG, "FS8W edge=WAYLAND_STAGE result=REJECT reason=INVALID_TOKEN");
    return false;
  }

  std::scoped_lock lock(m_videoOutputSurfaceMutex);
  const auto admission = m_outputPresentationAdmission.load(std::memory_order_acquire);
  if (admission != OutputPresentationAdmission::VIDEO_AND_GUI)
  {
    CLog::LogF(LOGDEBUG, "FS8W edge=WAYLAND_STAGE result=REJECT reason=ADMISSION_NOT_VIDEO_AND_GUI admission={}",
               static_cast<int>(admission));
    return false;
  }
  if (!m_lastQualifiedSurfaceCommand)
  {
    CLog::LogF(LOGDEBUG, "FS8W edge=WAYLAND_STAGE result=REJECT reason=NO_CURRENT_COMMAND");
    return false;
  }
  if (!HasSameQualifiedOutputCommand(token.outputCommand, *m_lastQualifiedSurfaceCommand))
  {
    CLog::LogF(LOGDEBUG,
               "FS8W edge=WAYLAND_STAGE result=REJECT reason=COMMAND_MISMATCH tokenMailbox={} tokenQualification={} currentMailbox={} currentQualification={}",
               token.outputCommand.mailboxGeneration, token.outputCommand.qualificationGeneration,
               m_lastQualifiedSurfaceCommand->mailboxGeneration,
               m_lastQualifiedSurfaceCommand->qualificationGeneration);
    return false;
  }
  if (m_pendingQualifiedVideoDraw &&
      (*m_pendingQualifiedVideoDraw != token ||
       !HasSameQualifiedOutputCommand(m_pendingQualifiedVideoDraw->outputCommand,
                                      token.outputCommand)))
  {
    CLog::LogF(LOGDEBUG, "FS8W edge=WAYLAND_STAGE result=REJECT reason=COLLISION");
    return false;
  }
  m_pendingQualifiedVideoDraw = token;
  return true;
}

KODI::CSignalRegistration CWinSystemWaylandEGLContext::RegisterOnQualifiedNativePresentationSubmission(
    const QualifiedNativePresentationSubmissionHandler& handler)
{
  return m_qualifiedNativePresentationSubmissionHandlers.Register(handler);
}

bool CWinSystemWaylandEGLContext::BeginOutputPreparationSurfaceLifetime(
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
    return false;
  }
  return true;
}

bool CWinSystemWaylandEGLContext::PublishOutputPreparationSurfaceAvailable(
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
    return false;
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
    return false;
  }
  return true;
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
  // A newly-created native window/context lifetime is no longer part of any
  // previously prepared terminal teardown transaction.
  m_waylandPreparedForWindowSystemDestruction = false;
  m_contextPreparedForWindowSystemDestruction = false;

  if (!CWinSystemWaylandImpl::CreateNewWindow(name, fullScreen, res))
  {
    return false;
  }

  if (!CreateContext())
  {
    return false;
  }

  m_nativeWindow = wayland::egl_window_t{GetMainSurface(), GetBufferSize().Width(), GetBufferSize().Height()};

  if (!BeginOutputPreparationSurfaceLifetime(
          KODI::VIDEO::OutputSurfaceEncoding::SDR))
  {
    return false;
  }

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
  if (!PublishOutputPreparationSurfaceAvailable(
          KODI::VIDEO::OutputSurfaceEncoding::SDR, false))
  {
    return false;
  }
  // The startup SDR surface is physically usable for application controls,
  // but no video contract has yet qualified it for a decoded target.
  m_outputPresentationAdmission.store(OutputPresentationAdmission::GUI_CONTROL,
                                      std::memory_order_release);
  CLog::Log(LOGINFO, "WAYLAND EGL: physical surface current admission=GUI_CONTROL encoding={} reason=startup",
            static_cast<int>(KODI::VIDEO::OutputSurfaceEncoding::SDR));

  // Never enable the vsync of the EGL implementation, we handle that ourselves
  // in WinSystemWayland
  m_eglContext.SetVSync(false);

  return true;
}

bool CWinSystemWaylandEGLContext::PrepareWindowSystemDestruction()
{
  if (m_contextPreparedForWindowSystemDestruction)
    return true;

  if (m_eglContext.GetEGLDisplay() != EGL_NO_DISPLAY &&
      !m_eglSurfaceCapabilities.IsOwnerThread())
  {
    CLog::Log(LOGERROR,
              "WAYLAND-QUIESCENCE destruction=FAILED stage=EGL_OWNER_THREAD");
    return false;
  }

  // Terminal shutdown differs from recoverable context loss. Revoke common
  // output authority first so every live GUI bundle becomes an exact
  // retirement obligation while its owning GL context and backend resource
  // still exist. The common Wayland close then completes those resources and
  // proves owner quiescence before context-loss cleanup is permitted to run.
  //
  // Keep this phase independently checkpointed. If context retirement vetoes
  // teardown, retrying terminal preparation must not replay surface
  // invalidation, coordinator close, GUI retirement, or UnsetSurface().
  if (!m_waylandPreparedForWindowSystemDestruction)
  {
    if (!PrepareWaylandWindowDestruction())
    {
      CLog::Log(
          LOGERROR,
          "WAYLAND-QUIESCENCE destruction=FAILED stage=WAYLAND_TERMINAL_PREPARATION");
      return false;
    }

    m_waylandPreparedForWindowSystemDestruction = true;
  }

  // The common terminal Wayland close has now discharged exact GUI physical
  // ownership. Context-affine backend retirement may safely use ordinary
  // context-loss cleanup without converting a still-live GUI resource into
  // PHYSICAL_UNAVAILABLE ahead of RevokeAll().
  if (!OnContextDestroying())
  {
    CLog::Log(LOGERROR,
              "WAYLAND-QUIESCENCE destruction=FAILED stage=OPENGL_CONTEXT_RETIREMENT_UNRESOLVED");
    return false;
  }

  m_contextPreparedForWindowSystemDestruction = true;
  return true;
}

bool CWinSystemWaylandEGLContext::DestroyWindow()
{
  // Ordinary window/surface replacement still performs the complete common
  // Wayland close here. Terminal window-system destruction performs that
  // phase earlier, while the current GL context and exact GUI resources are
  // still available, and must not replay it.
  if (!m_waylandPreparedForWindowSystemDestruction &&
      !PrepareWaylandWindowDestruction())
    return false;
  if (!m_eglContext.DestroySurface())
    return false;
  static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());
  m_pendingQualifiedVideoDraw.reset();
  m_lastQualifiedSurfaceCommand.reset();
  m_qualifiedPhysicalSurfaceLifetime.reset();
  m_outputPresentationAdmission.store(OutputPresentationAdmission::NONE,
                                      std::memory_order_release);
  m_nativeWindow = {};

  CompleteWaylandWindowDestruction();
  return true;
}

CEGLContextUtils::DisplayLifetimeOperationStatus
CWinSystemWaylandEGLContext::DestroyEglContextForWindowSystem()
{
  return m_eglContext.Destroy();
}

bool CWinSystemWaylandEGLContext::DestroyWindowSystem()
{
  if (!PrepareWindowSystemDestruction())
    return false;

  static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());
  m_lastQualifiedSurfaceCommand.reset();
  m_qualifiedPhysicalSurfaceLifetime.reset();
  m_outputPresentationAdmission.store(OutputPresentationAdmission::NONE,
                                      std::memory_order_release);

  ResetEglSurfaceCapabilities();
  const auto destroyStatus = DestroyEglContextForWindowSystem();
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
  CLog::Log(LOGINFO,
            "WAYLAND EGL: SetVideoOutput bootstrap called, bitDepth={}, transfer={}", bitDepth,
            transfer);

  std::scoped_lock lock(m_videoOutputSurfaceMutex);
  const auto current = m_outputPreparationSurfaceOwner.GetSnapshot();
  if (!current.IsValid() ||
      current.facts.availability != KODI::VIDEO::OutputPreparationAvailability::AVAILABLE)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL: source bootstrap rejected without an available physical surface");
    return false;
  }

  // Configure precedes qualified output policy. It may observe source facts,
  // but cannot select a physical SDR/PQ/HLG surface from them. Adopt the
  // already-current startup surface; only a qualified command may replace it.
  CLog::Log(LOGINFO,
            "WAYLAND EGL: source bootstrap action=ADOPT_EXISTING encoding={} surfaceLifetime={}",
            static_cast<int>(current.facts.encoding), current.publicationGeneration);
  return true;
}

void CWinSystemWaylandEGLContext::CompleteQualifiedVideoOutputActivation(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  std::scoped_lock lock(m_videoOutputSurfaceMutex);
  if (!m_lastQualifiedSurfaceCommand)
    return;

  const auto& command = *m_lastQualifiedSurfaceCommand;
  const auto& expected = command.authorization;
  const bool sameAuthorization =
      authorization.owner == expected.owner &&
      authorization.identity.epoch == expected.identity.epoch &&
      authorization.identity.sequence == expected.identity.sequence &&
      authorization.identity.timelineGeneration == expected.identity.timelineGeneration &&
      authorization.handle.index == expected.handle.index &&
      authorization.handle.generation == expected.handle.generation &&
      authorization.rendererGeneration == expected.rendererGeneration &&
      authorization.displayGeneration == expected.displayGeneration &&
      authorization.settingsGeneration == expected.settingsGeneration;
  if (!sameAuthorization)
  {
    CLog::Log(LOGWARNING,
              "WAYLAND EGL: active-output completion rejected for a stale qualified surface command");
    return;
  }

  const auto current = m_outputPreparationSurfaceOwner.GetSnapshot();
  const auto decision =
      ClassifyQualifiedOutputSurfaceTransition(command, current, m_lastQualifiedSurfaceCommand);
  if (decision.status != QualifiedOutputSurfaceTransitionStatus::ACCEPTED)
  {
    CLog::Log(LOGWARNING,
              "WAYLAND EGL: active-output completion rejected without the exact physical surface");
    return;
  }

  m_outputPresentationAdmission.store(OutputPresentationAdmission::VIDEO_AND_GUI,
                                      std::memory_order_release);
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "PLAYBACK-RUNTIME milestone=OUTPUT_CONTRACT_ACTIVATED state=VIDEO_AND_GUI "
      "identity={}:{}:{} handle={} encoding={} mode={} mailbox={} qualification={} "
      "generations={}/{}/{}",
      authorization.identity.epoch, authorization.identity.sequence,
      authorization.identity.timelineGeneration, authorization.handle.ToString(),
      static_cast<int>(command.policy.desiredOutput.encoding),
      static_cast<int>(command.policy.desiredOutput.mode), command.mailboxGeneration,
      command.qualificationGeneration, authorization.rendererGeneration,
      authorization.displayGeneration, authorization.settingsGeneration);
}

bool CWinSystemWaylandEGLContext::IsHdrSurfaceEncoding(
    KODI::VIDEO::OutputSurfaceEncoding encoding)
{
  return encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         encoding == KODI::VIDEO::OutputSurfaceEncoding::HLG;
}

EGLint CWinSystemWaylandEGLContext::ResolveEglColorSpace(
    KODI::VIDEO::OutputSurfaceEncoding encoding) const
{
  // EGL exposes a BT.2020 PQ colorspace extension but no standard HLG token.
  // Wayland's exact image description remains the native HDR signal. Request
  // the optional EGL PQ attribute only when both of its runtime extensions
  // are advertised; Mesa commonly exposes KHR_gl_colorspace without the
  // BT.2020-PQ value extension.
  if (encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      m_eglContext.SupportsPlatformSurfaceColorSpace(EGL_GL_COLORSPACE_BT2020_PQ_EXT))
  {
    return EGL_GL_COLORSPACE_BT2020_PQ_EXT;
  }
  return EGL_NONE;
}

CWinSystemWaylandEGLContext::PhysicalSurfaceTransitionResult
CWinSystemWaylandEGLContext::RecreateVideoOutputSurface(
    KODI::VIDEO::OutputSurfaceEncoding encoding, const char* reason)
{
  const auto current = m_outputPreparationSurfaceOwner.GetSnapshot();
  if (current.IsValid() &&
      current.facts.availability == KODI::VIDEO::OutputPreparationAvailability::AVAILABLE &&
      current.facts.encoding == encoding)
  {
    CLog::Log(LOGINFO,
              "WAYLAND EGL: surface transition reason={} encoding={} action=ADOPT_EXISTING",
              reason, static_cast<int>(encoding));
    return PhysicalSurfaceTransitionResult::ADOPTED;
  }

  if (!current.IsValid() ||
      current.facts.availability != KODI::VIDEO::OutputPreparationAvailability::AVAILABLE)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL: surface transition reason={} rejected without an available predecessor",
              reason);
    return PhysicalSurfaceTransitionResult::FAILED_BEFORE_REPLACEMENT;
  }

  const bool hdr = IsHdrSurfaceEncoding(encoding);
  const bool ok = m_eglContext.ChooseConfig(EGL_OPENGL_BIT, 0, hdr, 8);
  CLog::Log(LOGINFO,
            "WAYLAND EGL: surface transition reason={} encoding={} chooseConfig={}", reason,
            static_cast<int>(encoding), ok ? "true" : "false");
  if (!ok)
    return PhysicalSurfaceTransitionResult::FAILED_BEFORE_REPLACEMENT;

  // A same-native-window Wayland EGL replacement is destructive. Close all
  // presentation admission until either the exact predecessor is restored or
  // the new lifetime has been published.
  m_outputPresentationAdmission.store(OutputPresentationAdmission::NONE,
                                      std::memory_order_release);

  const auto replacement = m_eglContext.ReplacePlatformSurface(
      m_nativeWindow.c_ptr(), reinterpret_cast<khronos_uintptr_t>(m_nativeWindow.c_ptr()),
      ResolveEglColorSpace(encoding), hdr, ResolveEglColorSpace(current.facts.encoding),
      IsHdrSurfaceEncoding(current.facts.encoding));
  if (replacement == EGLPlatformSurfaceReplacementStatus::FAILED)
  {
    CLog::Log(LOGERROR,
              "WAYLAND EGL: failed to create contract surface reason={} encoding={}", reason,
              static_cast<int>(encoding));
    return PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT;
  }

  m_lastDestroyedOutputSurfaceGeneration = current.publicationGeneration;
  const auto activeEncoding = replacement == EGLPlatformSurfaceReplacementStatus::RESTORED
                                  ? current.facts.encoding
                                  : encoding;
  const bool activeHdr = IsHdrSurfaceEncoding(activeEncoding);

  // A replacement (including a successful restore) is current before this
  // point. Publish its physical lifetime before invalidating the old output
  // authority: the invalidation fanout reissues the exact successor
  // synchronously/asynchronously, and that successor must observe this new
  // surface fact rather than the retired lifetime.
  if (!BeginOutputPreparationSurfaceLifetime(activeEncoding))
    return PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT;

  if (!PublishOutputPreparationSurfaceAvailable(activeEncoding, activeHdr))
  {
    // The EGL surface is current but cannot be made an authoritative output
    // lifetime. The caller revokes the predecessor after releasing the EGL
    // mutex so the production invalidation callback cannot re-enter this
    // physical transition while it is still locked.
    return PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT;
  }
  m_outputPresentationAdmission.store(OutputPresentationAdmission::GUI_CONTROL,
                                      std::memory_order_release);
  CLog::Log(LOGINFO,
            "WAYLAND EGL: physical surface current admission=GUI_CONTROL encoding={} reason={}",
            static_cast<int>(activeEncoding), reason);
  OnVideoOutputSurfaceRecreated(activeEncoding);
  return replacement == EGLPlatformSurfaceReplacementStatus::RESTORED
             ? PhysicalSurfaceTransitionResult::RESTORED
             : PhysicalSurfaceTransitionResult::REPLACED;
}

QualifiedOutputSurfaceTransitionStatus
CWinSystemWaylandEGLContext::TransitionQualifiedOutputSurface(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  const auto resultName = [](QualifiedOutputSurfaceTransitionStatus result)
  {
    switch (result)
    {
      case QualifiedOutputSurfaceTransitionStatus::ACCEPTED:
        return "ACCEPTED";
      case QualifiedOutputSurfaceTransitionStatus::PENDING:
        return "PENDING";
      case QualifiedOutputSurfaceTransitionStatus::REJECTED:
        return "REJECTED";
      case QualifiedOutputSurfaceTransitionStatus::STALE:
        return "STALE";
    }
    return "INVALID";
  };
  const auto logResult = [&command, &resultName](QualifiedOutputSurfaceTransitionStatus result,
                                                 const char* reason)
  {
    CLog::Log(LOGINFO,
              "WAYLAND EGL: PHYSICAL-RESULT status={} reason={} mailbox={} qualification={}",
              resultName(result), reason, command.mailboxGeneration,
              command.qualificationGeneration);
    return result;
  };

  if (!command.IsTransportValid())
    return logResult(QualifiedOutputSurfaceTransitionStatus::REJECTED, "INVALID_COMMAND");

  std::unique_lock lock(m_videoOutputSurfaceMutex);
  const auto current = m_outputPreparationSurfaceOwner.GetSnapshot();
  const auto admission = m_outputPresentationAdmission.load(std::memory_order_acquire);
  const auto decision = ClassifyQualifiedOutputSurfaceTransition(
      command, current, m_lastQualifiedSurfaceCommand);
  if (!decision.requiredEncoding)
    return logResult(decision.status, "NO_QUALIFIED_ENCODING");

  if (decision.status == QualifiedOutputSurfaceTransitionStatus::STALE ||
      decision.status == QualifiedOutputSurfaceTransitionStatus::REJECTED)
  {
    return logResult(decision.status, "TRANSITION_PRECHECK");
  }

  if (decision.status == QualifiedOutputSurfaceTransitionStatus::ACCEPTED)
  {
    if (m_qualifiedPhysicalSurfaceLifetime &&
        m_qualifiedPhysicalSurfaceLifetime->successorState ==
            QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR)
    {
      const auto alreadyCurrent = ClassifyQualifiedOutputSurfaceAlreadyCurrent(
          command, current, *m_qualifiedPhysicalSurfaceLifetime, admission);
      if (alreadyCurrent != QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED)
      {
        const auto result = alreadyCurrent == QualifiedOutputSurfaceAlreadyCurrentStatus::STALE
                                ? QualifiedOutputSurfaceTransitionStatus::STALE
                                : QualifiedOutputSurfaceTransitionStatus::REJECTED;
        return logResult(result, "ALREADY_CURRENT_MISMATCH");
      }

      CLog::Log(LOGINFO,
                "WAYLAND EGL: PHYSICAL-ALREADY_CURRENT mailbox={} qualification={} "
                "surfaceLifetime={} encoding={} action=ADOPT_EXACT_SUCCESSOR",
                command.mailboxGeneration, command.qualificationGeneration,
                current.publicationGeneration, static_cast<int>(current.facts.encoding));
      m_lastQualifiedSurfaceCommand = command;
      m_qualifiedPhysicalSurfaceLifetime->successorState =
          QualifiedOutputSurfaceSuccessorState::ADOPTED;
      return logResult(QualifiedOutputSurfaceTransitionStatus::ACCEPTED, "ALREADY_CURRENT");
    }

    // Existing startup SDR and an already-adopted physical lifetime may be
    // accepted without EGL mutation. A replacement successor cannot take this
    // path until it has passed the exact lifetime validation above.
    m_lastQualifiedSurfaceCommand = command;
    return logResult(QualifiedOutputSurfaceTransitionStatus::ACCEPTED,
                     "CURRENT_PHYSICAL_CONTRACT");
  }

  CLog::Log(LOGINFO,
            "WAYLAND EGL: qualified surface transition state=RESERVED mailbox={} qualification={} "
            "from={} to={}",
            command.mailboxGeneration, command.qualificationGeneration,
            static_cast<int>(current.facts.encoding), static_cast<int>(*decision.requiredEncoding));
  // A new destructive transaction invalidates any older successor-adoption
  // record before the old EGL lifetime can change. A failed transaction cannot
  // later let a stale successor adopt an obsolete physical publication.
  m_qualifiedPhysicalSurfaceLifetime.reset();
  m_pendingQualifiedVideoDraw.reset();
  const auto transition =
      RecreateVideoOutputSurface(*decision.requiredEncoding, "qualified-output-contract");
  if (transition == PhysicalSurfaceTransitionResult::FAILED_BEFORE_REPLACEMENT ||
      transition == PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT ||
      transition == PhysicalSurfaceTransitionResult::RESTORED)
  {
    const bool surfaceLifetimeChanged =
        transition == PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT ||
        transition == PhysicalSurfaceTransitionResult::RESTORED;
    if (transition == PhysicalSurfaceTransitionResult::FAILED_BEFORE_REPLACEMENT ||
        transition == PhysicalSurfaceTransitionResult::FAILED_AFTER_REPLACEMENT)
      m_outputPresentationAdmission.store(OutputPresentationAdmission::NONE,
                                          std::memory_order_release);
    if (transition == PhysicalSurfaceTransitionResult::RESTORED)
      OnVideoOutputTransitionRejected(KODI::VIDEO::OutputSurfaceEncoding::SDR);
    lock.unlock();
    if (surfaceLifetimeChanged)
      QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);
    return logResult(QualifiedOutputSurfaceTransitionStatus::REJECTED, "REPLACEMENT_FAILED");
  }

  const auto replacementSurface = m_outputPreparationSurfaceOwner.GetSnapshot();
  if (transition != PhysicalSurfaceTransitionResult::REPLACED || !replacementSurface.IsValid() ||
      replacementSurface.facts.availability !=
          KODI::VIDEO::OutputPreparationAvailability::AVAILABLE ||
      replacementSurface.facts.encoding != *decision.requiredEncoding ||
      !AllowsGuiPresentation(m_outputPresentationAdmission.load(std::memory_order_acquire)))
  {
    m_outputPresentationAdmission.store(OutputPresentationAdmission::NONE,
                                        std::memory_order_release);
    lock.unlock();
    if (transition == PhysicalSurfaceTransitionResult::REPLACED)
      QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);
    return logResult(QualifiedOutputSurfaceTransitionStatus::REJECTED,
                     "REPLACEMENT_PUBLICATION_INVALID");
  }

  m_lastQualifiedSurfaceCommand = command;
  m_qualifiedPhysicalSurfaceLifetime =
      QualifiedOutputSurfaceLifetime{command, replacementSurface.publicationGeneration,
                                     replacementSurface.facts.encoding,
                                     QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR};

  // The actual Wayland invalidation handler is allowed to synchronously build,
  // submit, and drain the exact successor. It re-enters this function through
  // the qualified-surface transition handler, so publication must occur only
  // after the non-recursive physical-surface mutex is released.
  lock.unlock();
  if (transition == PhysicalSurfaceTransitionResult::REPLACED)
    QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);

  return logResult(QualifiedOutputSurfaceTransitionStatus::PENDING,
                   "REPLACED_AWAITING_EXACT_SUCCESSOR");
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
  std::optional<KODI::VIDEO::QualifiedNativePresentationSubmissionObservation>
      qualifiedSubmission;

  // This is Kodi's native Wayland presentation transaction boundary. G6 may
  // decide whether an exact video submission observation can be published, but
  // it does not own or gate the platform cadence transaction.
  bool frameCallbackReady{};
  uint64_t callbackGeneration{};
  const uint64_t comparisonOpportunity = KODI::UTILS::FlightRecorderIsEnabled()
                                            ? KODI::UTILS::NextFlightDiagnosticIdentity()
                                            : 0;
  uint64_t feedbackId{};
  if (!ConsumeRenderFrameCallbackPermission(frameCallbackReady, callbackGeneration))
    frameCallbackReady = PrepareFrameCallbackNonBlocking(&callbackGeneration);
  // The callback remains the presentation permission, but it no longer blocks Kodi's owner.
  // Do not create presentation feedback for an EGL swap that is not going to happen.
  if (frameCallbackReady)
    feedbackId = PrepareFramePresentation(true, false);

  {
    // The physical lock covers the EGL present operation itself. It must end
    // before FinishFramePresentation(), whose message pump can invoke the
    // SURFACE_REPLACEMENT handler and synchronously re-enter qualified
    // physical admission on this same thread.
    std::scoped_lock lock(m_videoOutputSurfaceMutex);
    const auto qualifiedDraw = m_pendingQualifiedVideoDraw;
    m_pendingQualifiedVideoDraw.reset();
    const auto admission = m_outputPresentationAdmission.load(std::memory_order_acquire);
    const bool physicalPresentationAllowed =
        AllowsPhysicalSurfacePresentation(admission, m_qualifiedPhysicalSurfaceLifetime);
    const bool eglSwapWillBeAttempted =
        physicalPresentationAllowed && rendered && frameCallbackReady;
    const auto comparisonSurface = GetPresentationSurfaceIdentity();
    const auto recordComparison = [&](KODI::UTILS::FlightEvent event, uint16_t result) {
      const auto& draw = qualifiedDraw;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, event, result,
          static_cast<uint16_t>(event == KODI::UTILS::FlightEvent::ADMIT
                                    ? KODI::UTILS::FlightRendererComparisonReason::EGL_PRESENT_DECISION
                                    : KODI::UTILS::FlightRendererComparisonReason::EGL_PRESENT_RESULT),
          {comparisonOpportunity, KODI::UTILS::CurrentFlightApplicationIteration(),
           callbackGeneration, feedbackId, rendered, frameCallbackReady,
           physicalPresentationAllowed, static_cast<uint64_t>(admission),
           comparisonSurface ? comparisonSurface->generation : 0,
           draw ? draw->identity.epoch : 0, draw ? draw->identity.sequence : 0,
           draw ? draw->identity.timelineGeneration : 0});
    };
    recordComparison(eglSwapWillBeAttempted ? KODI::UTILS::FlightEvent::ADMIT
                                            : KODI::UTILS::FlightEvent::DEFER,
                     static_cast<uint16_t>(eglSwapWillBeAttempted));
    if (!physicalPresentationAllowed && !AllowsGuiPresentation(admission))
    {
      CLog::Log(LOGERROR,
                "WAYLAND EGL: presentation unavailable while no physical surface lifetime is current");
    }

    if (physicalPresentationAllowed && rendered && frameCallbackReady)
    {
        const auto surface = m_outputPreparationSurfaceOwner.GetSnapshot();
        const auto surfaceQualification =
            m_lastQualifiedSurfaceCommand
                ? ClassifyQualifiedOutputSurfaceTransition(
                      *m_lastQualifiedSurfaceCommand, surface, m_lastQualifiedSurfaceCommand)
                : QualifiedOutputSurfaceTransitionDecision{};
        const auto activeOutput = GetQualifiedActiveOutputSnapshot();
        const bool activeOutputMatches =
            activeOutput && activeOutput->IsValid() && m_lastQualifiedSurfaceCommand &&
            HasSameQualifiedPhysicalAuthorization(
                activeOutput->identity.authorization,
                m_lastQualifiedSurfaceCommand->authorization) &&
            ((surface.facts.encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
              activeOutput->state == WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE &&
              activeOutput->identity.IsSdrUnset()) ||
             (surface.facts.encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR &&
              activeOutput->state == WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE &&
              activeOutput->identity.IsImageDescription()));
        const bool replacementLifetimeAccepted =
            !m_qualifiedPhysicalSurfaceLifetime ||
            (m_qualifiedPhysicalSurfaceLifetime->successorState ==
                 QualifiedOutputSurfaceSuccessorState::ADOPTED &&
             surface.publicationGeneration ==
                 m_qualifiedPhysicalSurfaceLifetime->surfacePublicationGeneration);
        const bool surfaceIsAvailable =
            surface.IsValid() &&
            surface.facts.availability == KODI::VIDEO::OutputPreparationAvailability::AVAILABLE;
        const bool qualifiedCandidate = IsQualifiedVideoPresentCandidate(
            qualifiedDraw && qualifiedDraw->IsValid(), admission, activeOutputMatches,
            surfaceQualification.status, replacementLifetimeAccepted, surfaceIsAvailable,
            qualifiedDraw && m_lastQualifiedSurfaceCommand &&
                HasSameQualifiedOutputCommand(qualifiedDraw->outputCommand,
                                              *m_lastQualifiedSurfaceCommand));
        if (KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
        {
          const auto cadence = KODI::VIDEO::CPresentationCadenceTrace::Snapshot();
          const bool videoBlocked = IsVideoOutputPresentationBlocked();
          KODI_VIDEO_DIAGNOSTIC_LOGF(
              LOGDEBUG,
              "PLAYBACK-CADENCE pre-swap swap={} loop={} videoDraws={} lastVideoDrawSwap={} "
              "current={}:{} currentState={} past={}:{} pastState={} renderingVideo={} "
              "renderingVideoLayer={} hasRendered={} videoBlocked={} lastNoDrawReason={}",
              cadence.serials.swapSerial, cadence.serials.renderLoopSerial,
              cadence.videoDrawCountSincePreviousSwap, cadence.lastVideoDrawSwapSerial,
              cadence.ownership.currentIndex, cadence.ownership.currentGeneration,
              KODI::VIDEO::PresentationCadenceSlotStateName(cadence.ownership.currentState),
              cadence.ownership.pastIndex, cadence.ownership.pastGeneration,
              KODI::VIDEO::PresentationCadenceSlotStateName(cadence.ownership.pastState),
              cadence.renderingVideo, cadence.renderingVideoLayer, cadence.hasRendered,
              videoBlocked,
              KODI::VIDEO::PresentationCadenceNoDrawReasonName(cadence.lastNoDrawReason));
          if (KODI::VIDEO::CPresentationCadenceTrace::IsZeroVideoDrawSwap(cadence,
                                                                            videoBlocked))
          {
            KODI_VIDEO_DIAGNOSTIC_LOGF(
                LOGDEBUG,
                "PLAYBACK-CADENCE ZERO-VIDEO-DRAW-SWAP swap={} loop={} current={}:{} "
                "currentState={} past={}:{} pastState={} reason={}",
                cadence.serials.swapSerial, cadence.serials.renderLoopSerial,
                cadence.ownership.currentIndex, cadence.ownership.currentGeneration,
                KODI::VIDEO::PresentationCadenceSlotStateName(cadence.ownership.currentState),
                cadence.ownership.pastIndex, cadence.ownership.pastGeneration,
                KODI::VIDEO::PresentationCadenceSlotStateName(cadence.ownership.pastState),
                KODI::VIDEO::PresentationCadenceNoDrawReasonName(cadence.lastNoDrawReason));
          }
        }
        const auto currentGeometry = GetPresentationGeometry();
        // All producers have completed by this point: GUI damage was staged
        // before GUI rendering, and the video renderer published its exact
        // destination projection after drawing. Consume the one presentation
        // transaction immediately before the existing swap.
        const uint64_t currentDrawableGeneration =
            currentGeometry && currentGeometry->drawableGeneration
                ? currentGeometry->drawableGeneration->value
                : 0;
        m_eglContext.SubmitPendingDamageRegions(currentDrawableGeneration);
        // Bind this swap's feedback to the picture it carries before the commit, so the
        // compositor's PRESENTED event can be counted for Video FPS.
        if (feedbackId != 0 && qualifiedDraw && qualifiedDraw->IsValid())
          TrackPresentedVideoRate(feedbackId, qualifiedDraw->identity);
        // The frame callback is this swap's pacing permission, as it is for the Vulkan
        // presenter: request it now so it rides on the commit eglSwapBuffers performs.
        // PrepareFramePresentation(true, false) does not arm one, and with no callback
        // outstanding the next pass is admitted at once and swaps again (swap interval 0).
        ArmFrameCallbackForNativePresentation();
        const bool swapResult = m_eglContext.TrySwapBuffers();
        if (!swapResult)
        {
          recordComparison(KODI::UTILS::FlightEvent::REJECT, 0);
          // For now we just hard fail if this fails
          // Theoretically, EGL_CONTEXT_LOST could be handled, but it needs to be checked
          // whether egl implementations actually use it (mesa does not)
          CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
          throw std::runtime_error("eglSwapBuffers failed");
        }
        recordComparison(KODI::UTILS::FlightEvent::COMPLETE, 1);
        KODI::VIDEO::CPresentationCadenceTrace::FinishSwap();
        if (qualifiedCandidate)
        {
          if (m_qualifiedNativePresentationSubmissionGeneration ==
              std::numeric_limits<uint64_t>::max())
          {
            CLog::Log(LOGERROR,
                      "WAYLAND EGL: qualified native submission generation exhausted");
          }
          else
          {
            const uint64_t publicationGeneration =
                ++m_qualifiedNativePresentationSubmissionGeneration;

            qualifiedSubmission = {
                publicationGeneration,
                qualifiedDraw->identity,
                qualifiedDraw->handle,
                qualifiedDraw->rendererExecutionGeneration,
                qualifiedDraw->outputCommand};
          }
        }
        // eglSwapBuffers() (hopefully) calls commit on the surface and flushes
        // ... well mesa does anyway
    }
    else
    {
      // A blocked/replacement physical lifetime still completes the native
      // Wayland frame cycle, but does not publish video submission evidence.
      // With no rendered swap this is also Kodi's normal pacing commit.
      GetMainSurface().commit();
      GetConnection()->GetDisplay().flush();
      recordComparison(KODI::UTILS::FlightEvent::COMPLETE, 2);
    }
  }

  // This may dispatch arbitrary output-authority callbacks. In particular a
  // replacement successor re-enters TransitionQualifiedOutputSurface(), so no
  // physical EGL mutex is held across it. Clear the just-consumed damage before
  // any observer can re-enter and stage the next transaction.
  FinishFramePresentation();
  m_eglContext.ClearVideoPresentationDamage();

  // This is submission evidence only. FinishFramePresentation() has completed
  // Kodi's native cadence transaction; no display-completion claim is made.
  if (qualifiedSubmission)
    m_qualifiedNativePresentationSubmissionHandlers.Invoke(*qualifiedSubmission);
}

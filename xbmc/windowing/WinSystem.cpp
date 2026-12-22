/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystem.h"

#include <algorithm>

#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "guilib/DispResource.h"
#if HAS_GLES
#include "guilib/GUIFontTTFGL.h"
#endif
#include "powermanagement/DPMSSupport.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/GuiSdrPeakLuminance.h"

#include <memory>
#include <mutex>
#include <limits>

const char* CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY = "winsystem.ishdrdisplay";

KODI::VIDEO::ColorOutputSignalSubmissionStatus CWinSystemBase::SetColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& /*output*/)
{
  return KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
}

RESOLUTION_WHR::RESOLUTION_WHR(int newWidth,
                               int newHeight,
                               int screenWidth,
                               int screenHeight,
                               int newflags,
                               int newIdx,
                               std::string&& newId)
  : width(newWidth),
    height(newHeight),
    m_screenWidth(screenWidth),
    m_screenHeight(screenHeight),
    flags(newflags),
    ResInfo_Index(newIdx),
    id(std::move(newId))
{
}

CWinSystemBase::CWinSystemBase()
  : m_gfxContext(std::make_unique<CGraphicContext>()),
    m_presentationTargetAuthority(std::make_unique<KODI::VIDEO::PresentationTargetAuthority>()),
    m_videoColorPolicyAuthority(std::make_unique<KODI::VIDEO::VideoColorPolicyAuthority>()),
    m_videoOutputPreparationAuthority(
        std::make_unique<KODI::VIDEO::VideoOutputPreparationAuthority>())
{
}

CWinSystemBase::~CWinSystemBase() = default;

KODI::VIDEO::PresentationTargetCoordinatorResult CWinSystemBase::PublishGuiPresentationTarget(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable)
{
  if (!surface || !drawable)
  {
    return m_presentationTargetAuthority->ReconcileCandidate(
        {KODI::VIDEO::PresentationTargetCandidateAvailability::UNAVAILABLE, std::nullopt});
  }

  const KODI::VIDEO::PresentationTargetOutputProjection output{
      KODI::VIDEO::OutputSurfaceEncoding::SDR,
      KODI::VIDEO::OutputColorPrimaries::BT709,
      KODI::VIDEO::OutputColorTransfer::SDR,
      UseLimitedColor() ? KODI::VIDEO::OutputColorRange::LIMITED
                        : KODI::VIDEO::OutputColorRange::FULL,
      KODI::VIDEO::OutputEncoding::SDR_BT709};
  const auto formatAlpha =
      KODI::VIDEO::BuildPresentationTargetFormatAlphaRequirements(output);
  const auto identity = KODI::VIDEO::BuildPresentationTargetIdentity(
      surface, drawable, output, formatAlpha ? *formatAlpha
                                             : KODI::VIDEO::PresentationTargetFormatAlphaRequirements{});
  if (!identity)
    return KODI::VIDEO::PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  return m_presentationTargetAuthority->PublishSemanticTarget(*identity);
}

void CWinSystemBase::ProgressDetachedPresentationTargetRetirement()
{
  if (!PreservesPresentationTargetOnVideoDetach() || m_compatibilityVideoParticipant)
    return;
  using namespace KODI::VIDEO;
  auto& authority = GetPresentationTargetAuthority();
  auto& transitions = GetVideoOutputTransitionService();
  const auto roles = authority.Snapshot();
  if (roles.retiring)
  {
    const auto& retiring = *roles.retiring;
    const PresentationTargetUseCorrelation correlation{retiring.generation, retiring.identity};
    const auto video = transitions.ObservePresentationTargetVideoRetirement(
        retiring.generation, retiring.identity);
    PresentationTargetRetirementEvidence evidence{retiring.generation, retiring.identity};
    if (video.frameReferences)
      evidence.frameReferences = *video.frameReferences;
    else if (video.realizations.empty())
      evidence.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
    if (std::all_of(video.realizations.begin(), video.realizations.end(), [&](const auto& known)
        {
          return std::find(video.terminalities.begin(), video.terminalities.end(), known) !=
                 video.terminalities.end();
        }))
      evidence.realization = PresentationTargetRetirementEvidenceState::COMPLETE;

    const auto guiState = [&]()
    {
      const auto gui = GetGuiCompositeParticipantSnapshot();
      return gui && gui->consumerUse && gui->consumerUse->target == correlation
                 ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                 : PresentationTargetRetirementEvidenceState::COMPLETE;
    };
    const auto guiFirst = guiState();
    if (guiFirst == guiState())
      evidence.guiReferences = guiFirst;
    const auto outputFirst = transitions.ObservePresentationTargetOutputRetirement(correlation);
    if (outputFirst == transitions.ObservePresentationTargetOutputRetirement(correlation))
      evidence.output = outputFirst;

    const auto current = authority.Snapshot();
    if (QualifyPresentationTargetRetirement(current, evidence) ==
            PresentationTargetCoordinatorResult::ACCEPTED &&
        authority.MarkTerminal(retiring.generation) == PresentationTargetCoordinatorResult::ACCEPTED)
    {
      transitions.ForgetPresentationTargetVideoRetirement(retiring.generation, retiring.identity);
      CLog::Log(LOGDEBUG, "PRESENTATION-TARGET-RETIREMENT generation={} result=TERMINALIZED "
                          "owner=WAYLAND_EGL_DETACHED", retiring.generation.value);
    }
  }
}

KODI::VIDEO::VideoColorPolicySnapshots CWinSystemBase::PublishInitialVideoColorPolicySnapshot()
{
  return m_videoColorPolicyAuthority->Publish(ResolveVideoColorPolicyEnvironment());
}

KODI::VIDEO::VideoColorPolicySnapshots CWinSystemBase::ResolveVideoColorPolicyEnvironment()
{
  using namespace KODI::VIDEO;

  VideoColorPolicySnapshots candidate;
  const auto query = QueryDisplayCapabilities();
  // A qualified compositor HDR surface route and a physical HDR mode change are
  // different operations. On modern Wayland the automatic switching permission and the
  // active surface encoding do not veto the advertised PQ route. The output's own
  // witnessed SDR state is published beside it, not in place of it: compositors accept PQ
  // on SDR outputs and tone-map it themselves, which the policy uses only when Kodi will not
  // run its own HDR-to-SDR route. Automatic HDR switching runs on the prospective route and
  // republishes this once the witness reports HDR. No witness keeps the advertised route.
  const bool compositorManaged = UsesCompositorManagedHdrOutput();
  const bool hdrOutputRouteEnabled = compositorManaged
                                    ? query.status == DisplayCapabilityQueryStatus::AVAILABLE &&
                                          query.capabilities.SupportsHDR10()
                                    : IsHdrPolicyOutputEnabled(
                                          query.capabilities,
                                          GetOSHDRStatus() == HDR_STATUS::HDR_ON,
                                          IsHDRDisplaySettingEnabled());
  candidate.display = MakeConservativeDisplayColorCapabilities(query, hdrOutputRouteEnabled);
  candidate.display.compositorOutputHdrState =
      compositorManaged ? GetObservedOutputHdrEnabled() : std::nullopt;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  candidate.outputEnvironment.displayQuery = query;
  candidate.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  // Compositor-managed output uses full-range RGB.
  // The compositor owns the physical display output range.
  candidate.outputEnvironment.range =
      !compositorManaged && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE)
          ? OutputColorRange::LIMITED
          : OutputColorRange::FULL;
  const auto referenceWhite = KODI::WINDOWING::ResolveGuiSdrPeakLuminance(
      settings->GetBool(CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE), std::nullopt,
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE));
  candidate.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.guiReferenceWhiteNits = referenceWhite.nits;
  candidate.outputEnvironment.guiReferenceWhiteProvenance =
      referenceWhite.source == KODI::WINDOWING::GuiSdrPeakSource::SYSTEM
          ? GuiReferenceWhiteProvenance::SYSTEM_POLICY
          : referenceWhite.source == KODI::WINDOWING::GuiSdrPeakSource::USER_SETTING
                ? GuiReferenceWhiteProvenance::USER_POLICY
                : GuiReferenceWhiteProvenance::POLICY_FALLBACK;
  candidate.hasOutputEnvironment = true;
  return candidate;
}

std::optional<KODI::VIDEO::VideoColorPolicySnapshots>
CWinSystemBase::RefreshVideoColorPolicyEnvironment()
{
  auto previous = m_videoColorPolicyAuthority->GetLastPublished();
  if (!previous)
    return std::nullopt;

  auto environment = ResolveVideoColorPolicyEnvironment();
  auto candidate = std::move(*previous);
  candidate.display = std::move(environment.display);
  candidate.outputEnvironment = std::move(environment.outputEnvironment);
  candidate.hasOutputEnvironment = environment.hasOutputEnvironment;
  return m_videoColorPolicyAuthority->Publish(std::move(candidate));
}

void CWinSystemBase::PublishInitialVideoOutputPreparation(
    const KODI::VIDEO::VideoColorPolicySnapshots& colorPolicy)
{
  using namespace KODI::VIDEO;

  constexpr uint64_t startupPublicationGeneration{1};
  const auto& environment = colorPolicy.outputEnvironment;
  const auto range = environment.range;
  const int outputBitDepth = GetOutputBitDepth();
  const bool hasSurfaceFacts = colorPolicy.hasOutputEnvironment && range.has_value() &&
                               outputBitDepth > 0 &&
                               outputBitDepth <= std::numeric_limits<uint8_t>::max();

  const OutputSurfacePreparationPublication surface{
      startupPublicationGeneration,
      hasSurfaceFacts ? OutputPreparationAvailability::AVAILABLE
                      : OutputPreparationAvailability::INCOMPLETE,
      OutputSurfaceEncoding::SDR,
      static_cast<uint8_t>(hasSurfaceFacts ? outputBitDepth : 0),
      hasSurfaceFacts ? range : std::nullopt,
      OutputPreparationSupport::UNSUPPORTED};
  const auto surfaceResult = m_videoOutputPreparationAuthority->PublishSurface(surface);

  const OutputImageDescriptionPreparationPublication metadata{
      startupPublicationGeneration,
      hasSurfaceFacts ? OutputPreparationAvailability::AVAILABLE
                      : OutputPreparationAvailability::INCOMPLETE,
      OutputSurfaceEncoding::SDR,
      OutputColorPrimaries::BT709,
      OutputColorTransfer::SDR,
      hasSurfaceFacts ? range : std::nullopt,
      OutputPreparationSupport::UNSUPPORTED,
      OutputPreparationSupport::UNSUPPORTED,
      0,
      OutputMetadataPreparationKind::NATIVE_SDR};
  const auto metadataResult = m_videoOutputPreparationAuthority->PublishImageDescription(metadata);

  const bool hasGuiFacts = hasSurfaceFacts && environment.guiReferenceWhiteNits.has_value() &&
                           *environment.guiReferenceWhiteNits > 0.0F;
  const GuiCompositePreparationPublication gui{
      startupPublicationGeneration,
      hasGuiFacts ? OutputPreparationAvailability::AVAILABLE
                  : OutputPreparationAvailability::INCOMPLETE,
      GuiCompositeEncoding::SDR_DIRECT,
      hasGuiFacts ? *environment.guiReferenceWhiteNits : 0.0F,
      hasGuiFacts ? range : std::nullopt,
      OutputPreparationSupport::UNSUPPORTED,
      0};
  const auto guiResult = m_videoOutputPreparationAuthority->PublishGui(gui);

  if (surfaceResult.status == OutputPreparationPublicationStatus::INVALID ||
      metadataResult.status == OutputPreparationPublicationStatus::INVALID ||
      guiResult.status == OutputPreparationPublicationStatus::INVALID)
  {
    CLog::Log(LOGERROR, "Video output-preparation startup publication was rejected");
  }
}

KODI::CSignalRegistration CWinSystemBase::RegisterOnOutputAuthorityInvalidation(
    const OutputAuthorityInvalidationHandler& /*handler*/)
{
  return {};
}

bool CWinSystemBase::InitWindowSystem()
{
  UpdateResolutions();
  CDisplaySettings::GetInstance().ApplyCalibrations();

  const auto colorPolicy = PublishInitialVideoColorPolicySnapshot();
  PublishInitialVideoOutputPreparation(colorPolicy);

  CResolutionUtils::PrintWhitelist();

  return true;
}

bool CWinSystemBase::DestroyWindowSystem()
{
  m_screenSaverManager.reset();
  return false;
}

void CWinSystemBase::UpdateDesktopResolution(RESOLUTION_INFO& newRes,
                                             const std::string& output,
                                             int width,
                                             int height,
                                             int screenWidth,
                                             int screenHeight,
                                             float refreshRate,
                                             uint32_t dwFlags)
{
  newRes.Overscan.left = 0;
  newRes.Overscan.top = 0;
  newRes.Overscan.right = width;
  newRes.Overscan.bottom = height;
  newRes.bFullScreen = true;
  newRes.iSubtitles = height;
  newRes.dwFlags = dwFlags;
  newRes.fRefreshRate = refreshRate;
  newRes.fPixelRatio = 1.0f;
  newRes.iWidth = width;
  newRes.iHeight = height;
  newRes.iScreenWidth = screenWidth;
  newRes.iScreenHeight = screenHeight;
  newRes.strMode = StringUtils::Format("{}: {}x{}", output, width, height);
  if (refreshRate > 1)
    newRes.strMode += StringUtils::Format(" @ {:.2f}Hz", refreshRate);
  if (dwFlags & D3DPRESENTFLAG_INTERLACED)
    newRes.strMode += "i";
  if (dwFlags & D3DPRESENTFLAG_MODE3DTB)
    newRes.strMode += "tab";
  if (dwFlags & D3DPRESENTFLAG_MODE3DSBS)
    newRes.strMode += "sbs";
  newRes.strOutput = output;
}

void CWinSystemBase::UpdateDesktopResolution(RESOLUTION_INFO& newRes,
                                             const std::string& output,
                                             int width,
                                             int height,
                                             float refreshRate,
                                             uint32_t dwFlags)
{
  UpdateDesktopResolution(newRes, output, width, height, width, height, refreshRate, dwFlags);
}

void CWinSystemBase::UpdateResolutions()
{
  // add the window res - defaults are fine.
  RESOLUTION_INFO& window = CDisplaySettings::GetInstance().GetResolutionInfo(RES_WINDOW);
  window.bFullScreen = false;
  if (window.iWidth == 0)
    window.iWidth = 720;
  if (window.iHeight == 0)
    window.iHeight = 480;
  window.iScreenWidth  = window.iWidth;
  window.iScreenHeight = window.iHeight;
  if (window.iSubtitles == 0)
    window.iSubtitles = window.iHeight;
  window.fPixelRatio = 1.0f;
  window.strMode = "Windowed";
}

void CWinSystemBase::SetWindowResolution(int width, int height)
{
  RESOLUTION_INFO& window = CDisplaySettings::GetInstance().GetResolutionInfo(RES_WINDOW);
  window.iWidth = width;
  window.iHeight = height;
  window.iScreenWidth = width;
  window.iScreenHeight = height;
  window.iSubtitles = window.iHeight;
  CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(window);
}

static void AddResolution(std::vector<RESOLUTION_WHR> &resolutions, unsigned int addindex, float bestRefreshrate)
{
  // non-const for move
  RESOLUTION_INFO resInfo = CDisplaySettings::GetInstance().GetResolutionInfo(addindex);
  const int width = resInfo.iWidth;
  const int height = resInfo.iHeight;
  const int screenWidth = resInfo.iScreenWidth;
  const int screenHeight = resInfo.iScreenHeight;
  const int flags = resInfo.dwFlags & D3DPRESENTFLAG_MODEMASK;
  float refreshrate = resInfo.fRefreshRate;

  // don't touch RES_DESKTOP
  for (auto& resolution : resolutions)
  {
    if (resolution.width == width && resolution.height == height &&
        resolution.m_screenWidth == screenWidth && resolution.m_screenHeight == screenHeight &&
        (resolution.flags & D3DPRESENTFLAG_MODEMASK) == flags)
    {
      // check if the refresh rate of this resolution is better suited than
      // the refresh rate of the resolution with the same width/height/interlaced
      // property and if so replace it
      if (bestRefreshrate > 0.0f && refreshrate == bestRefreshrate)
        resolution.ResInfo_Index = addindex;

      // no need to add the resolution again
      return;
    }
  }

  resolutions.emplace_back(width, height, screenWidth, screenHeight, flags,
                           static_cast<int>(addindex), std::move(resInfo.strId));
}

static bool resSortPredicate(const RESOLUTION_WHR& i, const RESOLUTION_WHR& j)
{
  // note: this comparison must obey "strict weak ordering"
  // a "!=" on the flags comparison resulted in memory corruption
  return (    i.width < j.width
          || (i.width == j.width && i.height < j.height)
          || (i.width == j.width && i.height == j.height && i.flags < j.flags) );
}

std::vector<RESOLUTION_WHR> CWinSystemBase::ScreenResolutions(float refreshrate)
{
  std::vector<RESOLUTION_WHR> resolutions;

  for (unsigned int idx = RES_CUSTOM; idx < CDisplaySettings::GetInstance().ResolutionInfoSize(); idx++)
  {
    RESOLUTION_INFO info = CDisplaySettings::GetInstance().GetResolutionInfo(idx);
    AddResolution(resolutions, idx, refreshrate);
  }

  // Can't assume a sort order
  sort(resolutions.begin(), resolutions.end(), resSortPredicate);

  return resolutions;
}

static void AddRefreshRate(std::vector<REFRESHRATE> &refreshrates, unsigned int addindex)
{
  float RefreshRate = CDisplaySettings::GetInstance().GetResolutionInfo(addindex).fRefreshRate;

  for (unsigned int idx = 0; idx < refreshrates.size(); idx++)
    if (   refreshrates[idx].RefreshRate == RefreshRate)
      return; // already taken care of.

  REFRESHRATE rr = {RefreshRate, (int)addindex};
  refreshrates.push_back(rr);
}

static bool rrSortPredicate(REFRESHRATE i, REFRESHRATE j)
{
  return (i.RefreshRate < j.RefreshRate);
}

std::vector<REFRESHRATE> CWinSystemBase::RefreshRates(int width, int height, uint32_t dwFlags)
{
  std::vector<REFRESHRATE> refreshrates;

  for (unsigned int idx = RES_DESKTOP; idx < CDisplaySettings::GetInstance().ResolutionInfoSize(); idx++)
  {
    if (CDisplaySettings::GetInstance().GetResolutionInfo(idx).iScreenWidth  == width &&
        CDisplaySettings::GetInstance().GetResolutionInfo(idx).iScreenHeight == height &&
        (CDisplaySettings::GetInstance().GetResolutionInfo(idx).dwFlags & D3DPRESENTFLAG_MODEMASK) == (dwFlags & D3DPRESENTFLAG_MODEMASK))
      AddRefreshRate(refreshrates, idx);
  }

  // Can't assume a sort order
  sort(refreshrates.begin(), refreshrates.end(), rrSortPredicate);

  return refreshrates;
}

REFRESHRATE CWinSystemBase::DefaultRefreshRate(const std::vector<REFRESHRATE>& rates)
{
  REFRESHRATE bestmatch = rates[0];
  float bestfitness = -1.0f;
  float targetfps = CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP).fRefreshRate;

  for (unsigned i = 0; i < rates.size(); i++)
  {
    float fitness = fabs(targetfps - rates[i].RefreshRate);

    if (bestfitness <0 || fitness < bestfitness)
    {
      bestfitness = fitness;
      bestmatch = rates[i];
      if (bestfitness == 0.0f) // perfect match
        break;
    }
  }
  return bestmatch;
}

bool CWinSystemBase::UseLimitedColor()
{
  return false;
}

std::string CWinSystemBase::GetClipboardText(void)
{
  return "";
}

int CWinSystemBase::NoOfBuffers(void)
{
  int buffers = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOSCREEN_NOOFBUFFERS);
  return buffers;
}

KODI::WINDOWING::COSScreenSaverManager* CWinSystemBase::GetOSScreenSaver()
{
  if (!m_screenSaverManager)
  {
    auto impl = GetOSScreenSaverImpl();
    if (impl)
    {
      m_screenSaverManager =
          std::make_unique<KODI::WINDOWING::COSScreenSaverManager>(std::move(impl));
    }
  }

  return m_screenSaverManager.get();
}

void CWinSystemBase::RegisterRenderLoop(IRenderLoop *client)
{
  std::unique_lock lock(m_renderLoopSection);
  m_renderLoopClients.push_back(client);
}

void CWinSystemBase::UnregisterRenderLoop(IRenderLoop *client)
{
  std::unique_lock lock(m_renderLoopSection);
  auto i = find(m_renderLoopClients.begin(), m_renderLoopClients.end(), client);
  if (i != m_renderLoopClients.end())
    m_renderLoopClients.erase(i);
}

void CWinSystemBase::DriveRenderLoop()
{
  {
    std::unique_lock lock(m_renderLoopSection);
    for (auto i = m_renderLoopClients.begin(); i != m_renderLoopClients.end(); ++i)
      (*i)->FrameMove();
  }
}

bool CWinSystemBase::ProgressRegisteredVideoSelection(
    const CRenderManager* manager,
    const KODI::VIDEO::VideoSelectionDeadline& observation,
    std::chrono::steady_clock::time_point now)
{
  if (!manager)
    return false;
  std::unique_lock lock(m_renderLoopSection);
  for (auto* client : m_renderLoopClients)
  {
    if (client->ProgressOwnerVideoSelectionAt(manager, observation, now))
      return true;
  }
  return false;
}

CGraphicContext& CWinSystemBase::GetGfxContext() const
{
  return *m_gfxContext;
}

std::shared_ptr<CDPMSSupport> CWinSystemBase::GetDPMSManager()
{
  return m_dpms;
}

bool CWinSystemBase::IsHDRDisplaySettingEnabled()
{
  // The old stored preference is not consumed at all on modern Wayland.
  // Compatibility callers that ask about automatic switching see the new permission;
  // native transaction admission continues to use its own qualified backend evidence.
  if (UsesCompositorManagedHdrOutput())
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    return settings && settings->GetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR);
  }

  if (!IsHDRDisplay())
    return false;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  return (settings && settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY));
}

bool CWinSystemBase::IsVideoSuperResolutionSettingEnabled()
{
  if (!SupportsVideoSuperResolution())
    return false;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  return (settings && settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USESUPERRESOLUTION));
}

bool CWinSystemBase::IsHighPrecisionProcessingSettingEnabled()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  return (settings && settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HIGHPRECISIONPROCESSING));
}

std::pair<bool, int> CWinSystemBase::GetDitherSettings()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  if (!settings)
    return {};

  return std::pair<bool, int>{settings->GetBool(CSettings::SETTING_VIDEOSCREEN_DITHER),
                              settings->GetInt(CSettings::SETTING_VIDEOSCREEN_DITHERDEPTH)};
}

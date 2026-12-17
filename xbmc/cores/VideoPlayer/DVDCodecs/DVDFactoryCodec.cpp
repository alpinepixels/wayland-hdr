/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFactoryCodec.h"

#include "Audio/DVDAudioCodec.h"
#include "Audio/DVDAudioCodecFFmpeg.h"
#include "Audio/DVDAudioCodecPassthrough.h"
#include "DVDStreamInfo.h"
#include "Overlay/DVDOverlayCodec.h"
#include "Overlay/DVDOverlayCodecCCText.h"
#include "Overlay/DVDOverlayCodecFFmpeg.h"
#include "Overlay/DVDOverlayCodecSSA.h"
#include "Overlay/DVDOverlayCodecTX3G.h"
#include "Overlay/DVDOverlayCodecText.h"
#include "Overlay/OverlayCodecWebVTT.h"
#include "Video/AddonVideoCodec.h"
#include "Video/DVDVideoCodec.h"
#include "Video/DVDVideoCodecFFmpeg.h"
#include "Video/VideoDecodeOverride.h"
#include "addons/AddonProvider.h"
#include "ServiceBroker.h"
#include "application/AppParams.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <mutex>
#include <cstdlib>
#include <utility>
#include <string_view>

//------------------------------------------------------------------------------
// Video
//------------------------------------------------------------------------------

std::map<std::string, CreateHWVideoCodec> CDVDFactoryCodec::m_hwVideoCodecs;
std::map<std::string, CreateHWAudioCodec> CDVDFactoryCodec::m_hwAudioCodecs;

std::map<std::string, CreateHWAccel> CDVDFactoryCodec::m_hwAccels;

CCriticalSection videoCodecSection, audioCodecSection;

bool IsIntegratedWaylandPlaybackSession(
    const KODI::RENDERING::GraphicsSessionIdentity& session) noexcept
{
  return session.WindowSystem() == "wayland" || session.WindowSystem() == "wayland-vulkan";
}

VideoCodecFactoryRoute ResolveVideoCodecFactoryRoute(
    VideoCodecCreationUse use, CWinSystemBase* activeWindowSystem)
{
  if (use == VideoCodecCreationUse::INSPECTION)
    return VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE;

  if (!activeWindowSystem)
    return VideoCodecFactoryRoute::ACTIVE_WINDOW_SYSTEM_UNAVAILABLE;

  const auto windowSystemName = activeWindowSystem->GetName();
  return windowSystemName == "wayland" || windowSystemName == "wayland-vulkan"
             ? VideoCodecFactoryRoute::INTEGRATED_WAYLAND
             : VideoCodecFactoryRoute::EXISTING_PLATFORM_ROUTE;
}

bool IsGraphicsSessionConsistentWithWindowSystem(
    CWinSystemBase& activeWindowSystem,
    const KODI::RENDERING::GraphicsSessionIdentity& session)
{
  const auto windowSystemName = activeWindowSystem.GetName();
  if (session.WindowSystem() != windowSystemName)
    return false;

  if (windowSystemName == "wayland")
    return session.Backend() == RenderBackend::OPENGL;
  if (windowSystemName == "wayland-vulkan")
    return session.Backend() == RenderBackend::VULKAN;
  return false;
}

PlaybackDecoderFactoryPlan ResolvePlaybackDecoderFactoryPlan(
    const KODI::RENDERING::CGraphicsSessionAuthority* graphicsAuthority,
    StartupDecodeOverride requested,
    bool commandLineOverridePresent,
    bool codecRequiresSoftware,
    KODI::VIDEO::SELECTION::PreferenceSource preferenceSource)
{
  using namespace KODI::VIDEO::SELECTION;
  PlaybackDecoderFactoryPlan plan;
  plan.requested = requested;
  plan.effective = requested;
  plan.preferenceSource = commandLineOverridePresent ? PreferenceSource::COMMAND_LINE
                                                     : preferenceSource;

  if (!graphicsAuthority)
    return plan;

  plan.graphicsSession = graphicsAuthority->Snapshot();
  if (!plan.graphicsSession)
    return plan;
  plan.renderer = plan.graphicsSession->Backend();
  if (!plan.graphicsSession->IsActive() || !graphicsAuthority->IsCurrent(*plan.graphicsSession))
  {
    plan.rejection = RejectionReason::GRAPHICS_SESSION_STALE;
    return plan;
  }
  plan.sessionValid = true;

  if (codecRequiresSoftware && requested == StartupDecodeOverride::AUTO)
  {
    plan.effective = StartupDecodeOverride::SOFTWARE;
    plan.preferenceSource = PreferenceSource::STREAM_CONSTRAINT;
  }

  const auto order = ResolveDecoderBackendAttemptOrder(plan.renderer, plan.effective);
  plan.rejection = order.rejection;
  if (!order.requestValid || !order.requestCompatible || order.orderedBackends.empty())
    return plan;

  plan.orderedBackends = order.orderedBackends;
  plan.rejection = RejectionReason::NONE;
  plan.accepted = true;
  return plan;
}

std::unique_ptr<CDVDVideoCodec> CDVDFactoryCodec::CreateVideoCodec(CDVDStreamInfo& hint,
                                                                   CProcessInfo& processInfo,
                                                                   VideoCodecCreationUse use)
{
  std::unique_lock lock(videoCodecSection);

  std::unique_ptr<CDVDVideoCodec> pCodec;
  CDVDCodecOptions options;
  const auto appParams = CServiceBroker::GetAppParams();
  const auto decodeOverride = appParams ? appParams->GetDecodeOverride()
                                        : StartupDecodeOverride::AUTO;
  const bool forcedDecode = KODI::VIDEO::DECODE::RequiresFfmpegDecodePath(decodeOverride);

  if (forcedDecode)
  {
    const char* requested = decodeOverride == StartupDecodeOverride::SOFTWARE ? "SOFTWARE" :
                            decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "VULKAN";
    CLog::Log(LOGINFO, "VIDEO-DECODE requested={} forced=true codec-factory=FFMPEG_ONLY", requested);
  }

  // addon handler for this stream ?

  if (!forcedDecode && hint.externalInterfaces)
  {
    ADDON::AddonInfoPtr addonInfo;
    KODI_HANDLE parentInstance;
    hint.externalInterfaces->GetAddonInstance(ADDON::IAddonProvider::InstanceType::VIDEOCODEC,
                                              addonInfo, parentInstance);
    if (addonInfo && parentInstance)
    {
      pCodec = std::make_unique<CAddonVideoCodec>(processInfo, addonInfo, parentInstance);
      if (pCodec->Open(hint, options))
      {
        return pCodec;
      }
    }
    return nullptr;
  }

#if defined(TARGET_LINUX) && defined(HAVE_WAYLAND) && defined(HAVE_LIBPLACEBO)
  // C2 commits exactly one graphics backend before playback. Keep the platform hardware-codec
  // registry out of this integrated path: in particular, drm_prime registration order cannot
  // preempt C1's Vulkan Video -> VAAPI -> software decoder order. Non-playback consumers retain
  // their established factory path and do not require graphics-session authority.
  const auto route = ResolveVideoCodecFactoryRoute(use, CServiceBroker::GetWinSystem());
  if (route == VideoCodecFactoryRoute::ACTIVE_WINDOW_SYSTEM_UNAVAILABLE)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE factory=PLAYBACK result=REJECTED reason=ACTIVE_WINDOW_SYSTEM_UNAVAILABLE");
    return nullptr;
  }
  const auto graphicsAuthority = CServiceBroker::GetGraphicsSessionAuthority();
  if (route == VideoCodecFactoryRoute::INTEGRATED_WAYLAND)
  {
    const auto commandLineOverride =
        appParams ? appParams->GetDecodeCommandLineOverride() : std::nullopt;
    std::optional<std::string_view> savedDecoderPreference;
    if (!commandLineOverride)
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      const auto setting = std::static_pointer_cast<CSettingString>(
          settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_DECODERBACKEND));
      if (setting && !setting->IsDefault())
        savedDecoderPreference = setting->GetValue();
    }
    const auto effectiveDecodePreference =
        KODI::VIDEO::SELECTION::ResolveStartupDecoderPreference(commandLineOverride,
                                                               savedDecoderPreference);
    if (!effectiveDecodePreference.valid)
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE preference=result=REJECTED source=SAVED reason=INVALID_VALUE");
      return nullptr;
    }

#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
    const bool diagnosticP7SoftwarePrimary =
        CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(
            hint, std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr);
#else
    constexpr bool diagnosticP7SoftwarePrimary = false;
#endif
    const auto committedSession = graphicsAuthority ? graphicsAuthority->Snapshot() : std::nullopt;
    if (!committedSession || !CServiceBroker::GetWinSystem() ||
        !IsGraphicsSessionConsistentWithWindowSystem(*CServiceBroker::GetWinSystem(),
                                                     *committedSession))
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE factory=PLAYBACK result=REJECTED reason=GRAPHICS_SESSION_PLATFORM_MISMATCH");
      return nullptr;
    }
    const auto plan = ResolvePlaybackDecoderFactoryPlan(
        graphicsAuthority.get(), effectiveDecodePreference.value,
        commandLineOverride.has_value(),
        (hint.codecOptions & CODEC_FORCE_SOFTWARE) != 0 || diagnosticP7SoftwarePrimary,
        effectiveDecodePreference.source);
    if (!plan.accepted)
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE factory=PLAYBACK result=REJECTED renderer={} requested={} "
                "effective={} reason={}",
                static_cast<int>(plan.renderer), static_cast<int>(plan.requested),
                static_cast<int>(plan.effective),
                KODI::VIDEO::SELECTION::RejectionReasonName(plan.rejection));
      return nullptr;
    }

    auto ffmpegCodec = std::make_unique<CDVDVideoCodecFFmpeg>(processInfo);
    if (!ffmpegCodec->SetPlaybackDecoderSelection(
            graphicsAuthority, *plan.graphicsSession, plan.requested, plan.effective,
            plan.preferenceSource, plan.orderedBackends))
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE factory=PLAYBACK result=REJECTED renderer={} reason={}",
                static_cast<int>(plan.renderer),
                KODI::VIDEO::SELECTION::RejectionReasonName(
                    KODI::VIDEO::SELECTION::RejectionReason::GRAPHICS_SESSION_STALE));
      return nullptr;
    }

    pCodec = std::move(ffmpegCodec);
    if (pCodec->Open(hint, options))
    {
      CLog::Log(LOGINFO,
                "VIDEO-DECODE factory=FFMPEG renderer={} requested={} preferenceSource={} "
                "effective={} candidateOrderCount={} codec={} profile={}",
                static_cast<int>(plan.renderer), static_cast<int>(plan.requested),
                static_cast<int>(plan.preferenceSource), static_cast<int>(plan.effective),
                plan.orderedBackends.size(), hint.codec, hint.profile);
      return pCodec;
    }
    CLog::Log(LOGDEBUG,
              "VIDEO-DECODE factory=FFMPEG renderer={} result=OPEN_FAILED codec={} "
              "fallback=NO_ALTERNATE_FACTORY_ROUTE",
              static_cast<int>(plan.renderer), hint.codec);
    return nullptr;
  }
#else
  static_cast<void>(use);
#endif

  // platform specific video decoders
  if (!forcedDecode && !(hint.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    for (auto &codec : m_hwVideoCodecs)
    {
      pCodec = CreateVideoCodecHW(codec.first, processInfo);
      if (pCodec && pCodec->Open(hint, options))
      {
        return pCodec;
      }
    }
    if (!(hint.codecOptions & CODEC_ALLOW_FALLBACK))
      return nullptr;
  }

  pCodec = std::make_unique<CDVDVideoCodecFFmpeg>(processInfo);
  if (pCodec->Open(hint, options))
  {
    return pCodec;
  }

  return nullptr;
}

std::unique_ptr<CDVDVideoCodec> CDVDFactoryCodec::CreateVideoCodecHW(const std::string& id,
                                                                     CProcessInfo& processInfo)
{
  std::unique_lock lock(videoCodecSection);

  auto it = m_hwVideoCodecs.find(id);
  if (it != m_hwVideoCodecs.end())
  {
    return it->second(processInfo);
  }

  return nullptr;
}

IHardwareDecoder* CDVDFactoryCodec::CreateVideoCodecHWAccel(const std::string& id,
                                                            CDVDStreamInfo& hint,
                                                            CProcessInfo& processInfo,
                                                            AVPixelFormat fmt)
{
  std::unique_lock lock(videoCodecSection);

  auto it = m_hwAccels.find(id);
  if (it != m_hwAccels.end())
  {
    return it->second(hint, processInfo, fmt);
  }

  return nullptr;
}


void CDVDFactoryCodec::RegisterHWVideoCodec(const std::string& id, CreateHWVideoCodec createFunc)
{
  std::unique_lock lock(videoCodecSection);

  m_hwVideoCodecs[id] = std::move(createFunc);
}

void CDVDFactoryCodec::ClearHWVideoCodecs()
{
  std::unique_lock lock(videoCodecSection);

  m_hwVideoCodecs.clear();
}

std::vector<std::string> CDVDFactoryCodec::GetHWAccels()
{
  std::unique_lock lock(videoCodecSection);

  std::vector<std::string> ret;
  ret.reserve(m_hwAccels.size());
  for (auto &hwaccel : m_hwAccels)
  {
    ret.push_back(hwaccel.first);
  }
  return ret;
}

void CDVDFactoryCodec::RegisterHWAccel(const std::string& id, CreateHWAccel createFunc)
{
  std::unique_lock lock(videoCodecSection);

  m_hwAccels[id] = std::move(createFunc);
}

void CDVDFactoryCodec::ClearHWAccels()
{
  std::unique_lock lock(videoCodecSection);

  m_hwAccels.clear();
}

//------------------------------------------------------------------------------
// Audio
//------------------------------------------------------------------------------

std::unique_ptr<CDVDAudioCodec> CDVDFactoryCodec::CreateAudioCodec(
    CDVDStreamInfo& hint,
    CProcessInfo& processInfo,
    bool allowpassthrough,
    bool allowdtshddecode,
    CAEStreamInfo::DataType ptStreamType)
{
  std::unique_ptr<CDVDAudioCodec> pCodec;
  CDVDCodecOptions options;

  if (allowpassthrough && ptStreamType != CAEStreamInfo::STREAM_TYPE_NULL)
    options.m_keys.emplace_back("ptstreamtype", StringUtils::SizeToString(ptStreamType));

  if (!allowdtshddecode)
    options.m_keys.emplace_back("allowdtshddecode", "0");

  // platform specific audio decoders
  for (auto &codec : m_hwAudioCodecs)
  {
    pCodec = CreateAudioCodecHW(codec.first, processInfo);
    if (pCodec && pCodec->Open(hint, options))
    {
      return pCodec;
    }
  }

  // we don't use passthrough if "sync playback to display" is enabled
  if (allowpassthrough && ptStreamType != CAEStreamInfo::STREAM_TYPE_NULL)
  {
    pCodec = std::make_unique<CDVDAudioCodecPassthrough>(processInfo, ptStreamType);
    if (pCodec->Open(hint, options))
    {
      return pCodec;
    }
  }

  pCodec = std::make_unique<CDVDAudioCodecFFmpeg>(processInfo);
  if (pCodec->Open(hint, options))
  {
    return pCodec;
  }

  return nullptr;
}

void CDVDFactoryCodec::RegisterHWAudioCodec(const std::string& id, CreateHWAudioCodec createFunc)
{
  std::unique_lock lock(audioCodecSection);

  m_hwAudioCodecs[id] = std::move(createFunc);
}

void CDVDFactoryCodec::ClearHWAudioCodecs()
{
  std::unique_lock lock(audioCodecSection);

  m_hwAudioCodecs.clear();
}

std::unique_ptr<CDVDAudioCodec> CDVDFactoryCodec::CreateAudioCodecHW(const std::string& id,
                                                                     CProcessInfo& processInfo)
{
  std::unique_lock lock(audioCodecSection);

  auto it = m_hwAudioCodecs.find(id);
  if (it != m_hwAudioCodecs.end())
  {
    return it->second(processInfo);
  }

  return nullptr;
}

//------------------------------------------------------------------------------
// Overlay
//------------------------------------------------------------------------------

std::unique_ptr<CDVDOverlayCodec> CDVDFactoryCodec::CreateOverlayCodec(CDVDStreamInfo& hint)
{
  std::unique_ptr<CDVDOverlayCodec> pCodec;
  CDVDCodecOptions options;

  switch (hint.codec)
  {
    case AV_CODEC_ID_TEXT:
    {
      if (hint.source == STREAM_SOURCE_VIDEOMUX)
        pCodec = std::make_unique<CDVDOverlayCodecCCText>();
      else
        pCodec = std::make_unique<CDVDOverlayCodecText>();
      break;
    }
    case AV_CODEC_ID_SUBRIP:
      pCodec = std::make_unique<CDVDOverlayCodecText>();
      break;

    case AV_CODEC_ID_SSA:
    case AV_CODEC_ID_ASS:
      pCodec = std::make_unique<CDVDOverlayCodecSSA>();
      break;

    case AV_CODEC_ID_MOV_TEXT:
      pCodec = std::make_unique<CDVDOverlayCodecTX3G>();
      break;

    case AV_CODEC_ID_WEBVTT:
      pCodec = std::make_unique<COverlayCodecWebVTT>();
      break;

    default:
      pCodec = std::make_unique<CDVDOverlayCodecFFmpeg>();
      break;
  }

  if (pCodec->Open(hint, options))
    return pCodec;

  return nullptr;
}

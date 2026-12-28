/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Application.h"
#include "application/ApplicationEventWait.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/RenderEligibilityDiagnostics.h"

#include "Autorun.h"
#include "CompileInfo.h"
#include "DatabaseManager.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUILargeTextureManager.h"
#include "GUIPassword.h"
#include "GUIUserMessages.h"
#include "HDRStatus.h"
#include "LangInfo.h"
#include "PartyModeManager.h"
#include "PlayListPlayer.h"
#include "SectionLoader.h"
#include "SeekHandler.h"
#include "ServiceBroker.h"
#include "ServiceManager.h"
#include "TextureCache.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonManager.h"
#include "addons/AddonSystemSettings.h"
#include "addons/RepositoryUpdater.h"
#include "addons/Service.h"
#include "addons/Skin.h"
#include "addons/VFSEntry.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "addons/gui/GUIDialogAddonSettings.h"
#include "application/AppInboundProtocol.h"
#include "application/AppParams.h"
#include "application/ApplicationActionListeners.h"
#include "application/ApplicationMessageHandling.h"
#include "application/ApplicationPlay.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationProcessTrace.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "application/ApplicationOwnerWait.h"
#include "application/ApplicationRendererSelection.h"
#include "application/ApplicationSkinHandling.h"
#include "application/ApplicationStackHelper.h"
#include "application/ApplicationVolumeHandling.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/DataCacheCore.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationCadenceTrace.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogCache.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "events/EventLog.h"
#include "events/NotificationEvent.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"
#ifdef HAVE_LIBBLURAY
#include "filesystem/BlurayDiscCache.h"
#endif
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/DllLibCurl.h"
#include "filesystem/File.h"
#include "music/MusicFileItemClassify.h"
#include "network/DNSNameCache.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#include "video/VideoFileItemClassify.h"
#ifdef HAS_FILESYSTEM_NFS
#include "filesystem/NFSFile.h"
#endif
#include "filesystem/PluginDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlProfiler.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUIWindowManager.h"
#include "windows/GUIMediaWindow.h"
#include "guilib/StereoscopicsManager.h"
#include "guilib/TextureManager.h"
#include "input/InertialScrollingHandler.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/actions/ActionTranslator.h"
#include "input/keyboard/KeyboardLayoutManager.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/builtins/Builtins.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "interfaces/json-rpc/JSONRPC.h"
#ifdef HAS_PYTHON
#include "interfaces/legacy/LanguageHook.h"
#include "interfaces/python/XBPython.h"
#endif
#include "messaging/ApplicationMessenger.h"
#include "messaging/ThreadMessage.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "music/MusicLibraryQueue.h"
#include "music/MusicThumbLoader.h"
#include "music/MusicUtils.h"
#include "music/infoscanner/MusicInfoScanner.h"
#include "music/tags/MusicInfoTag.h"
#include "network/EventServer.h"
#include "network/Network.h"
#include "network/ZeroconfBrowser.h"
#ifdef HAS_UPNP
#include "filesystem/UPnPDirectory.h"
#include "network/upnp/UPnP.h"
#endif
#include "jobs/JobManager.h"
#include "peripherals/Peripherals.h"
#include "pictures/SlideShowDelegator.h"
#include "platform/Environment.h"
#include "playlists/PlayList.h"
#include "playlists/PlayListFactory.h"
#include "playlists/SmartPlayList.h"
#include "powermanagement/PowerManager.h"
#include "profiles/ProfileManager.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/PVRGUIActionsPlayback.h"
#include "pvr/guilib/PVRGUIActionsPowerManagement.h"
#include "rendering/RenderSystem.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureService.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "speech/ISpeechRecognition.h"
#include "storage/MediaManager.h"
#include "utils/AlarmClock.h"
#include "utils/CPUInfo.h"
#include "utils/GpuTelemetryService.h"
#include "utils/CharsetConverter.h"
#include "utils/ContentUtils.h"
#include "utils/FileExtensionProvider.h"
#include "utils/FlightRecorder.h"
#include "utils/LangCodeExpander.h"
#include "utils/PlayerUtils.h"
#include "utils/RegExp.h"
#include "utils/Screenshot.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/TimeUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/PlayerController.h"
#include "video/VideoLibraryQueue.h"
#include "video/dialogs/GUIDialogVideoBookmarks.h"
#ifdef TARGET_WINDOWS
#include "win32util.h"
#endif
#include "windowing/GraphicContext.h"
#include "utils/RefreshPassBudget.h"
#include "windowing/WinSystem.h"
#include "windowing/WindowSystemFactory.h"
#if defined(TARGET_LINUX) && defined(HAVE_WAYLAND) && defined(HAVE_LIBPLACEBO)
#include "platform/linux/AnvVideoDecodeStartup.h"
#include "rendering/gl/RenderSystemGL.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#endif
#if defined(TARGET_ANDROID)
#include "platform/android/activity/XBMCApp.h"
#endif
#ifdef TARGET_DARWIN
#include "platform/darwin/DarwinUtils.h"
#endif
#ifdef TARGET_POSIX
#include "platform/posix/PlatformPosix.h"
#include "platform/posix/XHandle.h"
#endif
#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
#include "platform/posix/filesystem/SMBFile.h"
#endif
#ifndef TARGET_POSIX
#include "platform/win32/threads/Win32Exception.h"
#endif

#include <utility>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>

#include <tinyxml.h>

//TODO: XInitThreads
#ifdef HAVE_X11
#include <X11/Xlib.h>
#endif
#ifdef HAS_OPTICAL_DRIVE
#include <cdio/logging.h>
#endif

using namespace ADDON;
using namespace XFILE;
#ifdef HAS_OPTICAL_DRIVE
using namespace MEDIA_DETECT;
#endif
using namespace MUSIC_INFO;
using namespace EVENTSERVER;
using namespace JSONRPC;
using namespace PVR;
using namespace PERIPHERALS;
using namespace KODI;
using namespace KODI::MESSAGING;
using namespace ActiveAE;

namespace
{
// Sparse opt-in attribution for long owner FrameMove suboperations. Facts:
// [0] operation identity, [1] application iteration, [2] parent FrameMove span,
// [3] operation code, [4..5] wall start/end ns, [6] thread CPU ns,
// [7..8] application/graphics lock held at completion, [9..10] CPU start/end ns,
// [11] wall duration ns. No work is done on ordinary frames unless causal tracing is enabled.
template<typename ApplicationMutex, typename GraphicsMutex>
class ScopedSlowFrameMoveObservation
{
public:
  ScopedSlowFrameMoveObservation(uint64_t parent, uint64_t operation,
                                 ApplicationMutex& applicationMutex,
                                 GraphicsMutex& graphicsMutex)
    : m_enabled(KODI::UTILS::CAUSAL::ApplicationLatencyEnabled()),
      m_identity(m_enabled ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0),
      m_parent(parent),
      m_operation(operation),
      m_applicationMutex(applicationMutex),
      m_graphicsMutex(graphicsMutex)
  {
    if (!m_enabled)
      return;
    m_wallStart = KODI::UTILS::FlightRecorderMonotonicNowNs();
    m_cpuStart = KODI::UTILS::CAUSAL::CpuNs();
  }

  ~ScopedSlowFrameMoveObservation()
  {
    if (!m_enabled)
      return;
    const auto wallEnd = KODI::UTILS::FlightRecorderMonotonicNowNs();
    const auto cpuEnd = KODI::UTILS::CAUSAL::CpuNs();
    if (wallEnd < m_wallStart || wallEnd - m_wallStart < 5000000)
      return;
    KODI::UTILS::CAUSAL::Record(
        KODI::UTILS::CAUSAL::FRAME_MOVE_SUBOPERATION, KODI::UTILS::FlightEvent::STATE,
        1, {m_identity, KODI::UTILS::CurrentFlightApplicationIteration(), m_parent,
            m_operation, m_wallStart, wallEnd, cpuEnd >= m_cpuStart ? cpuEnd - m_cpuStart : 0,
            m_applicationMutex.IsLocked(), m_graphicsMutex.IsLocked(), m_cpuStart, cpuEnd,
            wallEnd - m_wallStart});
  }

private:
  bool m_enabled;
  uint64_t m_identity;
  uint64_t m_parent;
  uint64_t m_operation;
  ApplicationMutex& m_applicationMutex;
  GraphicsMutex& m_graphicsMutex;
  uint64_t m_wallStart{};
  uint64_t m_cpuStart{};
};
} // namespace

using namespace XbmcThreads;
using namespace std::chrono_literals;

using KODI::MESSAGING::HELPERS::DialogResponse;

using namespace std::chrono_literals;

#define MAX_FFWD_SPEED 5

CApplication::CApplication(void)
  :
#ifdef HAS_OPTICAL_DRIVE
    m_Autorun(new CAutorun()),
#endif
    m_pInertialScrollingHandler(new CInertialScrollingHandler()),
    m_WaitingExternalCalls(0),
    m_itemCurrentFile(std::make_shared<CFileItem>()),
    m_legacyPlayerEvent(true, true)
{
  m_playbackMimePreparation = std::make_unique<CPlaybackMimePreparationAuthority>();
  TiXmlBase::SetCondenseWhiteSpace(false);
  m_systemNeutralOutputCompletionLedger =
      std::make_shared<KODI::VIDEO::SystemNeutralOutputCompletionLedger>();

#ifdef HAVE_X11
  XInitThreads();
#endif

  // register application components
  RegisterComponent(std::make_shared<CApplicationActionListeners>(m_critSection));
  RegisterComponent(std::make_shared<CApplicationPlayer>());
  RegisterComponent(std::make_shared<CApplicationPresentationPolicy>());
  RegisterComponent(std::make_shared<CApplicationPowerHandling>());
  RegisterComponent(std::make_shared<CApplicationSkinHandling>(this, this, m_bInitializing));
  RegisterComponent(std::make_shared<CApplicationVolumeHandling>());
  RegisterComponent(std::make_shared<CApplicationStackHelper>());
}

CApplication::~CApplication(void)
{
  RetireGraphicsSessionAuthority();
  if (m_systemNeutralOutputCompletionLedger)
    m_systemNeutralOutputCompletionLedger->CancelPending();
  DeregisterComponent(typeid(CApplicationStackHelper));
  DeregisterComponent(typeid(CApplicationVolumeHandling));
  DeregisterComponent(typeid(CApplicationSkinHandling));
  DeregisterComponent(typeid(CApplicationPowerHandling));
  DeregisterComponent(typeid(CApplicationPlayer));
  DeregisterComponent(typeid(CApplicationPresentationPolicy));
  DeregisterComponent(typeid(CApplicationActionListeners));
}

void CApplication::RetireGraphicsSessionAuthority()
{
  m_lastGlComposition.reset();
  if (!m_graphicsSessionAuthority)
    return;

  // Invalidate copied session identities before render-system/window-system teardown.
  m_graphicsSessionAuthority->Retire();
  CServiceBroker::UnregisterGraphicsSessionAuthority(m_graphicsSessionAuthority.get());
  m_graphicsSessionAuthority.reset();
}

extern "C" void __stdcall init_emu_environ();
extern "C" void __stdcall update_emu_environ();
extern "C" void __stdcall cleanup_emu_environ();

bool CApplication::Create()
{
  KODI::UTILS::InitializeFlightRecorder();
  m_bStop = false;
#ifdef HAS_PYTHON
  XBMCAddon::LanguageHook::ModalShutdownEvent().Reset();
#endif

  RegisterSettings();

  CServiceBroker::RegisterCPUInfo(CCPUInfo::GetCPUInfo());

  // Register JobManager service
  CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());

  // Screen capture service
  CServiceBroker::RegisterCaptureService(
      std::make_shared<KODI::RENDERING::CAPTURE::CCaptureService>());

  // Announcement service
  m_pAnnouncementManager = std::make_shared<ANNOUNCEMENT::CAnnouncementManager>();
  m_pAnnouncementManager->Start();
  CServiceBroker::RegisterAnnouncementManager(m_pAnnouncementManager);

  const auto appMessenger = std::make_shared<CApplicationMessenger>();
  CServiceBroker::RegisterAppMessenger(appMessenger);

  const auto keyboardLayoutManager = std::make_shared<KEYBOARD::CKeyboardLayoutManager>();
  CServiceBroker::RegisterKeyboardLayoutManager(keyboardLayoutManager);

  CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());

  m_ServiceManager = std::make_unique<CServiceManager>();

  if (!m_ServiceManager->InitStageOne())
  {
    return false;
  }

  // here we register all global classes for the CApplicationMessenger,
  // after that we can send messages to the corresponding modules
  appMessenger->RegisterReceiver(this);
  appMessenger->RegisterReceiver(&CServiceBroker::GetPlaylistPlayer());
  appMessenger->SetGUIThread(CThread::GetCurrentThreadId());
  appMessenger->SetProcessThread(CThread::GetCurrentThreadId());

  // copy required files
  CUtil::CopyUserDataIfNeeded("special://masterprofile/", "RssFeeds.xml");
  CUtil::CopyUserDataIfNeeded("special://masterprofile/", "favourites.xml");
  CUtil::CopyUserDataIfNeeded("special://masterprofile/", "Lircmap.xml");

  CServiceBroker::GetLogging().Initialize(CSpecialProtocol::TranslatePath("special://logpath"));

#ifdef TARGET_POSIX //! @todo Win32 has no special://home/ mapping by default, so we
  //!       must create these here. Ideally this should be using special://home/ and
  //!      be platform agnostic (i.e. unify the InitDirectories*() functions)
  if (CServiceBroker::GetAppParams()->GetUserDirectoriesLocation() !=
      UserDirectoriesLocation::PLATFORM)
#endif
  {
    CDirectory::Create("special://xbmc/addons");
  }

  // Init our DllLoaders emu env
  init_emu_environ();

  PrintStartupLog();

  // initialize network protocols
  avformat_network_init();
  // set avutil callback
  av_log_set_callback(ff_avutil_log);

  CLog::Log(LOGINFO, "loading settings");
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent->Load())
    return false;

  // Log Cache GUI settings (replacement of cache in advancedsettings.xml)
  const auto settings = settingsComponent->GetSettings();
  const float readFactor = settings->GetInt(CSettings::SETTING_FILECACHE_READFACTOR) / 100.0f;
  CLog::Log(LOGINFO,
            "New Cache GUI Settings (replacement of cache in advancedsettings.xml) are:\n  Buffer "
            "Mode: {}\n  Memory Size: {} MB\n  Read "
            "Factor: {:.2f} x {}\n  Chunk Size : {} bytes",
            settings->GetInt(CSettings::SETTING_FILECACHE_BUFFERMODE),
            settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE), readFactor,
            (readFactor < 1.0f) ? "(adaptive)" : "",
            settings->GetInt(CSettings::SETTING_FILECACHE_CHUNKSIZE));

  CLog::Log(LOGINFO, "creating subdirectories");
  const std::shared_ptr<CProfileManager> profileManager = settingsComponent->GetProfileManager();
  CLog::Log(LOGINFO, "userdata folder: {}",
            CURL::GetRedacted(profileManager->GetProfileUserDataFolder()));
  CLog::Log(LOGINFO, "recording folder: {}",
            CURL::GetRedacted(settings->GetString(CSettings::SETTING_AUDIOCDS_RECORDINGPATH)));
  CLog::Log(LOGINFO, "screenshots folder: {}",
            CURL::GetRedacted(settings->GetString(CSettings::SETTING_DEBUG_SCREENSHOTPATH)));
  CDirectory::Create(profileManager->GetUserDataFolder());
  CDirectory::Create(profileManager->GetProfileUserDataFolder());
  profileManager->CreateProfileFolders();

  update_emu_environ(); //apply the GUI settings

  // application message handling service
  m_pMsgHandling = std::make_shared<CApplicationMessageHandling>(*this);
  CServiceBroker::RegisterAppPort(std::static_pointer_cast<CAppInboundProtocol>(m_pMsgHandling));

#ifdef HAVE_LIBBLURAY
  CServiceBroker::RegisterBlurayDiscCache(std::make_shared<CBlurayDiscCache>());
#endif

  if (!m_ServiceManager->InitStageTwo(
          settingsComponent->GetProfileManager()->GetProfileUserDataFolder()))
  {
    return false;
  }

  m_pActiveAE = std::make_unique<ActiveAE::CActiveAE>();
  CServiceBroker::RegisterAE(m_pActiveAE.get());

  // initialize m_replayGainSettings
  GetComponent<CApplicationVolumeHandling>()->CacheReplayGainSettings(*settings);

  // load the keyboard layouts
  if (!keyboardLayoutManager->Load())
  {
    CLog::Log(LOGFATAL, "CApplication::Create: Unable to load keyboard layouts");
    return false;
  }

  // set user defined CA trust bundle
  std::string caCert =
      CSpecialProtocol::TranslatePath(settingsComponent->GetAdvancedSettings()->m_caTrustFile);
  if (!caCert.empty())
  {
    if (XFILE::CFile::Exists(caCert))
    {
      CEnvironment::setenv("SSL_CERT_FILE", caCert, 1);
      CLog::Log(LOGDEBUG, "CApplication::Create - SSL_CERT_FILE: {}", caCert);
    }
    else
    {
      CLog::Log(LOGDEBUG, "CApplication::Create - Error reading SSL_CERT_FILE: {} -> ignored",
                caCert);
    }
  }

  CUtil::InitRandomSeed();

  m_lastRenderTime = std::chrono::steady_clock::now();
  return true;
}

bool CApplication::CreateGUI()
{
  m_frameMoveGuard.lock();

  const auto appPower = GetComponent<CApplicationPowerHandling>();
  appPower->SetRenderGUI(true);

  const std::string& windowing = CServiceBroker::GetAppParams()->GetWindowing();
  const auto appParams = CServiceBroker::GetAppParams();
  auto rendererOverride = appParams->GetRendererOverride();
  const auto decodeOverride = appParams->GetDecodeOverride();
  const auto guiOverride = appParams->GetGuiOverride();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  std::string rendererPreferenceSource =
      appParams->GetRendererCommandLineOverride() ? "COMMAND_LINE" : "DEFAULT";
#if defined(TARGET_LINUX) && defined(HAVE_WAYLAND) && defined(HAVE_LIBPLACEBO)
  {
    const auto commandLinePreference = appParams->GetRendererCommandLineOverride();
    std::optional<std::string_view> savedPreference;
    const auto savedSetting = std::static_pointer_cast<CSettingString>(
        settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND));
    if (!commandLinePreference && savedSetting && !savedSetting->IsDefault())
      savedPreference = savedSetting->GetValue();

    const auto effective = ResolveStartupRendererPreference(commandLinePreference, savedPreference);
    if (!effective.valid)
    {
      CLog::Log(LOGFATAL, "RENDERER-SELECTION effective preference is invalid source={} value={}",
                effective.source == KODI::VIDEO::SELECTION::PreferenceSource::COMMAND_LINE
                    ? "COMMAND_LINE"
                    : "SAVED",
                savedPreference.value_or("<invalid CLI value>"));
      return false;
    }
    rendererOverride = effective.value;
    switch (effective.source)
    {
      case KODI::VIDEO::SELECTION::PreferenceSource::COMMAND_LINE:
        rendererPreferenceSource = "COMMAND_LINE";
        break;
      case KODI::VIDEO::SELECTION::PreferenceSource::SAVED:
        rendererPreferenceSource = "SAVED";
        break;
      case KODI::VIDEO::SELECTION::PreferenceSource::DEFAULT:
        rendererPreferenceSource = "DEFAULT";
        break;
      case KODI::VIDEO::SELECTION::PreferenceSource::STREAM_CONSTRAINT:
        rendererPreferenceSource = "STREAM_CONSTRAINT";
        break;
    }
  }
#endif
  bool sav_res = false;
  const auto rendererName = [](StartupRendererOverride value) -> const char*
  {
    switch (value)
    {
      case StartupRendererOverride::GL:
        return "OPENGL";
      case StartupRendererOverride::VULKAN:
        return "VULKAN";
      default:
        return "AUTO";
    }
  };
  const auto decodeName = [](StartupDecodeOverride value) -> const char*
  {
    switch (value)
    {
      case StartupDecodeOverride::SOFTWARE:
        return "SOFTWARE";
      case StartupDecodeOverride::VAAPI:
        return "VAAPI";
      case StartupDecodeOverride::VULKAN:
        return "VULKAN";
      default:
        return "AUTO";
    }
  };
  const char* guiName = guiOverride == StartupGuiOverride::SDR   ? "SDR"
                        : guiOverride == StartupGuiOverride::HDR ? "HDR"
                                                                 : "SAVED";
  CLog::Log(LOGINFO, "STARTUP-OVERRIDE renderer={} rendererSource={} decode={} gui={}",
            rendererName(rendererOverride), rendererPreferenceSource, decodeName(decodeOverride),
            guiName);

  const auto actualRenderer = [](CWinSystemBase* winSystem)
  {
    auto* renderSystem = winSystem ? winSystem->GetRenderSystem() : nullptr;
    return renderSystem ? renderSystem->GetRenderBackend() : RenderBackend::UNKNOWN;
  };
  const auto backendName = [](RenderBackend backend)
  {
    switch (backend)
    {
      case RenderBackend::OPENGL:
        return "OPENGL";
      case RenderBackend::VULKAN:
        return "VULKAN";
      case RenderBackend::UNKNOWN:
        return "UNKNOWN";
    }
    return "UNKNOWN";
  };

#if defined(TARGET_LINUX) && defined(HAVE_WAYLAND) && defined(HAVE_LIBPLACEBO)
  using KODI::VIDEO::SELECTION::CapabilityState;
  using KODI::VIDEO::SELECTION::RejectionReason;
  const auto rejectionName = [](RejectionReason reason)
  {
    switch (reason)
    {
      case RejectionReason::NONE:
        return "NONE";
      case RejectionReason::UNKNOWN_QUALIFICATION:
        return "UNKNOWN_QUALIFICATION";
      case RejectionReason::BACKEND_NOT_COMPILED:
        return "BACKEND_NOT_COMPILED";
      case RejectionReason::BACKEND_UNAVAILABLE:
        return "BACKEND_UNAVAILABLE";
      case RejectionReason::QUALIFICATION_FAILED:
        return "QUALIFICATION_FAILED";
      case RejectionReason::BACKEND_IDENTITY_MISMATCH:
        return "BACKEND_IDENTITY_MISMATCH";
      case RejectionReason::SOFTWARE_RENDERING_ONLY:
        return "SOFTWARE_RENDERING_ONLY";
      case RejectionReason::RENDERER_DECODER_INCOMPATIBLE:
        return "RENDERER_DECODER_INCOMPATIBLE";
      case RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED:
        return "STREAM_REQUIREMENTS_UNSUPPORTED";
      case RejectionReason::RESOURCE_INCOMPATIBLE:
        return "RESOURCE_INCOMPATIBLE";
      case RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED:
        return "PROCESSING_REQUIREMENTS_UNSUPPORTED";
      case RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE:
        return "TEMPORARY_RESOURCE_UNAVAILABLE";
      case RejectionReason::DUPLICATE_CAPABILITY:
        return "DUPLICATE_CAPABILITY";
      case RejectionReason::INVALID_BACKEND:
        return "INVALID_BACKEND";
      case RejectionReason::INVALID_PREFERENCE:
        return "INVALID_PREFERENCE";
      case RejectionReason::RENDERER_NOT_RESOLVED:
        return "RENDERER_NOT_RESOLVED";
      case RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED:
        return "GRAPHICS_SESSION_NOT_COMMITTED";
      case RejectionReason::GRAPHICS_SESSION_STALE:
        return "GRAPHICS_SESSION_STALE";
      case RejectionReason::NOT_REQUESTED:
        return "NOT_REQUESTED";
    }
    return "UNKNOWN_QUALIFICATION";
  };
  const auto capabilityName = [](CapabilityState state)
  {
    switch (state)
    {
      case CapabilityState::UNKNOWN:
        return "UNKNOWN";
      case CapabilityState::NOT_REQUIRED:
        return "NOT_REQUIRED";
      case CapabilityState::SHARED_PATH_AVAILABLE:
        return "SHARED_PATH_AVAILABLE";
      case CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING:
        return "PROVISIONAL_PRIMARY_PROCESSING_PENDING";
      case CapabilityState::NOT_COMPILED:
        return "NOT_COMPILED";
      case CapabilityState::UNAVAILABLE:
        return "UNAVAILABLE";
      case CapabilityState::UNQUALIFIED:
        return "UNQUALIFIED";
      case CapabilityState::BACKEND_IDENTITY_MISMATCH:
        return "BACKEND_IDENTITY_MISMATCH";
      case CapabilityState::SOFTWARE_IMPLEMENTATION:
        return "SOFTWARE_IMPLEMENTATION";
      case CapabilityState::RENDERER_INCOMPATIBLE:
        return "RENDERER_INCOMPATIBLE";
      case CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED:
        return "STREAM_REQUIREMENTS_UNSUPPORTED";
      case CapabilityState::RESOURCE_INCOMPATIBLE:
        return "RESOURCE_INCOMPATIBLE";
      case CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED:
        return "PROCESSING_REQUIREMENTS_UNSUPPORTED";
      case CapabilityState::TEMPORARILY_UNAVAILABLE:
        return "TEMPORARILY_UNAVAILABLE";
      case CapabilityState::QUALIFIED:
        return "QUALIFIED";
    }
    return "UNKNOWN";
  };

  auto availableSystems = KODI::WINDOWING::CWindowSystemFactory::GetWindowSystems();
  const std::vector<std::string> systemNames(availableSystems.begin(), availableSystems.end());
  const auto windowSystemEnvironment = StartupWindowSystemEnvironment{
      []
      {
        const char* display = std::getenv("WAYLAND_DISPLAY");
        return display && *display != '\0';
      }(),
      []
      {
        const char* display = std::getenv("DISPLAY");
        return display && *display != '\0';
      }()};
  const auto windowingSelection = ResolveStartupWindowSystems(
      systemNames, windowSystemEnvironment, windowing);
  const auto windowSystemRouteName = [](StartupWindowSystemRoute route)
  {
    switch (route)
    {
      case StartupWindowSystemRoute::WAYLAND:
        return "WAYLAND";
      case StartupWindowSystemRoute::X11:
        return "X11";
      case StartupWindowSystemRoute::GBM:
        return "GBM";
      case StartupWindowSystemRoute::UNKNOWN:
        return "UNKNOWN";
    }
    return "UNKNOWN";
  };
  const auto windowSystemRejectionName = [](StartupWindowSystemRejection rejection)
  {
    switch (rejection)
    {
      case StartupWindowSystemRejection::NONE:
        return "NONE";
      case StartupWindowSystemRejection::FACTORY_UNAVAILABLE:
        return "FACTORY_UNAVAILABLE";
      case StartupWindowSystemRejection::SESSION_INCOMPATIBLE:
        return "SESSION_INCOMPATIBLE";
      case StartupWindowSystemRejection::UNSUPPORTED_WINDOW_SYSTEM:
        return "UNSUPPORTED_WINDOW_SYSTEM";
      case StartupWindowSystemRejection::NO_SUITABLE_WINDOW_SYSTEM:
        return "NO_SUITABLE_WINDOW_SYSTEM";
    }
    return "UNSUPPORTED_WINDOW_SYSTEM";
  };
  if (!windowingSelection.IsUsable())
  {
    CLog::Log(LOGFATAL,
              "WINDOWING-SELECTION route={} requested={} result=REJECTED reason={} "
              "waylandAvailable={} x11Available={}",
              windowSystemRouteName(windowingSelection.route),
              windowing.empty() ? "AUTO" : windowing,
              windowSystemRejectionName(windowingSelection.rejection),
              windowSystemEnvironment.waylandDisplayAvailable,
              windowSystemEnvironment.x11DisplayAvailable);
    return false;
  }
  for (const auto& name : windowingSelection.eligibleWindowSystems)
    CLog::Log(LOGINFO, "WINDOWING-SELECTION route={} requested={} candidate={} result=ELIGIBLE",
              windowSystemRouteName(windowingSelection.route),
              windowing.empty() ? "AUTO" : windowing, name);
  if (!windowing.empty() && rendererOverride != StartupRendererOverride::AUTO)
  {
    const auto compatible = ResolveRendererWindowSystem(
        rendererOverride, windowingSelection.eligibleWindowSystems, windowing);
    if (!compatible.windowing)
    {
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} source={} result=WINDOWING_CONFLICT reason={}",
                rendererName(rendererOverride), rendererPreferenceSource, compatible.error);
      return false;
    }
  }
  const auto acceptsBackend = [](RenderBackend backend, CWinSystemBase& candidate)
  {
    auto* renderSystem = candidate.GetRenderSystem();
    if (!renderSystem || renderSystem->GetRenderBackend() != backend)
      return false;
    // GLES has a distinct RenderSystem class but shares the historical OPENGL enum. The new
    // preference is specifically desktop OpenGL/libplacebo.
    return backend != RenderBackend::OPENGL || dynamic_cast<CRenderSystemGL*>(renderSystem);
  };
  std::vector<RendererStartupCandidate> candidates;
  for (const auto& name : windowingSelection.eligibleWindowSystems)
  {
    for (const auto backend : {RenderBackend::VULKAN, RenderBackend::OPENGL})
    {
      auto candidate = KODI::WINDOWING::CWindowSystemFactory::CreateWindowSystem(
          name, [backend, &acceptsBackend](CWinSystemBase& system)
          { return acceptsBackend(backend, system); });
      if (candidate)
        candidates.push_back({name, backend});
    }
  }
  for (const auto& candidate : candidates)
    CLog::Log(LOGINFO,
              "RENDERER-SELECTION candidate={} backend={} qualification=PROVISIONAL "
              "reason=QUALIFICATION_PENDING",
              candidate.windowingSystem, backendName(candidate.backend));

  struct CandidateLifecycle
  {
    bool registered{false};
    bool windowSystemInitializationAttempted{false};
    bool windowCreationAttempted{false};
    bool renderInitializationMayHaveStarted{false};
    bool completionLedgerAttached{false};
  } lifecycle;
  std::string currentCandidate;
  bool candidateSaveResolution = false;
  const auto requestedResolution =
      static_cast<RESOLUTION>(CDisplaySettings::GetInstance().GetDisplayResolution());

  const auto configureCandidate = [&]()
  {
    bool saveResolution = false;
    CDisplaySettings::GetInstance().SetCurrentResolution(requestedResolution);
    CLog::Log(LOGINFO, "Checking resolution {}",
              CDisplaySettings::GetInstance().GetCurrentResolution());
    if (!CServiceBroker::GetWinSystem()->GetGfxContext().IsValidResolution(
            CDisplaySettings::GetInstance().GetCurrentResolution()))
    {
      CLog::Log(LOGINFO, "Setting safe mode {}", RES_DESKTOP);
      CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
      saveResolution = true;
    }
    CServiceBroker::GetWinSystem()->SetWindowResolution(
        settings->GetInt(CSettings::SETTING_WINDOW_WIDTH),
        settings->GetInt(CSettings::SETTING_WINDOW_HEIGHT));
    if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_startFullScreen &&
        CDisplaySettings::GetInstance().GetCurrentResolution() == RES_WINDOW)
    {
      CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
      saveResolution = true;
    }
    if (!CServiceBroker::GetWinSystem()->GetGfxContext().IsValidResolution(
            CDisplaySettings::GetInstance().GetCurrentResolution()))
    {
      CLog::Log(LOGERROR,
                "The screen resolution requested is not valid, resetting to a valid mode");
      CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
      saveResolution = true;
    }
    return saveResolution;
  };

  const auto probe = [&](const RendererStartupCandidate& candidate)
  {
    currentCandidate = candidate.windowingSystem;
    lifecycle = {};
    CLog::Log(LOGINFO, "RENDERER-STARTUP candidate={} backend={} attempt=INITIALIZE",
              candidate.windowingSystem, backendName(candidate.backend));
    // ANV reads its video options before device/queue enumeration. Make the capability
    // available at the first native Vulkan startup so live decoder preference changes do
    // not require a separate process environment. Decoder selection remains independent.
    using namespace KODI::PLATFORM::LINUX;
    const auto anvDecode = PrepareAnvVideoDecodeStartup(
        candidate.backend == RenderBackend::VULKAN, std::getenv("ANV_DEBUG"),
        [] { return HasIntelDrmRenderNode(); },
        [] { return ::setenv("ANV_DEBUG", "video-decode", 0) == 0; });
    if (anvDecode == AnvVideoDecodeStartupResult::ENABLED)
      CLog::Log(LOGINFO, "Vulkan Video: enabled ANV decoder capability for this process");
    else if (anvDecode == AnvVideoDecodeStartupResult::FAILED)
      CLog::Log(LOGWARNING, "Vulkan Video: unable to configure ANV decoder capability");

    m_pWinSystem = KODI::WINDOWING::CWindowSystemFactory::CreateWindowSystem(
        candidate.windowingSystem, [&candidate, &acceptsBackend](CWinSystemBase& system)
        { return acceptsBackend(candidate.backend, system); });
    if (!m_pWinSystem)
    {
      CLog::Log(LOGINFO,
                "RENDERER-STARTUP candidate={} backend={} outcome=REJECTED "
                "reason=WINDOW_SYSTEM_UNAVAILABLE",
                candidate.windowingSystem, backendName(candidate.backend));
      return RendererStartupProbeResult{CapabilityState::UNAVAILABLE, false, false};
    }

    CServiceBroker::RegisterWinSystem(m_pWinSystem.get());
    lifecycle.registered = true;
    lifecycle.windowSystemInitializationAttempted = true;
    if (!m_pWinSystem->InitWindowSystem())
    {
      CLog::Log(LOGINFO,
                "RENDERER-STARTUP candidate={} backend={} outcome=REJECTED "
                "reason=WINDOW_SYSTEM_INITIALIZATION_FAILED",
                candidate.windowingSystem, backendName(candidate.backend));
      return RendererStartupProbeResult{CapabilityState::UNAVAILABLE, true, false};
    }

    // Keep the request available to Vulkan runtime construction, but defer saved-setting
    // normalization until the selected candidate is known.
    if (!ApplyGuiOutputModePreference(false, true))
    {
      CLog::Log(LOGERROR,
                "RENDERER-STARTUP candidate={} outcome=TERMINAL_FAILURE "
                "reason=GUI_OUTPUT_PREFERENCE_REJECTED",
                candidate.windowingSystem);
      return RendererStartupProbeResult{CapabilityState::UNAVAILABLE, true, true};
    }
    m_pWinSystem->SetSystemNeutralOutputCompletionLedger(m_systemNeutralOutputCompletionLedger);
    lifecycle.completionLedgerAttached = true;

    candidateSaveResolution = configureCandidate();
    lifecycle.windowCreationAttempted = true;
    lifecycle.renderInitializationMayHaveStarted = true;
    if (!InitWindow(RES_INVALID, true))
    {
      CLog::Log(LOGINFO,
                "RENDERER-STARTUP candidate={} backend={} outcome=REJECTED "
                "reason=WINDOW_OR_RENDER_INITIALIZATION_FAILED",
                candidate.windowingSystem, backendName(candidate.backend));
      return RendererStartupProbeResult{CapabilityState::UNAVAILABLE, true, false};
    }

    auto* renderSystem = CServiceBroker::GetRenderSystem();
    if (!renderSystem || renderSystem->GetRenderBackend() != candidate.backend)
    {
      CLog::Log(
          LOGERROR,
          "RENDERER-STARTUP candidate={} requestedBackend={} actualBackend={} "
          "outcome=REJECTED reason=AUTHORITATIVE_BACKEND_MISMATCH",
          candidate.windowingSystem, backendName(candidate.backend),
          backendName(renderSystem ? renderSystem->GetRenderBackend() : RenderBackend::UNKNOWN));
      return RendererStartupProbeResult{CapabilityState::BACKEND_IDENTITY_MISMATCH, true, false};
    }

    CapabilityState state = CapabilityState::UNKNOWN;
    if (candidate.backend == RenderBackend::VULKAN)
    {
      auto* waylandVulkan =
          dynamic_cast<KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan*>(m_pWinSystem.get());
      auto* runtime = waylandVulkan ? waylandVulkan->RuntimeBundle() : nullptr;
      const auto* foundation = runtime ? runtime->Foundation() : nullptr;
      if (runtime && runtime->IsActive() && foundation && foundation->HasDevice())
      {
        switch (foundation->Device().PhysicalDeviceType())
        {
          case VK_PHYSICAL_DEVICE_TYPE_CPU:
            state = CapabilityState::SOFTWARE_IMPLEMENTATION;
            break;
          case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
          case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            state = CapabilityState::QUALIFIED;
            break;
          case VK_PHYSICAL_DEVICE_TYPE_OTHER:
          case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
          default:
            state = CapabilityState::UNQUALIFIED;
            break;
        }
      }
    }
    else if (auto* gl = dynamic_cast<CRenderSystemGL*>(renderSystem))
    {
      state =
          gl->GetRenderRenderer().empty() ? CapabilityState::UNKNOWN : CapabilityState::QUALIFIED;
    }

    CLog::Log(state == CapabilityState::QUALIFIED ? LOGINFO : LOGDEBUG,
              "RENDERER-STARTUP candidate={} backend={} outcome={} qualification={}",
              candidate.windowingSystem, backendName(candidate.backend),
              state == CapabilityState::QUALIFIED ? "INITIALIZED" : "REJECTED",
              capabilityName(state));
    return RendererStartupProbeResult{state, state != CapabilityState::QUALIFIED, false};
  };

  const auto retire = [&](const RendererStartupCandidate& candidate)
  {
    if (!m_pWinSystem)
      return true;
    std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> replacementLedger;
    if (lifecycle.completionLedgerAttached)
    {
      try
      {
        // CancelPending() is terminal for this application-scoped ledger. Allocate its successor
        // before revoking the old candidate so a successful retirement can hand a fresh ledger
        // to the next renderer instance.
        replacementLedger =
            std::make_shared<KODI::VIDEO::SystemNeutralOutputCompletionLedger>();
      }
      catch (const std::bad_alloc&)
      {
        CLog::Log(LOGERROR,
                  "RENDERER-STARTUP retirement failed candidate={} stage=LEDGER_REPLACEMENT",
                  candidate.windowingSystem);
        return false;
      }
    }
    auto* const winSystem = m_pWinSystem.get();
    auto* const renderSystem = winSystem->GetRenderSystem();
    if (lifecycle.renderInitializationMayHaveStarted && renderSystem &&
        !renderSystem->DestroyRenderSystem())
    {
      CLog::Log(LOGERROR, "RENDERER-STARTUP retirement failed candidate={} stage=RENDER_SYSTEM",
                candidate.windowingSystem);
      return false;
    }
    if (lifecycle.windowSystemInitializationAttempted &&
        !winSystem->PrepareWindowSystemDestruction())
    {
      CLog::Log(LOGERROR, "RENDERER-STARTUP retirement failed candidate={} stage=PREPARE",
                candidate.windowingSystem);
      return false;
    }
    if (lifecycle.completionLedgerAttached)
    {
      if (m_systemNeutralOutputCompletionLedger)
        m_systemNeutralOutputCompletionLedger->CancelPending();
      winSystem->SetSystemNeutralOutputCompletionLedger({});
      lifecycle.completionLedgerAttached = false;
    }
    if (lifecycle.windowCreationAttempted && !winSystem->DestroyWindow())
    {
      CLog::Log(LOGERROR, "RENDERER-STARTUP retirement failed candidate={} stage=WINDOW",
                candidate.windowingSystem);
      return false;
    }
    if (lifecycle.windowSystemInitializationAttempted && !winSystem->DestroyWindowSystem())
    {
      CLog::Log(LOGERROR, "RENDERER-STARTUP retirement failed candidate={} stage=WINDOW_SYSTEM",
                candidate.windowingSystem);
      return false;
    }
    if (replacementLedger)
      m_systemNeutralOutputCompletionLedger = std::move(replacementLedger);
    if (lifecycle.registered)
      CServiceBroker::UnregisterWinSystem();
    m_pWinSystem.reset();
    lifecycle = {};
    CLog::Log(LOGINFO, "RENDERER-STARTUP candidate={} retirement=COMPLETE",
              candidate.windowingSystem);
    return true;
  };

  const auto startup =
      RunRendererStartupSelection(rendererOverride, std::move(candidates), probe, retire);
  if (startup.status != RendererStartupExecutionStatus::SELECTED || !startup.activeBackend)
  {
    const auto reason = rejectionName(startup.selection.requestRejection);
    if (startup.status == RendererStartupExecutionStatus::RETIREMENT_FAILED)
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} source={} result=RETIREMENT_FAILED candidate={}",
                rendererName(rendererOverride), rendererPreferenceSource, currentCandidate);
    else if (startup.status == RendererStartupExecutionStatus::TERMINAL_FAILURE)
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} source={} result=TERMINAL_FAILURE candidate={}",
                rendererName(rendererOverride), rendererPreferenceSource, currentCandidate);
    else
      CLog::Log(LOGFATAL, "RENDERER-SELECTION requested={} source={} result=UNSATISFIED reason={}",
                rendererName(rendererOverride), rendererPreferenceSource, reason);
    return false;
  }

  const RenderBackend actual = actualRenderer(m_pWinSystem.get());
  if (actual != *startup.activeBackend || currentCandidate != startup.activeWindowingSystem)
  {
    CLog::Log(LOGERROR,
              "RENDERER-SELECTION commit rejected plannedBackend={} actualBackend={} "
              "plannedWindowing={} activeCandidate={} actualWindowingName={} "
              "reason=AUTHORITATIVE_IDENTITY_MISMATCH",
              backendName(*startup.activeBackend), backendName(actual),
              startup.activeWindowingSystem, currentCandidate, m_pWinSystem->GetName());
    static_cast<void>(retire({startup.activeWindowingSystem, *startup.activeBackend}));
    return false;
  }
  if (!ApplyGuiOutputModePreference(true))
  {
    CLog::Log(LOGFATAL,
              "RENDERER-SELECTION selected={} but final GUI output preference was rejected",
              backendName(actual));
    static_cast<void>(retire({startup.activeWindowingSystem, *startup.activeBackend}));
    return false;
  }

  auto graphicsSessionAuthority =
      std::make_shared<KODI::RENDERING::CGraphicsSessionAuthority>();
  const auto graphicsSessionCommit = CommitGraphicsSessionFromStartup(
      *graphicsSessionAuthority, startup, actual, currentCandidate, m_pWinSystem->GetName());
  if (graphicsSessionCommit != GraphicsSessionStartupCommitStatus::COMMITTED)
  {
    graphicsSessionAuthority->Retire();
    CLog::Log(LOGFATAL,
              "GRAPHICS-SESSION commit rejected status={} backend={} candidate={} actualName={}",
              static_cast<int>(graphicsSessionCommit), backendName(actual), currentCandidate,
              m_pWinSystem->GetName());
    static_cast<void>(retire({startup.activeWindowingSystem, *startup.activeBackend}));
    return false;
  }
  if (!CServiceBroker::RegisterGraphicsSessionAuthority(graphicsSessionAuthority))
  {
    graphicsSessionAuthority->Retire();
    CLog::Log(LOGFATAL,
              "GRAPHICS-SESSION publication rejected backend={} candidate={} "
              "reason=AUTHORITY_ALREADY_REGISTERED",
              backendName(actual), currentCandidate);
    static_cast<void>(retire({startup.activeWindowingSystem, *startup.activeBackend}));
    return false;
  }
  m_graphicsSessionAuthority = std::move(graphicsSessionAuthority);
  CLog::Log(LOGINFO,
            "GRAPHICS-SESSION committed backend={} windowSystem={} "
            "executionContext=DEFERRED rendererGraph=NOT_CONFIGURED",
            backendName(actual), m_pWinSystem->GetName());
  sav_res = candidateSaveResolution;

  for (const auto& decision : startup.selection.decisions)
    CLog::Log(LOGINFO, "RENDERER-SELECTION decision backend={} eligible={} reason={}",
              backendName(decision.backend), decision.eligible, rejectionName(decision.reason));
  if (rendererOverride == StartupRendererOverride::AUTO && actual == RenderBackend::OPENGL)
  {
    RejectionReason fallbackReason = startup.selection.requestRejection;
    const auto vulkanDecision = std::find_if(
        startup.selection.decisions.begin(), startup.selection.decisions.end(),
        [](const auto& decision) { return decision.backend == RenderBackend::VULKAN; });
    if (vulkanDecision != startup.selection.decisions.end())
      fallbackReason = vulkanDecision->reason;
    CLog::Log(LOGINFO,
              "RENDERER-SELECTION fallback requested={} selected={} reason={} candidate={}",
              rendererName(rendererOverride), backendName(actual), rejectionName(fallbackReason),
              startup.activeWindowingSystem);
  }
  CLog::Log(LOGINFO,
            "RENDERER-SELECTION requested={} source={} result=ACTIVE backend={} "
            "windowing={} windowSystemName={} "
            "identitySource=GetRenderSystem-after-full-initialization",
            rendererName(rendererOverride), rendererPreferenceSource, backendName(actual),
            startup.activeWindowingSystem, m_pWinSystem->GetName());
#else
  auto windowSystems = KODI::WINDOWING::CWindowSystemFactory::GetWindowSystems();
  if (rendererOverride != StartupRendererOverride::AUTO)
  {
    const std::vector<std::string> available(windowSystems.begin(), windowSystems.end());
    const auto selection = ResolveRendererWindowSystem(rendererOverride, available, windowing);
    if (!selection.windowing)
    {
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} forced=true result=UNAVAILABLE reason={}",
                rendererName(rendererOverride), selection.error);
      return false;
    }
    windowSystems = {*selection.windowing};
  }
  else if (!windowing.empty())
    windowSystems = {windowing};
  else if (windowSystems.empty())
  {
    CLog::Log(LOGFATAL, "CApplication::{} - no windowing systems are available", __FUNCTION__);
    return false;
  }

  if (rendererOverride != StartupRendererOverride::AUTO)
  {
    const auto preInitValidation = ValidateRendererBackend(
        rendererOverride, RenderBackend::UNKNOWN, RendererBackendIdentityPhase::BEFORE_WINDOW_INIT);
    if (preInitValidation != RendererBackendValidation::VALIDATION_DEFERRED)
    {
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} forced=true result=INVALID_PREINIT_STATE",
                rendererName(rendererOverride));
      return false;
    }
  }

  for (auto& windowSystem : windowSystems)
  {
    CLog::Log(LOGDEBUG, "CApplication::{} - trying to init {} windowing system", __FUNCTION__,
              windowSystem);
    m_pWinSystem = KODI::WINDOWING::CWindowSystemFactory::CreateWindowSystem(windowSystem);
    if (!m_pWinSystem)
      continue;
    CServiceBroker::RegisterWinSystem(m_pWinSystem.get());
    if (!m_pWinSystem->InitWindowSystem())
    {
      CLog::Log(LOGDEBUG, "CApplication::{} - unable to init {} windowing system", __FUNCTION__,
                windowSystem);
      m_pWinSystem->DestroyWindowSystem();
      m_pWinSystem.reset();
      CServiceBroker::UnregisterWinSystem();
      if (rendererOverride != StartupRendererOverride::AUTO)
      {
        CLog::Log(
            LOGFATAL,
            "RENDERER-SELECTION requested={} forced=true result=INITIALIZATION_FAILED windowing={}",
            rendererName(rendererOverride), windowSystem);
        return false;
      }
      continue;
    }
    CLog::Log(LOGINFO, "CApplication::{} - using the {} windowing system", __FUNCTION__,
              windowSystem);
    break;
  }

  if (!m_pWinSystem)
  {
    CLog::Log(LOGFATAL, "CApplication::{} - unable to init windowing system", __FUNCTION__);
    CServiceBroker::UnregisterWinSystem();
    return false;
  }
  if (!ApplyGuiOutputModePreference())
  {
    CLog::Log(LOGFATAL, "GUI-OUTPUT startup preference could not be applied");
    return false;
  }
  m_pWinSystem->SetSystemNeutralOutputCompletionLedger(m_systemNeutralOutputCompletionLedger);

  CDisplaySettings::GetInstance().SetCurrentResolution(
      CDisplaySettings::GetInstance().GetDisplayResolution());
  CLog::Log(LOGINFO, "Checking resolution {}",
            CDisplaySettings::GetInstance().GetCurrentResolution());
  if (!CServiceBroker::GetWinSystem()->GetGfxContext().IsValidResolution(
          CDisplaySettings::GetInstance().GetCurrentResolution()))
  {
    CLog::Log(LOGINFO, "Setting safe mode {}", RES_DESKTOP);
    CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
    sav_res = true;
  }
  CServiceBroker::GetWinSystem()->SetWindowResolution(
      settings->GetInt(CSettings::SETTING_WINDOW_WIDTH),
      settings->GetInt(CSettings::SETTING_WINDOW_HEIGHT));
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_startFullScreen &&
      CDisplaySettings::GetInstance().GetCurrentResolution() == RES_WINDOW)
  {
    CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
    sav_res = true;
  }
  if (!CServiceBroker::GetWinSystem()->GetGfxContext().IsValidResolution(
          CDisplaySettings::GetInstance().GetCurrentResolution()))
  {
    CLog::Log(LOGERROR, "The screen resolution requested is not valid, resetting to a valid mode");
    CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP);
    sav_res = true;
  }
  if (!InitWindow())
    return false;
  if (rendererOverride != StartupRendererOverride::AUTO)
  {
    const auto validation = ValidateRendererBackend(
        rendererOverride, actualRenderer(m_pWinSystem.get()),
        RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED);
    if (validation != RendererBackendValidation::ACCEPTED)
    {
      CLog::Log(LOGFATAL,
                "RENDERER-SELECTION requested={} forced=true result=BACKEND_IDENTITY_REJECTED",
                rendererName(rendererOverride));
      return false;
    }
  }
#endif

  // Set default screen saver mode
  auto screensaverModeSetting = std::static_pointer_cast<CSettingString>(
      settings->GetSetting(CSettings::SETTING_SCREENSAVER_MODE));
  // Can only set this after windowing has been initialized since it depends on it
  if (CServiceBroker::GetWinSystem()->GetOSScreenSaver())
  {
    // If OS has a screen saver, use it by default
    screensaverModeSetting->SetDefault("");
  }
  else
  {
    // If OS has no screen saver, use Kodi one by default
    screensaverModeSetting->SetDefault("screensaver.xbmc.builtin.dim");
  }

  if (sav_res)
    CDisplaySettings::GetInstance().SetCurrentResolution(RES_DESKTOP, true);

  m_pGUI = std::make_unique<CGUIComponent>();
  m_pGUI->Init();

  // Splash requires gui component!!
  CServiceBroker::GetRenderSystem()->ShowSplash("");

  // The key mappings may already have been loaded by a peripheral
  CLog::Log(LOGINFO, "load keymapping");
  if (!CServiceBroker::GetInputManager().LoadKeymaps())
    return false;

  RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  CLog::Log(LOGINFO, "GUI format {}x{}, Display {}", info.iWidth, info.iHeight, info.strMode);

  return true;
}

bool CApplication::InitWindow(RESOLUTION res, bool rendererCandidate)
{
  if (res == RES_INVALID)
    res = CDisplaySettings::GetInstance().GetCurrentResolution();

  bool bFullScreen = res != RES_WINDOW;
  if (!CServiceBroker::GetWinSystem()->CreateNewWindow(
          CSysInfo::GetAppName(), bFullScreen,
          CDisplaySettings::GetInstance().GetResolutionInfo(res)))
  {
    CLog::Log(rendererCandidate ? LOGDEBUG : LOGFATAL,
              "CApplication::Create: Unable to create window");
    return false;
  }

  if (!CServiceBroker::GetRenderSystem()->InitRenderSystem())
  {
    CLog::Log(rendererCandidate ? LOGDEBUG : LOGFATAL,
              "CApplication::Create: Unable to init rendering system");
    return false;
  }
  // set GUI res and force the clear of the screen
  CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(res, false);
  return true;
}

bool CApplication::Initialize()
{
  m_pActiveAE->Start();
  // restore AE's previous volume state

  const auto appVolume = GetComponent<CApplicationVolumeHandling>();
  const auto level = appVolume->GetVolumeRatio();
  const auto muted = appVolume->IsMuted();
  appVolume->SetHardwareVolume(level);
  CServiceBroker::GetActiveAE()->SetMute(muted);

#if defined(HAS_OPTICAL_DRIVE) && \
    !defined(TARGET_WINDOWS) // somehow this throws an "unresolved external symbol" on win32
  // turn off cdio logging
  cdio_loglevel_default = CDIO_LOG_ERROR;
#endif

  // load the language and its translated strings
  if (!LoadLanguage(false))
    return false;

  // load media manager sources (e.g. root addon type sources depend on language strings to be available)
  CServiceBroker::GetMediaManager().LoadSources();

  const std::shared_ptr<CProfileManager> profileManager =
      CServiceBroker::GetSettingsComponent()->GetProfileManager();

  profileManager->GetEventLog().Add(EventPtr(new CNotificationEvent(
      StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(177),
                          g_sysinfo.GetAppName()),
      StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(178),
                          g_sysinfo.GetAppName()),
      "special://xbmc/media/icon256x256.png", EventLevel::Basic)));

  m_ServiceManager->GetNetwork().WaitForNet();

  // initialize (and update as needed) our databases
  CDatabaseManager& databaseManager = m_ServiceManager->GetDatabaseManager();

  bool allDatabasesInitialized{false};
  CEvent event(true);
  CServiceBroker::GetJobManager()->Submit(
      [&allDatabasesInitialized, &databaseManager, &event]()
      {
        allDatabasesInitialized = databaseManager.Initialize();
        event.Set();
      });

  const std::string& connecting{
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24186)};
  const std::string& updating{
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24150)};
  int iDots = 1;
  while (!event.Wait(1000ms))
  {
    if (databaseManager.IsConnecting() || databaseManager.IsUpgrading())
    {
      CServiceBroker::GetRenderSystem()->ShowSplash(
          std::string(iDots, ' ') + (databaseManager.IsConnecting() ? connecting : updating) +
          std::string(iDots, '.'));
    }

    if (iDots == 3)
      iDots = 1;
    else
      ++iDots;
  }
  CServiceBroker::GetRenderSystem()->ShowSplash("");

  if (!allDatabasesInitialized)
  {
    // Bail out if any of the databases failed to initialize properly.
    CLog::Log(LOGFATAL, "Failed to initialize databases");

    const std::string& dbInitFailedExiting{
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24187)};

    unsigned int secondsLeftUntilExit{10};
    while (secondsLeftUntilExit)
    {
      CServiceBroker::GetRenderSystem()->ShowSplash(
          StringUtils::Format(dbInitFailedExiting, secondsLeftUntilExit));
      KODI::TIME::Sleep(1s);
      secondsLeftUntilExit--;
    }
    return false;
  }

  // Initialize GUI font manager to build/update fonts cache
  //! @todo Move GUIFontManager into service broker and drop the global reference
  event.Reset();
  GUIFontManager& guiFontManager = g_fontManager;
  CServiceBroker::GetJobManager()->Submit(
      [&guiFontManager, &event]()
      {
        guiFontManager.Initialize();
        event.Set();
      });

  std::string localizedStr{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39175)};
  iDots = 1;
  while (!event.Wait(1000ms))
  {
    if (g_fontManager.IsUpdating())
      CServiceBroker::GetRenderSystem()->ShowSplash(std::string(iDots, ' ') + localizedStr +
                                                    std::string(iDots, '.'));

    if (iDots == 3)
      iDots = 1;
    else
      ++iDots;
  }
  CServiceBroker::GetRenderSystem()->ShowSplash("");

  // GUI depends on seek handler
  GetComponent<CApplicationPlayer>()->GetSeekHandler().Configure();

  const auto skinHandling = GetComponent<CApplicationSkinHandling>();

  const bool guiCreated = CServiceBroker::GetGUI()->GetWindowManager().Initialized();
  bool uiInitializationFinished = !guiCreated;

  if (guiCreated)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

    CServiceBroker::GetGUI()->GetWindowManager().CreateWindows();

    skinHandling->m_confirmSkinChange = false;

    std::vector<AddonInfoPtr> incompatibleAddons;
    event.Reset();

    // Addon migration
    if (CServiceBroker::GetAddonMgr().GetIncompatibleEnabledAddonInfos(incompatibleAddons))
    {
      if (CAddonSystemSettings::GetInstance().GetAddonAutoUpdateMode() == AUTO_UPDATES_ON)
      {
        CServiceBroker::GetJobManager()->Submit(
            [&event, &incompatibleAddons]()
            {
              if (CServiceBroker::GetRepositoryUpdater().CheckForUpdates())
                CServiceBroker::GetRepositoryUpdater().Await();

              incompatibleAddons = CServiceBroker::GetAddonMgr().MigrateAddons();
              event.Set();
            },
            CJob::PRIORITY_DEDICATED);
        localizedStr = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24151);
        iDots = 1;
        while (!event.Wait(1000ms))
        {
          CServiceBroker::GetRenderSystem()->ShowSplash(std::string(iDots, ' ') + localizedStr +
                                                        std::string(iDots, '.'));
          if (iDots == 3)
            iDots = 1;
          else
            ++iDots;
        }
        m_incompatibleAddons = incompatibleAddons;
      }
      else
      {
        // If no update is active disable all incompatible addons during start
        m_incompatibleAddons =
            CServiceBroker::GetAddonMgr().DisableIncompatibleAddons(incompatibleAddons);
      }
    }

    // Start splashscreen and load skin
    CServiceBroker::GetRenderSystem()->ShowSplash("");
    skinHandling->m_confirmSkinChange = true;

    auto setting = settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_SKIN);
    if (!setting)
    {
      CLog::Log(LOGFATAL, "Failed to load setting for: {}", CSettings::SETTING_LOOKANDFEEL_SKIN);
      return false;
    }

    CServiceBroker::RegisterTextureCache(std::make_shared<CTextureCache>());

    std::string skinId = settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN);
    if (!skinHandling->LoadSkin(skinId))
    {
      CLog::Log(LOGERROR, "Failed to load skin '{}'", skinId);
      std::string defaultSkin =
          std::static_pointer_cast<const CSettingString>(setting)->GetDefault();
      if (!skinHandling->LoadSkin(defaultSkin))
      {
        CLog::Log(LOGFATAL, "Default skin '{}' could not be loaded! Terminating..", defaultSkin);
        return false;
      }
    }

    // initialize splash window after splash screen disappears
    // because we need a real window in the background which gets
    // rendered while we load the main window or enter the master lock key
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_SPLASH);
  }

  // Must stay above the window activation below: that can raise a modal dialog, whose nested
  // render loop reaches anything after it only once the dialog has been dismissed.
  CJSONRPC::Initialize();

  CServiceBroker::RegisterSpeechRecognition(speech::ISpeechRecognition::CreateInstance());

  if (!m_ServiceManager->InitStageThree(profileManager))
  {
    CLog::Log(LOGERROR, "Application - Init3 failed");
  }

  if (guiCreated)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

    if (settings->GetBool(CSettings::SETTING_MASTERLOCK_STARTUPLOCK) &&
        profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !profileManager->GetMasterProfile().getLockCode().empty())
    {
      g_passwordManager.CheckStartUpLock();
    }

    // check if we should use the login screen
    if (profileManager->UsingLoginScreen())
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_LOGIN_SCREEN);
    }
    else
    {
      // activate the configured start window
      auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      int firstWindow = skin ? skin->GetFirstWindow() : WINDOW_HOME;
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(firstWindow);

      if (CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_STARTUP_ANIM))
      {
        CLog::Log(LOGWARNING, "CApplication::Initialize - startup.xml taints init process");
      }

      // the startup window is considered part of the initialization as it most likely switches to the final window
      uiInitializationFinished = firstWindow != WINDOW_STARTUP_ANIM;
    }
  }

  g_sysinfo.Refresh();

  CLog::Log(LOGINFO, "removing tempfiles");
  CUtil::RemoveTempFiles();

  if (!profileManager->UsingLoginScreen())
  {
    UpdateLibraries();
    SetLoggingIn(false);
  }

  m_slowTimer.StartZero();

  // register action listeners
  const auto appListener = GetComponent<CApplicationActionListeners>();
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  appListener->RegisterActionListener(&appPlayer->GetSeekHandler());
  appListener->RegisterActionListener(&CPlayerController::GetInstance());

  CServiceBroker::GetRepositoryUpdater().Start();
  if (!profileManager->UsingLoginScreen())
    CServiceBroker::GetServiceAddons().Start();

  CLog::Log(LOGINFO, "initialize done");

  const auto appPower = GetComponent<CApplicationPowerHandling>();
  appPower->CheckOSScreenSaverInhibitionSetting();
  // reset our screensaver (starts timers etc.)
  appPower->ResetScreenSaver();

  // if the user interfaces has been fully initialized let everyone know
  if (uiInitializationFinished)
  {
    CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UI_READY);
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  }

  return true;
}

bool CApplication::OnSettingsSaving() const
{
  // don't save settings when we're busy stopping the application
  // a lot of screens try to save settings on deinit and deinit is
  // called for every screen when the application is stopping
  return !m_bStop;
}

namespace
{
// capture tap: serve pending requests from the finished frame before it is
// presented.
void ServiceCaptureTaps()
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::COMPOSITE);
  if (requests.empty())
    return;
  const auto& request = requests.front(); // at most one consumer per frame

  auto* winSystem = CServiceBroker::GetWinSystem();
  auto surface = CScreenShot::CreateSurface();
  if (!winSystem || !surface)
  {
    captureService->Fail(request);
    return;
  }

  const ScreenshotContext ctx{*winSystem};
  if (!surface->Read(ctx))
  {
    captureService->Fail(request);
    return;
  }

  CaptureResult result;
  result.pixels =
      std::make_shared<CHeapCapturePixels>(std::unique_ptr<uint8_t[]>(surface->TakeBuffer()));
  result.width = static_cast<unsigned int>(surface->GetWidth());
  result.height = static_cast<unsigned int>(surface->GetHeight());
  result.stride = surface->GetStride();
  result.format = surface->GetFormat();
  result.color = GetOutputColorMetadata(*winSystem);
  result.content = CaptureContent::COMPOSITE; // this tap is the composite half

  captureService->Complete(request, result);
}

} // namespace

void CApplication::Render()
{
  static_cast<void>(DispatchCompatibilityRender());
}

namespace
{
// Idle-wait bounds shared by the owner loop and ProcessRenderLoop() passes.
constexpr uint64_t IDLE_OUTPUT_PROGRESS_BOUND_NS = 2'000'000;
constexpr float IDLE_FEEDBACK_BOUND_MS = 1.0f;
constexpr float IDLE_OUTPUT_POLL_MS = 0.25f;
} // namespace

template <typename Wait>
auto CApplication::AdmitScriptThreadsDuring(Wait&& wait)
{
  if (auto* winSystem = CServiceBroker::GetWinSystem())
    return KODI::APPLICATION::WaitWithExternalCalls(
        m_frameMoveGuard, winSystem->GetGfxContext(), std::forward<Wait>(wait));
  CSingleExit exitFrameMove(m_frameMoveGuard);
  return wait();
}

// Wait on the owner port. Only already dispatched native media hints may use a newer
// reason-specific boundary; everything else keeps the original pass generation.
auto CApplication::WaitOnOwnerPort(const OwnerWaitScope& scope, const OwnerPortWait& wait)
{
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  const auto admittingScriptThreads = [this](auto&& admitted)
  { return AdmitScriptThreadsDuring(std::forward<decltype(admitted)>(admitted)); };
  const uint64_t generation = wait.generation;
  const auto deadline = wait.deadline;
  const bool deferQueueTail = wait.deferQueueTail;
  const auto& reconciled = wait.reconciled;
  const uint64_t deferredFrameCallbackIdentity = wait.deferredFrameCallbackIdentity;
  return admittingScriptThreads([&]
  {
    auto& work = appWakePort->WorkAvailable();
    if (reconciled)
      return work.WaitForNativeMediaUntil(generation, deadline, deferQueueTail, *reconciled,
                                          deferredFrameCallbackIdentity);
    return deferQueueTail
               ? work.WaitForPresentationReleaseUntil(generation, deadline)
               : work.WaitForReasonsUntil(generation, ~CApplicationWakeSignal::ReasonMask{0},
                                          deadline);
  });
}

// Whether current GUI work can relax an owner wait bound. Memoised for the pass in
// scope.guiActiveObservation; owner servicing resets it.
bool CApplication::IsOwnerGuiActive(OwnerWaitScope& scope)
{
  auto& guiActiveObservation = scope.guiActiveObservation;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  const bool scopedRenderLoop = scope.scopedRenderLoop;
  const auto& ownerMaintenanceDeadline = scope.ownerMaintenanceDeadline;
  const auto& ownerObservation = *scope.ownerObservation;
  if (guiActiveObservation)
    return *guiActiveObservation;
  const auto& guiWindowManager = CServiceBroker::GetGUI()->GetWindowManager();
  const bool currentGuiWork = appWakePort && !scopedRenderLoop &&
      !appWakePort->WorkAvailable().IsClosed() &&
      appWakePort->WorkAvailable().SnapshotGuiWork() == m_guiWorkAtPassStart &&
      guiWindowManager.GetActiveWindow() == m_lastProcessedActiveWindow &&
      !guiWindowManager.HasUnrenderedGuiChanges() &&
      !guiWindowManager.HasPendingInvalidation() &&
      !guiWindowManager.HasPendingGuiPublication();
  const bool deferredGuiCurrent = ownerMaintenanceDeadline &&
      ownerMaintenanceDeadline == m_fullscreenGuiProcessDeadline &&
      m_fullscreenGuiWorkGeneration == m_guiWorkAtPassStart;
  guiActiveObservation = !KODI::APPLICATION::HasCurrentQuietGuiWaitObservation(
      ownerObservation, ownerMaintenanceDeadline, std::chrono::steady_clock::now(),
      currentGuiWork && (!ownerMaintenanceDeadline || deferredGuiCurrent));
  return *guiActiveObservation;
}

// One owner wait: records the wait boundary, waits on the owner port (continuing once
// through an exact frame-callback wake when the presentation owner allows it) and counts
// the idle wait.
auto CApplication::WaitForOwnerWork(OwnerWaitScope& scope, const OwnerWorkWait& wait)
{
  const auto& pass = *scope.pass;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  RenderPassIdleCounters* const counters = scope.counters;
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  const auto waitOnOwnerPort = [&](uint64_t generation,
                                   std::chrono::steady_clock::time_point deadline,
                                   bool deferQueueTail,
                                   std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                       reconciled = std::nullopt,
                                   uint64_t deferredFrameCallbackIdentity = 0)
  {
    return WaitOnOwnerPort(scope, {generation, deadline, deferQueueTail, std::move(reconciled),
                                   deferredFrameCallbackIdentity});
  };
  const auto currentGuiActive = [&]() { return IsOwnerGuiActive(scope); };
  const uint64_t observedGeneration = wait.observedGeneration;
  const auto deadline = wait.deadline;
  const float boundMs = wait.boundMs;
  const bool deferQueueTail = wait.deferQueueTail;
  const bool exactExecution = wait.exactExecution;
  const auto& reconciled = wait.reconciled;
  const auto& presentationDeferrals = wait.presentationDeferrals;
  bool* const callbackDeferred = wait.callbackDeferred;
  const uint64_t carriedCallbackIdentity = wait.carriedCallbackIdentity;
  const uint64_t waitStartNs =
      KODI::UTILS::FlightRecorderIsEnabled() ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  const uint64_t waitDeferrals = static_cast<uint64_t>(deferQueueTail) |
      (static_cast<uint64_t>(reconciled && reconciled->deferPlayerCacheLevel) << 1) |
      (static_cast<uint64_t>(reconciled && reconciled->feedback != 0) << 2) |
      (static_cast<uint64_t>(reconciled && reconciled->admission != 0) << 3);
  if (waitStartNs != 0)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SPAN_BEGIN, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAIT_BOUNDARY),
        {appIteration, observedGeneration, static_cast<uint64_t>(boundMs * 1'000'000.0f),
         waitStartNs, static_cast<uint64_t>(pass.frameCallbackPending),
         static_cast<uint64_t>(m_bStop), 1,
         appWakePort->WorkAvailable().DiagnosticInstanceIdentity(),
         pass.pendingFrameCallbackIdentity});
  if (waitStartNs && KODI::UTILS::CAUSAL::ApplicationLatencyEnabled())
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::WAIT_DEADLINE,
        KODI::UTILS::FlightEvent::ADMIT, 0,
        {appIteration, appWakePort->WorkAvailable().DiagnosticInstanceIdentity(),
         observedGeneration, waitStartNs, KODI::UTILS::CAUSAL::Ns(deadline),
         waitDeferrals, exactExecution, reconciled.has_value(),
         reconciled ? reconciled->retirement : 0,
         reconciled ? reconciled->replenishment : 0,
         carriedCallbackIdentity ? carriedCallbackIdentity : presentationDeferrals.frameCallbackIdentity,
         // Admission continuation is exclusive of callback/feedback continuation.
         reconciled && reconciled->admission ? reconciled->admission :
         reconciled && reconciled->feedback ? reconciled->feedback
                                           : presentationDeferrals.feedbackIdentity});
  // Admission records a prospective continuation only. The callback must first
  // interrupt the wait, then completion is sampled on the application owner
  // with the graphics and FrameMove guards reacquired. Never call Vulkan from
  // the Wayland notification thread or under the wake-signal mutex.
  // Low-rate, value-only observation. Do not acquire presentation authority or
  // extend the wait; this is also useful with the binary recorder disabled.
  static thread_local std::chrono::steady_clock::time_point lastOwnershipWait;
  const auto diagnosticNow = std::chrono::steady_clock::now();
  bool sampleOwnershipWait = false;
  if (diagnosticNow - lastOwnershipWait >= 1s)
  {
    lastOwnershipWait = diagnosticNow;
    sampleOwnershipWait = CServiceBroker::GetLogging().IsLogLevelLogged(LOGDEBUG);
  }
  if (sampleOwnershipWait)
  {
    CLog::Log(LOGDEBUG,
              "OWNERSHIP owner_wait iteration={} generation={} bound_ms={} callback={} "
              "output={} admission={} release={} video_admission={} selection={} feedback={} "
              "settled_gui={} retained_gui={} blocked={} reobserve={} exact={} deferrals={}",
              appIteration, observedGeneration, boundMs, pass.pendingFrameCallbackIdentity,
              pass.idleAwaitingOutput, pass.idleAwaitingAdmission, pass.idleAwaitingRelease,
              pass.idleAwaitingVideoAdmission, pass.idleAwaitingVideoSelection,
              pass.idleAwaitingFeedback, pass.settledGui, pass.retainedGuiWait,
              pass.ownerExecutionBlocked, pass.ownerReobserve, exactExecution, waitDeferrals);
  }
  auto wakeResult = waitOnOwnerPort(observedGeneration, deadline, deferQueueTail, reconciled,
                                    carriedCallbackIdentity);
  uint64_t callbackContinuation = carriedCallbackIdentity ? 3 : 1;
  if (callbackDeferred)
    *callbackDeferred = false;
  if (!carriedCallbackIdentity && reconciled && presentationDeferrals.frameCallbackIdentity &&
      wakeResult.notified &&
      !wakeResult.closedAtReturn && !m_bStop && std::chrono::steady_clock::now() < deadline &&
      appWakePort->WorkAvailable().CanContinueNativeMediaWaitAfterCallback(
          observedGeneration, deferQueueTail, *reconciled,
          presentationDeferrals.frameCallbackIdentity))
  {
    callbackContinuation = 2; // probe rejected, or original bound reached
    if (currentWinSystem->CanContinueOwnerPresentationWaitAfterCallback(presentationDeferrals) &&
        !m_bStop && std::chrono::steady_clock::now() < deadline)
    {
      callbackContinuation = 3; // exact callback wake may share the existing feedback wait
      if (callbackDeferred)
        *callbackDeferred = true;
      // Reuse the original pass generation and absolute deadline. Any newer
      // independent work, including feedback racing the probe, still returns
      // immediately. No callback or feedback generation is acknowledged here.
      wakeResult = waitOnOwnerPort(observedGeneration, deadline, deferQueueTail, reconciled,
                                   presentationDeferrals.frameCallbackIdentity);
    }
  }
  const bool workNotified = wakeResult.notified;
  if (sampleOwnershipWait)
    CLog::Log(LOGDEBUG, "OWNERSHIP owner_wake iteration={} notified={} closed={} continuation={}",
              appIteration, workNotified, wakeResult.closedAtReturn, callbackContinuation);
  if (counters && pass.idlePresentPass)
  {
    if (pass.idleAwaitingOutput)
    {
      if (exactExecution)
        ++counters->idleOutputWaits;
      else
        ++counters->idleOutputPollFallbacks;
    }
    else if (pass.idleAwaitingRelease)
      ++counters->idleReleaseWaits;
    else if (pass.idleAwaitingVideoAdmission)
    {
      ++counters->idleVideoAdmissionWaits;
      if (workNotified)
        ++counters->idleVideoAdmissionWaitsNotified;
    }
    else if (pass.idleAwaitingVideoSelection)
    {
      ++counters->idleVideoSelectionWaits;
      if (workNotified)
        ++counters->idleVideoSelectionWaitsNotified;
    }
    else if (!pass.settledGui)
    {
      ++counters->idleFeedbackWaits;
      if (workNotified)
        ++counters->idleFeedbackWaitsNotified;
      if (!currentGuiActive())
        ++counters->idleFeedbackWaitsGuiIdle;
    }
  }
  if (waitStartNs != 0)
  {
    const uint64_t waitEndNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
    const auto returnedGeneration = wakeResult.generationAtReturn;
    if (KODI::UTILS::CAUSAL::ApplicationLatencyEnabled())
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::WAIT_DEADLINE,
          KODI::UTILS::FlightEvent::COMPLETE, 0,
          {appIteration, appWakePort->WorkAvailable().DiagnosticInstanceIdentity(),
           observedGeneration, waitStartNs, KODI::UTILS::CAUSAL::Ns(deadline),
           waitDeferrals, exactExecution, returnedGeneration, waitEndNs,
           workNotified, wakeResult.closedAtReturn, callbackContinuation});
    const uint64_t waitFlags = static_cast<uint64_t>(pass.idleAwaitingVideoAdmission) |
                               (static_cast<uint64_t>(pass.idleAwaitingOutput) << 1) |
                               (static_cast<uint64_t>(pass.idleAwaitingRelease) << 2) |
                               (static_cast<uint64_t>(pass.frameCallbackPending) << 3) |
                               (static_cast<uint64_t>(pass.idlePresentPass) << 4) |
                               (static_cast<uint64_t>(pass.idleAwaitingVideoSelection) << 5) |
                               (static_cast<uint64_t>(deferQueueTail) << 6) |
                               (static_cast<uint64_t>(observedGeneration != wakeGeneration) << 7) |
                               ((waitDeferrals >> 1) << 8);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION,
        KODI::UTILS::FlightEvent::STATE, static_cast<uint16_t>(workNotified),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_WAKE_ATTRIBUTION),
        {appIteration, observedGeneration, returnedGeneration,
         static_cast<uint64_t>(workNotified),
         static_cast<uint64_t>(wakeResult.closedAtReturn), waitEndNs - waitStartNs,
         static_cast<uint64_t>(boundMs * 1'000'000.0f), waitFlags,
         pass.pendingFrameCallbackIdentity,
         appWakePort->WorkAvailable().DiagnosticInstanceIdentity(),
         static_cast<uint64_t>(pass.postPresentationCallback), 0});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SPAN_END,
        static_cast<uint16_t>(workNotified),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAIT_BOUNDARY),
        {appIteration, observedGeneration, returnedGeneration, waitStartNs, waitEndNs,
         static_cast<uint64_t>(workNotified), static_cast<uint64_t>(m_bStop),
         static_cast<uint64_t>(boundMs * 1'000'000.0f),
         appWakePort->WorkAvailable().DiagnosticInstanceIdentity(),
         static_cast<uint64_t>(wakeResult.closedAtReturn), pass.pendingFrameCallbackIdentity});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION,
        workNotified ? KODI::UTILS::FlightEvent::TRANSFER : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(workNotified),
        static_cast<uint16_t>(
            KODI::UTILS::FlightGuiPathReason::APPLICATION_WAIT_FOR_RENDER_PERMIT),
        {appIteration, observedGeneration, returnedGeneration,
         static_cast<uint64_t>(boundMs * 1'000'000.0f), waitEndNs - waitStartNs,
         static_cast<uint64_t>(workNotified), static_cast<uint64_t>(m_bStop), 0, 0, 0, 0, 0});
  }
  return wakeResult;
}

// Whether a quiet GUI may share the native media wait until its armed maintenance deadline.
bool CApplication::HasQuietNativeMediaGui(OwnerWaitScope& scope)
{
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  const auto& ownerObservation = *scope.ownerObservation;
  const auto currentGuiActive = [&]() { return IsOwnerGuiActive(scope); };
  // Unknown information providers still require their already armed GUI
  // maintenance deadline. They do not, by themselves, require an independent
  // full media dispatch before that deadline. boundNativeWait() retains the
  // absolute GUI boundary, including on feedback continuation.
  return KODI::APPLICATION::CanShareNativeMediaWaitWithGuiObservation(
             ownerObservation, m_fullscreenGuiProcessDeadline,
             std::chrono::steady_clock::now(), !currentGuiActive()) &&
         m_fullscreenGuiWorkGeneration == m_guiWorkAtPassStart &&
         appWakePort->WorkAvailable().SnapshotGuiWork() == m_fullscreenGuiWorkGeneration &&
         GetComponent<CApplicationPlayer>()->UsesNativeOwnerMediaExecution();
}

// A callback, feedback or selection wait whose GUI is quiet.
bool CApplication::IsQuietNativeMediaWait(OwnerWaitScope& scope)
{
  auto& pass = *scope.pass;
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  return (pass.frameCallbackPending || pass.idleAwaitingFeedback ||
          pass.idleAwaitingVideoSelection) && hasQuietNativeMediaGui();
}

// Bound a native owner wait by the presentation, maintenance, display-adaptation and GUI
// deadlines, and by display cadence when GUI cadence is unqualified.
std::chrono::steady_clock::time_point CApplication::BoundNativeOwnerWait(
    const OwnerWaitScope& scope, const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point bounded, std::chrono::steady_clock::time_point boundNow)
{
  auto* const currentWinSystem = scope.currentWinSystem;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  const auto& maintenanceDeadline = scope.maintenanceDeadline;
  const auto& ownerObservation = *scope.ownerObservation;
  bounded = KODI::APPLICATION::BoundNativeOwnerPresentationWait(bounded, current, boundNow);
  bounded = KODI::APPLICATION::BoundOwnerWaitDeadline(
      bounded, std::nullopt, std::nullopt, maintenanceDeadline, m_fullscreenGuiProcessDeadline);
  if (displayAdaptationPollDeadline)
    bounded = std::min(bounded, *displayAdaptationPollDeadline);
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw)
    bounded = std::min(bounded, boundNow + m_guiRefreshTimer.GetTimeLeft());
  if (ownerObservation && !ownerObservation->skippedOrNestedTraversal)
  {
    for (const auto& guiDeadline : {ownerObservation->earliestDeadline,
                                   ownerObservation->animationDeadline})
      if (guiDeadline)
        bounded = std::min(bounded, *guiDeadline);
  }
  // Only genuinely unqualified GUI cadence still needs a display cadence
  // bound. This is control servicing, not video producer polling.
  if (!ownerObservation || ownerObservation->skippedOrNestedTraversal ||
      (ownerObservation->requiresCadence && !ownerObservation->HasOnlyScheduledCadence()))
  {
    const float fps = currentWinSystem->GetGfxContext().GetFPS();
    if (fps > 0.0f)
      bounded = std::min(bounded, boundNow + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                     std::chrono::duration<float>{1.0f / fps}));
  }
  return bounded;
}

// Causal record of the deadlines that bounded a native owner wait.
void CApplication::TraceNativeOwnerWait(const OwnerWaitScope& scope,
                                       const OwnerPresentationDeadlines& current,
                                       const OwnerWaitTrace& trace)
{
  const auto bound = trace.bound;
  const auto base = trace.base;
  const auto cause = trace.cause;
  const bool execution = trace.execution;
  const uint64_t callbackIdentity = trace.callbackIdentity;
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  const auto& maintenanceDeadline = scope.maintenanceDeadline;
  const auto& ownerObservation = *scope.ownerObservation;
  if (!KODI::UTILS::CAUSAL::Enabled())
    return;
  const auto ns = [](const auto& time) {
    return time ? KODI::UTILS::CAUSAL::Ns(*time) : uint64_t{};
  };
  KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::DEADLINES, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(static_cast<uint16_t>(cause) |
                            (bound == base ? 0x8000u : 0u)),
      {appIteration, wakeGeneration, KODI::UTILS::CAUSAL::Ns(bound),
          ns(current.videoSelection), ns(current.presentationRelease), ns(maintenanceDeadline),
          ns(m_fullscreenGuiProcessDeadline), ns(displayAdaptationPollDeadline),
          ownerObservation ? ns(ownerObservation->earliestDeadline) : 0,
          ownerObservation ? ns(ownerObservation->animationDeadline) : 0,
          execution, callbackIdentity});
}

// A sole admission wake during an exact release wait: service its consumers now and resume
// only the unchanged exact wait. One bounded continuation.
bool CApplication::ContinueOwnerReleaseAdmission(OwnerWaitScope& scope, NativeOwnerWait& native)
{
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  auto& pass = *scope.pass;
  auto& guiActiveObservation = scope.guiActiveObservation;
  auto& current = *native.current;
  const bool exactExecution = native.exactExecution;
  const auto waitCause = native.waitCause;
  const auto& deadline = native.deadline;
  auto* const eventServer = native.eventServer;
  const auto until = native.until;
  const bool exactReleaseWait = native.exactReleaseWait;
  const auto& reconciled = *native.reconciled;
  const char* const releaseWaitBlocker = native.releaseWaitBlocker;
  const uint64_t releaseWaitIdentity = native.releaseWaitIdentity;
  const bool callbackDeferred = native.callbackDeferred;
  const auto& result = *native.result;
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(scope, {observedGeneration, deadline, boundMs, deferQueueTail,
                                    exactExecution, std::move(reconciled), presentationDeferrals,
                                    callbackDeferred, carriedCallbackIdentity});
  };
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  const auto traceNativeWait = [&](auto bound, auto base,
                                   KODI::APPLICATION::NativeOwnerWaitCause cause,
                                   bool execution, uint64_t callbackIdentity)
  { TraceNativeOwnerWait(scope, current, {bound, base, cause, execution, callbackIdentity}); };
  using KODI::APPLICATION::OwnerNativeWork;
  if (!reconciled || callbackDeferred || !result.notified || result.closedAtReturn || m_bStop)
    return false;
  auto& work = appWakePort->WorkAvailable();
  if (!releaseWaitIdentity || std::chrono::steady_clock::now() >= until)
  {
    if (exactReleaseWait && KODI::UTILS::CAUSAL::Enabled())
    {
      const auto admission = work.ObserveExactReason(ApplicationWakeReason::VIDEO_ADMISSION).generation;
      if (admission > wakeGeneration && admission <= result.generationAtReturn)
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "VULKAN-FRAME-DISPATCH OWNER_RELEASE_ADMISSION_ELIGIBILITY iteration={} generation={} blocker={}",
            appIteration, admission, releaseWaitIdentity ? "deadline_due" : releaseWaitBlocker);
    }
    return false;
  }
  const auto admission = work.ObserveNativeMediaVideoAdmissionContinuation(
      wakeGeneration, result.generationAtReturn, *reconciled);
  if (!admission || *admission <= m_lastOwnerVideoAdmissionNotification)
  {
    if (KODI::UTILS::CAUSAL::Enabled())
    {
      const auto generation = work.ObserveExactReason(ApplicationWakeReason::VIDEO_ADMISSION).generation;
      if (generation > wakeGeneration && generation <= result.generationAtReturn)
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "VULKAN-FRAME-DISPATCH OWNER_RELEASE_ADMISSION_ELIGIBILITY iteration={} generation={} blocker={}",
            appIteration, generation, admission ? "configuration_already_serviced" : "wake_authority");
    }
    return false;
  }
  const auto continuationStart = std::chrono::steady_clock::now();
  const auto continuationCpu = KODI::UTILS::CAUSAL::Enabled() ? KODI::UTILS::CAUSAL::CpuNs() : 0;
  const auto trace = [&](const char* reason) {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "VULKAN-FRAME-DISPATCH OWNER_RELEASE_ADMISSION_CONTINUATION iteration={} generation={} witness={} result={} elapsedNs={} cpuNs={}",
        appIteration, *admission, releaseWaitIdentity, reason,
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - continuationStart).count(),
        continuationCpu ? KODI::UTILS::CAUSAL::CpuNs() - continuationCpu : 0);
  };
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto quietScope = [&]() {
    guiActiveObservation.reset();
    return !m_bStop && !work.IsClosed() &&
           GetComponent<CApplicationPowerHandling>()->GetRenderGUI() &&
           !appPlayer->GetSubtitleVisible() && CanMaintainFullscreenGuiProcessing(*appPlayer) &&
           hasQuietNativeMediaGui() &&
           !CServiceBroker::GetDataCacheCore().HasPendingAVInfoChanges() &&
           !CScriptInvocationManager::GetInstance().HasPendingOwnerWork() &&
           !(eventServer && eventServer->Running() && eventServer->HasPendingInput());
  };
  const auto sameRelease = [&]() {
    const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
    const auto identity = currentWinSystem->ObserveOwnerPendingReleaseWaitIdentity();
    return KODI::APPLICATION::CanContinueOwnerReleaseAdmissionWait(
        pass, latest, std::chrono::steady_clock::now(), until, releaseWaitIdentity,
        identity, quietScope(), work.Snapshot() != result.generationAtReturn);
  };
  if (!quietScope() || work.ObserveNativeMediaVideoAdmissionContinuation(
                           wakeGeneration, result.generationAtReturn, *reconciled) != admission)
  {
    trace("competing_work_or_gui");
    return false;
  }
  // The decoder may have published routine PQ preparation or content while
  // the owner slept. Reuse the normal publication reconciler before testing
  // the original release certificate; changed requests remain fail-closed.
  currentWinSystem->ReconcileOwnerPresentationPublications();
  const char* serviceResult = "unqualified";
  const auto resumed = KODI::APPLICATION::ServiceOwnerReleaseVideoAdmission(
      work, wakeGeneration, result.generationAtReturn, *reconciled,
      m_lastOwnerVideoAdmissionNotification, m_lastOwnerRendererRetirementNotification,
      m_lastOwnerVideoPreparationNotification, sameRelease,
      [&] { static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::RENDERER_RETIREMENT)); },
      [&] { appPlayer->ProgressOwnerVideoConfiguration(); },
      [&] {
        bool published = false;
        static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::VIDEO_PREPARATION, &published));
        return published;
      }, serviceResult);
  if (!resumed)
  {
    trace(serviceResult);
    return false;
  }
  // Retain the already armed GPU-release obligation and original deadline.
  // No fresh global snapshot, no additional selection or observer arming.
  const auto resumedAt = std::chrono::steady_clock::now();
  if (resumedAt >= until)
  {
    trace("deadline_due");
    return false;
  }
  trace("qualified");
  traceNativeWait(until, *deadline, waitCause, exactExecution, 0);
  static_cast<void>(waitForWork(
      wakeGeneration, until,
      std::chrono::duration<float, std::milli>(until - resumedAt).count(),
      false, exactExecution, *resumed));
  return true;
}

// Settle qualified feedback immediately and rearm only from a fresh exact selection witness.
void CApplication::ContinueOwnerFeedback(OwnerWaitScope& scope, NativeOwnerWait& native,
                                        const OwnerFeedbackContinuation& request)
{
  const auto& feedbackResult = *request.feedbackResult;
  const auto feedbackUntil = request.feedbackUntil;
  const bool feedbackDeferQueueTail = request.feedbackDeferQueueTail;
  const bool feedbackDeferPlayerCacheLevel = request.feedbackDeferPlayerCacheLevel;
  const bool feedbackCallbackDeferred = request.feedbackCallbackDeferred;
  const auto& feedbackHints = *request.feedbackHints;
  const auto& feedbackDeferrals = *request.feedbackDeferrals;
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  auto& pass = *scope.pass;
  auto& guiActiveObservation = scope.guiActiveObservation;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  auto& current = *native.current;
  auto* const eventServer = native.eventServer;
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(scope, {observedGeneration, deadline, boundMs, deferQueueTail,
                                    exactExecution, std::move(reconciled), presentationDeferrals,
                                    callbackDeferred, carriedCallbackIdentity});
  };
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  const auto isQuietNativeMediaWait = [&] { return IsQuietNativeMediaWait(scope); };
  const auto boundNativeWait = [&](auto bounded, auto boundNow)
  { return BoundNativeOwnerWait(scope, current, bounded, boundNow); };
  const auto traceNativeWait = [&](auto bound, auto base,
                                   KODI::APPLICATION::NativeOwnerWaitCause cause,
                                   bool execution, uint64_t callbackIdentity)
  { TraceNativeOwnerWait(scope, current, {bound, base, cause, execution, callbackIdentity}); };
  using KODI::APPLICATION::OwnerNativeWork;
  const bool independent = feedbackDeferrals.independentFeedbackTicket.has_value() &&
                           !feedbackDeferrals.frameCallbackIdentity && !feedbackDeferQueueTail &&
                           !feedbackDeferPlayerCacheLevel && !feedbackCallbackDeferred &&
                           pass.idleAwaitingFeedback && !pass.frameCallbackPending;
  if ((!feedbackCallbackDeferred && !independent) || !feedbackHints || !feedbackResult.notified ||
      feedbackResult.closedAtReturn || m_bStop || std::chrono::steady_clock::now() >= feedbackUntil ||
      !feedbackDeferrals.feedbackIdentity)
    return;
  auto& work = appWakePort->WorkAvailable();
  const auto feedback = work.ObserveNativeMediaFeedbackContinuation(
      wakeGeneration, feedbackResult.generationAtReturn, feedbackDeferQueueTail, *feedbackHints,
      feedbackDeferrals.frameCallbackIdentity, feedbackDeferrals.feedbackIdentity);
  if (!feedback || *feedback <= m_lastOwnerFeedbackNotification)
    return;
  const bool traceCausal = KODI::UTILS::CAUSAL::Enabled();
  const auto continuationStart = std::chrono::steady_clock::now();
  const auto continuationCpu = traceCausal ? KODI::UTILS::CAUSAL::CpuNs() : 0;
  const auto trace = [&](const char* reason) {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "VULKAN-FRAME-DISPATCH OWNER_FEEDBACK_CONTINUATION iteration={} feedback={} result={} elapsedNs={} cpuNs={} independent={} carriedExecution={} carriedCallback={}",
        appIteration, feedbackDeferrals.feedbackIdentity, reason,
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - continuationStart).count(),
        continuationCpu ? KODI::UTILS::CAUSAL::CpuNs() - continuationCpu : 0, independent,
        feedbackHints->execution, feedbackHints->servicedCallbackIdentity);
  };
  guiActiveObservation.reset();
  if (!isQuietNativeMediaWait() || (eventServer && eventServer->Running() &&
                                     eventServer->HasPendingInput()) ||
      !currentWinSystem->CanSettleOwnerPresentationWaitFeedback(feedbackDeferrals))
  {
    trace("qualification");
    return;
  }
  if (independent && work.ObserveNativeMediaFeedbackContinuation(
                         wakeGeneration, feedbackResult.generationAtReturn, false, *feedbackHints,
                         0, feedbackDeferrals.feedbackIdentity) != feedback)
  {
    trace("feedback_competing_work");
    return;
  }
  // Existing owner consumer and its actual reason cursor, never a
  // notification-thread settlement or invented acknowledgement.
  if (!DispatchOwnerNativeWork(OwnerNativeWork::PRESENTATION_FEEDBACK) ||
      m_lastOwnerFeedbackNotification != *feedback || m_bStop || work.IsClosed())
  {
    trace("feedback_dispatch");
    return;
  }
  static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::WSI_FENCE_READINESS));
  static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::RENDERER_RETIREMENT));
  if (!currentWinSystem->ReconcileOwnerPresentationWaitAfterFeedback(feedbackDeferrals))
  {
    trace("callback_reconciliation");
    return;
  }
  // Feedback/callback settlement may itself publish new work. Only the
  // exact carried reasons and actually serviced retirement may be excluded
  // before allowing the ordinary scheduler to evaluate a fresh frontier.
  guiActiveObservation.reset();
  auto selectionHints = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(
      m_lastOwnerRendererRetirementNotification, m_lastOwnerVideoReplenishmentNotification,
      m_lastOwnerVideoPreparationNotification, false, 0, feedbackHints->execution);
  selectionHints.servicedCallbackIdentity = feedbackHints->servicedCallbackIdentity;
  if (m_bStop || work.IsClosed() || !isQuietNativeMediaWait() ||
      (eventServer && eventServer->Running() && eventServer->HasPendingInput()) ||
      work.ObserveNativeMediaFeedbackContinuation(
          wakeGeneration, feedbackResult.generationAtReturn, feedbackDeferQueueTail, selectionHints,
          feedbackDeferrals.frameCallbackIdentity,
          feedbackDeferrals.feedbackIdentity) != feedback)
  {
    trace("selection_competing_work");
    return;
  }
  bool freshSelectionEvaluated = false;
  auto refreshed = currentWinSystem->ObserveOwnerVideoWait(&freshSelectionEvaluated);
  if (freshSelectionEvaluated)
  {
    // Drain the ordinary evaluation's real obligations. Only independent
    // PQ feedback may recover a newly expired timing certificate once;
    // the backend must revalidate the exact old witness and live target.
    const auto completed = KODI::APPLICATION::CompleteFeedbackSelectionEvaluation(
        [&] {
          static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::VIDEO_PREPARATION));
          static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::RENDERER_RETIREMENT));
          return !m_bStop && !work.IsClosed();
        },
        [&] {
          if (!independent || m_bStop || work.IsClosed() || !isQuietNativeMediaWait() ||
              (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
            return false;
          auto recoveryHints = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(
              m_lastOwnerRendererRetirementNotification, m_lastOwnerVideoReplenishmentNotification,
              m_lastOwnerVideoPreparationNotification, false, 0, feedbackHints->execution);
          recoveryHints.servicedCallbackIdentity = feedbackHints->servicedCallbackIdentity;
          return work.ObserveNativeMediaFeedbackContinuation(
                     wakeGeneration, feedbackResult.generationAtReturn, false, recoveryHints,
                     feedbackDeferrals.frameCallbackIdentity, feedbackDeferrals.feedbackIdentity) ==
                 feedback;
        },
        [&](bool* recovered, bool staleOnly) {
          return currentWinSystem->ObserveOwnerVideoWait(recovered, staleOnly);
        });
    if (!completed)
    {
      trace("selection_stopped");
      return;
    }
    refreshed = *completed;
  }
  const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
  const auto resumedAt = std::chrono::steady_clock::now();
  const auto projected = KODI::APPLICATION::DescribeFeedbackFallbackSelectionWait(
      refreshed, latest, resumedAt);
  guiActiveObservation.reset();
  if (!projected || m_bStop || work.IsClosed() || !isQuietNativeMediaWait() ||
      (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
  {
    trace("selection_or_gui");
    return;
  }
  current = latest;
  const auto resumedUntil = boundNativeWait(*latest.videoSelection, resumedAt);
  if (resumedUntil <= resumedAt ||
      !KODI::APPLICATION::CanDeferQueueTailAtSelectionWait(
          *projected, latest, resumedAt, resumedUntil, false, true) ||
      (!independent &&
       !currentWinSystem->CanDeferVideoQueueReplenishmentForSelection(latest.videoSelection)))
  {
    trace("selection_wait");
    return;
  }
  // Independent PQ feedback does not confer SDR queue-tail deferral authority.
  const bool resumeDeferQueueTail = !independent;
  // Maintain the ordinary accepted GPU observer contract even though this
  // owner opportunity did not enter the full application pass.
  currentWinSystem->ArmOwnerExecutionCompletion(!independent, std::nullopt);
  auto resumed = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(
      m_lastOwnerRendererRetirementNotification, m_lastOwnerVideoReplenishmentNotification,
      m_lastOwnerVideoPreparationNotification, false, 0, feedbackHints->execution);
  resumed.feedback = *feedback;
  resumed.servicedCallbackIdentity = feedbackHints->servicedCallbackIdentity;
  // Revalidate the original boundary with only the actually serviced
  // feedback and callback excluded. Later generations remain actionable.
  if (work.ObserveNativeMediaFeedbackContinuation(
          wakeGeneration, feedbackResult.generationAtReturn, resumeDeferQueueTail, resumed,
          feedbackDeferrals.frameCallbackIdentity,
          feedbackDeferrals.feedbackIdentity) != feedback ||
      std::chrono::steady_clock::now() >= resumedUntil)
  {
    trace("competing_work");
    return;
  }
  pass = *projected;
  trace("qualified");
  traceNativeWait(resumedUntil, *latest.videoSelection,
                  KODI::APPLICATION::NativeOwnerWaitCause::EXACT_DEADLINE, false, 0);
  const auto selectionIdentity = independent && !displayAdaptationPollDeadline
      ? currentWinSystem->ObserveOwnerPqSelectionWaitIdentity() : std::nullopt;
  const auto carriedCallback = resumed.servicedCallbackIdentity
      ? resumed.servicedCallbackIdentity : feedbackDeferrals.frameCallbackIdentity;
  const auto selectionResult = waitForWork(
      wakeGeneration, resumedUntil,
      std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count(),
      resumeDeferQueueTail, false, resumed, {}, nullptr, carriedCallback);
  // A new admission is real work, not an old callback or GPU wake. Reuse
  // the existing exact-admission consumer sequence once, then resume only
  // the same committed selection witness and absolute deadline.
  if (!selectionIdentity || !selectionResult.notified || selectionResult.closedAtReturn ||
      m_bStop || std::chrono::steady_clock::now() >= resumedUntil)
    return;
  const auto admission = work.ObserveNativeMediaVideoAdmissionContinuation(
      wakeGeneration, selectionResult.generationAtReturn, resumed);
  if (!admission || *admission <= m_lastOwnerVideoAdmissionNotification)
    return;
  const auto admissionTrace = [&](const char* reason) {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "VULKAN-FRAME-DISPATCH OWNER_SELECTION_ADMISSION_CONTINUATION iteration={} generation={} witness={} result={} carriedCallback={} carriedExecution={} carriedFeedback={}",
        appIteration, *admission, selectionIdentity->observationGeneration, reason,
        resumed.servicedCallbackIdentity, resumed.execution, resumed.feedback);
  };
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto quietSelection = [&]() {
    guiActiveObservation.reset();
    return !m_bStop && !work.IsClosed() &&
           GetComponent<CApplicationPowerHandling>()->GetRenderGUI() &&
           !appPlayer->GetSubtitleVisible() && CanMaintainFullscreenGuiProcessing(*appPlayer) &&
           hasQuietNativeMediaGui() &&
           !CServiceBroker::GetDataCacheCore().HasPendingAVInfoChanges() &&
           !CScriptInvocationManager::GetInstance().HasPendingOwnerWork() &&
           !(eventServer && eventServer->Running() && eventServer->HasPendingInput());
  };
  const auto sameSelection = [&]() {
    return KODI::APPLICATION::CanContinueOwnerSelectionAdmissionWait(
        pass, selectionIdentity, currentWinSystem->ObserveOwnerPqSelectionWaitIdentity(),
        std::chrono::steady_clock::now(), resumedUntil, quietSelection(),
        work.Snapshot() != selectionResult.generationAtReturn);
  };
  const char* serviceResult = "unqualified";
  // The existing release-admission helper is parameterized by the exact
  // witness revalidator; it does not itself consume a release deadline.
  const auto serviced = KODI::APPLICATION::ServiceOwnerReleaseVideoAdmission(
      work, wakeGeneration, selectionResult.generationAtReturn, resumed,
      m_lastOwnerVideoAdmissionNotification, m_lastOwnerRendererRetirementNotification,
      m_lastOwnerVideoPreparationNotification, sameSelection,
      [&] { static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::RENDERER_RETIREMENT)); },
      [&] { appPlayer->ProgressOwnerVideoConfiguration(); },
      [&] {
        bool published = false;
        static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::VIDEO_PREPARATION, &published));
        return published;
      }, serviceResult);
  if (!serviced)
  {
    admissionTrace(serviceResult);
    return;
  }
  // No new selection evaluation allowance. Reobserve the production
  // backend and retain the original exact witness, not merely an equal
  // time point. Newly accepted execution remains separately observable.
  if (!KODI::APPLICATION::RequalifyOwnerSelectionAfterAdmission(
          current.videoSelection, sameSelection,
          [&] { currentWinSystem->ReconcileOwnerPresentationPublications(selectionIdentity); },
          [&] { return currentWinSystem->ObserveOwnerVideoWait(); },
          [&] { return currentWinSystem->GetOwnerPresentationDeadlines(); },
          [] { return std::chrono::steady_clock::now(); }))
  {
    admissionTrace("selection_after_service");
    return;
  }
  currentWinSystem->ArmOwnerExecutionCompletion(false, std::nullopt);
  if (!sameSelection() || work.ObserveNativeMediaVideoAdmissionContinuation(
          wakeGeneration, selectionResult.generationAtReturn, *serviced) != admission)
  {
    admissionTrace("competing_work");
    return;
  }
  const auto admissionResumedAt = std::chrono::steady_clock::now();
  if (admissionResumedAt >= resumedUntil)
  {
    admissionTrace("deadline_due");
    return;
  }
  admissionTrace("qualified");
  traceNativeWait(resumedUntil, *latest.videoSelection,
                  KODI::APPLICATION::NativeOwnerWaitCause::EXACT_DEADLINE, false, 0);
  static_cast<void>(waitForWork(
      wakeGeneration, resumedUntil,
      std::chrono::duration<float, std::milli>(resumedUntil - admissionResumedAt).count(),
      false, false, *serviced, {}, nullptr, carriedCallback));
}

// A queued preparation completion interrupting an output wait: consume it through the
// ordinary GPU consumer and admit the existing feedback wait only when settled and live.
bool CApplication::ContinueOwnerQueuedPreparation(
    OwnerWaitScope& scope, NativeOwnerWait& native, const OwnerPreparationContinuation& request)
{
  const auto& preparationResult = *request.preparationResult;
  const auto& preparationHints = *request.preparationHints;
  const uint64_t callbackMarker = request.callbackMarker;
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  auto& pass = *scope.pass;
  auto& guiActiveObservation = scope.guiActiveObservation;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  auto& current = *native.current;
  const bool exactExecution = native.exactExecution;
  const auto waitCause = native.waitCause;
  auto* const eventServer = native.eventServer;
  const bool deferQueueTail = native.deferQueueTail;
  const bool callbackDeferred = native.callbackDeferred;
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(scope, {observedGeneration, deadline, boundMs, deferQueueTail,
                                    exactExecution, std::move(reconciled), presentationDeferrals,
                                    callbackDeferred, carriedCallbackIdentity});
  };
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  const auto boundNativeWait = [&](auto bounded, auto boundNow)
  { return BoundNativeOwnerWait(scope, current, bounded, boundNow); };
  const auto traceNativeWait = [&](auto bound, auto base,
                                   KODI::APPLICATION::NativeOwnerWaitCause cause,
                                   bool execution, uint64_t callbackIdentity)
  { TraceNativeOwnerWait(scope, current, {bound, base, cause, execution, callbackIdentity}); };
  const auto continueFeedback = [&](
      const CApplicationWakeSignal::WaitResult& feedbackResult,
      std::chrono::steady_clock::time_point feedbackUntil,
      bool feedbackDeferQueueTail, bool feedbackDeferPlayerCacheLevel,
      bool feedbackCallbackDeferred,
      const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>& feedbackHints,
      const OwnerPresentationWaitDeferrals& feedbackDeferrals)
  {
    ContinueOwnerFeedback(scope, native,
                          {&feedbackResult, feedbackUntil, feedbackDeferQueueTail,
                           feedbackDeferPlayerCacheLevel, feedbackCallbackDeferred,
                           &feedbackHints, &feedbackDeferrals});
  };
  using KODI::APPLICATION::OwnerNativeWork;
  using Cause = KODI::APPLICATION::NativeOwnerWaitCause;
  if (!preparationHints || callbackDeferred || !preparationResult.notified ||
      preparationResult.closedAtReturn || m_bStop || displayAdaptationPollDeadline ||
      (!callbackMarker && ((waitCause != Cause::OUTPUT_FALLBACK &&
                            waitCause != Cause::OUTPUT_COMPLETION) ||
       !KODI::APPLICATION::CanReobserveFeedbackAfterOutputFallback(
           pass, currentWinSystem->GetOwnerPresentationDeadlines(), true, exactExecution))) ||
      (callbackMarker && (!preparationHints->servicedCallbackIdentity || !pass.ownerExecutionBlocked)))
    return false;
  auto& work = appWakePort->WorkAvailable();
  const auto execution = work.ObserveNativeMediaExecutionContinuation(
      wakeGeneration, preparationResult.generationAtReturn, deferQueueTail, *preparationHints);
  if (!execution || (callbackMarker && execution->marker != callbackMarker) ||
      execution->generation <= m_lastOwnerExecutionNotification)
    return false;
  guiActiveObservation.reset();
  if (!hasQuietNativeMediaGui() || (eventServer && eventServer->Running() &&
                                    eventServer->HasPendingInput()))
    return false;
  const auto feedback = currentWinSystem->ObserveOwnerQueuedPreparationFeedback(
      execution->marker, false);
  if (!feedback || work.ObserveNativeMediaExecutionContinuation(
                       wakeGeneration, preparationResult.generationAtReturn, deferQueueTail,
                       *preparationHints) != execution)
    return false;
  bool nativeProgressed = false;
  const bool downstream = DispatchOwnerNativeWork(OwnerNativeWork::EXECUTION,
                                                  &nativeProgressed);
  if (m_lastOwnerExecutionNotification != execution->generation || downstream ||
      nativeProgressed || m_bStop || work.IsClosed())
    return false;
  static_cast<void>(DispatchOwnerNativeWork(OwnerNativeWork::RENDERER_RETIREMENT));
  if (currentWinSystem->ObserveOwnerQueuedPreparationFeedback(execution->marker, true) !=
      feedback)
    return false;
  const auto refreshed = currentWinSystem->ObserveOwnerVideoWait();
  const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
  guiActiveObservation.reset();
  const bool quietGui = hasQuietNativeMediaGui();
  const auto projected = callbackMarker
      ? KODI::APPLICATION::DescribeOwnerVideoRetry(
            refreshed, quietGui && !m_bStop && !work.IsClosed() &&
            !latest.videoSelection && !latest.presentationRelease && !refreshed.producerIdle &&
            refreshed.retry == OwnerVideoRetry::FEEDBACK &&
            !refreshed.deadlines.videoSelection && !refreshed.deadlines.presentationRelease)
      : KODI::APPLICATION::DescribeReconciledOutputFeedbackWait(
            pass, refreshed, latest, quietGui, exactExecution, !m_bStop && !work.IsClosed());
  if (!projected || (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
    return false;
  current = latest;
  const auto resumedAt = std::chrono::steady_clock::now();
  Cause resumedCause{};
  const auto feedbackBound = KODI::APPLICATION::NativeOwnerWaitDeadline(
      *projected, latest, resumedAt, false, &resumedCause);
  if (!feedbackBound || resumedCause != Cause::FEEDBACK)
    return false;
  const auto resumedUntil = boundNativeWait(*feedbackBound, resumedAt);
  if (resumedUntil <= resumedAt)
    return false;
  // Do not cancel a live execution dependency merely because the wait
  // changed classification. The existing arming path revalidates it.
  currentWinSystem->ArmOwnerExecutionCompletion(false, std::nullopt);
  auto resumed = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(
      m_lastOwnerRendererRetirementNotification, m_lastOwnerVideoReplenishmentNotification,
      m_lastOwnerVideoPreparationNotification);
  resumed.execution = m_lastOwnerExecutionNotification;
  resumed.servicedCallbackIdentity = preparationHints->servicedCallbackIdentity;
  if (work.ObserveNativeMediaExecutionContinuation(
          wakeGeneration, preparationResult.generationAtReturn, false, resumed) != execution ||
      currentWinSystem->ObserveOwnerQueuedPreparationFeedback(execution->marker, true) !=
          feedback || std::chrono::steady_clock::now() >= resumedUntil)
    return false;
  pass = *projected;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
      "VULKAN-FRAME-DISPATCH OWNER_QUEUED_PREPARATION_FEEDBACK_CONTINUATION iteration={} marker={} feedback={} generation={}",
      appIteration, execution->marker, feedback, execution->generation);
  // The completed queued composition and still-live feedback were qualified
  // above. Obtain the ordinary independent feedback certificate for this
  // exact same transaction; never carry a different completion or receipt.
  auto feedbackDeferrals = currentWinSystem->ObserveOwnerPresentationWaitDeferrals(0, true);
  if (!feedbackDeferrals.independentFeedbackTicket ||
      feedbackDeferrals.feedbackIdentity != feedback ||
      feedbackDeferrals.retainedFeedbackCompletion != execution->marker ||
      feedbackDeferrals.frameCallbackIdentity || feedbackDeferrals.queueTail)
    feedbackDeferrals = {};
  traceNativeWait(resumedUntil, *feedbackBound, resumedCause, false, 0);
  const auto feedbackResult = waitForWork(
      wakeGeneration, resumedUntil,
      std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count(),
      false, false, resumed, feedbackDeferrals, nullptr, resumed.servicedCallbackIdentity);
  // The original pass boundary and serviced execution cursor travel together.
  // A new execution, cache, input or any other reason still aborts settlement.
  continueFeedback(feedbackResult, resumedUntil, false, false, false, resumed,
                   feedbackDeferrals);
  return true;
}

// A delivered PQ frame callback services its exact copy and starts the qualified queued
// preparation, keeping the original wake generation throughout.
bool CApplication::ContinueOwnerPqCallback(OwnerWaitScope& scope, NativeOwnerWait& native)
{
  const uint64_t wakeGeneration = scope.wakeGeneration;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  auto& pass = *scope.pass;
  auto& guiActiveObservation = scope.guiActiveObservation;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  const uint64_t pendingFrameCallbackIdentity = scope.pendingFrameCallbackIdentity;
  auto& current = *native.current;
  const bool exactExecution = native.exactExecution;
  const auto waitCause = native.waitCause;
  auto* const eventServer = native.eventServer;
  const auto until = native.until;
  const auto& presentationDeferrals = *native.presentationDeferrals;
  const bool deferQueueTail = native.deferQueueTail;
  const bool deferPlayerCacheLevel = native.deferPlayerCacheLevel;
  const auto& reconciled = *native.reconciled;
  const bool callbackDeferred = native.callbackDeferred;
  const auto& result = *native.result;
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(scope, {observedGeneration, deadline, boundMs, deferQueueTail,
                                    exactExecution, std::move(reconciled), presentationDeferrals,
                                    callbackDeferred, carriedCallbackIdentity});
  };
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  const auto boundNativeWait = [&](auto bounded, auto boundNow)
  { return BoundNativeOwnerWait(scope, current, bounded, boundNow); };
  const auto traceNativeWait = [&](auto bound, auto base,
                                   KODI::APPLICATION::NativeOwnerWaitCause cause,
                                   bool execution, uint64_t callbackIdentity)
  { TraceNativeOwnerWait(scope, current, {bound, base, cause, execution, callbackIdentity}); };
  const auto continueFeedback = [&](
      const CApplicationWakeSignal::WaitResult& feedbackResult,
      std::chrono::steady_clock::time_point feedbackUntil,
      bool feedbackDeferQueueTail, bool feedbackDeferPlayerCacheLevel,
      bool feedbackCallbackDeferred,
      const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>& feedbackHints,
      const OwnerPresentationWaitDeferrals& feedbackDeferrals)
  {
    ContinueOwnerFeedback(scope, native,
                          {&feedbackResult, feedbackUntil, feedbackDeferQueueTail,
                           feedbackDeferPlayerCacheLevel, feedbackCallbackDeferred,
                           &feedbackHints, &feedbackDeferrals});
  };
  const auto continueQueuedPreparation = [&](
      const CApplicationWakeSignal::WaitResult& preparationResult,
      const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>& preparationHints,
      uint64_t callbackMarker = 0) -> bool
  {
    return ContinueOwnerQueuedPreparation(
        scope, native, {&preparationResult, &preparationHints, callbackMarker});
  };
  using Cause = KODI::APPLICATION::NativeOwnerWaitCause;
  if (!reconciled || callbackDeferred || !result.notified || result.closedAtReturn ||
      m_bStop || !pass.frameCallbackPending || !pendingFrameCallbackIdentity ||
      waitCause != Cause::CALLBACK || exactExecution || deferQueueTail ||
      deferPlayerCacheLevel || presentationDeferrals.frameCallbackIdentity ||
      displayAdaptationPollDeadline || std::chrono::steady_clock::now() >= until)
    return false;
  auto& work = appWakePort->WorkAvailable();
  guiActiveObservation.reset();
  if (!hasQuietNativeMediaGui() || (eventServer && eventServer->Running() &&
                                    eventServer->HasPendingInput()) ||
      !work.CanContinueNativeMediaWaitAfterCallback(
          wakeGeneration, false, *reconciled, pendingFrameCallbackIdentity))
    return false;
  const auto marker = currentWinSystem->ProgressOwnerPqCallbackQueuedPreparation(
      pendingFrameCallbackIdentity);
  if (!marker)
    return false;
  const auto alreadySettledFeedback =
      currentWinSystem->ObserveOwnerQueuedPreparationFeedback(marker, true);
  if (alreadySettledFeedback)
  {
    auto feedbackDeferrals = currentWinSystem->ObserveOwnerPresentationWaitDeferrals(0, true);
    if (feedbackDeferrals.feedbackIdentity != alreadySettledFeedback ||
        feedbackDeferrals.retainedFeedbackCompletion != marker ||
        !feedbackDeferrals.retainedFeedbackPreparation ||
        !feedbackDeferrals.retainedFeedbackProducer ||
        !feedbackDeferrals.independentFeedbackTicket)
      return true;
    current = currentWinSystem->GetOwnerPresentationDeadlines();
    if (current.videoSelection || current.presentationRelease || m_bStop || work.IsClosed() ||
        !hasQuietNativeMediaGui() ||
        (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
      return true;
    const auto refreshed = currentWinSystem->ObserveOwnerVideoWait();
    const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
    const auto resumedAt = std::chrono::steady_clock::now();
    const auto projected = KODI::APPLICATION::DescribeOwnerVideoRetry(
        refreshed, hasQuietNativeMediaGui() && !m_bStop && !work.IsClosed() &&
            !latest.videoSelection && !latest.presentationRelease &&
            !refreshed.producerIdle && refreshed.retry == OwnerVideoRetry::FEEDBACK &&
            !refreshed.deadlines.videoSelection && !refreshed.deadlines.presentationRelease);
    Cause feedbackCause{};
    const auto feedbackBound = projected
        ? KODI::APPLICATION::NativeOwnerWaitDeadline(*projected, latest, resumedAt, false,
                                                    &feedbackCause)
        : std::nullopt;
    if (!projected || !feedbackBound || feedbackCause != Cause::FEEDBACK ||
        (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
      return true;
    const auto resumedUntil = std::min(until, boundNativeWait(*feedbackBound, resumedAt));
    if (resumedUntil <= resumedAt)
      return true;
    auto feedbackHints = *reconciled;
    feedbackHints.servicedCallbackIdentity = pendingFrameCallbackIdentity;
    pass = *projected;
    traceNativeWait(resumedUntil, *feedbackBound, feedbackCause, false,
                    pendingFrameCallbackIdentity);
    const auto feedbackResult = waitForWork(
        wakeGeneration, resumedUntil,
        std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count(),
        false, false, feedbackHints, feedbackDeferrals, nullptr,
        pendingFrameCallbackIdentity);
    if (std::chrono::steady_clock::now() < resumedUntil)
      continueFeedback(feedbackResult, resumedUntil, false, false, false, feedbackHints,
                       feedbackDeferrals);
    return true;
  }
  // The backend accepted an exact new GPU dependency. Arm its existing
  // observer even if the subsequent continuation must yield to other work.
  currentWinSystem->ArmOwnerExecutionCompletion(false, std::nullopt);
  current = currentWinSystem->GetOwnerPresentationDeadlines();
  guiActiveObservation.reset();
  if (m_bStop || work.IsClosed() || current.videoSelection || current.presentationRelease ||
      !hasQuietNativeMediaGui() || (eventServer && eventServer->Running() &&
                                    eventServer->HasPendingInput()))
    return true;
  auto hints = *reconciled;
  hints.servicedCallbackIdentity = pendingFrameCallbackIdentity;
  pass = {};
  pass.idlePresentPass = true;
  pass.idleAwaitingOutput = true;
  pass.ownerExecutionBlocked = true;
  const auto resumedAt = std::chrono::steady_clock::now();
  Cause executionCause{};
  const auto executionBound = KODI::APPLICATION::NativeOwnerWaitDeadline(
      pass, current, resumedAt, true, &executionCause);
  if (!executionBound || executionCause != Cause::EXACT_EXECUTION)
    return true;
  const auto resumedUntil = std::min(until, boundNativeWait(*executionBound, resumedAt));
  if (resumedUntil <= resumedAt)
    return true;
  traceNativeWait(resumedUntil, *executionBound, executionCause, true,
                  pendingFrameCallbackIdentity);
  const auto preparationResult = waitForWork(
      wakeGeneration, resumedUntil,
      std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count(),
      false, true, hints, {}, nullptr, pendingFrameCallbackIdentity);
  if (std::chrono::steady_clock::now() < resumedUntil)
    continueQueuedPreparation(preparationResult, hints, marker);
  return true;
}

// Direct-presentation counterpart of ContinueOwnerPqCallback: settle the delivered callback
// on the owner, then wait for the exact selection deadline instead of a frame pass.
bool CApplication::ContinueOwnerDirectCallback(OwnerWaitScope& scope, NativeOwnerWait& native)
{
  const uint64_t appIteration = scope.appIteration;
  const uint64_t wakeGeneration = scope.wakeGeneration;
  CApplicationMessageHandling* const appWakePort = scope.appWakePort;
  auto* const currentWinSystem = scope.currentWinSystem;
  auto& pass = *scope.pass;
  auto& guiActiveObservation = scope.guiActiveObservation;
  const auto& displayAdaptationPollDeadline = scope.displayAdaptationPollDeadline;
  const uint64_t pendingFrameCallbackIdentity = scope.pendingFrameCallbackIdentity;
  auto& current = *native.current;
  const bool exactExecution = native.exactExecution;
  const auto waitCause = native.waitCause;
  auto* const eventServer = native.eventServer;
  const auto until = native.until;
  const auto& presentationDeferrals = *native.presentationDeferrals;
  const bool deferQueueTail = native.deferQueueTail;
  const bool deferPlayerCacheLevel = native.deferPlayerCacheLevel;
  const auto& reconciled = *native.reconciled;
  const bool callbackDeferred = native.callbackDeferred;
  const auto& result = *native.result;
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(scope, {observedGeneration, deadline, boundMs, deferQueueTail,
                                    exactExecution, std::move(reconciled), presentationDeferrals,
                                    callbackDeferred, carriedCallbackIdentity});
  };
  const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(scope); };
  const auto boundNativeWait = [&](auto bounded, auto boundNow)
  { return BoundNativeOwnerWait(scope, current, bounded, boundNow); };
  const auto traceNativeWait = [&](auto bound, auto base,
                                   KODI::APPLICATION::NativeOwnerWaitCause cause,
                                   bool execution, uint64_t callbackIdentity)
  { TraceNativeOwnerWait(scope, current, {bound, base, cause, execution, callbackIdentity}); };
  using Cause = KODI::APPLICATION::NativeOwnerWaitCause;
  if (!reconciled || callbackDeferred || !result.notified || result.closedAtReturn ||
      m_bStop || !pass.frameCallbackPending || !pendingFrameCallbackIdentity ||
      waitCause != Cause::CALLBACK || exactExecution || deferQueueTail ||
      deferPlayerCacheLevel || presentationDeferrals.frameCallbackIdentity ||
      displayAdaptationPollDeadline || std::chrono::steady_clock::now() >= until)
    return false;
  auto& work = appWakePort->WorkAvailable();
  guiActiveObservation.reset();
  if (!hasQuietNativeMediaGui() || (eventServer && eventServer->Running() &&
                                    eventServer->HasPendingInput()) ||
      !work.CanContinueNativeMediaWaitAfterCallback(
          wakeGeneration, false, *reconciled, pendingFrameCallbackIdentity))
    return false;
  const auto serviced =
      currentWinSystem->ProgressOwnerDirectCallbackSelection(pendingFrameCallbackIdentity);
  if (serviced == OwnerDirectCallbackSelection::NOT_SERVICED)
    return false;
  // The callback is consumed. Anything short of the exact committed deadline
  // returns to ordinary dispatch, never a retry or another continuation.
  if (serviced != OwnerDirectCallbackSelection::DEADLINE_COMMITTED || m_bStop ||
      work.IsClosed())
    return true;
  current = currentWinSystem->GetOwnerPresentationDeadlines();
  guiActiveObservation.reset();
  const auto resumedAt = std::chrono::steady_clock::now();
  const auto projected = KODI::APPLICATION::DescribeOwnerDeadlineWait(
      current, resumedAt, hasQuietNativeMediaGui());
  if (!projected || !projected->idleAwaitingVideoSelection ||
      projected->idleAwaitingRelease ||
      (eventServer && eventServer->Running() && eventServer->HasPendingInput()))
    return true;
  Cause selectionCause{};
  const auto selectionBound = KODI::APPLICATION::NativeOwnerWaitDeadline(
      *projected, current, resumedAt, false, &selectionCause);
  if (!selectionBound || selectionCause != Cause::EXACT_DEADLINE)
    return true;
  // A new obligation: re-apply every independent bound to its own deadline.
  const auto resumedUntil = boundNativeWait(*selectionBound, resumedAt);
  if (resumedUntil <= resumedAt)
    return true;
  auto hints = *reconciled;
  hints.servicedCallbackIdentity = pendingFrameCallbackIdentity;
  pass = *projected;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
      "VULKAN-FRAME-DISPATCH OWNER_DIRECT_CALLBACK_CONTINUATION iteration={} callback={} waitMs={:.3f}",
      appIteration, pendingFrameCallbackIdentity,
      std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count());
  traceNativeWait(resumedUntil, *selectionBound, selectionCause, false,
                  pendingFrameCallbackIdentity);
  static_cast<void>(waitForWork(
      wakeGeneration, resumedUntil,
      std::chrono::duration<float, std::milli>(resumedUntil - resumedAt).count(),
      false, false, hints, {}, nullptr, pendingFrameCallbackIdentity));
  return true;
}

void CApplication::WaitForOwnerOpportunity(const RenderPassOpportunity* renderPass,
                                            std::chrono::steady_clock::time_point passStart,
                                            uint64_t appIteration,
                                            uint64_t wakeGeneration,
                                            RenderPassIdleCounters* counters,
                                            KODI::UTILS::CRefreshPassBudgetSamples* outputWaitNs,
                                            const std::optional<KODI::GUILIB::GUIProcessingObservation>&
                                                ownerObservation,
                                            std::optional<std::chrono::steady_clock::time_point>
                                                ownerMaintenanceDeadline,
                                            bool scopedRenderLoop)
{
  CApplicationMessageHandling* const appWakePort = m_pMsgHandling.get();
  if (m_bStop)
    return;

  // Idle waits touch no GUI state. Admit external callers during these waits,
  // avoiding a separate guard handoff on the next owner pass when possible.
  const auto admittingScriptThreads = [this](auto&& wait)
  {
    return AdmitScriptThreadsDuring(std::forward<decltype(wait)>(wait));
  };
  // Keep the original pass generation for unrelated work. Only already
  // dispatched native media hints may use a newer reason-specific boundary.
  // Pass-level state shared by the owner wait primitives. The window system and the render
  // pass join it once they are known.
  OwnerWaitScope ownerWait;
  ownerWait.appWakePort = appWakePort;
  ownerWait.appIteration = appIteration;
  ownerWait.wakeGeneration = wakeGeneration;
  ownerWait.counters = counters;
  ownerWait.ownerObservation = &ownerObservation;
  ownerWait.ownerMaintenanceDeadline = ownerMaintenanceDeadline;
  ownerWait.scopedRenderLoop = scopedRenderLoop;
  const auto waitOnOwnerPort = [&](uint64_t generation,
                                   std::chrono::steady_clock::time_point deadline,
                                   bool deferQueueTail,
                                   std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                       reconciled = std::nullopt,
                                   uint64_t deferredFrameCallbackIdentity = 0)
  {
    return WaitOnOwnerPort(ownerWait, {generation, deadline, deferQueueTail, std::move(reconciled),
                                       deferredFrameCallbackIdentity});
  };

  const auto maintenanceDeadline = GetApplicationMaintenanceDeadline();
  auto* const currentWinSystem = CServiceBroker::GetWinSystem();
  ownerWait.currentWinSystem = currentWinSystem;
  ownerWait.maintenanceDeadline = maintenanceDeadline;
  const bool ownerPortOutputWait = !scopedRenderLoop && appWakePort && currentWinSystem &&
                                   currentWinSystem->UsesNativeOwnerMediaExecution();
  const auto waitEntry = std::chrono::steady_clock::now();
  const auto displayAdaptationPollDeadline =
      currentWinSystem && currentWinSystem->RequiresDisplayAdaptationPoll()
          ? std::optional{waitEntry + std::chrono::milliseconds(10)}
          : std::nullopt;
  ownerWait.displayAdaptationPollDeadline = displayAdaptationPollDeadline;

  if (!renderPass)
  {
    // No rendering authority: retain compatibility servicing for unnotified
    // input and display adaptation, using the same absolute wait boundary.
    auto deadline = KODI::APPLICATION::NonRenderingOwnerDeadline(passStart, maintenanceDeadline);
    if (displayAdaptationPollDeadline)
      deadline = std::min(deadline, *displayAdaptationPollDeadline);
    if (waitEntry >= deadline)
      return;
    if (appWakePort)
      static_cast<void>(waitOnOwnerPort(wakeGeneration, deadline, false));
    else
      admittingScriptThreads([deadline, waitEntry]
      {
        KODI::TIME::Sleep(std::chrono::ceil<std::chrono::milliseconds>(deadline - waitEntry));
      });
    return;
  }

  auto pass = *renderPass;
  ownerWait.pass = &pass;
  const bool frameCallbackPending = pass.frameCallbackPending;
  const bool idlePresentPass = pass.idlePresentPass;
  const bool idleAwaitingOutput = pass.idleAwaitingOutput;
  const bool idleAwaitingAdmission = pass.idleAwaitingAdmission;
  const bool idleAwaitingRelease = pass.idleAwaitingRelease;
  const bool idleAwaitingVideoAdmission = pass.idleAwaitingVideoAdmission;
  const uint64_t pendingFrameCallbackIdentity = pass.pendingFrameCallbackIdentity;
  ownerWait.pendingFrameCallbackIdentity = pendingFrameCallbackIdentity;
  // Only current-pass observations may constrain waiting. A completed pass with no wait
  // does not inherit a preceding presentation deadline.
  const auto deadlines = (frameCallbackPending || idlePresentPass)
                             ? CServiceBroker::GetWinSystem()->GetOwnerPresentationDeadlines()
                             : OwnerPresentationDeadlines{};
  const auto boundDeadline =
      [this, &deadlines, maintenanceDeadline, displayAdaptationPollDeadline,
       &ownerObservation](auto deadline)
  {
    auto bounded = KODI::APPLICATION::BoundOwnerWaitDeadline(
        deadline, deadlines.videoSelection, deadlines.presentationRelease, maintenanceDeadline,
        m_fullscreenGuiProcessDeadline);
    if (displayAdaptationPollDeadline)
      bounded = std::min(bounded, *displayAdaptationPollDeadline);
    // A positive GUI deadline can shorten an owner wait, but cannot
    // extend it or qualify a skipped/nested traversal.
    if (ownerObservation && !ownerObservation->skippedOrNestedTraversal)
    {
      if (ownerObservation->earliestDeadline)
        bounded = std::min(bounded, *ownerObservation->earliestDeadline);
      if (ownerObservation->animationDeadline)
        bounded = std::min(bounded, *ownerObservation->animationDeadline);
    }
    return bounded;
  };
  if (pass.compatibilityRetainedComposition && pass.ownerDeadline && appWakePort)
  {
    const auto deadline = boundDeadline(*pass.ownerDeadline);
    if (std::chrono::steady_clock::now() < deadline)
      static_cast<void>(waitOnOwnerPort(wakeGeneration, deadline, false));
    return;
  }
  // A historical render timestamp cannot certify current GUI work. Only a fresh
  // clean traversal or a still-current deferred traversal can relax a fallback
  // bound. Unknown and nested scopes retain conservative cadence.
  constexpr float IDLE_FEEDBACK_MAXIMUM_BOUND_MS = 50.0f;
  auto& guiActiveObservation = ownerWait.guiActiveObservation;
  const auto currentGuiActive = [&]() { return IsOwnerGuiActive(ownerWait); };
  const auto waitForWork = [&](uint64_t observedGeneration,
                               std::chrono::steady_clock::time_point deadline,
                               float boundMs, bool deferQueueTail, bool exactExecution = false,
                               std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
                                   reconciled = std::nullopt,
                               OwnerPresentationWaitDeferrals presentationDeferrals = {},
                               bool* callbackDeferred = nullptr,
                               uint64_t carriedCallbackIdentity = 0)
  {
    return WaitForOwnerWork(ownerWait, {observedGeneration, deadline, boundMs, deferQueueTail,
                                        exactExecution, std::move(reconciled),
                                        presentationDeferrals, callbackDeferred,
                                        carriedCallbackIdentity});
  };

  // Native owner execution has its own notification/deadline boundary. The
  // compatibility policy below is exclusively for other backends and nested loops.
  if (ownerPortOutputWait)
  {
    auto current = currentWinSystem->GetOwnerPresentationDeadlines();
    const bool exactExecution = pass.ownerExecutionBlocked ||
        (pass.idleAwaitingOutput && !pass.idleAwaitingAdmission &&
         currentWinSystem->ObserveOwnerFrameExecutionBlocked(true));
    // The dispatch above armed the completion observer for the earliest pending GPU
    // dependency. While it is armed, the output wait ends on that completion's wake.
    pass.outputCompletionObserved = pass.idleAwaitingOutput && !pass.idleAwaitingAdmission &&
                                    !exactExecution &&
                                    currentWinSystem->ObserveOwnerOutputCompletionObserved();
    const auto hasQuietNativeMediaGui = [&] { return HasQuietNativeMediaGui(ownerWait); };
    const auto isQuietNativeMediaWait = [&] { return IsQuietNativeMediaWait(ownerWait); };
    // Compatibility may have reconciled the final command or preparation lease
    // after its initial wait rejection. Reobserve once at the actual wait boundary;
    // do not carry the stale output fallback into an otherwise settled feedback wait.
    // No selection evaluation, notification acknowledgement or new rendering scope.
    if (!m_bStop && !displayAdaptationPollDeadline &&
        KODI::APPLICATION::CanReobserveFeedbackAfterOutputFallback(
            pass, current, true, exactExecution))
    {
      const auto appPlayer = GetComponent<CApplicationPlayer>();
      const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
      auto& work = appWakePort->WorkAvailable();
      if (!work.IsClosed() && currentWinSystem->GetGfxContext().IsFullScreenVideo() &&
          !windowManager.IsNested() && windowManager.HasStableVideoOsd(true) &&
          appPlayer->IsPlayingVideo() && appPlayer->IsRenderingVideoLayer() &&
          !appPlayer->IsPausedPlayback() && appPlayer->GetPlaySpeed() == 1.0f &&
          !appPlayer->IsCaching() && !appPlayer->IsInMenu() &&
          !appPlayer->GetSeekHandler().InProgress() && hasQuietNativeMediaGui())
      {
        const auto generation = work.Snapshot();
        const auto refreshed = currentWinSystem->ObserveOwnerVideoWait();
        const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
        guiActiveObservation.reset();
        const bool quietGui = hasQuietNativeMediaGui();
        const auto projected = KODI::APPLICATION::DescribeReconciledOutputFeedbackWait(
            pass, refreshed, latest, quietGui, exactExecution,
            !m_bStop && !work.IsClosed() && generation == work.Snapshot());
        if (projected)
        {
          pass = *projected;
          current = latest;
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "VULKAN-FRAME-DISPATCH OWNER_OUTPUT_FALLBACK_FEEDBACK_REOBSERVED iteration={}",
              appIteration);
        }
        else if (latest.videoSelection || latest.presentationRelease)
        {
          // A new deadline must be serviced by the ordinary dispatch boundary.
          return;
        }
      }
    }
    // Only provisional compatibility feedback is eligible for this single late
    // observation. Keep the pass generation and all reason-specific generations.
    if (!m_bStop && KODI::APPLICATION::CanReobserveSelectionAfterFeedbackFallback(
                        pass, current, true, exactExecution, true))
    {
      const auto tail = appWakePort->WorkAvailable().ObserveExactReason(
          ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
      if (!tail.closed && tail.generation > wakeGeneration &&
          tail.generation > m_lastOwnerVideoReplenishmentNotification && isQuietNativeMediaWait())
      {
        // A late append may have completed after the compatibility pass sampled
        // producer ownership. Reobserve once, not another media dispatch or
        // selection evaluation. A live feedback request cannot qualify here:
        // ObserveOwnerVideoWait retains its actual callback/feedback exclusions.
        const auto refreshed = currentWinSystem->ObserveOwnerVideoWait();
        const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
        const auto projected = KODI::APPLICATION::DescribeFeedbackFallbackSelectionWait(
            refreshed, latest, std::chrono::steady_clock::now());
        if (projected)
        {
          pass = *projected;
          current = latest;
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "VULKAN-FRAME-DISPATCH OWNER_FEEDBACK_FALLBACK_SELECTION_REOBSERVED iteration={} result=qualified",
              appIteration);
        }
        else if (latest.videoSelection || latest.presentationRelease)
        {
          // A new but unqualified authority must not sleep behind the obsolete
          // feedback projection. Return to ordinary dispatch without acknowledging work.
          return;
        }
        else
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "VULKAN-FRAME-DISPATCH OWNER_FEEDBACK_FALLBACK_SELECTION_REOBSERVED iteration={} result=refused work={} retry={}",
              appIteration, static_cast<int>(refreshed.compatibilityWork),
              static_cast<int>(refreshed.retry));
      }
    }
    const auto now = std::chrono::steady_clock::now();
    KODI::APPLICATION::NativeOwnerWaitCause waitCause{};
    auto deadline = KODI::APPLICATION::NativeOwnerWaitDeadline(pass, current, now,
                                                              exactExecution, &waitCause);
    if (!deadline || *deadline <= now)
      return;
    auto* const eventServer = CEventServer::GetInstance();
    if (eventServer && eventServer->Running() && eventServer->HasPendingInput())
      return;
    auto until = *deadline;
    if (pass.settledGui && ownerObservation && !ownerObservation->requiresCadence &&
        !ownerObservation->skippedOrNestedTraversal)
    {
      const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
      const auto appPower = GetComponent<CApplicationPowerHandling>();
      const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
      if (skin && skin->ID() == "skin.estuary" && !appPower->IsInScreenSaver() &&
          !appPower->IsDPMSActive() && !m_deferredStartupVideoPlayback &&
          !windowManager.HasUnrenderedGuiChanges() && !windowManager.HasPendingInvalidation() &&
          !windowManager.HasPendingGuiPublication() && !m_pInertialScrollingHandler->IsScrolling() &&
          !CGUIDialogKaiToast::HasPendingNotifications() && m_WaitingExternalCalls == 0)
      {
        if (windowManager.GetActiveWindow() == WINDOW_HOME)
        {
          // Home dependencies are not yet notification-complete. Extend the
          // settled wait only to the already armed, absolute traversal deadline.
          if (m_fullscreenGuiProcessDeadline &&
              CanMaintainIdleHomeGuiProcessing(*GetComponent<CApplicationPlayer>()) &&
              KODI::APPLICATION::CanReuseFullscreenGuiObservation(
                  ownerObservation, m_fullscreenGuiProcessDeadline, now,
                  !appWakePort->WorkAvailable().IsClosed(), m_fullscreenGuiWorkGeneration,
                  appWakePort->WorkAvailable().SnapshotGuiWork()))
            until = *m_fullscreenGuiProcessDeadline;
        }
        else
          until = now + 500ms;
      }
    }
    // Use the same absolute bounds for both initial admission and a late
    // promotion of a provisional selection retry to an exact scheduler deadline.
    const auto boundNativeWait = [&](auto bounded, auto boundNow)
    { return BoundNativeOwnerWait(ownerWait, current, bounded, boundNow); };
    until = boundNativeWait(until, now);
    // The backend has certified an exact held SDR release, and queue-tail
    // replenishment cannot supersede its selection frontier. Its notification
    // can be deferred to the already bounded release wait, not a speculative
    // display-grid step. All other work reasons still interrupt the wait.
    const bool deferReleaseQueueTail =
        pass.idleAwaitingRelease && current.presentationRelease &&
        *current.presentationRelease > now && ownerMaintenanceDeadline && ownerObservation &&
        KODI::APPLICATION::HasCurrentQuietGuiWaitObservation(
            ownerObservation, ownerMaintenanceDeadline, now, true) &&
        ownerMaintenanceDeadline == m_fullscreenGuiProcessDeadline &&
        m_fullscreenGuiWorkGeneration == m_guiWorkAtPassStart &&
        appWakePort->WorkAvailable().SnapshotGuiWork() == m_fullscreenGuiWorkGeneration &&
        currentWinSystem->CanDeferVideoQueueReplenishmentForRelease();
    // A notification-complete GUI traversal has no maintenance deadline. Its
    // retained generation still qualifies a quiet wait. Do not require the
    // obsolete periodic fallback in order to share a routine tail notification.
    const bool quietNativeMediaWait = isQuietNativeMediaWait();
    const auto presentationDeferrals =
        KODI::APPLICATION::CanDeferQueueTailAtPresentationWait(
            pass, current, now, until, exactExecution, quietNativeMediaWait, true)
            ? currentWinSystem->ObserveOwnerPresentationWaitDeferrals(
                  pass.frameCallbackPending ? pendingFrameCallbackIdentity : 0,
                  pass.idleAwaitingFeedback)
            : OwnerPresentationWaitDeferrals{};
    bool selectionQueueTailPolicy = KODI::APPLICATION::CanDeferQueueTailAtSelectionWait(
        pass, current, now, until, exactExecution, quietNativeMediaWait);
    bool deferSelectionQueueTail = selectionQueueTailPolicy &&
        currentWinSystem->CanDeferVideoQueueReplenishmentForSelection(current.videoSelection);
    // A late tail can have settled after ObserveOwnerVideoWait rejected its
    // transient submitting slot. The restricted preparation consumer above
    // has now reconciled its mailbox. Reobserve once, using the existing timing
    // witness; do not evaluate selection again or acknowledge any notification.
    if (deferSelectionQueueTail &&
        waitCause == KODI::APPLICATION::NativeOwnerWaitCause::RETRY_SELECTION &&
        !current.videoSelection && !current.presentationRelease && !m_bStop &&
        !appWakePort->WorkAvailable().IsClosed() &&
        appWakePort->WorkAvailable().ObserveExactReason(
            ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT).generation >
            m_lastOwnerVideoReplenishmentNotification)
    {
      const auto refreshed = currentWinSystem->ObserveOwnerVideoWait();
      const auto latest = currentWinSystem->GetOwnerPresentationDeadlines();
      if (KODI::APPLICATION::CanPromoteQualifiedSelectionRetry(
              waitCause, deferSelectionQueueTail, current, refreshed, latest,
              std::chrono::steady_clock::now()))
      {
        current = latest;
        deadline = KODI::APPLICATION::NativeOwnerWaitDeadline(pass, current, now,
                                                              exactExecution, &waitCause);
        if (!deadline || *deadline <= std::chrono::steady_clock::now())
          return;
        until = boundNativeWait(*deadline, now);
        selectionQueueTailPolicy = KODI::APPLICATION::CanDeferQueueTailAtSelectionWait(
            pass, current, now, until, exactExecution, quietNativeMediaWait);
        deferSelectionQueueTail = selectionQueueTailPolicy &&
            currentWinSystem->CanDeferVideoQueueReplenishmentForSelection(current.videoSelection);
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "VULKAN-FRAME-DISPATCH OWNER_SELECTION_RETRY_PROMOTED iteration={}", appIteration);
      }
      else if (latest.videoSelection || latest.presentationRelease ||
               refreshed.compatibilityWork != OwnerCompatibilityWork::NONE)
      {
        // A changed/foreign authority must be serviced by the next owner
        // dispatch, not hidden behind the previous retry classification.
        return;
      }
    }
    if (pass.idleAwaitingVideoSelection && !deferSelectionQueueTail)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
          "VULKAN-FRAME-DISPATCH OWNER_SELECTION_QUEUE_TAIL_WAIT iteration={} policy={} "
          "quietGui={} exactExecution={} passDeadline={} currentDeadline={} baseCause={}",
          appIteration, selectionQueueTailPolicy, quietNativeMediaWait, exactExecution,
          pass.ownerDeadline.has_value(), current.videoSelection.has_value(),
          static_cast<unsigned int>(waitCause));
    }
    const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const auto selectionDeferrals = KODI::APPLICATION::DescribeNativeSelectionWaitDeferrals(
        waitCause, selectionQueueTailPolicy, deferSelectionQueueTail,
        selectionQueueTailPolicy && quietNativeMediaWait &&
            windowManager.GetActiveWindowOrDialog() == WINDOW_FULLSCREEN_VIDEO &&
            windowManager.HasStableVideoOsd(true) &&
            !GetComponent<CApplicationPlayer>()->IsCaching() &&
            !windowManager.HasPendingInvalidation() &&
            !windowManager.HasPendingGuiPublication() &&
            appWakePort->WorkAvailable().SnapshotGuiWork() == m_fullscreenGuiWorkGeneration,
        current, now, until);
    const bool deferQueueTail = deferReleaseQueueTail || presentationDeferrals.queueTail ||
                                selectionDeferrals.queueTail;
    const bool deferPlayerCacheLevel = selectionDeferrals.playerCacheLevel;
    const auto traceNativeWait = [&](auto bound, auto base,
                                     KODI::APPLICATION::NativeOwnerWaitCause cause,
                                     bool execution, uint64_t callbackIdentity)
    { TraceNativeOwnerWait(ownerWait, current, {bound, base, cause, execution, callbackIdentity}); };
    traceNativeWait(until, *deadline, waitCause, exactExecution, pendingFrameCallbackIdentity);
    if (until > now)
    {
      const float boundMs = std::chrono::duration<float, std::milli>(until - now).count();
      const bool exactReleaseWait =
          !deferQueueTail && !deferPlayerCacheLevel && !exactExecution &&
          !displayAdaptationPollDeadline &&
          waitCause == KODI::APPLICATION::NativeOwnerWaitCause::EXACT_DEADLINE &&
          pass.idleAwaitingRelease && current.presentationRelease == until;
      // A release held by the compatibility pass itself (the direct write's latched
      // image) reaches this wait without a projected owner deadline, although the wait
      // is exactly that release. Record it, so the admission continuation below can
      // match the same release instead of refusing it as release_before_service.
      if (exactReleaseWait && !pass.ownerDeadline)
        pass.ownerDeadline = current.presentationRelease;
      const auto reconciled = GetComponent<CApplicationPlayer>()->UsesNativeOwnerMediaExecution()
                                  ? std::optional{CApplicationWakeSignal::NativeMediaWaitHints::
                                                      FromServicedGenerations(
                                                          m_lastOwnerRendererRetirementNotification,
                                                          m_lastOwnerVideoReplenishmentNotification,
                                                          m_lastOwnerVideoPreparationNotification,
                                                          deferPlayerCacheLevel,
                                                          exactReleaseWait &&
                                                                  m_lastOwnerVideoAdmissionNotification > wakeGeneration &&
                                                                  m_lastOwnerRendererRetirementNotification > wakeGeneration &&
                                                                  m_lastOwnerVideoPreparationNotification > wakeGeneration
                                                              ? m_lastOwnerVideoAdmissionNotification : 0)}
                                  : std::nullopt;
      // A routine producer publication can arrive between release arming and the
      // initial wait. Reconcile it through the existing steady-state consumer
      // before observing the exact certificate. Keep the original wake snapshot
      // and deadline; an unresolved or changed release still fails qualification.
      const char* releaseWaitBlocker = "wait_scope";
      const uint64_t releaseWaitIdentity =
          KODI::APPLICATION::ObserveInitialOwnerReleaseWaitIdentity(
              reconciled && exactReleaseWait && !m_bStop &&
                  !appWakePort->WorkAvailable().IsClosed(),
              [&] { currentWinSystem->ReconcileOwnerPresentationPublications(); },
              [&] {
                return currentWinSystem->ObserveOwnerPendingReleaseWaitIdentity(&releaseWaitBlocker);
              });
      bool callbackDeferred = false;
      const auto result = waitForWork(wakeGeneration, until, boundMs, deferQueueTail, exactExecution,
                                      reconciled, reconciled ? presentationDeferrals
                                                             : OwnerPresentationWaitDeferrals{},
                                      &callbackDeferred);
      // A sole admission wake is real work. Service its existing consumers now,
      // not at the release deadline, and resume only the unchanged exact wait.
      // This is one bounded continuation, never another scheduler or retry loop.
      // State of this native wait, shared by its continuations below.
      NativeOwnerWait nativeWait;
      nativeWait.current = &current;
      nativeWait.exactExecution = exactExecution;
      nativeWait.waitCause = waitCause;
      nativeWait.deadline = deadline;
      nativeWait.eventServer = eventServer;
      nativeWait.until = until;
      nativeWait.presentationDeferrals = &presentationDeferrals;
      nativeWait.deferQueueTail = deferQueueTail;
      nativeWait.deferPlayerCacheLevel = deferPlayerCacheLevel;
      nativeWait.exactReleaseWait = exactReleaseWait;
      nativeWait.reconciled = &reconciled;
      nativeWait.releaseWaitBlocker = releaseWaitBlocker;
      nativeWait.releaseWaitIdentity = releaseWaitIdentity;
      nativeWait.callbackDeferred = callbackDeferred;
      nativeWait.result = &result;
      const auto continueReleaseAdmission = [&]() { return ContinueOwnerReleaseAdmission(ownerWait, nativeWait); };
      if (continueReleaseAdmission())
      {
        if (!m_bStop && std::chrono::steady_clock::now() - now > 17ms)
          CTimeUtils::UpdateFrameTime(false);
        return;
      }
      // The callback and feedback are separate authorities, but their already
      // qualified ordinary settlement need not start an entire application pass.
      // Settle feedback immediately and only rearm from a fresh exact selection
      // witness. This is one continuation, never a loop or a renewed retry.
      const auto continueFeedback = [&](
          const CApplicationWakeSignal::WaitResult& feedbackResult,
          std::chrono::steady_clock::time_point feedbackUntil,
          bool feedbackDeferQueueTail, bool feedbackDeferPlayerCacheLevel,
          bool feedbackCallbackDeferred,
          const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>& feedbackHints,
          const OwnerPresentationWaitDeferrals& feedbackDeferrals)
      {
        ContinueOwnerFeedback(ownerWait, nativeWait,
                              {&feedbackResult, feedbackUntil, feedbackDeferQueueTail,
                               feedbackDeferPlayerCacheLevel, feedbackCallbackDeferred,
                               &feedbackHints, &feedbackDeferrals});
      };
      // A queued preparation completion may be the sole reason interrupting a
      // compatibility output wait. Reuse the ordinary GPU consumer now; only
      // its settled exact transaction and a still-live ordinary feedback
      // request can admit the existing feedback wait without a full owner pass.
      const auto continueQueuedPreparation = [&](
          const CApplicationWakeSignal::WaitResult& preparationResult,
          const std::optional<CApplicationWakeSignal::NativeMediaWaitHints>& preparationHints,
          uint64_t callbackMarker = 0) -> bool
      {
        return ContinueOwnerQueuedPreparation(
            ownerWait, nativeWait, {&preparationResult, &preparationHints, callbackMarker});
      };
      // A delivered callback can service its own exact copy and start the already
      // qualified queued preparation. The retained-composition group is excluded
      // by the backend. Keep the original wake generation throughout the chain.
      const auto continuePqCallback = [&]() -> bool { return ContinueOwnerPqCallback(ownerWait, nativeWait); };
      // Direct-presentation counterpart of continuePqCallback. The delivered callback
      // is the only obligation between the native present and the scheduler's next
      // selection deadline: settle it on the owner, then wait for that exact deadline
      // instead of a frame pass. Same preconditions and wake generation as above.
      const auto continueDirectCallback = [&]() -> bool { return ContinueOwnerDirectCallback(ownerWait, nativeWait); };
      if (!continuePqCallback() && !continueDirectCallback() &&
          !continueQueuedPreparation(result, reconciled))
        continueFeedback(result, until, deferQueueTail, deferPlayerCacheLevel, callbackDeferred,
                         reconciled, presentationDeferrals);
      if (!m_bStop && std::chrono::steady_clock::now() - now > 17ms)
        CTimeUtils::UpdateFrameTime(false);
    }
    return;
  }

  const bool guiActive = currentGuiActive();
  const float displayRefreshHz = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const float idleFeedbackBoundMs =
      !guiActive && displayRefreshHz > 0.0f
          ? std::min(1000.0f / displayRefreshHz, IDLE_FEEDBACK_MAXIMUM_BOUND_MS)
          : IDLE_FEEDBACK_BOUND_MS;
  bool idleOutputProgressWaited = false;
  if (idleAwaitingOutput && !m_bStop)
  {
    // While a frame is displayed and the GUI is idle, the next output is the next frame, and
    // selection cannot choose it before the backend's next selection step. Waiting only the
    // short bound would wake the owner several times per refresh for nothing; wait for the
    // step instead. GPU progress still ends the wait at once. The bound is also the latency of
    // input that arrives during the wait, so it stays short while the GUI is active.
    constexpr uint64_t SELECTION_STEP_GUARD_NS = 100'000;
    constexpr uint64_t IDLE_OUTPUT_MAXIMUM_BOUND_NS = 20'000'000;
    uint64_t outputBoundNs = IDLE_OUTPUT_PROGRESS_BOUND_NS;
    // A refused begin has no displayed frame whose successor the selection step decides; keep
    // the short bound so the retry follows the backend, not the refresh grid.
    if (!guiActive && !idleAwaitingAdmission)
    {
      if (const auto step = CServiceBroker::GetWinSystem()->NextSelectionStepDelayNs())
      {
        outputBoundNs = std::clamp(*step + SELECTION_STEP_GUARD_NS,
                                   IDLE_OUTPUT_PROGRESS_BOUND_NS, IDLE_OUTPUT_MAXIMUM_BOUND_NS);
        if (counters)
          ++counters->idleOutputWaitsToSelectionStep;
      }
    }
    // The ordinary owner has already armed its exact accepted timeline observer.
    // Do not dispatch GPU work from this wait, or wait on a speculative next marker.
    // The existing bounded deadline remains a fallback for unnotified native fences
    // and lifecycle work; nested render loops still need their compatibility wait.
    const bool traceOutputWait = KODI::UTILS::FlightRecorderIsEnabled();
    const auto waitForOutput = [&](uint64_t boundNs, IdlePresentProgressObservation* observation)
    {
      const uint64_t outputWaitSpanIdentity =
          traceOutputWait ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
      const uint64_t outputWaitFlags = static_cast<uint64_t>(idleAwaitingOutput) |
                                       (static_cast<uint64_t>(idleAwaitingAdmission) << 1) |
                                       (static_cast<uint64_t>(idleAwaitingVideoAdmission) << 2) |
                                       (static_cast<uint64_t>(idleAwaitingRelease) << 3) |
                                       (static_cast<uint64_t>(frameCallbackPending) << 4);
      const auto now = std::chrono::steady_clock::now();
      boundNs = KODI::APPLICATION::RemainingOwnerDeadlineNs(
          boundDeadline(now + std::chrono::nanoseconds(boundNs)), now);
      if (boundNs == 0)
        return IdlePresentProgressWait::UNAVAILABLE;
      if (traceOutputWait)
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SPAN_BEGIN,
            0, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_OUTPUT_WAIT),
            {outputWaitSpanIdentity, appIteration, boundNs, outputWaitFlags,
             pendingFrameCallbackIdentity});
      const auto outputWaitStart = traceOutputWait || outputWaitNs
                                       ? std::chrono::steady_clock::now()
                                       : std::chrono::steady_clock::time_point{};
      const auto progress = admittingScriptThreads([boundNs, observation, wakeGeneration]
      {
        return CServiceBroker::GetWinSystem()->WaitForIdlePresentProgress(
            boundNs, observation, wakeGeneration);
      });
      if (traceOutputWait)
      {
        const uint64_t outputWaitActualNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - outputWaitStart)
                .count());
        const uint64_t packedQueue = (observation->queueFamily << 32) |
                                     (observation->queueIndex & 0xffffffffULL);
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SPAN_END,
            static_cast<uint16_t>(progress),
            static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_OUTPUT_WAIT),
            {outputWaitSpanIdentity, appIteration, boundNs, outputWaitActualNs,
             observation->backendWaitDurationNs, observation->runtimeOwner,
             observation->runtimeGeneration,
             observation->executionContextGeneration, packedQueue,
             observation->completionCounterObserved
                 ? observation->completionCounterAtEntry
                 : 0,
             observation->awaitedCompletionCounter,
             static_cast<uint64_t>(observation->waitIssued)});
      }
      if (progress != IdlePresentProgressWait::UNAVAILABLE)
      {
        idleOutputProgressWaited = true;
        if (counters)
        {
          ++counters->idleOutputWaits;
          if (idleAwaitingAdmission)
            ++counters->idleAdmissionWaits;
          if (progress == IdlePresentProgressWait::PROGRESSED)
            ++counters->idleOutputWaitsProgressed;
        }
        if (outputWaitNs)
          outputWaitNs->Add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - outputWaitStart)
                                .count());
      }
      return progress;
    };
    IdlePresentProgressObservation observation;
    static_cast<void>(waitForOutput(outputBoundNs, traceOutputWait ? &observation : nullptr));
  }

  if ((frameCallbackPending || (idlePresentPass && !idleOutputProgressWaited)) && !m_bStop &&
      appWakePort)
  {
    // Application maintenance has its own absolute deadline. Input, messages,
    // callback completion and invalidation can wake this wait earlier.
    // Keep a bounded compatibility wait if the maintenance timer is not yet armed
    // (for example during a nested startup loop).
    // Presentation feedback wakes this wait, so its bound only limits the cost of a missing
    // wake. An output wait reaches here only when the backend cannot wait on its GPU progress;
    // it is then a poll, kept short because every interval is latency added to the next
    // submission.
    const float deadlineMs = maintenanceDeadline
        ? static_cast<float>(KODI::APPLICATION::RemainingOwnerDeadlineNs(
              maintenanceDeadline, std::chrono::steady_clock::now())) / 1'000'000.0f
        : 501.0f;
    // A held output is released at a known time and nothing wakes the port for it, so the wait
    // ends exactly then.
    const float releaseMs =
        idleAwaitingRelease
            ? static_cast<float>(KODI::APPLICATION::RemainingOwnerDeadlineNs(
                  deadlines.presentationRelease, std::chrono::steady_clock::now())) / 1'000'000.0f
            : 0.0f;
    // Carry the current retained-GUI witness through either feedback or exact
    // selection waiting. If the longer selection wait is not qualified, the
    // established retained-GUI refresh/step bound still applies.
    const float feedbackBoundMs =
        pass.retainedGuiWait
            ? KODI::APPLICATION::RetainedGuiFeedbackWaitBoundMs(
                  idleFeedbackBoundMs, displayRefreshHz, IDLE_FEEDBACK_MAXIMUM_BOUND_MS,
                  CServiceBroker::GetWinSystem()->NextSelectionStepDelayNs())
            : idleFeedbackBoundMs;
    // Nested loops have no ordinary owner's processing or deferral witness.
    // Other backends do not publish native output readiness. Keep only the
    // conservative compatibility bound; do not re-create native policy here.
    const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const bool cleanWindow = pass.settledGui &&
        m_lastProcessedActiveWindow == windowManager.GetActiveWindow() &&
        !GetComponent<CApplicationPlayer>()->IsPlaying() &&
        windowManager.CanRetainGuiOnlyWindow();
    const float settledGuiBoundMs = KODI::APPLICATION::SettledGuiWaitBoundMs(
        idleFeedbackBoundMs, cleanWindow, guiActive, displayRefreshHz);
    const float videoSelectionBoundMs = std::min(
        feedbackBoundMs, static_cast<float>(KODI::APPLICATION::RemainingOwnerDeadlineNs(
                             deadlines.videoSelection, std::chrono::steady_clock::now())) /
                             1'000'000.0f);
    float remainingMs = frameCallbackPending
        ? (pass.postPresentationCallback ? std::min(deadlineMs, IDLE_FEEDBACK_BOUND_MS)
                                         : deadlineMs)
        : std::min(deadlineMs, idleAwaitingOutput ? IDLE_OUTPUT_POLL_MS
                             : idleAwaitingRelease ? releaseMs
                             // Producer idle (a settled paused hold) owes nothing until a wake.
                             : pass.ownerProducerIdle
                                 ? std::chrono::duration<float, std::milli>(
                                       KODI::APPLICATION::OWNER_PRODUCER_IDLE_BOUND).count()
                             : idleAwaitingVideoAdmission ? std::min(idleFeedbackBoundMs,
                                     IDLE_OUTPUT_PROGRESS_BOUND_NS / 1'000'000.0f)
                             : pass.settledGui ? settledGuiBoundMs
                             : pass.idleAwaitingVideoSelection ? videoSelectionBoundMs
                             : feedbackBoundMs);
    const auto waitStart = std::chrono::steady_clock::now();
    const auto waitDeadline = boundDeadline(
        waitStart + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                        std::chrono::duration<float, std::milli>{remainingMs}));
    if (waitDeadline <= waitStart)
      return;
    remainingMs = std::chrono::duration<float, std::milli>(waitDeadline - waitStart).count();
    static_cast<void>(waitForWork(wakeGeneration, waitDeadline, remainingMs, false));
    if (!m_bStop && std::chrono::steady_clock::now() - waitStart > 17ms)
      CTimeUtils::UpdateFrameTime(false);
  }
}

uint64_t CApplication::BeginRenderLoopPass()
{
  // Snapshot before the pass's Process() so a wake raised during the pass ends its wait at once.
  auto* const appWakePort = m_pMsgHandling.get();
  return appWakePort ? appWakePort->WorkAvailable().Snapshot() : 0;
}

struct CApplication::NestedPausedHoldWait
{
  RenderPassOpportunity pass;
  std::optional<KODI::GUILIB::GUIProcessingObservation> gui;
};

void CApplication::RenderLoopPassRender(uint64_t pass, bool processed)
{
  // A ProcessRenderLoop() pass renders exactly like an owner pass and then waits for the same
  // event. Without the wait, a pass that presents nothing (a nonblocking frame-callback gate, or
  // a presenter waiting for video) re-runs Process()/FrameMove()/Render() back to back and the
  // modal loop never yields.
  if (m_bStop || !GetComponent<CApplicationPowerHandling>()->GetRenderGUI())
  {
    Render();
    return;
  }
  const auto result = DispatchCompatibilityRender();
  if (m_bStop)
    return;
  // Nested and render-only loops retain their previous admission scope. They do
  // not run the general owner execution dispatcher.
  if (m_pMsgHandling && !result.idleAwaitingOutput &&
      (result.frameCallbackPending || result.idlePresentPass))
    CServiceBroker::GetWinSystem()->ArmOwnerExecutionCompletion();
  // A modal dialog over paused video (the video OSD) runs this loop for as long as it is open.
  // Its settled paused hold has no output to wait for; take the owner's producer-idle wait,
  // bounded by the GUI's own animation and maintenance deadlines, instead of polling for one.
  if (const auto held = ObserveNestedPausedHoldWait(result, pass, processed))
  {
    WaitForOwnerOpportunity(&held->pass, std::chrono::steady_clock::now(),
                            KODI::UTILS::CurrentFlightApplicationIteration(), pass, nullptr,
                            nullptr, held->gui, std::nullopt, true);
    return;
  }
  WaitForOwnerOpportunity(&result, std::chrono::steady_clock::now(),
                          KODI::UTILS::CurrentFlightApplicationIteration(), pass, nullptr,
                          nullptr, std::nullopt, std::nullopt, true);
}

std::optional<CApplication::NestedPausedHoldWait> CApplication::ObserveNestedPausedHoldWait(
    const RenderPassOpportunity& compatibilityPass, uint64_t pass, bool processed)
{
  if (m_bStop || !m_pMsgHandling || !processed ||
      !(compatibilityPass.idleAwaitingOutput || compatibilityPass.idleAwaitingFeedback))
    return std::nullopt;
  auto& work = m_pMsgHandling->WorkAvailable();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto capture = CServiceBroker::GetCaptureService();
  using KODI::RENDERING::CAPTURE::CaptureContent;
  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  // The owner's own admission for retained paused video, minus the nesting and stable-OSD
  // terms that a modal dialog's loop exists to violate. The GUI terms below and the backend
  // classifier's GUI-content check stand in for them.
  const bool quietPausedVideoScope = !work.IsClosed() &&
      winSystem->UsesNativeOwnerMediaExecution() &&
      GetComponent<CApplicationPowerHandling>()->GetRenderGUI() && !m_bInitializing &&
      m_WaitingExternalCalls == 0 && CGUIWindowManager::IsRetainedVideoOsdEnabled() &&
      !winSystem->RequiresDisplayAdaptationPoll() &&
      winSystem->GetGfxContext().IsFullScreenVideo() &&
      windowManager.GetActiveWindow() == m_lastProcessedActiveWindow &&
      winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      !advanced->m_guiVisualizeDirtyRegions && !advanced->m_guiSmartRedraw &&
      appPlayer->IsPlayingVideo() && appPlayer->IsRenderingVideoLayer() &&
      appPlayer->IsPausedPlayback() && !appPlayer->IsCaching() && !appPlayer->IsInMenu() &&
      !appPlayer->GetSeekHandler().InProgress() && !windowManager.HasUnrenderedGuiChanges() &&
      !windowManager.HasPendingInvalidation() && !windowManager.HasPendingGuiPublication() &&
      (!capture || (capture->TakeActive(CaptureContent::COMPOSITE).empty() &&
                    capture->TakeActive(CaptureContent::VIDEO).empty()));
  if (!quietPausedVideoScope)
    return std::nullopt;
  auto gui = CurrentOwnerGuiObservation();
  const auto backend = winSystem->ObserveOwnerVideoWait();
  auto held = KODI::APPLICATION::DescribeNestedPausedHoldWait(
      compatibilityPass, backend, gui, processed, quietPausedVideoScope,
      !m_bStop && !work.IsClosed() && work.Snapshot() == pass);
  // Transition-keyed: log entering and leaving the nested idle only.
  if (KODI::UTILS::VideoDiagnosticControl::IsEnabled(
          KODI::UTILS::VideoDiagnosticCategory::RUNTIME) &&
      held.has_value() != m_nestedPausedHoldIdle)
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(KODI::UTILS::VideoDiagnosticCategory::RUNTIME, LOGDEBUG,
        "VULKAN-FRAME-DISPATCH NESTED_PAUSED_HOLD_IDLE iteration={} idle={} backendWork={}",
        KODI::UTILS::CurrentFlightApplicationIteration(), held.has_value(),
        static_cast<int>(backend.compatibilityWork));
  m_nestedPausedHoldIdle = held.has_value();
  if (!held)
    return std::nullopt;
  return NestedPausedHoldWait{*held, std::move(gui)};
}

bool CApplication::DispatchOwnerGuiPublication()
{
  // Produce GUI content on the application owner, not on a native callback
  // refusal. The backend still owns exact runtime and composition-mode admission.
  // Newly activated, nested and transitional windows keep compatibility servicing.
  auto* winSystem = CServiceBroker::GetWinSystem();
  auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (m_bStop || m_bInitializing || !m_pMsgHandling || m_WaitingExternalCalls != 0 ||
      !GetComponent<CApplicationPowerHandling>()->GetRenderGUI() ||
      !winSystem->UsesNativeOwnerMediaExecution() ||
      !CGUIWindowManager::IsRetainedVideoOsdEnabled() || windowManager.IsNested() ||
      winSystem->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF ||
      settings->m_guiVisualizeDirtyRegions || settings->m_guiSmartRedraw ||
      windowManager.GetActiveWindow() != m_lastProcessedActiveWindow)
    return false;

  const bool videoExpected = winSystem->GetGfxContext().IsFullScreenVideo();
  bool publicationDemand = false;
  bool subtitleWork = false;
  if (videoExpected)
  {
    // Publication is not retention: dialogs that are opening or closing and the pointer are
    // rendered as current content. Requiring the stable-OSD retention gate here sent them to
    // compatibility rendering, whose callback gate the video presenter consumes first on the
    // native video route, so their animations could never complete.
    if (!appPlayer->IsPlayingVideo() || !appPlayer->IsRenderingVideoLayer() ||
        appPlayer->IsInMenu() || !windowManager.CanPublishVideoOsdOffscreen())
      return false;
    // The independent producer must consume the same player-side subtitle
    // obligation as the compatibility path. Other player GUI work retains
    // its existing collector until it has an independent consumer.
    if (!appPlayer->CanSkipPlayerGuiPassForRetainedVideo(&subtitleWork) && !subtitleWork)
      return false;
    if (subtitleWork)
      windowManager.RequestGuiPublication();
    publicationDemand = windowManager.HasPendingGuiPublication() ||
                        windowManager.HasUnrenderedGuiChanges();
  }
  else
  {
    if (appPlayer->IsPlaying() || appPlayer->IsRenderingVideo() ||
        appPlayer->IsRenderingVideoLayer())
      return false;
    publicationDemand = windowManager.HasQualifiedGuiOnlyPublicationWork();
    if (!publicationDemand && !windowManager.CanRetainGuiOnlyWindow())
      return false;
  }

  using KODI::RENDERING::CAPTURE::CaptureContent;
  if (const auto captureService = CServiceBroker::GetCaptureService();
      captureService && (!captureService->TakeActive(CaptureContent::COMPOSITE).empty() ||
                         !captureService->TakeActive(CaptureContent::VIDEO).empty()))
    return false;

  // A clean qualified scope needs no recording transaction. The following
  // consumer still has to prove that its current publication is reusable.
  if (!publicationDemand)
    return true;

  // Coalesce repeated animation traversal at the same animation time. This is
  // not a producer rate limit: explicit publication, subtitle and invalidation
  // obligations, and a new GUI work generation, can render immediately.
  const auto guiWork = m_pMsgHandling->WorkAvailable().SnapshotGuiWork();
  const auto frameTime = CTimeUtils::GetFrameTime();
  const auto ownerObservation = CurrentOwnerGuiObservation();
  if (!subtitleWork && !windowManager.HasPendingGuiPublication() &&
      !windowManager.HasPendingInvalidation() &&
      m_lastOwnerGuiPublicationWork == guiWork && m_lastGuiRenderedFrameTime == frameTime &&
      ownerObservation && ownerObservation->HasOnlyScheduledCadence() &&
      ownerObservation->earliestDeadline == ownerObservation->animationDeadline)
    return true;

  if (!winSystem->BeginOwnerGuiPublication(videoExpected))
    return false;

  auto* renderSystem = CServiceBroker::GetRenderSystem();
  const auto disposition = winSystem->BeginGuiComposite(true);
  bool executed = false;
  if (disposition == GuiCompositeRenderDisposition::COMPOSITED)
  {
    // Target admission can request full reconstruction. Consume that request
    // before the admitted producer consumes window-manager publication demand.
    if (renderSystem->ConsumeGuiReconstructionRequest())
      windowManager.RequestGuiPublication();
    executed = windowManager.Render();
    windowManager.AfterRender();
    winSystem->ObserveGuiRenderExecution(executed);
    winSystem->EndGuiComposite();
  }
  const bool ended = renderSystem->EndRender();
  const bool reconstruction = renderSystem->ConsumeGuiReconstructionRequest();
  if (!ended || reconstruction)
    windowManager.RequestGuiPublication();
  if (executed && ended && !reconstruction)
  {
    m_lastRenderTime = std::chrono::steady_clock::now();
    m_lastGuiRenderedFrameTime = frameTime;
    m_lastOwnerGuiPublicationWork = guiWork;
    m_lastStartupGuiFrame.reset();
    // A completed publication is a GUI frame: count it, so GUI FPS reports how often the
    // interface is redrawn on the producer route as well as the compatibility route.
    CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetSystemInfoProvider().UpdateFPS();
    // The publication is not a presented frame. Do not advance the display
    // clock, service capture taps, run RenderEx or call Flip here.
  }
  // A considered owner scope is not proof of a completed publication or
  // native presentation. The consumer checks the current backend identity.
  return ended;
}

CApplication::RenderPassOpportunity CApplication::DispatchOwnerRenderWork(
    bool notificationDriven, bool deadlineWorkAttempted, bool nativeProgressed,
    bool selectedPublication)
{
  if (m_bStop)
    return {};
  auto* const appWakePort = m_pMsgHandling.get();
  const auto ownerObservation = CurrentOwnerGuiObservation();
  // Accepted execution, renderer retirement and video preparation were serviced at the
  // owner-media boundary, independently of GUI-render permission. Publication remains separate.
  // GUI production has its own owner opportunity, regardless of whether
  // the following compatibility pass obtains native presentation permission.
  const bool ownerGuiConsidered = !m_bStop && DispatchOwnerGuiPublication();
  // Reobserve after media, execution and GUI production. An already attempted
  // deadline is not permission to issue a second native transaction in this pass.
  // An unheld ready output may use the latest completed compatible publication;
  // backend transaction authority, not a quiet-GUI witness, decides admission.
  if (notificationDriven && !deadlineWorkAttempted && !m_bStop)
  {
    bool presentationProgressed = false;
    static_cast<void>(DispatchOwnerPresentationWork(true, &presentationProgressed));
    nativeProgressed = nativeProgressed || presentationProgressed;
  }
  if (!m_bStop)
  {
    // Admit waiting only from a fresh, positive backend obligation or a
    // physically settled ordinary GUI publication. Unknown states retain
    // compatibility rendering; a producer attempt alone is not authority.
    // Native lifecycle work has a distinct owner entry. If it grants the
    // existing rendering gate, consume it immediately below rather than
    // querying the callback twice or entering another independent presenter.
    std::optional<bool> ownerLifecycle;
    // Non-native/nested/closed-port scopes and unresolved GUI work retain their
    // own compatibility collector. Ordinary native video replaces this reason
    // with the backend's actual current obligation below.
    auto compatibilityWork = OwnerCompatibilityWork::SCOPED_RENDERING;
    if (notificationDriven && !appWakePort->WorkAvailable().IsClosed() &&
        !CServiceBroker::GetGUI()->GetWindowManager().IsNested())
      ownerLifecycle = CServiceBroker::GetWinSystem()->DispatchOwnerRuntimeLifecycle();
    if (ownerLifecycle.has_value())
      compatibilityWork = OwnerCompatibilityWork::RUNTIME_LIFECYCLE;
    std::optional<RenderPassOpportunity> ownerPass;
    bool qualifiedVideoRenderScope = false;
    if (!ownerLifecycle && notificationDriven && !appWakePort->WorkAvailable().IsClosed())
    {
      auto& work = appWakePort->WorkAvailable();
      const auto observed = work.Snapshot();
      auto* const winSystem = CServiceBroker::GetWinSystem();
      auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
      const auto appPlayer = GetComponent<CApplicationPlayer>();
      const auto capture = CServiceBroker::GetCaptureService();
      using KODI::RENDERING::CAPTURE::CaptureContent;
      if (GetComponent<CApplicationPowerHandling>()->GetRenderGUI() &&
          !m_bInitializing && m_WaitingExternalCalls == 0 &&
          CGUIWindowManager::IsRetainedVideoOsdEnabled() &&
          !winSystem->RequiresDisplayAdaptationPoll() &&
          !windowManager.IsNested() && winSystem->GetGfxContext().IsFullScreenVideo() &&
          windowManager.GetActiveWindow() == m_lastProcessedActiveWindow &&
          windowManager.HasStableVideoOsd(true, appPlayer->IsPausedPlayback()) &&
          winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
          !CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiVisualizeDirtyRegions &&
          !CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw &&
          appPlayer->IsPlayingVideo() && appPlayer->IsRenderingVideoLayer() &&
          // A paused player is admitted as well: the backend wait classifier keeps
          // compatibility service for every paused pass except an exact, settled hold.
          (appPlayer->IsPausedPlayback() || appPlayer->GetPlaySpeed() == 1.0f) &&
          !appPlayer->IsCaching() && !appPlayer->IsInMenu() &&
          !appPlayer->GetSeekHandler().InProgress() &&
          !windowManager.HasUnrenderedGuiChanges() && !windowManager.HasPendingInvalidation() &&
          !windowManager.HasPendingGuiPublication() &&
          appPlayer->CanSkipPlayerGuiPassForRetainedVideo() &&
          (!capture || (capture->TakeActive(CaptureContent::COMPOSITE).empty() &&
                        capture->TakeActive(CaptureContent::VIDEO).empty())))
      {
        compatibilityWork = OwnerCompatibilityWork::GUI_PUBLICATION;
        if (CServiceBroker::GetRenderSystem()->ConsumeGuiReconstructionRequest())
          windowManager.RequestGuiPublication();
        else
        {
          qualifiedVideoRenderScope = ownerGuiConsidered;
          // A successful due selection can publish a new exact source and its latch
          // before composition has been admitted. Continue that source here, after
          // media and GUI servicing, rather than requiring an empty owner pass to
          // rediscover the composition obligation. This is not another selection
          // or native presentation opportunity; the backend revalidates the input.
          if (selectedPublication && ownerGuiConsidered &&
              KODI::APPLICATION::CanContinueOwnerSelectedComposition(
                  selectedPublication, ownerGuiConsidered,
                  !m_bStop && !work.IsClosed() && observed == work.Snapshot(),
                  winSystem->GetOwnerPresentationDeadlines(), GetApplicationMaintenanceDeadline(),
                  std::chrono::steady_clock::now()))
          {
            const bool accepted = winSystem->ProgressOwnerVideoComposition(true);
            nativeProgressed = nativeProgressed || accepted;
            // A fused selected output may already be complete. Establish its
            // future latch hold now, before observing the wait, without a second
            // selection, GPU submission or native presentation opportunity.
            const bool releaseHeld = accepted && !m_bStop && !work.IsClosed() &&
                observed == work.Snapshot() && winSystem->ProgressOwnerSelectedVideoReleaseHold();
            KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                "VULKAN-FRAME-DISPATCH OWNER_SELECTED_COMPOSITION_CONTINUATION iteration={} accepted={} releaseHeld={}",
                KODI::UTILS::CurrentFlightApplicationIteration(), accepted, releaseHeld);
          }
          const auto videoWait = winSystem->ObserveOwnerVideoWait();
          if (ownerGuiConsidered)
            compatibilityWork = videoWait.compatibilityWork;
          const auto now = std::chrono::steady_clock::now();
          bool currentWork = !m_bStop && !work.IsClosed() && observed == work.Snapshot();
          // An independent producer must have considered the GUI scope before
          // a settled video tuple can replace the compatibility collector.
          auto qualifiedWait = videoWait;
          if (!ownerGuiConsidered)
          {
            qualifiedWait.producerIdle = false;
            qualifiedWait.retry = OwnerVideoRetry::NONE;
          }
          bool backendObligationObserved = qualifiedWait.producerIdle ||
              qualifiedWait.retry != OwnerVideoRetry::NONE ||
              qualifiedWait.deadlines.videoSelection || qualifiedWait.deadlines.presentationRelease;
          ownerPass = KODI::APPLICATION::DescribeOwnerVideoWait(qualifiedWait, now, currentWork);
          // A live physical receipt does not prevent preparation of the exact
          // queued producer. Only the positively admitted preparation transaction
          // can replace compatibility; retain the existing output wait and its
          // ordinary GPU observer/feedback continuation.
          if (!ownerPass && currentWork && ownerGuiConsidered &&
              compatibilityWork == OwnerCompatibilityWork::FRAME_GRAPH &&
              winSystem->ProgressOwnerQueuedPreparationForFeedbackWait())
          {
            const auto currentDeadlines = winSystem->GetOwnerPresentationDeadlines();
            if (!m_bStop && !work.IsClosed() && observed == work.Snapshot() &&
                !currentDeadlines.presentationRelease && !currentDeadlines.videoSelection)
            {
              OwnerPresentationReadiness readiness;
              readiness.steadyStateIdle = true;
              ownerPass = KODI::APPLICATION::DescribeOwnerRenderPass(readiness);
            }
          }
          currentWork = !m_bStop && !work.IsClosed() && observed == work.Snapshot();
          const auto outstanding = winSystem->GetOwnerPresentationDeadlines();
          if (!ownerPass && currentWork && !outstanding.presentationRelease &&
              !outstanding.videoSelection && winSystem->ObserveOwnerFrameExecutionBlocked())
          {
            OwnerPresentationReadiness readiness;
            readiness.steadyStateIdle = true;
            readiness.sdrExecutionOutstanding = true;
            ownerPass = KODI::APPLICATION::DescribeOwnerRenderPass(readiness);
            ownerPass->ownerExecutionBlocked = true;
          }
          if (!ownerPass && currentWork && ownerGuiConsidered)
          {
            // The independent native presenter may already have armed this exact
            // callback. Do not re-enter the compatibility gate just to refuse it.
            const auto callback = winSystem->ObserveOwnerVideoCallbackWait();
            backendObligationObserved |= callback != 0;
            const auto currentDeadlines = winSystem->GetOwnerPresentationDeadlines();
            ownerPass = KODI::APPLICATION::DescribeOwnerCallbackWait(
                callback, currentDeadlines, std::chrono::steady_clock::now(),
                !m_bStop && !work.IsClosed() && observed == work.Snapshot());
          }
          // An exact native scheduler/release retry is not a draw obligation.
          // A current callback retains priority when it can pace native issue.
          if (!ownerPass && !m_bStop && !work.IsClosed() && ownerGuiConsidered)
            ownerPass = KODI::APPLICATION::DescribeOwnerVideoRetry(
                qualifiedWait, observed == work.Snapshot());
          // Exact native publication, composition admission or submitted-step
          // advancement already progressed this pass. A superseded positive wait
          // observation likewise needs fresh dispatch, not a draw. Unknown runtime
          // obligations keep compatibility service.
          if (!ownerPass && !m_bStop && !work.IsClosed())
            ownerPass = KODI::APPLICATION::DescribeOwnerReobserve(
                ownerGuiConsidered, ownerLifecycle, observed == work.Snapshot(),
                backendObligationObserved, nativeProgressed);
        }
      }
      else if (ownerGuiConsidered && GetComponent<CApplicationPowerHandling>()->GetRenderGUI() &&
               !winSystem->RequiresDisplayAdaptationPoll() && !windowManager.IsNested() &&
               !winSystem->GetGfxContext().IsFullScreenVideo() &&
               !appPlayer->IsPlaying() && !appPlayer->IsRenderingVideo() &&
               !appPlayer->IsRenderingVideoLayer() && !m_deferredStartupVideoPlayback &&
               !GetComponent<CApplicationPowerHandling>()->IsInScreenSaver() &&
               !GetComponent<CApplicationPowerHandling>()->IsDPMSActive() &&
               m_WaitingExternalCalls == 0 && !m_pInertialScrollingHandler->IsScrolling() &&
               !CGUIDialogKaiToast::HasPendingNotifications() &&
               ownerObservation && !ownerObservation->skippedOrNestedTraversal &&
               windowManager.GetActiveWindow() == m_lastProcessedActiveWindow &&
               windowManager.CanRetainGuiOnlyWindow() &&
               (!capture || (capture->TakeActive(CaptureContent::COMPOSITE).empty() &&
                             capture->TakeActive(CaptureContent::VIDEO).empty())))
      {
        compatibilityWork = OwnerCompatibilityWork::GUI_PUBLICATION;
        if (CServiceBroker::GetRenderSystem()->ConsumeGuiReconstructionRequest())
          windowManager.RequestGuiPublication();
        else
        {
          // A completed GUI output needs presentation, not another producer
          // traversal. This admission is independent of future animation cadence.
          const auto presentation = !m_bStop && !work.IsClosed() && observed == work.Snapshot()
              ? winSystem->ProgressOwnerGuiPresentation()
              : OwnerGuiPresentationResult::NOT_APPLICABLE;
          if (presentation == OwnerGuiPresentationResult::PRESENTED)
          {
            ownerPass = KODI::APPLICATION::DescribeOwnerRenderPass(
                winSystem->ConsumeOwnerPresentationReadiness());
            if (ownerPass->frameCallbackPending)
              ownerPass->pendingFrameCallbackIdentity =
                  winSystem->PendingFrameCallbackDiagnosticIdentity();
          }
          else if (presentation == OwnerGuiPresentationResult::CALLBACK_REFUSED ||
                   presentation == OwnerGuiPresentationResult::RENDER_ADMITTED)
          {
            // The native lifecycle gate was already observed. The existing
            // compatibility boundary consumes this result without another query.
            ownerLifecycle = presentation == OwnerGuiPresentationResult::RENDER_ADMITTED;
            compatibilityWork = OwnerCompatibilityWork::RUNTIME_LIFECYCLE;
          }
          else if (!ownerObservation->requiresCadence)
          {
            const bool settled = winSystem->ObserveOwnerSettledGui();
            const auto now = std::chrono::steady_clock::now();
            const bool currentGui = work.SnapshotGuiWork() == m_guiWorkAtPassStart &&
                !windowManager.HasUnrenderedGuiChanges() && !windowManager.HasPendingInvalidation() &&
                !windowManager.HasPendingGuiPublication() &&
                (!ownerObservation->earliestDeadline || *ownerObservation->earliestDeadline > now) &&
                (!ownerObservation->animationDeadline || *ownerObservation->animationDeadline > now);
            // Work serviced earlier in this iteration is not new rendering demand.
            // Preserve the original generation for the wait, not for admission.
            ownerPass = KODI::APPLICATION::DescribeOwnerSettledGuiWait(
                settled, currentGui, !m_bStop && !work.IsClosed() && observed == work.Snapshot());
          }
        }
      }
    }
    if (ownerPass)
    {
      // Preserve the non-rendering housekeeping that previously rode on
      // the ordinary pass. No additional Flip, RenderEx or GPU scope.
      const auto appPlayer = GetComponent<CApplicationPlayer>();
      if ((!appPlayer->IsExternalPlaying() || m_AppFocused) &&
          CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() &&
          !appPlayer->IsPausedPlayback())
        GetComponent<CApplicationPowerHandling>()->ResetScreenSaver();
      ResetOwnerGuiInfoCache();
      CTimeUtils::UpdateFrameTime(false);
      return *ownerPass;
    }
    // A consumed callback refusal is a wait, not admission to the legacy
    // collector. Preserve its identity and do not query the gate again.
    if (ownerLifecycle == std::optional<bool>{false})
    {
      // A refused pass is still a pass of the loop: the GUI frame clock advances as it does
      // for owner passes, so animations progress while the callback belongs to video.
      CTimeUtils::UpdateFrameTime(false);
      auto pass = KODI::APPLICATION::DescribeOwnerRenderPass(
          {}, false, KODI::APPLICATION::OwnerRenderBoundary::CALLBACK_GATE);
      pass.pendingFrameCallbackIdentity =
          CServiceBroker::GetWinSystem()->PendingFrameCallbackDiagnosticIdentity();
      return pass;
    }
    if (KODI::APPLICATION::ShouldDispatchOwnerCompatibility(compatibilityWork, ownerLifecycle))
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
          "VULKAN-FRAME-DISPATCH OWNER_COMPATIBILITY iteration={} lifecycle={} work={}",
          KODI::UTILS::CurrentFlightApplicationIteration(), ownerLifecycle.has_value(),
          static_cast<int>(compatibilityWork));
      auto pass = DispatchCompatibilityRender(ownerGuiConsidered, ownerLifecycle, !notificationDriven);
      // Compatibility may have accepted a new PQ output after the early wait
      // observation. Reobserve once, before the outer pass arms completion.
      // Keep lifecycle, callback, nested and dirty GUI scopes conservative.
      if (qualifiedVideoRenderScope && !ownerLifecycle.has_value() && !m_bStop &&
          !appWakePort->WorkAvailable().IsClosed() &&
          KODI::APPLICATION::CanReobserveFeedbackAfterOutputFallback(pass, {}, true, false))
      {
        auto* const winSystem = CServiceBroker::GetWinSystem();
        auto& work = appWakePort->WorkAvailable();
        const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
        const auto appPlayer = GetComponent<CApplicationPlayer>();
        const auto now = std::chrono::steady_clock::now();
        const auto quiet = [&] {
          return !m_bStop && !work.IsClosed() &&
                 GetComponent<CApplicationPowerHandling>()->GetRenderGUI() &&
                 !winSystem->RequiresDisplayAdaptationPoll() &&
                 winSystem->GetGfxContext().IsFullScreenVideo() && !windowManager.IsNested() &&
                 windowManager.GetActiveWindow() == m_lastProcessedActiveWindow &&
                 windowManager.HasStableVideoOsd(true) && !windowManager.HasUnrenderedGuiChanges() &&
                 !windowManager.HasPendingInvalidation() && !windowManager.HasPendingGuiPublication() &&
                 appPlayer->IsPlayingVideo() && appPlayer->IsRenderingVideoLayer() &&
                 !appPlayer->IsPausedPlayback() && appPlayer->GetPlaySpeed() == 1.0f &&
                 !appPlayer->IsCaching() && !appPlayer->IsInMenu() &&
                 !appPlayer->GetSeekHandler().InProgress() &&
                 appPlayer->CanSkipPlayerGuiPassForRetainedVideo() &&
                 KODI::APPLICATION::CanShareNativeMediaWaitWithGuiObservation(
                     CurrentOwnerGuiObservation(), m_fullscreenGuiProcessDeadline,
                     std::chrono::steady_clock::now(),
                     m_fullscreenGuiWorkGeneration == m_guiWorkAtPassStart &&
                     work.SnapshotGuiWork() == m_fullscreenGuiWorkGeneration);
        };
        if (quiet())
        {
          const auto generation = work.Snapshot();
          const auto projected = KODI::APPLICATION::ReobserveOwnerOutputReleaseAfterRender(
              pass, winSystem->GetOwnerPresentationDeadlines(), true, now,
              [&] { return winSystem->ObserveOwnerPendingPqReleaseAfterRender(); },
              [&] { return quiet() && generation == work.Snapshot(); });
          if (projected)
          {
            pass = *projected;
            KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                "VULKAN-FRAME-DISPATCH OWNER_PQ_RELEASE_AFTER_RENDER iteration={}",
                KODI::UTILS::CurrentFlightApplicationIteration());
          }
        }
      }
      return pass;
    }
    // The backend gave a positive independent observation, but it expired or
    // was superseded before projection. Reobserve on the owner; never consume
    // legacy rendering permission to discover whether the observation changed.
    RenderPassOpportunity pass;
    pass.idlePresentPass = true;
    pass.ownerReobserve = true;
    return pass;
  }
  return {};
}

void CApplication::ResetOwnerGuiInfoCache()
{
  auto& info = CServiceBroker::GetGUI()->GetInfoManager();
  info.ResetCache();
  info.GetInfoProviders().GetGUIControlsInfoProvider().ResetContainerMovingCache();
}

std::unique_ptr<KODI::APPLICATION::GlRetainedCompositionWitness>
CApplication::ObserveGlRetainedComposition(bool requireQuietGui)
{
  using namespace KODI::VIDEO;
  const auto reject = [requireQuietGui](const char* reason)
      -> std::unique_ptr<KODI::APPLICATION::GlRetainedCompositionWitness>
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG, "GL-COMPOSITION-WITNESS result=REJECT reason={} quiet={}",
                               reason, requireQuietGui);
    return {};
  };
  auto* const win = CServiceBroker::GetWinSystem();
  auto* const render = CServiceBroker::GetRenderSystem();
  if (!win || !render || render->GetRenderBackend() != RenderBackend::OPENGL ||
      win->GetName() != "wayland" || win->UsesNativeOwnerMediaExecution() ||
      !m_pMsgHandling || m_pMsgHandling->WorkAvailable().IsClosed() || m_bInitializing ||
      !m_AppFocused || m_bStop || m_WaitingExternalCalls != 0 ||
      win->RequiresDisplayAdaptationPoll() || win->IsVideoOutputPresentationBlocked() ||
      !win->CanRetainGuiForVideo())
    return reject("backend-or-lifecycle");

  const auto player = GetComponent<CApplicationPlayer>();
  const auto power = GetComponent<CApplicationPowerHandling>();
  const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (!power->GetRenderGUI() || power->IsInScreenSaver() || power->IsDPMSActive() ||
      !CGUIWindowManager::IsRetainedVideoOsdEnabled() || windows.IsNested() ||
      windows.GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO ||
      m_lastProcessedActiveWindow != WINDOW_FULLSCREEN_VIDEO ||
      !win->GetGfxContext().IsFullScreenVideo() ||
      win->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF ||
      settings->m_guiSmartRedraw || settings->m_guiVisualizeDirtyRegions ||
      !player->IsPlayingVideo() || !player->IsRenderingVideo() || player->IsRenderingVideoLayer() ||
      player->IsPausedPlayback() || player->GetPlaySpeed() != 1.0f || player->IsCaching() ||
      player->IsInMenu() || player->GetSeekHandler().InProgress() || player->GetSubtitleVisible() ||
      player->HasVisibleOverlay() || m_pInertialScrollingHandler->IsScrolling() ||
      CGUIDialogKaiToast::HasPendingNotifications() ||
      !player->CanSkipPlayerGuiPassForRetainedVideo())
    return reject("player-or-gui-obligation");

  auto& work = m_pMsgHandling->WorkAvailable();
  const auto guiWork = work.SnapshotGuiWork();
  const auto guiWorkExceptPlayerCacheLevel = work.SnapshotGuiWorkExceptPlayerCacheLevel();
  if (!windows.CanObserveRetainedVideoComposition(false))
    return reject("gui-dialog-lifecycle");
  if (requireQuietGui && (!windows.CanObserveRetainedVideoComposition(true) ||
                          guiWork != m_guiWorkAtPassStart))
    return reject("gui-work-changed");
  using KODI::RENDERING::CAPTURE::CaptureContent;
  if (const auto capture = CServiceBroker::GetCaptureService();
      capture && (!capture->TakeActive(CaptureContent::COMPOSITE).empty() ||
                  !capture->TakeActive(CaptureContent::VIDEO).empty()))
    return reject("capture");

  const auto info = player->GetVideoPresentationInfo();
  const auto output = win->GetVideoRealizedOutputObservation();
  const auto gui = win->GetGuiCompositeParticipantSnapshot();
  const auto surface = win->GetPresentationSurfaceIdentity();
  const auto geometry = win->GetPresentationGeometry();
  if (!info.IsCurrent())
    return reject("stable-output-picture-not-current");
  if (!info.stablePresentationOutput)
    return reject(info.stablePresentationOutputRejection);
  const auto& stable = *info.stablePresentationOutput;
  if (!stable.targetBinding)
    return reject("current-target-binding");
  if (info.executionScanState.scan != VideoSourceScanType::PROGRESSIVE ||
      info.fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::NONE ||
      info.selectedFieldSample || !info.geometryPublication ||
      !info.geometryPublication->IsStructurallyValid() ||
      info.geometryPublication->frame != info.identity ||
      info.rendererCapabilities.rendererExecutionGeneration == 0)
    return reject("video-or-geometry-evidence");
  if (!surface || !surface->IsValid() || !geometry || !geometry->IsValid() ||
      !geometry->drawableGeneration || !geometry->drawableGeneration->IsValid() ||
      !output || !output->IsActive() || !output->encoding ||
      output->outputLifetimeGeneration == 0 || output->bindingGeneration == 0 ||
      !HasSameQualifiedPhysicalAuthorization(output->authorization, stable.command.authorization) ||
      win->ObserveQualifiedOutputPresentationReadiness(stable.command) !=
          QualifiedOutputPresentationReadiness::READY)
    return reject("physical-output-evidence");
  if (!gui || !gui->active || !gui->activePhysicalResourceAvailable ||
      !gui->active->resource.IsValid() || gui->preparing || gui->ready || gui->requalifying ||
      !gui->retiring.empty() || work.SnapshotGuiWork() != guiWork)
    return reject("gui-resource-evidence");

  uint64_t submission = 0;
  if (stable.nativeSubmission && IsCurrentNativePresentation(
          *stable.nativeSubmission, info.identity, info.handle,
          info.rendererCapabilities.rendererExecutionGeneration, stable.command))
    submission = stable.nativeSubmission->publicationGeneration;
  return std::make_unique<KODI::APPLICATION::GlRetainedCompositionWitness>(
      KODI::APPLICATION::GlRetainedCompositionWitness{
          stable.command, info.identity, info.handle,
          info.rendererCapabilities.rendererExecutionGeneration,
          info.geometryPublication->semantic.identity, *surface, *geometry,
          gui->active->resource, guiWork, output->outputLifetimeGeneration,
          output->bindingGeneration, output->imageDescriptionGeneration, *output->encoding,
          submission, info.workTicket, stable.targetBinding, info.compatibilitySelectionDeadline,
          guiWorkExceptPlayerCacheLevel});
}

CApplication::RenderPassOpportunity CApplication::DispatchCompatibilityRender(
    bool ownerGuiConsidered, std::optional<bool> ownerPermission, bool allowGlRetention)
{
  if (m_bStop)
    return {};
  auto* const winSystem = CServiceBroker::GetWinSystem();
  // Retain a submitted composition before acquiring a callback grant or
  // touching the default framebuffer. Compatibility media/GUI processing has
  // already run; no draw, swap, synthetic callback commit or 40 ms GL sleep.
  if (allowGlRetention && m_lastGlComposition && !ownerGuiConsidered && !ownerPermission.has_value())
  {
    auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
    auto* const render = CServiceBroker::GetRenderSystem();
    if (render && render->ConsumeGuiReconstructionRequest())
      windows.RequestGuiPublication();
    // The quiet observation checks the full GUI work generation against the
    // start of this compatibility pass and the live processed dirty state.
    // Only a cache-level-only change between passes can reuse the receipt.
    else if (const auto current = ObserveGlRetainedComposition(true);
             current && KODI::APPLICATION::CanReuseGlRetainedComposition(
                            *m_lastGlComposition, *current, true))
    {
      if (const auto deadline = KODI::APPLICATION::GlCompatibilityOwnerDeadline(
              std::chrono::steady_clock::now(), winSystem->GetGfxContext().GetFPS(),
              current->compatibilitySelectionDeadline))
      {
        GetComponent<CApplicationPowerHandling>()->ResetScreenSaver();
        ResetOwnerGuiInfoCache();
        CTimeUtils::UpdateFrameTime(false);
        RenderPassOpportunity pass;
        pass.compatibilityRetainedComposition = true;
        pass.ownerDeadline = *deadline;
        KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
            "GL-COMPATIBILITY-WAIT source={} remainingUs={}",
            current->compatibilitySelectionDeadline ? "scheduler" : "refresh",
            std::chrono::duration_cast<std::chrono::microseconds>(
                *deadline - std::chrono::steady_clock::now()).count());
        KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
            "GL-COMPOSITION-RETAINED submission={} frame={}:{}:{}",
            current->submission, current->frame.epoch, current->frame.sequence,
            current->frame.timelineGeneration);
        return pass;
      }
    }
    // Any changed or unqualified observation revokes this local witness.
    m_lastGlComposition.reset();
  }
  // Resolve the gate once. A lifecycle grant is already a consumed one-shot
  // permission; neither ordinary nor nested callers may query it again.
  if (!KODI::APPLICATION::ResolveOwnerRenderPermission(
          ownerPermission, [&] { return winSystem->PrepareRenderFrame(); }))
  {
    // RenderFrame advances the GUI frame clock after every pass. A pass refused at the
    // callback gate renders nothing but must still advance it, or Process sees the same
    // frame time and dialog animations stall for as long as the gate is refused.
    CTimeUtils::UpdateFrameTime(false);
    auto pass = KODI::APPLICATION::DescribeOwnerRenderPass(
        {}, false, KODI::APPLICATION::OwnerRenderBoundary::CALLBACK_GATE);
    pass.pendingFrameCallbackIdentity = winSystem->PendingFrameCallbackDiagnosticIdentity();
    return pass;
  }
  return RenderFrame(ownerGuiConsidered, allowGlRetention);
}

CApplication::RenderPassOpportunity CApplication::RenderFrame(bool ownerGuiConsidered,
                                                                bool allowGlRetention)
{
  KODI::UTILS::FlightDiagnosticSpan renderSpan(KODI::UTILS::FlightGuiPathReason::APPLICATION_RENDER,
                                               {m_bStop, m_skipGuiRender, 0, 0, 0, 0, 0, 0, 0});
  // do not render if we are stopped or in background
  if (m_bStop)
    return {};

  const auto describe = [](OwnerPresentationReadiness readiness, bool retainedGui,
                           KODI::APPLICATION::OwnerRenderBoundary boundary)
  {
    auto pass = KODI::APPLICATION::DescribeOwnerRenderPass(readiness, retainedGui, boundary);
    if (pass.frameCallbackPending)
    {
      if (const auto* winSystem = CServiceBroker::GetWinSystem())
        pass.pendingFrameCallbackIdentity = winSystem->PendingFrameCallbackDiagnosticIdentity();
    }
    return pass;
  };

  // Every real traversal may overwrite the default framebuffer. Only the
  // qualified swap receipt below may establish another retention witness.
  m_lastGlComposition.reset();

  // Opt-in only. This reserves the render-pass/swap correlation before GUI
  // and video rendering begin; it does not affect dirty-region or Flip logic.
  static_cast<void>(KODI::VIDEO::CPresentationCadenceTrace::BeginRenderLoop());

  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto appPower = GetComponent<CApplicationPowerHandling>();

  bool hasRendered = false;

  // Whether externalplayer is playing and we're unfocused
  bool extPlayerActive = appPlayer->IsExternalPlaying() && !m_AppFocused;

  if (!extPlayerActive && CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() &&
      !appPlayer->IsPausedPlayback())
  {
    appPower->ResetScreenSaver();
  }

  auto* renderSystem = CServiceBroker::GetRenderSystem();
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH APP_RENDER_ENTER activeWindow={} renderGUI={} "
      "playingVideo={} renderingVideo={} videoLayer={} skipGui={}",
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow(),
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>()->GetRenderGUI(),
      appPlayer->IsPlayingVideo(), appPlayer->IsRenderingVideo(),
      appPlayer->IsRenderingVideoLayer(), m_skipGuiRender);
  const bool beginRender = renderSystem->BeginRender();
  renderSpan.SetFact(0, beginRender);
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH APP_RENDER_BEGIN_RESULT success={}",
                             beginRender);
  if (!beginRender)
  {
    m_lastStartupGuiFrame.reset();
    // A refused begin ran no GUI, video or presentation pass. Only the backend knows whether it
    // is waiting in steady state; without that report, retry at once as before.
    return describe(CServiceBroker::GetWinSystem()->ConsumeOwnerPresentationReadiness(), false,
                    KODI::APPLICATION::OwnerRenderBoundary::BEGIN_REFUSED);
  }

  const bool guiEnabled = appPower->GetRenderGUI();
  const int activeWindow = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
  const bool fullscreenVideo = CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo();
  if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
          KODI::UTILS::VulkanBackgroundVideoTraceSite::APPLICATION, activeWindow,
          fullscreenVideo))
  {
    CLog::Log(LOGDEBUG,
              "VULKAN-BACKGROUND-VIDEO stage=APPLICATION window={} fullscreenVideo={} "
              "playingVideo={} renderingVideo={} backgroundVideoEligible={} guiEnabled={}",
              activeWindow, fullscreenVideo, appPlayer->IsPlayingVideo(),
              appPlayer->IsRenderingVideo(),
              appPlayer->IsPlayingVideo() && activeWindow != WINDOW_FULLSCREEN_VIDEO && guiEnabled,
              guiEnabled);
  }
  auto* winSystem = CServiceBroker::GetWinSystem();
  auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  const bool backendReconstruction = guiEnabled && renderSystem->ConsumeGuiReconstructionRequest();
  if (backendReconstruction)
    windowManager.RequestGuiPublication();
  const bool forceGuiReconstruction =
      guiEnabled && (backendReconstruction || windowManager.HasPendingGuiPublication());
  if (forceGuiReconstruction)
    m_skipGuiRender = false;

  // render gui layer
  // A window activated after this iteration's GUI processing (input and messages are handled
  // after it) has not been processed yet: its controls have no visibility or layout for this
  // frame, so rendering it now produces a frame with the window's clear and nothing drawn, shown
  // as a dark flash (or bare video under the GUI). Wait one pass; the next iteration processes
  // the window first, and the dirty state is kept until then.
  const bool activeWindowUnprocessed =
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() != m_lastProcessedActiveWindow;
  bool guiWillRender = guiEnabled && !activeWindowUnprocessed &&
                       (forceGuiReconstruction || !m_skipGuiRender);
  const bool retainedOsdEnabled = CGUIWindowManager::IsRetainedVideoOsdEnabled();
  const bool nativeVulkanRetention =
      renderSystem->GetRenderBackend() == RenderBackend::VULKAN &&
      winSystem->UsesNativeOwnerMediaExecution();
  const bool compositedGlRetention = retainedOsdEnabled &&
      renderSystem->GetRenderBackend() == RenderBackend::OPENGL &&
      winSystem->GetName() == "wayland" && !windowManager.IsNested() &&
      winSystem->CanRetainGuiForVideo();

  // Before the native VideoPlayer renderer is configured, GPU GUI completion
  // can wake this compatibility pass many times at the same GUI frame time.
  // Coalesce the GUI producer only; RenderEx, runtime progression, Flip and
  // all backend reconstruction/admission checks still have their opportunity.
  const auto startupSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const bool startupGuiScope = guiEnabled && nativeVulkanRetention && retainedOsdEnabled &&
      fullscreenVideo && activeWindow == WINDOW_FULLSCREEN_VIDEO && !activeWindowUnprocessed &&
      !m_bInitializing && m_WaitingExternalCalls == 0 && m_pMsgHandling &&
      !m_pMsgHandling->WorkAvailable().IsClosed() && !windowManager.IsNested() &&
      winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      !startupSettings->m_guiVisualizeDirtyRegions && !startupSettings->m_guiSmartRedraw &&
      appPlayer->UsesNativeOwnerMediaExecution() && appPlayer->IsPlayingVideo() &&
      !appPlayer->IsRenderingVideo() && !appPlayer->IsRenderingVideoLayer() && !appPlayer->IsInMenu();
  std::optional<KODI::APPLICATION::StartupGuiFrameWitness> startupGuiFrame;
  if (startupGuiScope)
    startupGuiFrame.emplace(activeWindow, CTimeUtils::GetFrameTime(),
                            m_pMsgHandling->WorkAvailable().SnapshotGuiWork());
  else
    m_lastStartupGuiFrame.reset();
  if (KODI::APPLICATION::CanCoalesceStartupGuiFrame(
          startupGuiFrame, m_lastStartupGuiFrame, windowManager.HasPendingInvalidation(),
          forceGuiReconstruction || windowManager.HasPendingGuiPublication()))
    guiWillRender = false;

  const char* videoGuiWorkReason = "current-video-gui-work";
  bool subtitleWork = false;
  const bool videoGuiWork = retainedOsdEnabled && [&]()
  {
    // Native Vulkan's framebuffer classification is not an obligation
    // to reconstruct the GUI image. Consult the exact player-side work
    // authority instead. A qualified GL composite can likewise separate
    // video drawing from GUI production, but retains the overlay vetoes.
    if (nativeVulkanRetention)
    {
      if (!appPlayer->CanSkipPlayerGuiPassForRetainedVideo(&subtitleWork))
      {
        videoGuiWorkReason = subtitleWork ? "subtitle-publication-required"
                                          : "player-gui-pass-required";
        return true;
      }
      // The native player has qualified the current subtitle publication.
      // Visibility or the enable switch is not itself a reconstruction obligation.
      return false;
    }
    else if (compositedGlRetention)
    {
      if (!appPlayer->CanSkipPlayerGuiPassForRetainedVideo())
      {
        videoGuiWorkReason = "player-gui-pass-required";
        return true;
      }
    }
    else if (appPlayer->IsRenderingGuiLayer())
    {
      videoGuiWorkReason = "player-gui-layer-active";
      return true;
    }
    if (appPlayer->HasVisibleOverlay())
    {
      videoGuiWorkReason = "player-overlay-visible";
      return true;
    }
    if (appPlayer->GetSubtitleVisible())
    {
      videoGuiWorkReason = "player-subtitles-enabled";
      return true;
    }
    return false;
  }();
  // FrameMove may have set the skip before VideoPlayer prepared the latest cue.
  // Reassert the subtitle obligation until its exact publication is complete,
  // including disappearance and failed/blocked reconstruction. Do not bypass
  // window processing, stereo qualification or backend admission.
  if (nativeVulkanRetention && subtitleWork && guiEnabled && fullscreenVideo &&
      !activeWindowUnprocessed && appPlayer->IsRenderingVideoLayer())
  {
    guiWillRender = true;
    m_skipGuiRender = false;
    if (!windowManager.HasPendingInvalidation())
      windowManager.RequestGuiPublication();
  }
  // The independent producer has already had its opportunity. Do not admit a
  // second producer just because the compatibility traversal is scheduled.
  // Revalidate the consumer against the current runtime after BeginRender;
  // replacement, reconstruction and player GUI work retain their own authority.
  const bool ownerGuiReuse = ownerGuiConsidered && nativeVulkanRetention && retainedOsdEnabled && guiEnabled &&
      !activeWindowUnprocessed && !forceGuiReconstruction && !videoGuiWork &&
      !winSystem->IsVideoOutputPresentationBlocked() &&
      !windowManager.IsNested() &&
      !CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiVisualizeDirtyRegions &&
      !CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw &&
      winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      (fullscreenVideo
           ? (appPlayer->IsRenderingVideoLayer() && !appPlayer->IsInMenu() &&
              windowManager.HasStableVideoOsd(true) && winSystem->TryBeginRetainedGuiComposite())
           : (!appPlayer->IsPlaying() && !appPlayer->IsRenderingVideo() &&
              !appPlayer->IsRenderingVideoLayer() &&
              (windowManager.CanRetainGuiOnlyWindow() ||
               windowManager.HasQualifiedGuiOnlyPublicationWork()) &&
              winSystem->TryBeginRetainedGuiOnlyComposite()));
  bool retainedGui = ownerGuiReuse && fullscreenVideo;
  GuiCompositeRenderDisposition guiCompositeDisposition = GuiCompositeRenderDisposition::DIRECT;
  KODI::UTILS::RenderEligibilityProbe probe;
  static thread_local KODI::UTILS::RenderEligibilityCounters
      osdEligibility{"retained-osd"};
  // A processed, stable fullscreen video OSD with no pending
  // producer work. Do not change modal navigation or direct GL rendering.
  using RetentionPredicate = KODI::UTILS::FlightGuiRetentionPredicate;
  if (!ownerGuiConsidered &&
      probe.Check(guiWillRender, "gui-not-scheduled", RetentionPredicate::GUI_SCHEDULED) &&
      probe.Check(!forceGuiReconstruction, "forced-reconstruction",
                  RetentionPredicate::NO_FORCED_RECONSTRUCTION) &&
      probe.Check(fullscreenVideo, "not-fullscreen-video", RetentionPredicate::FULLSCREEN_VIDEO) &&
      probe.Check(retainedOsdEnabled, "disabled", RetentionPredicate::RETENTION_ENABLED) &&
      probe.Check(appPlayer->IsRenderingVideo(), "video-not-rendering",
                  RetentionPredicate::VIDEO_RENDERING) &&
      probe.Check(!appPlayer->IsInMenu(), "player-menu", RetentionPredicate::NOT_PLAYER_MENU) &&
      probe.Check(!videoGuiWork, videoGuiWorkReason, RetentionPredicate::NO_PLAYER_GUI_WORK) &&
      // Native current publication authority supersedes the previous-pass
      // heuristic. The backend still validates reuse admission below.
      probe.Check(nativeVulkanRetention || !m_lastGuiRenderHadVideoGuiWork,
                  "previous-video-gui-work", RetentionPredicate::NO_PREVIOUS_PLAYER_GUI_WORK) &&
      probe.Check(!winSystem->IsVideoOutputPresentationBlocked(), "output-blocked",
                  RetentionPredicate::OUTPUT_NOT_BLOCKED) &&
      probe.Check(!windowManager.HasUnrenderedGuiChanges(), "unrendered-gui-changes",
                  RetentionPredicate::NO_UNRENDERED_GUI_CHANGES) &&
      probe.Check(windowManager.HasStableVideoOsd(nativeVulkanRetention || compositedGlRetention),
                  "unstable-osd",
                  RetentionPredicate::STABLE_OSD) &&
      probe.Check(winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF,
                  "stereo-active", RetentionPredicate::STEREO_OFF) &&
      probe.Check(!CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiVisualizeDirtyRegions,
                  "visualize-dirty", RetentionPredicate::DIRTY_VISUALIZATION_OFF) &&
      probe.Check(!CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw,
                  "smart-redraw", RetentionPredicate::SMART_REDRAW_OFF))
  {
    if (nativeVulkanRetention)
    {
      if (probe.Check(appPlayer->IsRenderingVideoLayer(), "not-video-layer",
                      RetentionPredicate::VIDEO_LAYER) &&
          probe.Check(winSystem->TryBeginRetainedGuiComposite(), "backend-refused",
                      RetentionPredicate::BACKEND_RETAINED_COMPOSITE))
      {
        // Native Vulkan retains its existing publication without opening
        // a GUI producer transaction. Video composition remains independent.
        guiCompositeDisposition = GuiCompositeRenderDisposition::DIRECT;
        retainedGui = true;
      }
    }
    else if (probe.Check(static_cast<bool>(winSystem->TryBeginRetainedGuiComposite()),
                         "backend-refused", RetentionPredicate::BACKEND_RETAINED_COMPOSITE))
    {
      guiCompositeDisposition = GuiCompositeRenderDisposition::COMPOSITED;
      retainedGui = true;
    }
  }
  osdEligibility.Record(ownerGuiConsidered ? (ownerGuiReuse ? "owner-reuse" : "owner-reuse-refused")
                                           : probe.Reason());
  if (!retainedGui && renderSystem->GetRenderBackend() == RenderBackend::OPENGL &&
      winSystem->GetName() == "wayland" && fullscreenVideo)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
        "GL-GUI-RETENTION result=REJECT reason={} playerGuiWork={} playerReason={} qualifiedComposite={}",
        probe.Reason(), videoGuiWork, videoGuiWorkReason, compositedGlRetention);
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        retainedGui ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_RETENTION_ELIGIBILITY),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), retainedOsdEnabled,
         probe.EvaluatedMask(), probe.PassedMask(), probe.FirstFailedPredicate(), retainedGui,
         fullscreenVideo, static_cast<uint64_t>(windowManager.GetActiveWindow()), guiWillRender,
         forceGuiReconstruction, nativeVulkanRetention});
  // A qualified settled window may retain its independently completed GUI publication.
  // Keep normal GUI processing, video progression and presentation opportunities.
  // The retention policy also covers qualified GUI-only publications.
  const auto advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();

  const bool retainedWindow =
      (ownerGuiReuse && !fullscreenVideo) ||
      (!ownerGuiConsidered && !retainedGui && guiWillRender && !forceGuiReconstruction &&
       retainedOsdEnabled &&
       nativeVulkanRetention && !fullscreenVideo && !appPlayer->IsPlaying() &&
       !appPlayer->IsRenderingVideo() && !appPlayer->IsRenderingVideoLayer() &&
       !winSystem->IsVideoOutputPresentationBlocked() &&
       winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
       !advancedSettings->m_guiVisualizeDirtyRegions && !advancedSettings->m_guiSmartRedraw &&
       windowManager.CanRetainGuiOnlyWindow() && winSystem->TryBeginRetainedGuiOnlyComposite());

  if (retainedGui || retainedWindow)
    guiWillRender = false;
  else
    guiCompositeDisposition = winSystem->BeginGuiComposite(guiWillRender);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        guiWillRender ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_REDRAW_DECISION),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), guiEnabled, forceGuiReconstruction,
         m_skipGuiRender, CServiceBroker::GetGUI()->GetWindowManager().HasDirtyRegions(), beginRender,
         appPlayer->IsRenderingVideoLayer(), appPlayer->IsPlayingVideo(),
         static_cast<uint64_t>(guiCompositeDisposition), 0, 0});
  // Target acquisition may raise a reconstruction obligation. Route it through
  // the same publication request before Render consumes the admitted target.
  // Keep the existing zero-age handling on other backends.
  const bool guiReconstructionRequested =
      guiEnabled && renderSystem->ConsumeGuiReconstructionRequest();
  if (guiReconstructionRequested && (nativeVulkanRetention || winSystem->GetBufferAge() != 0))
    windowManager.RequestGuiPublication();
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH APP_RENDER_GUI_DECISION enabled={} force={} willRender={} "
      "disposition={} retainedCleanOsd={}",
      guiEnabled, forceGuiReconstruction, guiWillRender, static_cast<int>(guiCompositeDisposition),
      retainedGui);
  const bool compositing = guiCompositeDisposition == GuiCompositeRenderDisposition::COMPOSITED;
  // A modern output contract may be authoritative before its exact GUI
  // resource is ACTIVE. Direct default-framebuffer rendering would apply
  // stale GUI semantics to the new output, so wait for the exact resource.
  const bool renderGui =
      guiWillRender && guiCompositeDisposition != GuiCompositeRenderDisposition::BLOCKED;
  bool guiRenderExecuted = false;

  if (renderGui)
  {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF)
    {
      CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::LEFT);
      guiRenderExecuted |= CServiceBroker::GetGUI()->GetWindowManager().Render();
      hasRendered |= guiRenderExecuted;

      if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode() != RenderStereoMode::MONO)
      {
        CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::RIGHT);
        guiRenderExecuted |= CServiceBroker::GetGUI()->GetWindowManager().Render();
        hasRendered |= guiRenderExecuted;
      }
      CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::OFF);
    }
    else
    {
      guiRenderExecuted |= CServiceBroker::GetGUI()->GetWindowManager().Render();
      hasRendered |= guiRenderExecuted;
    }
    // execute post rendering actions (finalize window closing)
    CServiceBroker::GetGUI()->GetWindowManager().AfterRender();

    m_lastRenderTime = std::chrono::steady_clock::now();
    if (guiRenderExecuted)
    {
      m_lastGuiRenderedFrameTime = CTimeUtils::GetFrameTime();
      m_lastOwnerGuiPublicationWork.reset();
      m_lastGuiRenderHadVideoGuiWork = videoGuiWork;
    }
  }

  if (compositing)
  {
    CServiceBroker::GetWinSystem()->ObserveGuiRenderExecution(guiRenderExecuted);
    CServiceBroker::GetWinSystem()->EndGuiComposite();
  }
  // render video layer
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                             "VULKAN-FRAME-DISPATCH APP_RENDER_VIDEO_DISPATCH activeWindow={} "
                             "renderingVideo={} videoLayer={} guiExecuted={}",
                             CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow(),
                             appPlayer->IsRenderingVideo(), appPlayer->IsRenderingVideoLayer(),
                             guiRenderExecuted);
  CServiceBroker::GetGUI()->GetWindowManager().RenderEx();

  // RenderEx() is outside CGUIWindowManager::Render(), so its writes are not
  // represented by the GUI dirty-region hasRendered result above. A renderer
  // without a separate video plane draws this pass into Kodi's main/default
  // framebuffer and therefore requires a real buffer presentation even when
  // the GUI itself was clean. Without this accounting Wayland receives
  // rendered=false, skips eglSwapBuffers(), and the GL render system takes its
  // 40 ms idle sleep despite a freshly rendered video frame.
  const bool videoLayer = appPlayer->IsRenderingVideoLayer();
  const bool videoRenderedToMainFramebuffer =
      guiCompositeDisposition != GuiCompositeRenderDisposition::BLOCKED &&
      appPlayer->IsRenderingVideo() && !videoLayer;
  hasRendered |= videoRenderedToMainFramebuffer;

  if (compositing)
  {
    CServiceBroker::GetWinSystem()->CompositeGui();
  }

  // serve pending requests from the finished frame, then fail any left
  // unserved. Both need a frame that really drew: on a skipped frame nothing
  // could be served, so FrameComplete would kill live requests.
  if (hasRendered)
  {
    ServiceCaptureTaps();
    if (const auto captureService = CServiceBroker::GetCaptureService())
      captureService->FrameComplete();
  }

  const bool endRender = renderSystem->EndRender();
  renderSpan.SetResult(endRender ? 1 : 0);
  renderSpan.SetFact(1, guiWillRender);
  renderSpan.SetFact(2, guiRenderExecuted);
  renderSpan.SetFact(3, hasRendered);
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                              "VULKAN-FRAME-DISPATCH APP_RENDER_EXIT success={} hasRendered={}",
                              endRender, hasRendered);
  const bool endGuiReconstructionRequested = renderSystem->ConsumeGuiReconstructionRequest();
  if (endGuiReconstructionRequested)
    windowManager.RequestGuiPublication();

  // A target-local reconstruction obligation handed to the window manager
  // before Render() is consumed by that successful recording. A late request
  // or a failed recording still requires another producer opportunity.
  m_lastStartupGuiFrame = KODI::APPLICATION::ReconcileStartupGuiFrameWitness(
      startupGuiFrame, m_lastStartupGuiFrame, endRender, guiWillRender, guiRenderExecuted,
      guiReconstructionRequested, endGuiReconstructionRequested);

  // reset our info cache - we do this at the end of Render so that it is
  // fresh for the next process(), or after a windowclose animation (where process()
  // isn't called)
  ResetOwnerGuiInfoCache();
  if (hasRendered)
    CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetSystemInfoProvider().UpdateFPS();

  KODI::VIDEO::CPresentationCadenceTrace::RecordApplicationState(appPlayer->IsRenderingVideo(),
                                                                 videoLayer, hasRendered);
  // Observe the exact composition immediately before Flip. Do not infer
  // submission from a draw, retained GUI, or an EGL callback alone.
  // A completed GUI reconstruction is also eligible to establish a new witness.
  // Requiring a second video draw with a retained GUI would discard the actual
  // submitted composition whenever a label or focus state changed.
  const bool completedGlGui = retainedGui ||
      (guiRenderExecuted && !windowManager.HasPendingGuiPublication() &&
       !windowManager.HasPendingInvalidation());
  const auto glBefore = allowGlRetention && completedGlGui && compositing && endRender &&
                                hasRendered && renderSystem->GetRenderBackend() == RenderBackend::OPENGL &&
                                winSystem->GetName() == "wayland" && !guiReconstructionRequested &&
                                !endGuiReconstructionRequested
                            ? ObserveGlRetainedComposition(false)
                            : nullptr;
  CServiceBroker::GetWinSystem()->GetGfxContext().Flip(hasRendered, videoLayer);
  if (glBefore)
  {
    auto glAfter = ObserveGlRetainedComposition(false);
    const bool adopted = glAfter &&
                         KODI::APPLICATION::CanAdoptGlRetainedComposition(*glBefore, *glAfter);
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
        "GL-COMPOSITION-WITNESS result={} before={} after={}",
        adopted ? "ADOPTED" : "NO_FRESH_EXACT_SWAP", glBefore->submission,
        glAfter ? glAfter->submission : 0);
    if (adopted)
      m_lastGlComposition = std::move(glAfter);
  }

  CTimeUtils::UpdateFrameTime(hasRendered);
  // Flip() ran the backend presentation pass. If it had nothing to present and nothing to
  // advance, say so; the owner loop decides whether and how long to wait.
  const bool retainedGuiWait = retainedGui && nativeVulkanRetention && endRender && videoLayer &&
                               !hasRendered && !guiReconstructionRequested &&
                               !endGuiReconstructionRequested &&
                               (!ownerGuiReuse || (!windowManager.HasPendingGuiPublication() &&
                                                  !windowManager.HasUnrenderedGuiChanges()));
  return describe(CServiceBroker::GetWinSystem()->ConsumeOwnerPresentationReadiness(),
                  retainedGuiWait, KODI::APPLICATION::OwnerRenderBoundary::PRESENTATION_PASS);
}

bool CApplication::OnAction(const CAction& action)
{
  if (action.GetID() == ACTION_STOP)
    CancelPendingPlaybackMimePreparation();
  // special case for switching between GUI & fullscreen mode.
  if (action.GetID() == ACTION_SHOW_GUI)
  { // Switch to fullscreen mode if we can
    CGUIComponent* gui = CServiceBroker::GetGUI();
    if (gui)
    {
      if (gui->GetWindowManager().SwitchToFullScreen())
      {
        GetComponent<CApplicationPowerHandling>()->m_navigationTimer.StartZero();
        return true;
      }
    }
  }

  const auto appPlayer = GetComponent<CApplicationPlayer>();

  if (action.GetID() == ACTION_TOGGLE_FULLSCREEN)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().ToggleFullScreen();
    appPlayer->TriggerUpdateResolution();
    return true;
  }

  if (action.IsMouse())
    CServiceBroker::GetInputManager().SetMouseActive(true);

  if (action.GetID() == ACTION_CREATE_EPISODE_BOOKMARK)
  {
    CGUIDialogVideoBookmarks::OnAddEpisodeBookmark();
  }
  if (action.GetID() == ACTION_CREATE_BOOKMARK)
  {
    CGUIDialogVideoBookmarks::OnAddBookmark();
  }

  // The action PLAYPAUSE behaves as ACTION_PAUSE if we are currently
  // playing or ACTION_PLAYER_PLAY if we are seeking (FF/RW) or not playing.
  if (action.GetID() == ACTION_PLAYER_PLAYPAUSE)
  {
    CSlideShowDelegator& slideShow = CServiceBroker::GetSlideShowDelegator();
    if ((appPlayer->IsPlaying() && appPlayer->GetPlaySpeed() == 1) ||
        (slideShow.InSlideShow() && !slideShow.IsPaused()))
      return OnAction(CAction(ACTION_PAUSE));
    else
      return OnAction(CAction(ACTION_PLAYER_PLAY));
  }

  //if the action would start or stop inertial scrolling
  //by gesture - bypass the normal OnAction handler of current window
  if (!m_pInertialScrollingHandler->CheckForInertialScrolling(&action))
  {
    // in normal case
    // just pass the action to the current window and let it handle it
    if (CServiceBroker::GetGUI()->GetWindowManager().OnAction(action))
    {
      GetComponent<CApplicationPowerHandling>()->ResetNavigationTimer();
      return true;
    }
  }

  // handle extra global presses

  // notify action listeners
  if (GetComponent<CApplicationActionListeners>()->NotifyActionListeners(action))
    return true;

  // screenshot : take a screenshot :)
  if (action.GetID() == ACTION_TAKE_SCREENSHOT)
  {
    CScreenShot::TakeScreenshot();
    return true;
  }
  // Display HDR : toggle HDR on/off
  if (action.GetID() == ACTION_HDR_TOGGLE)
  {
    // Only enables manual HDR toggle if no video is playing or auto HDR switch is disabled
    if (appPlayer->IsPlayingVideo() && CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled())
      return true;

    HDR_STATUS hdrStatus = CServiceBroker::GetWinSystem()->ToggleHDR();

    if (hdrStatus == HDR_STATUS::HDR_OFF)
    {
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(34220),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(34221));
    }
    else if (hdrStatus == HDR_STATUS::HDR_ON)
    {
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(34220),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(34222));
    }
    return true;
  }
  // Tone Mapping : switch to next tone map method
  if (action.GetID() == ACTION_CYCLE_TONEMAP_METHOD)
  {
    // On compatibility backends retain the legacy shortcut rule. On modern Wayland,
    // permission to switch the physical HDR mode is independent of tone mapping policy.
    auto* winSystem = CServiceBroker::GetWinSystem();
    if (!winSystem->UsesCompositorManagedHdrOutput() && winSystem->IsHDRDisplaySettingEnabled())
      return true;

    if (appPlayer->IsPlayingVideo())
    {
      CVideoSettings vs = appPlayer->GetVideoSettings();
      vs.m_ToneMapMethod = static_cast<ETONEMAPMETHOD>(static_cast<int>(vs.m_ToneMapMethod) + 1);
      if (vs.m_ToneMapMethod >= VS_TONEMAPMETHOD_MAX)
        vs.m_ToneMapMethod =
            static_cast<ETONEMAPMETHOD>(static_cast<int>(VS_TONEMAPMETHOD_OFF) + 1);

      appPlayer->SetVideoSettings(vs);

      int code = 0;
      switch (vs.m_ToneMapMethod)
      {
        case VS_TONEMAPMETHOD_REINHARD:
          code = 36555;
          break;
        case VS_TONEMAPMETHOD_ACES:
          code = 36557;
          break;
        case VS_TONEMAPMETHOD_HABLE:
          code = 36558;
          break;
        case VS_TONEMAPMETHOD_SPLINE:
          code = 36647;
          break;
        case VS_TONEMAPMETHOD_BT2390:
          code = 36648;
          break;
        default:
          throw std::logic_error("Tonemapping method not found. Did you forget to add a mapping?");
      }
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(34224),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(code), 1000, false, 500);
    }
    return true;
  }
  // built in functions : execute the built-in
  if (action.GetID() == ACTION_BUILT_IN_FUNCTION)
  {
    if (!CBuiltins::GetInstance().IsSystemPowerdownCommand(action.GetName()) ||
        CServiceBroker::GetPVRManager().Get<PVR::GUI::PowerManagement>().CanSystemPowerdown())
    {
      CBuiltins::GetInstance().Execute(action.GetName());
      GetComponent<CApplicationPowerHandling>()->ResetNavigationTimer();
    }
    return true;
  }

  // reload keymaps
  if (action.GetID() == ACTION_RELOAD_KEYMAPS)
    CServiceBroker::GetInputManager().ReloadKeymaps();

  // show info : Shows the current video or song information
  if (action.GetID() == ACTION_SHOW_INFO)
  {
    CServiceBroker::GetGUI()
        ->GetInfoManager()
        .GetInfoProviders()
        .GetPlayerInfoProvider()
        .ToggleShowInfo();
    return true;
  }

  if (action.GetID() == ACTION_SET_RATING && appPlayer->IsPlayingAudio())
  {
    int userrating =
        MUSIC_UTILS::ShowSelectRatingDialog(m_itemCurrentFile->GetMusicInfoTag()->GetUserrating());
    if (userrating < 0) // Nothing selected, so user rating unchanged
      return true;
    userrating = std::min(userrating, 10);
    if (userrating != m_itemCurrentFile->GetMusicInfoTag()->GetUserrating())
    {
      m_itemCurrentFile->GetMusicInfoTag()->SetUserrating(userrating);
      // Mirror changes to GUI item
      CServiceBroker::GetGUI()->GetInfoManager().SetCurrentItem(*m_itemCurrentFile);

      // Asynchronously update song userrating in music library
      MUSIC_UTILS::UpdateSongRatingJob(m_itemCurrentFile, userrating);

      // Tell all windows (e.g. playlistplayer, media windows) to update the fileitem
      CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0, m_itemCurrentFile);
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);
    }
    return true;
  }

  else if ((action.GetID() == ACTION_INCREASE_RATING || action.GetID() == ACTION_DECREASE_RATING) &&
           appPlayer->IsPlayingAudio())
  {
    int userrating = m_itemCurrentFile->GetMusicInfoTag()->GetUserrating();
    bool needsUpdate(false);
    if (userrating > 0 && action.GetID() == ACTION_DECREASE_RATING)
    {
      m_itemCurrentFile->GetMusicInfoTag()->SetUserrating(userrating - 1);
      needsUpdate = true;
    }
    else if (userrating < 10 && action.GetID() == ACTION_INCREASE_RATING)
    {
      m_itemCurrentFile->GetMusicInfoTag()->SetUserrating(userrating + 1);
      needsUpdate = true;
    }
    if (needsUpdate)
    {
      // Mirror changes to current GUI item
      CServiceBroker::GetGUI()->GetInfoManager().SetCurrentItem(*m_itemCurrentFile);

      // Asynchronously update song userrating in music library
      MUSIC_UTILS::UpdateSongRatingJob(m_itemCurrentFile,
                                       m_itemCurrentFile->GetMusicInfoTag()->GetUserrating());

      // send a message to all windows to tell them to update the fileitem (eg playlistplayer, media windows)
      CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0, m_itemCurrentFile);
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);
    }

    return true;
  }
  else if ((action.GetID() == ACTION_INCREASE_RATING || action.GetID() == ACTION_DECREASE_RATING) &&
           appPlayer->IsPlayingVideo())
  {
    int rating = m_itemCurrentFile->GetVideoInfoTag()->m_iUserRating;
    bool needsUpdate(false);
    if (rating > 1 && action.GetID() == ACTION_DECREASE_RATING)
    {
      m_itemCurrentFile->GetVideoInfoTag()->m_iUserRating = rating - 1;
      needsUpdate = true;
    }
    else if (rating < 10 && action.GetID() == ACTION_INCREASE_RATING)
    {
      m_itemCurrentFile->GetVideoInfoTag()->m_iUserRating = rating + 1;
      needsUpdate = true;
    }
    if (needsUpdate)
    {
      // Mirror changes to GUI item
      CServiceBroker::GetGUI()->GetInfoManager().SetCurrentItem(*m_itemCurrentFile);

      CVideoDatabase db;
      if (db.Open())
      {
        db.SetVideoUserRating(m_itemCurrentFile->GetVideoInfoTag()->m_iDbId,
                              m_itemCurrentFile->GetVideoInfoTag()->m_iUserRating,
                              m_itemCurrentFile->GetVideoInfoTag()->m_type);
        db.Close();
      }
      // send a message to all windows to tell them to update the fileitem (eg playlistplayer, media windows)
      CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0, m_itemCurrentFile);
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);
    }
    return true;
  }

  // Now check with the playlist player if action can be handled.
  // In case of ACTION_PREV_ITEM, we only allow the playlist player to take it if we're less than ACTION_PREV_ITEM_THRESHOLD seconds into playback.
  if (!(action.GetID() == ACTION_PREV_ITEM && appPlayer->CanSeek() &&
        GetTime() > ACTION_PREV_ITEM_THRESHOLD))
  {
    if (CServiceBroker::GetPlaylistPlayer().OnAction(action))
      return true;
  }

  // Now check with the player if action can be handled.
  bool bIsPlayingPVRChannel =
      (CServiceBroker::GetPVRManager().IsStarted() && CurrentFileItem().IsPVRChannel());

  bool bNotifyPlayer = false;
  if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO)
    bNotifyPlayer = true;
  else if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_GAME)
    bNotifyPlayer = true;
  else if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_VISUALISATION &&
           bIsPlayingPVRChannel)
    bNotifyPlayer = true;
  else if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() ==
               WINDOW_DIALOG_VIDEO_OSD ||
           (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() ==
                WINDOW_DIALOG_MUSIC_OSD &&
            bIsPlayingPVRChannel))
  {
    switch (action.GetID())
    {
      case ACTION_NEXT_ITEM:
      case ACTION_PREV_ITEM:
      case ACTION_CHANNEL_UP:
      case ACTION_CHANNEL_DOWN:
        bNotifyPlayer = true;
        break;
      default:
        break;
    }
  }
  else if (action.GetID() == ACTION_STOP)
    bNotifyPlayer = true;

  if (bNotifyPlayer)
  {
    if (appPlayer->OnAction(action))
      return true;
  }

  // stop : stops playing current audio song
  if (action.GetID() == ACTION_STOP)
  {
    StopPlaying();
    return true;
  }

  // In case the playlist player nor the player didn't handle PREV_ITEM, because we are past the ACTION_PREV_ITEM_THRESHOLD secs limit.
  // If so, we just jump to the start of the track.
  if (action.GetID() == ACTION_PREV_ITEM && appPlayer->CanSeek())
  {
    SeekTime(0);
    appPlayer->SetPlaySpeed(1);
    return true;
  }

  // forward action to graphic context and see if it can handle it
  if (CServiceBroker::GetGUI()->GetStereoscopicsManager().OnAction(action))
    return true;

  if (appPlayer->IsPlaying())
  {
    const auto recordUserPause =
        [&](KODI::UTILS::FlightEvent event, bool wasPaused, float speedBefore, bool desiredPaused)
    {
      std::array<uint64_t, 12> facts{};
      facts[0] = static_cast<uint64_t>(action.GetID());
      facts[1] = wasPaused;
      facts[2] = static_cast<int64_t>(speedBefore * 1000000.0f);
      facts[3] = event == KODI::UTILS::FlightEvent::ADMIT ? desiredPaused : appPlayer->IsPaused();
      if (event == KODI::UTILS::FlightEvent::STATE)
        facts[4] = static_cast<int64_t>(appPlayer->GetPlaySpeed() * 1000000.0f);
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::PLAYBACK_CONTROL, event,
                                     facts[3], action.GetID(), facts);
    };

    // forward channel switches to the player - he knows what to do
    if (action.GetID() == ACTION_CHANNEL_UP || action.GetID() == ACTION_CHANNEL_DOWN)
    {
      appPlayer->OnAction(action);
      return true;
    }

    // pause : toggle pause action
    if (action.GetID() == ACTION_PAUSE)
    {
      const bool wasPaused = appPlayer->IsPaused();
      const float speedBefore = appPlayer->GetPlaySpeed();
      recordUserPause(KODI::UTILS::FlightEvent::ADMIT, wasPaused, speedBefore, !wasPaused);
      appPlayer->Pause();
      // go back to normal play speed on unpause
      if (!appPlayer->IsPaused() && appPlayer->GetPlaySpeed() != 1)
        appPlayer->SetPlaySpeed(1);

      CGUIComponent* gui = CServiceBroker::GetGUI();
      if (gui)
        gui->GetAudioManager().Enable(appPlayer->IsPaused());
      recordUserPause(KODI::UTILS::FlightEvent::STATE, wasPaused, speedBefore, !wasPaused);
      return true;
    }
    // play: unpause or set playspeed back to normal
    if (action.GetID() == ACTION_PLAYER_PLAY)
    {
      // if currently paused - unpause
      if (appPlayer->IsPaused())
        return OnAction(CAction(ACTION_PAUSE));
      // if we do a FF/RW then go back to normal speed
      if (appPlayer->GetPlaySpeed() != 1)
        appPlayer->SetPlaySpeed(1);
      return true;
    }
    if (!appPlayer->IsPaused())
    {
      if (action.GetID() == ACTION_PLAYER_FORWARD || action.GetID() == ACTION_PLAYER_REWIND)
      {
        float playSpeed = appPlayer->GetPlaySpeed();

        if (action.GetID() == ACTION_PLAYER_REWIND && (playSpeed == 1)) // Enables Rewinding
          playSpeed *= -2;
        else if (action.GetID() == ACTION_PLAYER_REWIND &&
                 playSpeed > 1) //goes down a notch if you're FFing
          playSpeed /= 2;
        else if (action.GetID() == ACTION_PLAYER_FORWARD &&
                 playSpeed < 1) //goes up a notch if you're RWing
          playSpeed /= 2;
        else
          playSpeed *= 2;

        if (action.GetID() == ACTION_PLAYER_FORWARD &&
            playSpeed == -1) //sets iSpeed back to 1 if -1 (didn't plan for a -1)
          playSpeed = 1;
        if (playSpeed > 32 || playSpeed < -32)
          playSpeed = 1;

        appPlayer->SetPlaySpeed(playSpeed);
        return true;
      }
      else if ((action.GetAmount() || appPlayer->GetPlaySpeed() != 1) &&
               (action.GetID() == ACTION_ANALOG_REWIND || action.GetID() == ACTION_ANALOG_FORWARD))
      {
        // calculate the speed based on the amount the button is held down
        int iPower = (int)(action.GetAmount() * MAX_FFWD_SPEED + 0.5f);
        // amount can be negative, for example rewind and forward share the same axis
        iPower = std::abs(iPower);
        // returns 0 -> MAX_FFWD_SPEED
        int iSpeed = 1 << iPower;
        if (iSpeed != 1 && action.GetID() == ACTION_ANALOG_REWIND)
          iSpeed = -iSpeed;
        appPlayer->SetPlaySpeed(static_cast<float>(iSpeed));
        if (iSpeed == 1)
          CLog::Log(LOGDEBUG, "Resetting playspeed");
        return true;
      }
      else if (action.GetID() == ACTION_PLAYER_INCREASE_TEMPO)
      {
        CPlayerUtils::AdvanceTempoStep(appPlayer, TempoStepChange::INCREASE);
        return true;
      }
      else if (action.GetID() == ACTION_PLAYER_DECREASE_TEMPO)
      {
        CPlayerUtils::AdvanceTempoStep(appPlayer, TempoStepChange::DECREASE);
        return true;
      }
    }
    // allow play to unpause
    else
    {
      if (action.GetID() == ACTION_PLAYER_PLAY)
      {
        // unpause, and set the playspeed back to normal
        const bool wasPaused = appPlayer->IsPaused();
        const float speedBefore = appPlayer->GetPlaySpeed();
        recordUserPause(KODI::UTILS::FlightEvent::ADMIT, wasPaused, speedBefore, false);
        appPlayer->Pause();

        CGUIComponent* gui = CServiceBroker::GetGUI();
        if (gui)
          gui->GetAudioManager().Enable(appPlayer->IsPaused());

        appPlayer->SetPlaySpeed(1);
        recordUserPause(KODI::UTILS::FlightEvent::STATE, wasPaused, speedBefore, false);
        return true;
      }
    }
  }

  if (action.GetID() == ACTION_SWITCH_PLAYER)
  {
    const CPlayerCoreFactory& playerCoreFactory = m_ServiceManager->GetPlayerCoreFactory();

    if (appPlayer->IsPlaying())
    {
      std::vector<std::string> players;
      CFileItem item(*m_itemCurrentFile.get());
      playerCoreFactory.GetPlayers(item, players);
      std::string player = playerCoreFactory.SelectPlayerDialog(players);
      if (!player.empty())
      {
        item.SetStartOffset(CUtil::ConvertSecsToMilliSecs(GetTime()));
        PlayFile(item, player, true);
      }
    }
    else
    {
      std::vector<std::string> players;
      playerCoreFactory.GetRemotePlayers(players);
      std::string player = playerCoreFactory.SelectPlayerDialog(players);
      if (!player.empty())
      {
        PlayFile(CFileItem(), player, false);
      }
    }
  }

  if (CServiceBroker::GetPeripherals().OnAction(action))
    return true;

  if (action.GetID() == ACTION_MUTE)
  {
    const auto appVolume = GetComponent<CApplicationVolumeHandling>();
    appVolume->ToggleMute();
    appVolume->ShowVolumeBar(&action);
    return true;
  }

  if (action.GetID() == ACTION_TOGGLE_DIGITAL_ANALOG)
  {
    const std::shared_ptr<CSettings> settings =
        CServiceBroker::GetSettingsComponent()->GetSettings();
    bool passthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
    settings->SetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH, !passthrough);

    if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_SETTINGS_SYSTEM)
    {
      CGUIMessage msg(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_INVALID,
                      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow());
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);
    }
    return true;
  }

  // Check for global volume control
  if ((action.GetAmount() &&
       (action.GetID() == ACTION_VOLUME_UP || action.GetID() == ACTION_VOLUME_DOWN)) ||
      action.GetID() == ACTION_VOLUME_SET)
  {
    const auto appVolume = GetComponent<CApplicationVolumeHandling>();
    if (!appPlayer->IsPassthrough())
    {
      if (appVolume->IsMuted())
        appVolume->UnMute();
      float volume = appVolume->GetVolumeRatio();
      int volumesteps = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_AUDIOOUTPUT_VOLUMESTEPS);
      // sanity check
      if (volumesteps == 0)
        volumesteps = 90;

// Android has steps based on the max available volume level
#if defined(TARGET_ANDROID)
      float step = (CApplicationVolumeHandling::VOLUME_MAXIMUM -
                    CApplicationVolumeHandling::VOLUME_MINIMUM) /
                   CXBMCApp::GetMaxSystemVolume();
#else
      float step = (CApplicationVolumeHandling::VOLUME_MAXIMUM -
                    CApplicationVolumeHandling::VOLUME_MINIMUM) /
                   volumesteps;

      if (action.GetRepeat())
        step *= action.GetRepeat() * 50; // 50 fps
#endif
      if (action.GetID() == ACTION_VOLUME_UP)
        volume += action.GetAmount() * action.GetAmount() * step;
      else if (action.GetID() == ACTION_VOLUME_DOWN)
        volume -= action.GetAmount() * action.GetAmount() * step;
      else
        volume = action.GetAmount() * step;
      if (volume != appVolume->GetVolumeRatio())
        appVolume->SetVolume(volume, false);
    }
    // show visual feedback of volume or passthrough indicator
    appVolume->ShowVolumeBar(&action);
    return true;
  }

  if (action.GetID() == ACTION_GUIPROFILE_BEGIN)
  {
    CGUIControlProfiler::Instance().SetOutputFile(
        CSpecialProtocol::TranslatePath("special://home/guiprofiler.xml"));
    CGUIControlProfiler::Instance().Start();
    return true;
  }
  if (action.GetID() == ACTION_SHOW_PLAYLIST)
  {
    const PLAYLIST::Id playlistId = CServiceBroker::GetPlaylistPlayer().GetCurrentPlaylist();
    if (playlistId == PLAYLIST::Id::TYPE_VIDEO &&
        CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() != WINDOW_VIDEO_PLAYLIST)
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_VIDEO_PLAYLIST);
    }
    else if (playlistId == PLAYLIST::Id::TYPE_MUSIC &&
             CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() !=
                 WINDOW_MUSIC_PLAYLIST)
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_MUSIC_PLAYLIST);
    }
    return true;
  }
  return false;
}

int CApplication::GetMessageMask()
{
  return TMSG_MASK_APPLICATION;
}

void CApplication::OnApplicationMessage(ThreadMessage* pMsg)
{
  m_pMsgHandling->OnApplicationMessage(pMsg);
}

void CApplication::LockFrameMoveGuard(bool readOnly, std::source_location publisher)
{
  ++m_WaitingExternalCalls;
  m_externalFrameMoveAdmission.Register();
  try
  {
    KODI::APPLICATION::ExternalFrameMoveAdmission::AcquireGuard(
        m_frameMoveGuard, readOnly, [&] {
          if (auto port = CServiceBroker::GetAppPort())
            port->NotifyWorkAvailable(ApplicationWakeReason::SCRIPT_WORK, 0, 0, publisher);
        });
  }
  catch (...)
  {
    m_externalFrameMoveAdmission.Settle();
    --m_WaitingExternalCalls;
    throw;
  }
  // Acknowledge only after acquiring the guard. The owner's reacquisition
  // cannot pass this protected call, including its graphics lock acquisition.
  m_externalFrameMoveAdmission.Settle();
  try
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().lock();
  }
  catch (...)
  {
    m_frameMoveGuard.unlock();
    --m_WaitingExternalCalls;
    throw;
  }
}

bool CApplication::TryLockFrameMoveGuardForRead()
{
  // Keep the existing acquisition order. A failed try never registers a
  // waiting caller, publishes a wake, or holds either guard across fallback.
  std::unique_lock frame(m_frameMoveGuard, std::try_to_lock);
  if (!frame.owns_lock())
    return false;

  std::unique_lock graphics(CServiceBroker::GetWinSystem()->GetGfxContext(), std::try_to_lock);
  if (!graphics.owns_lock())
    return false;

  ++m_WaitingExternalCalls;
  graphics.release();
  frame.release();
  return true;
}

bool CApplication::WaitForEventWithExternalCalls(CEvent& event, std::chrono::milliseconds timeout)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  // This handoff is for the application owner only. Other callers retain
  // their existing wait and must not release any external-call ownership.
  if (!messenger || !messenger->IsProcessThread() || !winSystem)
    return event.Wait(timeout);

  return KODI::APPLICATION::WaitForEventWithExternalCalls(
      event, timeout, m_frameMoveGuard, winSystem->GetGfxContext());
}

bool CApplication::RunWithExternalCalls(const std::function<bool()>& operation)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!operation)
    return false;
  if (!messenger || !messenger->IsProcessThread() || !winSystem)
    return operation();

  return KODI::APPLICATION::WaitWithExternalCalls(
      m_frameMoveGuard, winSystem->GetGfxContext(), operation);
}

void CApplication::UnlockFrameMoveGuard()
{
  CServiceBroker::GetWinSystem()->GetGfxContext().unlock();
  m_frameMoveGuard.unlock();
  --m_WaitingExternalCalls;
}

bool CApplication::CanMaintainFullscreenGuiProcessing(CApplicationPlayer& appPlayer)
{
  const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (!m_pMsgHandling || m_bInitializing ||
      !CGUIWindowManager::IsRetainedVideoOsdEnabled() ||
      windowManager.GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO ||
      m_lastProcessedActiveWindow != WINDOW_FULLSCREEN_VIDEO ||
      !winSystem->UsesNativeOwnerMediaExecution() ||
      !winSystem->GetGfxContext().IsFullScreenVideo() ||
      winSystem->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF ||
      winSystem->IsVideoOutputPresentationBlocked() || settings->m_guiSmartRedraw ||
      settings->m_guiVisualizeDirtyRegions ||
      !appPlayer.IsPlayingVideo() || appPlayer.IsPausedPlayback() ||
      appPlayer.GetPlaySpeed() != 1.0f || !appPlayer.IsRenderingVideoLayer() ||
      appPlayer.IsCaching() || appPlayer.IsInMenu() ||
      appPlayer.GetSeekHandler().InProgress() ||
      m_pInertialScrollingHandler->IsScrolling() || m_WaitingExternalCalls != 0 ||
      CGUIDialogKaiToast::HasPendingNotifications())
    return false;

  const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin || skin->ID() != "skin.estuary" ||
      !windowManager.CanDeferFullscreenVideoProcessing())
    return false;

  // Control processing does not own subtitle publication. Media owner services
  // (or the compatibility media loop) prepare overlays and request publication
  // or invalidation. Presentation waiting qualifies the current publication separately.
  return true;
}

bool CApplication::CanMaintainIdleHomeGuiProcessing(const CApplicationPlayer& appPlayer) const
{
  const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto power = GetComponent<CApplicationPowerHandling>();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  // First qualify the ordinary built-in home scope. Unknown information still
  // carries the existing bounded maintenance deadline; never infer completeness
  // from a retained image. All window FrameMove obligations remain independent.
  return m_pMsgHandling && !m_bStop && !m_bInitializing &&
         CGUIWindowManager::IsRetainedVideoOsdEnabled() && skin && skin->ID() == "skin.estuary" &&
         windowManager.GetActiveWindow() == WINDOW_HOME &&
         m_lastProcessedActiveWindow == WINDOW_HOME && power->GetRenderGUI() &&
         !power->IsInScreenSaver() && !power->IsDPMSActive() &&
         winSystem->UsesNativeOwnerMediaExecution() && !winSystem->RequiresDisplayAdaptationPoll() &&
         !winSystem->GetGfxContext().IsFullScreenVideo() &&
         winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
         !winSystem->IsVideoOutputPresentationBlocked() && !settings->m_guiSmartRedraw &&
         !settings->m_guiVisualizeDirtyRegions && !appPlayer.IsPlaying() &&
         !appPlayer.IsRenderingVideo() && !appPlayer.IsRenderingVideoLayer() &&
         !m_deferredStartupVideoPlayback && !m_pInertialScrollingHandler->IsScrolling() &&
         m_WaitingExternalCalls == 0 && !CGUIDialogKaiToast::HasPendingNotifications() &&
         windowManager.CanRetainGuiOnlyWindow();
}

void CApplication::FrameMove(bool processEvents, bool processGUI)
{
  // Modal/render-only callers share the service order without acquiring the
  // ordinary owner's independent presentation authority.
  static_cast<void>(DispatchOwnerFrameWork(processEvents, processGUI, false));
}

bool CApplication::DispatchOwnerFrameWork(bool processEvents, bool processGUI,
                                         bool notificationDriven, bool* nativeProgressed,
                                         bool* selectedPublication)
{
  if (nativeProgressed)
    *nativeProgressed = false;
  if (selectedPublication)
    *selectedPublication = false;
  if (m_bStop)
    return false;
  m_guiProcessingDeferred = false;
  if (!notificationDriven || !processEvents || !processGUI)
  {
    ResetOwnerGuiProcessingObservation();
  }
  KODI::UTILS::FlightDiagnosticSpan frameMoveSpan(
      KODI::UTILS::FlightGuiPathReason::APPLICATION_FRAME_MOVE,
      {processEvents, processGUI, m_bStop, m_skipGuiRender, 0, 0, 0, 0, 0});
  auto& gfxContext = CServiceBroker::GetWinSystem()->GetGfxContext();
  {
    ScopedSlowFrameMoveObservation observation(frameMoveSpan.Identity(), 1, m_frameMoveGuard,
                                                gfxContext);
    DispatchOwnerInputWork(processEvents, processGUI, notificationDriven);
  }
  if (m_bStop)
    return false;
  {
    ScopedSlowFrameMoveObservation observation(frameMoveSpan.Identity(), 2, m_frameMoveGuard,
                                                gfxContext);
    DispatchOwnerGuiWork(processEvents, processGUI, notificationDriven, frameMoveSpan);
  }
  if (m_bStop)
    return false;
  {
    ScopedSlowFrameMoveObservation observation(frameMoveSpan.Identity(), 3, m_frameMoveGuard,
                                                gfxContext);
    GetComponent<CApplicationPlayer>()->FrameMove();
  }
  // Due native presentation precedes registry media servicing in the ordinary
  // owner scope. Nested callers retain their existing media service contract.
  bool deadlineWorkAttempted = false;
  {
    ScopedSlowFrameMoveObservation observation(frameMoveSpan.Identity(), 4, m_frameMoveGuard,
                                                gfxContext);
    deadlineWorkAttempted = notificationDriven && processGUI && !m_bStop &&
        DispatchOwnerPresentationWork(false, nativeProgressed, selectedPublication);
  }
  if (!m_bStop)
  {
    ScopedSlowFrameMoveObservation observation(frameMoveSpan.Identity(), 5, m_frameMoveGuard,
                                                gfxContext);
    DispatchOwnerMediaWork(notificationDriven, deadlineWorkAttempted, nativeProgressed);
  }
  return deadlineWorkAttempted;
}

void CApplication::ResetOwnerGuiProcessingObservation()
{
  m_guiProcessingObservation.reset();
  m_fullscreenGuiProcessDeadline.reset();
  m_fullscreenGuiWorkGeneration.reset();
}

std::optional<KODI::GUILIB::GUIProcessingObservation> CApplication::CurrentOwnerGuiObservation() const
{
  if (m_bStop)
    return std::nullopt;
  if (!m_guiProcessingDeferred)
    return m_guiProcessingObservation;
  if (!m_pMsgHandling)
    return std::nullopt;

  // A deferred traversal retains its actual cadence and deadlines, not an
  // invented quiet observation. Revalidate after media and lifecycle work.
  const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  if (windowManager.IsNested() ||
      windowManager.GetActiveWindow() != m_lastProcessedActiveWindow ||
      windowManager.HasDirtyRegions() || windowManager.HasUnrenderedGuiChanges())
    return std::nullopt;
  if (m_lastProcessedActiveWindow == WINDOW_HOME &&
      !CanMaintainIdleHomeGuiProcessing(*GetComponent<CApplicationPlayer>()))
    return std::nullopt;
  auto& work = m_pMsgHandling->WorkAvailable();
  if (!KODI::APPLICATION::CanReuseFullscreenGuiObservation(
          m_guiProcessingObservation, m_fullscreenGuiProcessDeadline,
          std::chrono::steady_clock::now(), !work.IsClosed(),
          m_fullscreenGuiWorkGeneration, work.SnapshotGuiWork()))
    return std::nullopt;
  return m_guiProcessingObservation;
}

void CApplication::DispatchOwnerInputWork(bool processEvents, bool processGUI,
                                          bool notificationDriven)
{
  const bool traceInput = KODI::UTILS::CAUSAL::ApplicationLatencyEnabled();
  const auto observeInput = [&](uint64_t operation, auto&& work) {
    if (!traceInput)
    {
      work();
      return;
    }
    const auto wallStart = KODI::UTILS::FlightRecorderMonotonicNowNs();
    const auto cpuStart = KODI::UTILS::CAUSAL::CpuNs();
    work();
    const auto wallEnd = KODI::UTILS::FlightRecorderMonotonicNowNs();
    if (wallEnd >= wallStart && wallEnd - wallStart >= 5000000)
    {
      const auto cpuEnd = KODI::UTILS::CAUSAL::CpuNs();
      KODI::UTILS::CAUSAL::Record(
          KODI::UTILS::CAUSAL::INPUT_SUBOPERATION, KODI::UTILS::FlightEvent::STATE, 1,
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           KODI::UTILS::CurrentFlightApplicationIteration(), operation, wallStart, wallEnd,
           cpuStart, cpuEnd >= cpuStart ? cpuEnd - cpuStart : 0,
           wallEnd - wallStart, cpuEnd, static_cast<uint64_t>(processEvents),
           static_cast<uint64_t>(processGUI), 1});
    }
  };
  // Deliver window-system events before consuming the application input queue.
  // Wayland input is transferred to that queue by MessagePump; pumping only
  // after FrameMove made each event wait for the next application iteration.
  observeInput(1, [&] { CServiceBroker::GetWinSystem()->MessagePump(); });
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  bool renderGUI = GetComponent<CApplicationPowerHandling>()->GetRenderGUI();
  if (!renderGUI || m_bStop)
  {
    ResetOwnerGuiProcessingObservation();
  }
  if (processEvents)
  {
    // currently we calculate the repeat time (ie time from last similar keypress) just global as fps
    float frameTime = m_frameTime.GetElapsedSeconds();
    m_frameTime.StartZero();
    // never set a frametime less than 2 fps to avoid problems when debugging and on breaks
    if (frameTime > 0.5f)
      frameTime = 0.5f;

    if (processGUI && renderGUI)
    {
      observeInput(2, [&] {
        std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
        // check if there are notifications to display
        CGUIDialogKaiToast* toast =
            CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogKaiToast>(
                WINDOW_DIALOG_KAI_TOAST);
        if (toast && toast->DoWork())
        {
          if (!toast->IsDialogRunning())
            toast->Open();
        }
      });
    }

    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    bool serviceInput = true;
    if (notificationDriven && m_pMsgHandling)
    {
      // MessagePump above may enqueue APP_INPUT, including coalesced pointer
      // motion. Observe after the pump and before draining either input queue.
      constexpr auto inputReasons =
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::APP_INPUT) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::WAYLAND_INPUT);
      auto& work = m_pMsgHandling->WorkAvailable();
      const auto observed = work.SnapshotFor(inputReasons);
      auto* const eventServer = CEventServer::GetInstance();
      // EventServer repeat/axis processing is not notification-complete. Keep
      // servicing it while it has pending input, including held buttons.
      const bool activeEventServer =
          eventServer && eventServer->Running() && eventServer->HasPendingInput();
      serviceInput = KODI::APPLICATION::AdmitOwnerQueueService(
          m_ownerInputServiced, observed,
          activeEventServer || m_ownerInputWindow != windowManager.GetActiveWindowOrDialog());
    }
    else
    {
      // Nested loops and other platforms retain their existing input contract.
      m_ownerInputServiced.reset();
      m_ownerInputWindow.reset();
    }
    if (serviceInput)
    {
      observeInput(3, [&] { m_pMsgHandling->HandleEvents(); });
      const int window = windowManager.GetActiveWindowOrDialog();
      if (notificationDriven)
        m_ownerInputWindow = window;
      observeInput(4, [&] { CServiceBroker::GetInputManager().Process(window, frameTime); });
    }

    if (processGUI && renderGUI)
    {
      observeInput(5, [&] { m_pInertialScrollingHandler->ProcessInertialScroll(frameTime); });
      observeInput(6, [&] { appPlayer->GetSeekHandler().FrameMove(); });
    }

    // Admit a registered external call without estimating how long it needs
    // to reach the guard. Do not wait for the whole queue to drain: the guard
    // itself serializes completion, and later arrivals publish their own wake.
    if (m_WaitingExternalCalls != 0)
    {
      if (const auto observed = m_externalFrameMoveAdmission.ObservePending())
      {
        CSingleExit exitGfx(CServiceBroker::GetWinSystem()->GetGfxContext());
        CSingleExit exitFrameMove(m_frameMoveGuard);
        observeInput(7, [&] { m_externalFrameMoveAdmission.WaitForAdmission(*observed); });
      }
    }
  }
}

void CApplication::DispatchOwnerGuiWork(bool processEvents,
                                        bool processGUI,
                                        bool notificationDriven,
                                        KODI::UTILS::FlightDiagnosticSpan& frameMoveSpan)
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const bool renderGUI = GetComponent<CApplicationPowerHandling>()->GetRenderGUI();
  if (!processGUI || !renderGUI || m_bStop)
  {
    ResetOwnerGuiProcessingObservation();
    m_guiProcessingDeferred = false;
  }

  if (processGUI && renderGUI)
  {
    m_skipGuiRender = false;

    // a new request, or a latched one-shot still awaiting service, marks the
    // window manager dirty so an otherwise-idle GUI really renders a frame to tap
    if (const auto captureService = CServiceBroker::GetCaptureService();
        captureService && captureService->LatchFrame())
      CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();

    if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw &&
        m_guiRefreshTimer.IsTimePast())
    {
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(GUI_MSG_REFRESH_TIMER, 0, 0);
      m_guiRefreshTimer.Set(500ms);
    }

    if (!m_bStop)
    {
      auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
      // Consume AV information independently of the control traversal. A change
      // published during this service remains visible to the GUI work generation
      // checks below. Other backends retain their existing FrameMove servicing.
      if (CServiceBroker::GetWinSystem()->UsesNativeOwnerMediaExecution() &&
          CServiceBroker::GetDataCacheCore().HasPendingAVInfoChanges())
      {
        // The producer publishes the pending bit before its GUI wake. Do not
        // acquire the graphics lock for an empty mailbox; a racing arrival
        // remains pending and wakes the next owner pass.
        std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
        CServiceBroker::GetGUI()->GetInfoManager().UpdateAVInfo();
      }
      const auto eligibleForMaintenance = [&]()
      {
        return processEvents && (CanMaintainFullscreenGuiProcessing(*appPlayer) ||
                                 CanMaintainIdleHomeGuiProcessing(*appPlayer));
      };
      const bool observeWork = notificationDriven && processEvents && m_pMsgHandling &&
                               !m_pMsgHandling->WorkAvailable().IsClosed();
      const auto guiWorkGeneration =
          observeWork ? m_pMsgHandling->WorkAvailable().SnapshotGuiWork() : 0;
      const auto traversalStart = std::chrono::steady_clock::now();
      // A live deadline and unchanged work are cheap prerequisites. Inspect
      // the current control tree only when there is a traversal to defer.
      // A skipped traversal keeps its original observation and absolute deadline.
      const bool deferTraversal = observeWork &&
          KODI::APPLICATION::CanDeferFullscreenGuiTraversal(
              m_guiProcessingObservation, m_fullscreenGuiProcessDeadline, traversalStart, true,
              m_fullscreenGuiWorkGeneration, guiWorkGeneration) &&
          eligibleForMaintenance() &&
          KODI::APPLICATION::CanDeferFullscreenGuiTraversal(
              m_guiProcessingObservation, m_fullscreenGuiProcessDeadline,
              std::chrono::steady_clock::now(), !m_pMsgHandling->WorkAvailable().IsClosed(),
              m_fullscreenGuiWorkGeneration, m_pMsgHandling->WorkAvailable().SnapshotGuiWork());
      m_guiProcessingDeferred = deferTraversal;
      frameMoveSpan.SetFact(4, deferTraversal);
      if (!deferTraversal)
      {
        ResetOwnerGuiProcessingObservation();
        KODI::UTILS::FlightDiagnosticSpan guiProcessSpan(
            KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_PROCESS,
            {CTimeUtils::GetFrameTime(), static_cast<uint64_t>(windowManager.GetActiveWindow()),
             0, 0, 0, 0, 0, 0, 0});
        const int processedWindow = windowManager.GetActiveWindow();
        const bool previouslyProcessedWindow = processedWindow == m_lastProcessedActiveWindow;
        auto observation = windowManager.Process(CTimeUtils::GetFrameTime());
        // A nested pass can update the application fields while Process is running.
        // The outer traversal's own result is the only observation published here.
        m_guiProcessingDeferred = false;
        ResetOwnerGuiProcessingObservation();
        m_lastProcessedActiveWindow = windowManager.GetActiveWindow();
        if (processEvents && processedWindow == m_lastProcessedActiveWindow)
        {
          m_guiProcessingObservation = observation;
          // Arm a new witness from the completed traversal, not from an
          // earlier eligibility result. A notification-complete traversal
          // may have no deadline; the generation still carries its authority.
          // Work raised during this pass must force another traversal.
          const auto deadline =
              KODI::APPLICATION::FullscreenGuiMaintenanceDeadline(observation, traversalStart);
          if (observeWork && previouslyProcessedWindow &&
              guiWorkGeneration == m_guiWorkAtPassStart &&
              KODI::APPLICATION::CanReuseFullscreenGuiObservation(
                  observation, deadline, std::chrono::steady_clock::now(), true,
                  guiWorkGeneration, m_pMsgHandling->WorkAvailable().SnapshotGuiWork()) &&
              eligibleForMaintenance() &&
              KODI::APPLICATION::CanReuseFullscreenGuiObservation(
                  observation, deadline, std::chrono::steady_clock::now(), true,
                  guiWorkGeneration, m_pMsgHandling->WorkAvailable().SnapshotGuiWork()))
          {
            m_fullscreenGuiProcessDeadline = deadline;
            m_fullscreenGuiWorkGeneration = guiWorkGeneration;
            if (KODI::UTILS::CAUSAL::Enabled())
            {
              const auto ns = [](const auto& point) {
                return point ? KODI::UTILS::CAUSAL::Ns(*point) : uint64_t{};
              };
              KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GUI_MAINTENANCE,
                  KODI::UTILS::FlightEvent::STATE, 6,
                  {KODI::UTILS::CurrentFlightApplicationIteration(),
                   static_cast<uint64_t>(processedWindow), guiWorkGeneration,
                   KODI::UTILS::CAUSAL::Ns(traversalStart), ns(deadline),
                   observation.informationDependenciesComplete, ns(observation.earliestDeadline),
                   ns(observation.animationDeadline), observation.requiresCadence});
            }
          }
        }
      }
    }

    // Dirty-driven skip: on paths with a persistent framebuffer (D2P plane or
    // HDR GUI compositing FBO), skip Render when no controls dirtied themselves
    // this frame. The persistence keeps the previous OSD on screen for free.
    //
    // Only for fullscreen video with nothing over it. Windows and dialogs do not all report
    // their changes as dirty regions: a window opening while its content is still being built
    // can stay part-way through its opening animation until input marks it dirty. Fullscreen
    // video with no dialog is where the skip saves the most, and it has no such content.
    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    if (!m_skipGuiRender && appPlayer->IsRenderingVideoLayer() &&
        CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() &&
        !windowManager.HasVisibleModalDialog() && !windowManager.HasDirtyRegions())
      m_skipGuiRender = true;
    // Several render passes can run in one refresh, and the GUI frame clock advances once per
    // refresh. Only one GUI frame per refresh can be shown, so a pass whose frame time is the one
    // last rendered draws nothing new worth showing; the video layer keeps composing the retained
    // GUI instead. Unlike the skip above this holds with dialogs open: every new frame time still
    // renders, so animations and opening windows advance each refresh. Only a change made on
    // purpose within the refresh (input, an explicit invalidation) renders again. Dirty regions
    // Process finds on its own do not: an OSD whose labels and progress follow the player clock
    // reports dirty on every pass, which re-rendered the GUI several times per refresh. Those
    // regions stay in the tracker and are drawn at the next frame time.
    if (!m_skipGuiRender && appPlayer->IsRenderingVideoLayer() &&
        m_lastGuiRenderedFrameTime == CTimeUtils::GetFrameTime() &&
        !windowManager.HasPendingInvalidation())
      m_skipGuiRender = true;
    // Window lifecycle work remains independent of the retained control traversal.
    // The deferred traversal is only a hint: the manager rechecks the current
    // scope and each window's actual FrameMove obligation under the graphics lock.
    if (notificationDriven && processEvents &&
        CServiceBroker::GetWinSystem()->UsesNativeOwnerMediaExecution())
      windowManager.ServiceOwnerFrameMove(m_guiProcessingDeferred);
    else
      windowManager.FrameMove();
  }
}

void CApplication::DispatchOwnerMediaWork(bool notificationDriven, bool deadlineWorkAttempted,
                                          bool* nativeProgressed)
{
  // The active VideoPlayer on native Vulkan is serviced by explicit owner obligations.
  // RetroPlayer, OpenGL/other backends and nested callers retain the compatibility registry.
  // A wake is a scheduling hint, not authority to traverse the compatibility registry.
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return;

  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const bool nativeOwnerExecution = appPlayer->UsesNativeOwnerMediaExecution();
  // Native GUI-only submissions use the same accepted execution observer. Their completion
  // must not depend on an active VideoPlayer or on permission to render the GUI.
  if (notificationDriven && m_pMsgHandling && winSystem->UsesNativeOwnerMediaExecution())
    static_cast<void>(DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork::EXECUTION,
                                             nativeProgressed));
  // Nested GUI render loops retain compatibility presentation admission,
  // but execute on the same application owner. Already admitted native
  // retirement obligations must remain serviceable in that scope.
  const bool nestedOwnerRetirement =
      nativeOwnerExecution && !notificationDriven && m_pMsgHandling &&
      m_pGUI && m_pGUI->GetWindowManager().IsNested() &&
      CServiceBroker::GetAppMessenger() &&
      CServiceBroker::GetAppMessenger()->IsProcessThread();

  if (nativeOwnerExecution && m_pMsgHandling &&
      (notificationDriven || nestedOwnerRetirement))
    static_cast<void>(
        DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork::RENDERER_RETIREMENT));

  if (nativeOwnerExecution && notificationDriven && m_pMsgHandling)
  {
    auto& work = m_pMsgHandling->WorkAvailable();
    if (!work.IsClosed())
    {
      work.DispatchReasonsSince(KODI::APPLICATION::NativeOwnerVideoAdmissionReasons(),
                                m_lastOwnerVideoAdmissionNotification, [&] {
        if (!m_bStop && !work.IsClosed())
          appPlayer->ProgressOwnerVideoConfiguration();
      });
      work.DispatchReasonsSince(KODI::APPLICATION::NativeOwnerVideoReplenishmentReasons(),
                                m_lastOwnerVideoReplenishmentNotification, [&] {
        if (!m_bStop && !work.IsClosed())
          appPlayer->ProgressOwnerVideoAdmission();
      });
      work.DispatchReasonsSince(KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons(),
                                m_lastOwnerMediaMaintenanceNotification, [&] {
        if (!m_bStop && !work.IsClosed())
          appPlayer->ProgressOwnerMediaMaintenance();
      });
    }
    // The initial scheduler decision is independent of a previously armed deadline.
    // Do not supersede an exact held release or re-evaluate an already attempted deadline.
    if (!m_bStop && !work.IsClosed() && !deadlineWorkAttempted &&
        !winSystem->GetOwnerPresentationDeadlines().presentationRelease &&
        appPlayer->ProgressOwnerReadyVideoSelection() && !m_bStop && !work.IsClosed())
    {
      // Fresh frontier selection can consume FLIP without an earlier deadline.
      // Give only that newly selected source its exact publication opportunity.
      if (winSystem->ProgressOwnerSelectedVideoPublication() && nativeProgressed)
        *nativeProgressed = true;
    }
    // Video preparation is a media obligation, not a GUI-render permission. Service it at the
    // owner-media boundary so screensaver/GUI suppression cannot strand an admitted video frame.
    static_cast<void>(
        DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork::VIDEO_PREPARATION,
                                nativeProgressed));

    // Selection/publication can create a retirement after the earlier reaper.
    // Service the new hint once, preserving later asynchronous notifications.
    if (!m_bStop && !work.IsClosed() && appPlayer->UsesNativeOwnerMediaExecution() &&
        work.ObserveExactReason(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT).generation >
            m_lastOwnerRendererRetirementNotification)
      static_cast<void>(
          DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork::RENDERER_RETIREMENT));
  }

  const bool openNotificationScope = notificationDriven && m_pMsgHandling &&
                                     !m_pMsgHandling->WorkAvailable().IsClosed();
  if (KODI::APPLICATION::ShouldDriveOwnerMediaLoop(nativeOwnerExecution, openNotificationScope))
    winSystem->DriveRenderLoop();
}

void CApplication::ResetCurrentItem()
{
  m_itemCurrentFile = std::make_unique<CFileItem>();
  if (m_pGUI)
    m_pGUI->GetInfoManager().ResetCurrentItem();
}

int CApplication::Run()
{
  CLog::Log(LOGINFO, "Running the application...");

  // Borrow, do not share: m_pMsgHandling lives for the whole application, and
  // Stop() (reached from a message handled inside this loop) waits until it is
  // the port's only owner. A shared copy here made that wait always run to its
  // one-second timeout and log "CAppPort still in use".
  CApplicationMessageHandling* const appWakePort = m_pMsgHandling.get();

  CFileItemList& playlist = CServiceBroker::GetAppParams()->GetPlaylist();
  if (playlist.Size() > 0)
  {
    CServiceBroker::GetPlaylistPlayer().Add(PLAYLIST::Id::TYPE_MUSIC, playlist);
    CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(PLAYLIST::Id::TYPE_MUSIC);
    const auto* const winSystem = CServiceBroker::GetWinSystem();
    const bool startupVideo = playlist[0] && VIDEO::IsVideo(*playlist[0]);
    const auto readiness = startupVideo && winSystem
                               ? winSystem->GetInitialVideoPlaybackReadiness()
                               : CWinSystemBase::InitialVideoPlaybackReadiness::READY;
    if (startupVideo && readiness ==
                            CWinSystemBase::InitialVideoPlaybackReadiness::
                                WAITING_FOR_PHYSICAL_PRESENTATION)
    {
      // Keep the original item and its options in the existing playlist. The request is
      // consumed only after the platform reports exact physical activation; no failed player
      // instance or PREPARING-target video transaction is created here.
      m_deferredStartupVideoPlayback = true;
      CLog::Log(LOGINFO,
                "STARTUP-PLAYBACK state=DEFERRED reason=PHYSICAL_PRESENTATION_PENDING path={}",
                playlist[0]->GetPath());
    }
    else if (startupVideo &&
             readiness == CWinSystemBase::InitialVideoPlaybackReadiness::UNAVAILABLE)
    {
      // There is no exact active or preparing Vulkan owner to wait for. Do not create a player
      // that is guaranteed to fail renderer preparation; terminally report this startup request.
      CLog::Log(LOGERROR,
                "STARTUP-PLAYBACK state=ABANDONED reason=PHYSICAL_OWNER_UNAVAILABLE path={}",
                playlist[0]->GetPath());
    }
    else
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_PLAYLISTPLAYER_PLAY, -1);
  }

  // One summary line a second for the idle-presentation wait, so a flight shows whether the
  // wait is reached and what ends it without adding per-pass log volume.
  RenderPassIdleCounters idleCounters;
  auto idlePresentSummaryTime = std::chrono::steady_clock::now();
  // Diagnostic budget of render-loop passes: what each kind of pass costs, where in the refresh
  // the passes that made progress ended, and how long output waits lasted. It changes nothing;
  // it measures what a refresh-deadline schedule would need to budget for.
  const bool collectPassBudget = KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
      KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO);
  const std::size_t passBudgetCapacity =
      collectPassBudget ? KODI::UTILS::CRefreshPassBudgetSamples::DEFAULT_CAPACITY : 0;
  KODI::UTILS::CRefreshPassBudgetSamples progressedPassNs(passBudgetCapacity);
  KODI::UTILS::CRefreshPassBudgetSamples idlePassNs(passBudgetCapacity);
  KODI::UTILS::CRefreshPassBudgetSamples progressedEndPhaseNs(passBudgetCapacity);
  KODI::UTILS::CRefreshPassBudgetSamples outputWaitNs(passBudgetCapacity);
  uint64_t budgetFeedbackPasses = 0;
  uint64_t budgetCallbackPasses = 0;
  uint64_t budgetLateProgressedPasses = 0;
  int64_t budgetRefreshNs = 0;
  auto passBudgetSummaryTime = std::chrono::steady_clock::now();

  // Run the app
  while (!m_bStop)
  {
    const auto wakeGeneration =
        appWakePort ? appWakePort->WorkAvailable().Snapshot(&m_guiWorkAtPassStart) : 0;
    const uint64_t appIteration = KODI::UTILS::NextFlightDiagnosticIdentity();
    KODI::UTILS::FlightApplicationIterationScope iterationScope(appIteration);
    KODI::UTILS::FlightDiagnosticSpan iterationSpan(
        KODI::UTILS::FlightGuiPathReason::APPLICATION_LOOP,
        {appIteration, m_bStop, 0, 0, 0, 0, 0, 0, 0});
    const auto passStartTime = std::chrono::steady_clock::now();
    const bool traceOwner = KODI::UTILS::CAUSAL::ApplicationLatencyEnabled();
    const auto cpuStart = traceOwner ? KODI::UTILS::CAUSAL::CpuNs() : 0;
    if (traceOwner)
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::ITERATION,
          KODI::UTILS::FlightEvent::SPAN_BEGIN, 0,
          {appIteration, wakeGeneration, m_guiWorkAtPassStart,
           appWakePort ? appWakePort->WorkAvailable().DiagnosticInstanceIdentity() : 0, cpuStart});
    // Feedback is an owner obligation, not rendering permission. Consume it
    // before requesting another GUI or native rendering opportunity.
    static_cast<void>(DispatchOwnerNativeWork(
        KODI::APPLICATION::OwnerNativeWork::PRESENTATION_FEEDBACK));
    // Accepted binary-fence obligations can progress at any existing owner opportunity,
    // including a deadline wake without compositor feedback. No extra cadence is introduced.
    static_cast<void>(DispatchOwnerNativeWork(
        KODI::APPLICATION::OwnerNativeWork::WSI_FENCE_READINESS));

    const bool notificationDriven = appWakePort &&
        CServiceBroker::GetWinSystem()->UsesNativeOwnerMediaExecution();
    DispatchOwnerProcessWork(notificationDriven);

    bool renderGUI = !m_bStop && GetComponent<CApplicationPowerHandling>()->GetRenderGUI();
    bool nativeProgressed = false;
    bool selectedPublication = false;
    const bool deadlineWorkAttempted = DispatchOwnerFrameWork(
        true, renderGUI, notificationDriven, &nativeProgressed, &selectedPublication);
    // Input, modal dispatch and media servicing can change power/rendering state.
    // Admission and waiting must use the current value, not the earlier input scope.
    renderGUI = !m_bStop && GetComponent<CApplicationPowerHandling>()->GetRenderGUI();

    RenderPassOpportunity pass;
    if (renderGUI && !m_bStop)
    {
      pass = DispatchOwnerRenderWork(notificationDriven, deadlineWorkAttempted,
                                     nativeProgressed, selectedPublication);
      // Compatibility rendering can select a successor after the media reaper.
      // Reconcile only a fresh retirement hint, once, before arming/waiting.
      // Do not acknowledge unrelated work or repeat a pending release poll.
      if (!m_bStop && notificationDriven && !appWakePort->WorkAvailable().IsClosed() &&
          GetComponent<CApplicationPlayer>()->UsesNativeOwnerMediaExecution() &&
          appWakePort->WorkAvailable()
                  .ObserveExactReason(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT)
                  .generation > m_lastOwnerRendererRetirementNotification)
        static_cast<void>(
            DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork::RENDERER_RETIREMENT));
      if (!m_bStop && appWakePort && !pass.ownerExecutionBlocked)
        CServiceBroker::GetWinSystem()->ArmOwnerExecutionCompletion(
            notificationDriven && !pass.idleAwaitingOutput,
            notificationDriven && pass.idleAwaitingRelease ? pass.ownerDeadline : std::nullopt);

      const auto* const budgetWinSystem =
          collectPassBudget ? CServiceBroker::GetWinSystem() : nullptr;
      const auto refreshPhase =
          budgetWinSystem ? budgetWinSystem->GetPresentationRefreshPhase() : std::nullopt;
      if (refreshPhase)
      {
        const int64_t passNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - passStartTime)
                                   .count();
        budgetRefreshNs = refreshPhase->refreshNs;
        if (pass.postPresentationCallback || (!pass.frameCallbackPending && !pass.idlePresentPass))
        {
          progressedPassNs.Add(passNs);
          progressedEndPhaseNs.Add(refreshPhase->sinceVblankNs);
          // Ended in the last millisecond before the next vblank: too late for most
          // compositors to latch for that refresh.
          constexpr int64_t LATE_WINDOW_NS = 1'000'000;
          if (refreshPhase->refreshNs - refreshPhase->sinceVblankNs < LATE_WINDOW_NS)
            ++budgetLateProgressedPasses;
        }
        else if (pass.frameCallbackPending)
          ++budgetCallbackPasses;
        else if (pass.idlePresentPass)
        {
          idlePassNs.Add(passNs);
          if (pass.idleAwaitingFeedback)
            ++budgetFeedbackPasses;
        }
      }
    }
    if (traceOwner)
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::ITERATION,
          KODI::UTILS::FlightEvent::SPAN_END, 0,
          {appIteration, wakeGeneration, m_guiWorkAtPassStart,
           appWakePort ? appWakePort->WorkAvailable().DiagnosticInstanceIdentity() : 0,
           KODI::UTILS::CAUSAL::CpuNs(), nativeProgressed, deadlineWorkAttempted,
           pass.ownerExecutionBlocked, pass.idleAwaitingRelease, pass.idleAwaitingAdmission,
           pass.frameCallbackPending, pass.idleAwaitingFeedback});
    if (!m_bStop)
    {
      const auto ownerObservation = CurrentOwnerGuiObservation();
      const auto ownerMaintenanceDeadline = m_guiProcessingDeferred && renderGUI
                                                ? m_fullscreenGuiProcessDeadline
                                                : std::nullopt;
      WaitForOwnerOpportunity(
          GetComponent<CApplicationPowerHandling>()->GetRenderGUI() && renderGUI ? &pass : nullptr,
          passStartTime, appIteration, wakeGeneration, collectPassBudget ? &idleCounters : nullptr,
          collectPassBudget ? &outputWaitNs : nullptr, ownerObservation, ownerMaintenanceDeadline);
    }

    // The wait returns to the owner boundary. No post-wait dispatch based on
    // the preceding render result: the next iteration reobserves obligations.

    if (collectPassBudget && pass.idlePresentPass)
    {
      const auto summaryNow = std::chrono::steady_clock::now();
      if (summaryNow - idlePresentSummaryTime >= std::chrono::seconds(1))
      {
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
                  "APP-IDLE-PRESENT-WAIT outputWaits={} outputEndedByGpuProgress={} "
                  "outputEndedByBound={} outputBoundMs={} outputPollFallbacks={} "
                  "outputPollMs={} feedbackWaits={} feedbackEndedByWake={} "
                  "feedbackEndedByBound={} feedbackBoundMs={} feedbackWaitsGuiIdle={} "
                  "releaseWaits={} outputWaitsToSelectionStep={} admissionWaits={} "
                  "videoAdmissionWaits={} videoAdmissionEndedByWake={} "
                  "videoSelectionWaits={} videoSelectionEndedByWake={}",
                  idleCounters.idleOutputWaits, idleCounters.idleOutputWaitsProgressed,
                  idleCounters.idleOutputWaits - idleCounters.idleOutputWaitsProgressed,
                  IDLE_OUTPUT_PROGRESS_BOUND_NS / 1'000'000, idleCounters.idleOutputPollFallbacks,
                  IDLE_OUTPUT_POLL_MS, idleCounters.idleFeedbackWaits, idleCounters.idleFeedbackWaitsNotified,
                  idleCounters.idleFeedbackWaits - idleCounters.idleFeedbackWaitsNotified, IDLE_FEEDBACK_BOUND_MS,
                  idleCounters.idleFeedbackWaitsGuiIdle, idleCounters.idleReleaseWaits, idleCounters.idleOutputWaitsToSelectionStep,
                  idleCounters.idleAdmissionWaits,
                  idleCounters.idleVideoAdmissionWaits,
                  idleCounters.idleVideoAdmissionWaitsNotified,
                  idleCounters.idleVideoSelectionWaits,
                  idleCounters.idleVideoSelectionWaitsNotified);
        idleCounters = {};
        idlePresentSummaryTime = summaryNow;
      }
    }
    if (collectPassBudget && budgetRefreshNs > 0)
    {
      const auto summaryNow = std::chrono::steady_clock::now();
      if (summaryNow - passBudgetSummaryTime >= std::chrono::seconds(1))
      {
        const auto progressed = progressedPassNs.Summarise();
        const auto idle = idlePassNs.Summarise();
        const auto endPhase = progressedEndPhaseNs.Summarise();
        const auto outputWait = outputWaitNs.Summarise();
        const auto ms = [](int64_t ns) { return static_cast<double>(ns) / 1'000'000.0; };
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
            "APP-PASS-BUDGET refreshMs={:.3f} progressedPasses={} "
            "progressedMs={:.3f}/{:.3f}/{:.3f} progressedEndPhaseMs={:.3f}/{:.3f}/{:.3f} "
            "lateProgressed={} idlePasses={} feedbackPasses={} idleMs={:.3f}/{:.3f}/{:.3f} "
            "callbackPasses={} outputWaits={} outputWaitMs={:.3f}/{:.3f}/{:.3f}",
            ms(budgetRefreshNs), progressed.count, ms(progressed.p50Ns), ms(progressed.p95Ns),
            ms(progressed.maxNs), ms(endPhase.p50Ns), ms(endPhase.p95Ns), ms(endPhase.maxNs),
            budgetLateProgressedPasses, idle.count, budgetFeedbackPasses, ms(idle.p50Ns),
            ms(idle.p95Ns), ms(idle.maxNs), budgetCallbackPasses, outputWait.count,
            ms(outputWait.p50Ns), ms(outputWait.p95Ns), ms(outputWait.maxNs));
        progressedPassNs.Clear();
        idlePassNs.Clear();
        progressedEndPhaseNs.Clear();
        outputWaitNs.Clear();
        budgetFeedbackPasses = 0;
        budgetCallbackPasses = 0;
        budgetLateProgressedPasses = 0;
        budgetRefreshNs = 0;
        passBudgetSummaryTime = summaryNow;
      }
    }
    iterationSpan.SetResult(m_bStop ? 0 : 1);
  }

  CLog::Log(LOGINFO, LOGSHUTDOWN, "SHUTDOWN-TIMING stage=run-loop-exited");
  if (!Cleanup())
  {
    // A window-system quiescence failure leaves it as the last owner able to
    // reconcile accepted physical work. Returning to ordinary process
    // teardown would destroy that owner despite its fail-closed result.
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGFATAL, "APPLICATION-QUIESCENCE refusing destructive teardown after cleanup failure");
    std::terminate();
  }

  CLog::Log(LOGINFO, "Exiting the application...");
  return m_ExitCode;
}

namespace
{
// Shutdown diagnostics: wall time of one stop step, logged so a single shutdown shows which
// owner the time belongs to. Measurement only; it never changes the order or waits. Logged
// under the "shutdown" debug log component, so it is silent unless that component is enabled.
template<typename Step>
void TimedShutdownStep(const char* stage, Step&& step)
{
  const auto start = std::chrono::steady_clock::now();
  step();
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  CLog::Log(LOGINFO, LOGSHUTDOWN, "SHUTDOWN-TIMING stage={} ms={}", stage, elapsed);
}
} // namespace

bool CApplication::Cleanup()
{
  try
  {
    TimedShutdownStep("cleanup/reset-current-item", [&] { ResetCurrentItem(); });
    TimedShutdownStep("cleanup/stop-playing", [&] { StopPlaying(); });
    TimedShutdownStep("cleanup/playback-state-persistence",
                      [&] { DrainPlaybackStatePersistence(); });

    // Playback stop may create an exact restoration intent. Continue owner-thread observation
    // and native transaction reconciliation while the Wayland and KWin owners are still alive.
    if (!DrainPlaybackDisplayAdaptationForShutdown())
      return false;
    CloseAppInboundPort();

    if (m_ServiceManager)
      TimedShutdownStep("cleanup/service-manager-stage-three",
                        [&] { m_ServiceManager->DeinitStageThree(); });

#ifdef HAVE_LIBBLURAY
    TimedShutdownStep("cleanup/bluray-disc-cache",
                      [&] { CServiceBroker::UnregisterBlurayDiscCache(); });
#endif

    TimedShutdownStep("cleanup/speech-recognition",
                      [&] { CServiceBroker::UnregisterSpeechRecognition(); });

    CLog::Log(LOGINFO, "unload skin");
    TimedShutdownStep("cleanup/unload-skin",
                      [&] { GetComponent<CApplicationSkinHandling>()->UnloadSkin(); });

    TimedShutdownStep("cleanup/texture-cache", [&] { CServiceBroker::UnregisterTextureCache(); });

    TimedShutdownStep("cleanup/capture-service",
                      [&] { CServiceBroker::UnregisterCaptureService(); });

    // stop all remaining scripts; must be done after skin has been unloaded,
    // not before some windows still need it when deinitializing during skin
    // unloading
    TimedShutdownStep("cleanup/script-invocation-uninitialize",
                      [&] { CScriptInvocationManager::GetInstance().Uninitialize(); });

    const auto appPower = GetComponent<CApplicationPowerHandling>();
    appPower->m_globalScreensaverInhibitor.Release();
    appPower->m_screensaverInhibitor.Release();

    // Revoke the running-session identity before dependent graphics resources are retired.
    RetireGraphicsSessionAuthority();

    // GUI windows own graphics resources. Complete their destruction,
    // including windows queued for deferred deletion, before tearing down
    // the render system or native window they depend on.
    if (m_pGUI)
      TimedShutdownStep("cleanup/destroy-windows",
                        [&] { m_pGUI->GetWindowManager().DestroyWindows(); });

    CRenderSystemBase* renderSystem = CServiceBroker::GetRenderSystem();
    if (renderSystem)
      TimedShutdownStep("cleanup/destroy-render-system",
                        [&] { renderSystem->DestroyRenderSystem(); });

    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    if (winSystem)
    {
      // Context-affine terminal work must retire while the native graphics
      // context is still current. DestroyWindow() may unbind/destroy the
      // drawable, so give the backend one fail-closed preparation boundary
      // before that execution authority disappears.
      bool windowSystemPrepared = false;
      TimedShutdownStep("cleanup/prepare-window-system-destruction",
                        [&] { windowSystemPrepared = winSystem->PrepareWindowSystemDestruction(); });
      if (!windowSystemPrepared)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR,
            "APPLICATION-QUIESCENCE window-system preparation left unresolved physical work");
        return false;
      }

      // All ordinary owner-thread progression has completed. Any remaining accepted neutral
      // transactions are explicitly terminally cancelled before the platform drops its callback.
      if (m_systemNeutralOutputCompletionLedger)
        m_systemNeutralOutputCompletionLedger->CancelPending();
      winSystem->SetSystemNeutralOutputCompletionLedger({});

      bool windowDestroyed = false;
      TimedShutdownStep("cleanup/destroy-window",
                        [&] { windowDestroyed = winSystem->DestroyWindow(); });
      if (!windowDestroyed)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR, "APPLICATION-QUIESCENCE window destruction left unresolved physical work");
        return false;
      }
    }

    CLog::Log(LOGINFO, "unload sections");

    //  Shutdown as much as possible of the
    //  application, to reduce the leaks dumped
    //  to the vc output window before calling
    //  _CrtDumpMemoryLeaks(). Most of the leaks
    //  shown are no real leaks, as parts of the app
    //  are still allocated.

    TimedShutdownStep("cleanup/unload-sections", [&] {
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Clear();
      CLangCodeExpander::Clear();
      g_charsetConverter.clear();
      g_directoryCache.Clear();
      //CServiceBroker::GetInputManager().ClearKeymaps(); //! @todo
      CEventServer::RemoveInstance();
      CServiceBroker::GetPlaylistPlayer().Clear();
    });

    if (m_ServiceManager)
      TimedShutdownStep("cleanup/service-manager-stage-two",
                        [&] { m_ServiceManager->DeinitStageTwo(); });

#ifdef TARGET_POSIX
    CXHandle::DumpObjectTracker();

#ifdef HAS_OPTICAL_DRIVE
    CLibcdio::ReleaseInstance();
#endif
#endif
#ifdef _CRTDBG_MAP_ALLOC
    _CrtDumpMemoryLeaks();
    while (1)
      ; // execution ends
#endif

    if (m_pGUI)
    {
      TimedShutdownStep("cleanup/gui-deinit", [&] {
        m_pGUI->Deinit();
        m_pGUI.reset();
      });
    }

    if (winSystem)
    {
      bool windowSystemDestroyed = false;
      TimedShutdownStep("cleanup/destroy-window-system",
                        [&] { windowSystemDestroyed = winSystem->DestroyWindowSystem(); });
      if (!windowSystemDestroyed)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR,
            "APPLICATION-QUIESCENCE window-system destruction left unresolved physical work");
        return false;
      }
      CServiceBroker::UnregisterWinSystem();
      winSystem = nullptr;
      m_pWinSystem.reset();
    }

    // Cleanup was called more than once on exit during my tests
    if (m_ServiceManager)
    {
      TimedShutdownStep("cleanup/service-manager-stage-one", [&] {
        m_ServiceManager->DeinitStageOne();
        m_ServiceManager.reset();
      });
    }

    TimedShutdownStep("cleanup/final-services", [&] {
      CServiceBroker::UnregisterDNSNameCache();
      CServiceBroker::UnregisterKeyboardLayoutManager();
      CServiceBroker::UnregisterAppMessenger();
    });

    TimedShutdownStep("cleanup/announcement-manager", [&] {
      CServiceBroker::UnregisterAnnouncementManager();
      m_pAnnouncementManager->Deinitialize();
      m_pAnnouncementManager.reset();
    });

    TimedShutdownStep("cleanup/job-manager", [&] {
      CServiceBroker::UnregisterJobManager();
      CServiceBroker::UnregisterCPUInfo();
    });

    TimedShutdownStep("cleanup/settings", [&] { UnregisterSettings(); });

    m_bInitializing = true;

    return true;
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Exception in CApplication::Cleanup()");
    return false;
  }
}

bool CApplication::DrainPlaybackDisplayAdaptationForShutdown()
{
  using namespace std::chrono_literals;
  constexpr auto SHUTDOWN_ADAPTATION_DEADLINE = 30s;
  const auto deadline = std::chrono::steady_clock::now() + SHUTDOWN_ADAPTATION_DEADLINE;
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!appPlayer)
    return true;

  using Progress = KODI::WINDOWING::PlaybackDisplayShutdownProgress;
  std::optional<KODI::WINDOWING::PlaybackDisplayShutdownAssessment> last;
  while (true)
  {
    // Snapshot before progression so a notification racing with this pass remains observable.
    const auto wakeGeneration = m_pMsgHandling ? m_pMsgHandling->WorkAvailable().Snapshot() : 0;
    bool pumpAvailable = winSystem != nullptr;
    if (winSystem)
    {
      pumpAvailable = winSystem->MessagePump();
    }

    auto assessment = appPlayer->ProgressPlaybackDisplayAdaptationForShutdown();

    // The application player can publish a restoration request during its pass. Give the
    // existing Wayland owner one immediate pass to admit it before sleeping for an event.
    if (winSystem)
    {
      pumpAvailable = winSystem->MessagePump() && pumpAvailable;
      assessment = appPlayer->ProgressPlaybackDisplayAdaptationForShutdown();
    }

    if (!last || *last != assessment)
    {
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION shutdown-drain progress={} disposition={} obligation={} "
                "requestOutstanding={} nativeConfigurationOwned={} pumpAvailable={}",
                static_cast<int>(assessment.progress),
                static_cast<int>(assessment.restorationDisposition),
                assessment.restorationObligation, assessment.requestOutstanding,
                assessment.nativeConfigurationOwned, pumpAvailable);
      last = assessment;
    }

    if (assessment.progress == Progress::COMPLETE)
      return true;
    if (assessment.progress == Progress::TERMINAL_UNRESTORABLE)
    {
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION shutdown-drain state=TERMINAL_UNRESTORABLE disposition={}",
                static_cast<int>(assessment.restorationDisposition));
      return true;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!pumpAvailable || now >= deadline)
    {
      if (assessment.nativeConfigurationOwned || assessment.requestOutstanding)
      {
        CLog::Log(LOGERROR,
                  "DISPLAY-ADAPTATION shutdown-drain state=UNRESOLVED_NATIVE_WORK "
                  "reason={} disposition={} requestOutstanding={} nativeConfigurationOwned={} "
                  "authorityRetained=true",
                  pumpAvailable ? "DEADLINE" : "OWNER_PUMP_UNAVAILABLE",
                  static_cast<int>(assessment.restorationDisposition),
                  assessment.requestOutstanding, assessment.nativeConfigurationOwned);
        return false;
      }

      // There is no submitted or owned native configuration to release. Record the missed
      // restoration obligation explicitly, then allow bounded teardown instead of hanging.
      CLog::Log(LOGDEBUG,
                "DISPLAY-ADAPTATION shutdown-drain state=ABANDONED_NO_NATIVE_OWNER reason={} "
                "disposition={} restorationObligation=true",
                pumpAvailable ? "DEADLINE" : "OWNER_PUMP_UNAVAILABLE",
                static_cast<int>(assessment.restorationDisposition));
      return true;
    }

    if (!m_pMsgHandling)
    {
      CLog::Log(LOGERROR,
                "DISPLAY-ADAPTATION shutdown-drain state=UNRESOLVED_NATIVE_WORK "
                "reason=APPLICATION_WAKE_PORT_UNAVAILABLE authorityRetained=true");
      return false;
    }

    auto remaining = deadline - now;
    if (winSystem && winSystem->RequiresDisplayAdaptationPoll())
      remaining = std::min(remaining, std::chrono::steady_clock::duration{10ms});
    const auto wake = m_pMsgHandling->WorkAvailable().WaitForChangeForDetailed(
        wakeGeneration, remaining);
    if (wake.closedAtReturn)
    {
      CLog::Log(LOGERROR,
                "DISPLAY-ADAPTATION shutdown-drain state=UNRESOLVED_NATIVE_WORK "
                "reason=APPLICATION_WAKE_PORT_CLOSED authorityRetained=true");
      return false;
    }
  }
}

void CApplication::CloseAppInboundPort()
{
  if (!m_pMsgHandling)
    return;

  CServiceBroker::UnregisterAppPort();
  XbmcThreads::EndTime<> timer(1000ms);
  while (m_pMsgHandling.use_count() > 1)
  {
    KODI::TIME::Sleep(100ms);
    if (timer.IsTimePast())
    {
      CLog::Log(LOGERROR, "CApplication::Cleanup - CAppPort still in use, app may crash");
      break;
    }
  }
  m_pMsgHandling->Close();
}

bool CApplication::IsPlaybackAdmissionOpen() const
{
  return GetComponent<CApplicationPlayer>()->IsPlaybackAdmissionOpen();
}

bool CApplication::Stop(int exitCode)
{
#if defined(TARGET_ANDROID)
  // Note: On Android, the app must be stopped asynchronously, once Android has
  // signalled that the app shall be destroyed. See android_main() implementation.
  if (!CXBMCApp::Get().Stop(exitCode))
    return false;
#endif

  const auto appPlayer = GetComponent<CApplicationPlayer>();
  appPlayer->ClosePlaybackAdmission();
  CancelPendingPlaybackMimePreparation();
  if (m_pMsgHandling)
    m_pMsgHandling->RetirePlaybackStartupIndicator();

  // Retire any playback-start wait before stopping its
  // producer. Shutdown cancellation is not AV readiness.
  m_legacyPlayerEvent.Set();

  CLog::Log(LOGINFO, "Stopping the application...");
  m_deferredStartupVideoPlayback = false;

  bool success = true;

  CLog::Log(LOGINFO, "Stopping player");
  bool playerClosed = false;
  TimedShutdownStep("app/close-player", [&] { playerClosed = appPlayer->ClosePlayer(); });
  if (!playerClosed)
  {
    // The application owner must remain available to progress the exact
    // platform handoff. Do not destroy the retained video participant or
    // stop the message/render loop while its borrow remains outstanding.
    CLog::Log(LOGWARNING, "Application shutdown deferred: video participant still owned");
    return false;
  }
  TimedShutdownStep("app/gpu-telemetry", [] {
    KODI::UTILS::GpuTelemetrySamplingService::GetInstance().Shutdown();
  });

  try
  {
    m_frameMoveGuard.unlock();

    CVariant vExitCode(CVariant::VariantTypeObject);
    vExitCode["exitcode"] = exitCode;
    TimedShutdownStep("app/announce-quit", [&] {
      CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::System, "OnQuit",
                                                         vExitCode);
    });

    // Abort any active screensaver
    TimedShutdownStep("app/wake-screensaver",
                      [&] { GetComponent<CApplicationPowerHandling>()->WakeUpScreenSaverAndDPMS(); });

    TimedShutdownStep("app/alarm-clock", [&] { g_alarmClock.StopThread(); });

    CLog::Log(LOGINFO, "Storing total System Uptime");
    g_sysinfo.SetTotalUptime(g_sysinfo.GetTotalUptime() +
                             (int)(CTimeUtils::GetFrameTime() / 60000));

    // Update the settings information (volume, uptime etc. need saving)
    if (CFile::Exists(
            CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetSettingsFile()))
    {
      CLog::Log(LOGINFO, "Saving settings");
      TimedShutdownStep("app/save-settings",
                        [&] { CServiceBroker::GetSettingsComponent()->GetSettings()->Save(); });
    }
    else
      CLog::Log(LOGINFO, "Not saving settings (settings.xml is not present)");

    // kodi may crash or deadlock during exit (shutdown / reboot) due to
    // either a bug in core or misbehaving addons. so try saving
    // skin settings early
    CLog::Log(LOGINFO, "Saving skin settings");
    if (CGUIComponent* gui = CServiceBroker::GetGUI())
    {
      auto skin = gui->GetSkinInfo();
      if (skin)
        TimedShutdownStep("app/save-skin-settings", [&] { skin->SaveSettings(); });
    }

    m_bStop = true;
#ifdef HAS_PYTHON
    XBMCAddon::LanguageHook::ModalShutdownEvent().Set();
#endif
    // Wake a directory worker before the messenger and job service are stopped.
    CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
    // Add this here to keep the same ordering behaviour for now
    // Needs cleaning up
    TimedShutdownStep("app/messenger-stop", [&] { CServiceBroker::GetAppMessenger()->Stop(); });
    m_AppFocused = false;
    m_ExitCode = exitCode;
    CLog::Log(LOGINFO, "Stopping all");

    // Stop scanning before the job manager is cancelled below
    // otherwise scans underway are not stopped
    TimedShutdownStep("app/library-jobs", [&] {
      CMusicLibraryQueue::GetInstance().CancelAllJobs();
      CVideoLibraryQueue::GetInstance().CancelAllJobs();
    });

    // cancel any jobs from the jobmanager
    TimedShutdownStep("app/job-manager-cancel", [&] { CServiceBroker::GetJobManager()->CancelJobs(); });

    TimedShutdownStep("app/messenger-cleanup", [&] { CServiceBroker::GetAppMessenger()->Cleanup(); });

    TimedShutdownStep("app/network-services-down", [&] {
      m_ServiceManager->GetNetwork().NetworkMessage(CNetworkBase::SERVICES_DOWN, 0);
    });

#ifdef HAS_ZEROCONF
    if (CZeroconfBrowser::IsInstantiated())
    {
      CLog::Log(LOGINFO, "Stopping zeroconf browser");
      CZeroconfBrowser::GetInstance()->Stop();
      CZeroconfBrowser::ReleaseInstance();
    }
#endif

    TimedShutdownStep("app/vfs-addons-disconnect", [&] {
      for (const auto& vfsAddon : CServiceBroker::GetVFSAddonCache().GetAddonInstances())
        vfsAddon->DisconnectAll();
    });

#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
    TimedShutdownStep("app/smb-deinit", [&] { smb.Deinit(); });
#endif

    {
      // Admit script threads to the GUI while stopping them. The frame-move guard was released
      // above, but this owner still holds the graphics context from the iteration that handled
      // the quit message. A script blocked on it in its last GUI call (a window property or an
      // info label) cannot reach its abort check, so the stop below would wait on a thread that
      // is waiting on this one. Process() and StopPlaying() admit them the same way.
      std::optional<CSingleExit> admitScriptThreads;
      if (CWinSystemBase* const winSystem = CServiceBroker::GetWinSystem())
        admitScriptThreads.emplace(winSystem->GetGfxContext());

      // Stop services before unloading Python
      TimedShutdownStep("app/service-addons", [&] { CServiceBroker::GetServiceAddons().Stop(); });

      // Stop any other python scripts that may be looping waiting for monitor.abortRequested()
      TimedShutdownStep("app/running-scripts",
                        [&] { CScriptInvocationManager::GetInstance().StopRunningScripts(); });
    }

    // unregister action listeners
    const auto appListener = GetComponent<CApplicationActionListeners>();
    appListener->UnregisterActionListener(&GetComponent<CApplicationPlayer>()->GetSeekHandler());
    appListener->UnregisterActionListener(&CPlayerController::GetInstance());

    if (CGUIComponent* gui = CServiceBroker::GetGUI())
      gui->GetAudioManager().DeInitialize();

    // shutdown the AudioEngine
    TimedShutdownStep("app/audio-engine", [&] {
      CServiceBroker::UnregisterAE();
      m_pActiveAE->Shutdown();
      m_pActiveAE.reset();
    });

    CLog::Log(LOGINFO, "Application stopped");
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Exception in CApplication::Stop()");
    success = false;
  }

  cleanup_emu_environ();

  return success;
}

namespace
{
class CCreateAndLoadPlayList : public IRunnable
{
public:
  CCreateAndLoadPlayList(const CFileItem& item, std::unique_ptr<PLAYLIST::CPlayList>& playlist)
    : m_item(item),
      m_playlist(playlist)
  {
  }

  void Run() override
  {
    std::unique_ptr<PLAYLIST::CPlayList> playlist(PLAYLIST::CPlayListFactory::Create(m_item));
    if (playlist)
    {
      if (playlist->Load(m_item.GetPath()))
        m_playlist = std::move(playlist);
    }
  }

private:
  const CFileItem& m_item;
  std::unique_ptr<PLAYLIST::CPlayList>& m_playlist;
};
} // namespace

bool CApplication::PlayMedia(CFileItem& item, const std::string& player, PLAYLIST::Id playlistId)
{
  CancelPendingPlaybackMimePreparation();
  if (!IsPlaybackAdmissionOpen())
    return false;

  // if the item is a plugin we need to resolve the plugin paths
  if (URIUtils::HasPluginPath(item) && !XFILE::CPluginDirectory::GetResolvedPluginResult(item))
    return false;

  if (!IsPlaybackAdmissionOpen())
    return false;

  if (PLAYLIST::IsSmartPlayList(item))
  {
    CFileItemList items;
    CUtil::GetRecursiveListing(item.GetPath(), items, "", DIR_FLAG_NO_FILE_DIRS);

    if (!IsPlaybackAdmissionOpen())
      return false;

    if (items.Size())
    {
      PLAYLIST::CSmartPlaylist smartpl;
      //get name and type of smartplaylist, this will always succeed as GetDirectory also did this.
      smartpl.OpenAndReadName(item.GetURL());
      PLAYLIST::CPlayList playlist;
      playlist.Add(items);
      PLAYLIST::Id smartplPlaylistId = PLAYLIST::Id::TYPE_VIDEO;

      if (smartpl.GetType() == "songs" || smartpl.GetType() == "albums" ||
          smartpl.GetType() == "artists")
        smartplPlaylistId = PLAYLIST::Id::TYPE_MUSIC;

      return ProcessAndStartPlaylist(smartpl.GetName(), playlist, smartplPlaylistId);
    }
  }
  else if ((PLAYLIST::IsPlayList(item) && !item.IsGame()) || NETWORK::IsInternetStream(item))
  {
    // Not owner. Dialog auto-deletes itself.
    CGUIDialogCache* dlgCache = new CGUIDialogCache(
        5s, CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10214),
        item.GetLabel());

    //is or could be a playlist
    std::unique_ptr<PLAYLIST::CPlayList> playlist;
    CCreateAndLoadPlayList getPlaylist(item, playlist);
    bool cancelled = !CGUIDialogBusy::Wait(&getPlaylist, 100, true);

    // Nested GUI processing may have retired the dialog
    // and closed playback admission during the wait.
    if (!IsPlaybackAdmissionOpen())
      return false;

    if (dlgCache)
    {
      dlgCache->Close();
      if (dlgCache->IsCanceled())
        cancelled = true;
    }

    if (cancelled)
      return true;

    if (playlist)
    {

      if (playlistId != PLAYLIST::Id::TYPE_NONE)
      {
        int track = 0;
        if (item.HasProperty("playlist_starting_track"))
          track = (int)item.GetProperty("playlist_starting_track").asInteger();
        return ProcessAndStartPlaylist(item.GetPath(), *playlist, playlistId, track);
      }
      else
      {
        CLog::Log(LOGWARNING,
                  "CApplication::PlayMedia called to play a playlist {} but no idea which playlist "
                  "to use, playing first item",
                  item.GetPath());
        if (playlist->size())
          return PlayFile(*(*playlist)[0], "", false);
      }
    }
  }
  else if (item.IsPVR())
  {
    return CServiceBroker::GetPVRManager().Get<PVR::GUI::Playback>().PlayMedia(item);
  }

  CURL path(item.GetPath());
  if (path.GetProtocol() == "game")
  {
    AddonPtr addon;
    if (CServiceBroker::GetAddonMgr().GetAddon(path.GetHostName(), addon, AddonType::GAMEDLL,
                                               OnlyEnabled::CHOICE_YES))
    {
      CFileItem addonItem(addon);
      return PlayFile(addonItem, player, false);
    }
  }

  //nothing special just play
  return PlayFile(item, player, false);
}

void CApplication::CancelPendingPlaybackMimePreparation()
{
  if (auto retired = m_playbackMimePreparation->Replace({}))
  {
    if (const auto id = retired->jobId.load(); id != 0)
    {
      if (auto manager = CServiceBroker::GetJobManager())
        manager->CancelJob(id);
    }
  }
}

void CApplication::PlayPostedFile(const CFileItem& item, bool windowed)
{
  CancelPendingPlaybackMimePreparation();
  if (!IsPlaybackAdmissionOpen())
    return;

  const bool eligible = CPlaybackMimePreparation::CanPrepare(item);
  CLog::LogF(LOGDEBUG,
             "Posted playback MIME decision eligible={} lookup={} mimePresent={} videoTag={}",
             eligible, item.ContentLookup(), !item.GetMimeType().empty(), item.HasVideoInfoTag());
  auto settings = CServiceBroker::GetSettingsComponent();
  auto profiles = settings->GetProfileManager();
  auto manager = CServiceBroker::GetJobManager();
  auto messenger = CServiceBroker::GetAppMessenger();
  if (!eligible || !profiles || !manager || !messenger)
  {
    CMediaSettings::GetInstance().SetMediaStartWindowed(windowed);
    PlayFile(item, "", false);
    return;
  }

  auto request = std::make_shared<CPlaybackMimePreparation>(
      item, profiles->GetCurrentProfileId(), settings->GetAdvancedSettings()->m_userAgent, windowed);
  m_playbackMimePreparation->Replace(request);
  CLog::LogF(LOGDEBUG, "Posted playback MIME preparation admitted ({})", fmt::ptr(request.get()));
  auto work = [request, profiles, messenger]()
  {
    if (request->cancelled.load())
      return;
    bool beganProbe = false;
    try
    {
      request->profileAdmitted = profiles->RunPlaybackMimePreparation(request->profileId, [&]
      {
        if (!request->cancelled.load())
        {
          beganProbe = true;
          CLog::Log(LOGDEBUG, "Posted playback MIME probe beginning ({})", fmt::ptr(request.get()));
          CApplicationPlay::FillInitialMimeType(request->prepared, request->observation);
          request->attempted = true;
          CLog::Log(LOGDEBUG, "Posted playback MIME probe completed ({})", fmt::ptr(request.get()));
        }
      });
    }
    catch (...)
    {
      // Preserve the original fallback on the owner if the isolated probe threw.
      request->profileAdmitted = beganProbe;
      request->attempted = false;
    }
    // Even a refused profile lease settles the pending request on the owner. A revoked
    // request, in contrast, has already been retired and needs no completion message.
    if (request->cancelled.load())
      return;
    ThreadMessage message{TMSG_PLAYBACK_MIME_READY};
    message.sharedPayload = request;
    messenger->PostMsg(std::move(message));
  };
  const auto id = manager->AddJob(new CLambdaJob<decltype(work)>(std::move(work)), nullptr,
                                  CJob::PRIORITY_HIGH);
  request->jobId.store(id);
  if (request->cancelled.load() && id != 0)
    manager->CancelJob(id);
  if (id == 0 && m_playbackMimePreparation->Consume(request))
  {
    CMediaSettings::GetInstance().SetMediaStartWindowed(windowed);
    PlayFile(item, "", false);
  }
}

void CApplication::CompletePlaybackMimePreparation(
    const std::shared_ptr<CPlaybackMimePreparation>& request)
{
  if (!m_playbackMimePreparation->Consume(request) || !IsPlaybackAdmissionOpen() ||
      !request->profileAdmitted)
    return;
  const auto profiles = CServiceBroker::GetSettingsComponent()->GetProfileManager();
  if (profiles->GetCurrentProfileId() != request->profileId)
    return;
  CLog::LogF(LOGDEBUG, "Posted playback MIME result adopted ({})", fmt::ptr(request.get()));
  PlayFilePrepared(request->original, "", false, request.get(), request->windowed);
}

bool CApplication::PlayFile(CFileItem item, const std::string& player, bool bRestart /* = false */)
{
  CancelPendingPlaybackMimePreparation();
  return PlayFilePrepared(std::move(item), player, bRestart, nullptr, std::nullopt);
}

bool CApplication::PlayFilePrepared(CFileItem item, const std::string& player, bool bRestart,
                                    const CPlaybackMimePreparation* preparation,
                                    std::optional<bool> windowed)
{
  if (!IsPlaybackAdmissionOpen())
    return false;

  const auto appPlayer{GetComponent<CApplicationPlayer>()};
  const auto stackHelper{GetComponent<CApplicationStackHelper>()};

  // New items prepare privately. Restarts (including stack-part navigation) keep the
  // existing active-stack contract until those requests have their own admission authority.
  std::unique_ptr<CApplicationStackHelper> preparedStack;
  if (!bRestart)
  {
    preparedStack = stackHelper->BeginPreparation();
    if (VIDEO::IsVideo(item))
      CUtil::ClearSubtitles();
  }
  else
    stackHelper->SupersedePreparation();

  using enum CApplicationPlay::GatherPlaybackDetailsResult;

  CApplicationPlay appPlay{preparedStack ? *preparedStack : *stackHelper, *appPlayer};

  const auto result{appPlay.GatherPlaybackDetails(item, player, bRestart, preparation, windowed)};

  if (!appPlayer->IsPlaybackAdmissionOpen() || result == RESULT_ERROR)
    return false;
  else if (result == RESULT_NO_PLAYLIST_SELECTED)
  {
    m_cancelPlayback = true;
    return true; // Special case; not to be treated as error.
  }

  // Special handling for disc stubs.
  //! @todo Shouldn't disc stubs also be handled via appPlayer->OpenFile()?
  const CFileItem& resolvedItem{appPlay.GetResolvedItem()};
  if (VIDEO::IsDiscStub(resolvedItem))
    return CServiceBroker::GetMediaManager().playStubFile(resolvedItem);

  // OpenFile may publish callbacks before returning, and a successful return can mean
  // a deferred cross-core successor. Keep the existing pre-open handoff, but do not
  // mutate the active stack while resolution or playlist selection is still pending.
  if (!appPlayer->IsPlaybackAdmissionOpen())
    return false;
  if (preparedStack)
  {
    if (!stackHelper->PromotePreparation(*preparedStack))
      return false;
    appPlayer->SetPlaySpeed(1);
    m_nextPlaylistItem = -1;
  }
  CPlayerOptions options{appPlay.GetPlayerOptions()};
  options.closeContext = stackHelper->CapturePlaybackCloseContext(resolvedItem);
  options.requestIdentity = std::make_shared<const CPlaybackRequestIdentity>();

  // Explicit posted requests carry their own windowed intent; they must not consume
  // a temporary setting belonging to a different legacy request.
  if (!windowed)
    CMediaSettings::GetInstance().SetMediaStartWindowed(false);

  // For playing a new item, previous playing item's callback may already
  // pushed some delay message into the threadmessage list, they are not
  // expected be processed after or during the new item playback starting.
  // so we clean up previous playing item's playback callback delay messages here.
  static constexpr std::array previousMsgsIgnoredByNewPlaying{GUI_MSG_PLAYBACK_STARTED,
                                                              GUI_MSG_PLAYBACK_ENDED,
                                                              GUI_MSG_PLAYBACK_STOPPED,
                                                              GUI_MSG_PLAYLIST_CHANGED,
                                                              GUI_MSG_PLAYLISTPLAYER_STOPPED,
                                                              GUI_MSG_PLAYLISTPLAYER_STARTED,
                                                              GUI_MSG_PLAYLISTPLAYER_CHANGED,
                                                              GUI_MSG_QUEUE_NEXT_ITEM,
                                                              0};
  if (const int dMsgCount{
          CServiceBroker::GetGUI()->GetWindowManager().RemoveThreadMessageByMessageIds(
              &previousMsgsIgnoredByNewPlaying[0])};
      dMsgCount > 0)
    CLog::LogF(LOGDEBUG, "Ignored {} playback thread messages", dMsgCount);

  if (!appPlayer->IsPlaybackAdmissionOpen())
    return false;

  if (!appPlayer->OpenFile(resolvedItem, options,
                           m_ServiceManager->GetPlayerCoreFactory(), appPlay.GetResolvedPlayer(),
                           *this))
    return false;

  if (!appPlayer->IsPlaybackAdmissionOpen())
    return false;

  const auto appVolume{GetComponent<CApplicationVolumeHandling>()};
  appPlayer->SetVolume(appVolume->GetVolumeRatio());
  appPlayer->SetMute(appVolume->IsMuted());

#if !defined(TARGET_POSIX)
  if (CGUIComponent* gui{CServiceBroker::GetGUI()}; gui)
    gui->GetAudioManager().Enable(false);
#endif

  if (item.HasPVRChannelInfoTag())
    CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(PLAYLIST::Id::TYPE_NONE);

  return true;
}

void CApplication::PlaybackCleanup()
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (!appPlayer->IsPlaying())
  {
    CGUIComponent* gui = CServiceBroker::GetGUI();
    if (gui)
      CServiceBroker::GetGUI()->GetAudioManager().Enable(true);
    if (appPlayer->IsPlaybackAdmissionOpen())
      appPlayer->OpenNext(m_ServiceManager->GetPlayerCoreFactory());
  }

  if (!appPlayer->IsPlayingVideo())
  {
    if (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO ||
        CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_GAME)
    {
      CServiceBroker::GetGUI()->GetWindowManager().PreviousWindow();
    }
    else
    {
      //  resets to res_desktop or look&feel resolution (including refreshrate)
      CServiceBroker::GetWinSystem()->GetGfxContext().SetFullScreenVideo(false);
    }
#ifdef TARGET_DARWIN_EMBEDDED
    CDarwinUtils::SetScheduling(false);
#endif
  }

  const auto appPower = GetComponent<CApplicationPowerHandling>();

  if (!appPlayer->IsPlayingAudio() &&
      CServiceBroker::GetPlaylistPlayer().GetCurrentPlaylist() == PLAYLIST::Id::TYPE_NONE &&
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_VISUALISATION)
  {
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save(); // save vis settings
    appPower->WakeUpScreenSaverAndDPMS();
    CServiceBroker::GetGUI()->GetWindowManager().PreviousWindow();
  }

  // DVD ejected while playing in vis ?
  if (!appPlayer->IsPlayingAudio() &&
      (MUSIC::IsCDDA(*m_itemCurrentFile) || m_itemCurrentFile->IsOnDVD()) &&
      !CServiceBroker::GetMediaManager().IsDiscInDrive() &&
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_VISUALISATION)
  {
    // yes, disable vis
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save(); // save vis settings
    appPower->WakeUpScreenSaverAndDPMS();
    CServiceBroker::GetGUI()->GetWindowManager().PreviousWindow();
  }

  if (!appPlayer->IsPlaying())
  {
    stackHelper->Clear();
    appPlayer->ResetPlayer();
  }

  if (CServiceBroker::GetAppParams()->IsTestMode())
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
}

bool CApplication::IsPlayingFullScreenVideo() const
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  return appPlayer->IsPlayingVideo() &&
         CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo();
}

bool CApplication::IsFullScreen()
{
  return IsPlayingFullScreenVideo() ||
         (CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_VISUALISATION) ||
         CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_SLIDESHOW;
}

void CApplication::StopPlaying()
{
  CancelPendingPlaybackMimePreparation();
  CGUIComponent* gui = CServiceBroker::GetGUI();

  if (gui)
  {
    const auto appPlayer = GetComponent<CApplicationPlayer>();
    if (appPlayer->IsPlaying())
    {
      {
        // let script threads into the GUI while we close, or they can deadlock us
        CSingleExit exitGfx(CServiceBroker::GetWinSystem()->GetGfxContext());
        CSingleExit exitFrameMove(m_frameMoveGuard);
        appPlayer->ClosePlayer();
      }

      const int iWin = gui->GetWindowManager().GetActiveWindow();

      // turn off visualisation window when stopping
      if ((iWin == WINDOW_VISUALISATION || iWin == WINDOW_FULLSCREEN_VIDEO ||
           iWin == WINDOW_FULLSCREEN_GAME) &&
          !m_bStop)
        gui->GetWindowManager().PreviousWindow();

      g_partyModeManager.Disable();
    }
  }
}

bool CApplication::OnMessage(CGUIMessage& message)
{
  return m_pMsgHandling->OnMessage(message);
}

bool CApplication::ExecuteXBMCAction(std::string actionStr,
                                     const std::shared_ptr<CGUIListItem>& item /* = NULL */)
{
  // see if it is a user set string

  //We don't know if there is unsecure information in this yet, so we
  //postpone any logging
  const std::string in_actionStr(actionStr);
  if (item)
    actionStr = GUILIB::GUIINFO::CGUIInfoLabel::GetItemLabel(actionStr, item.get());
  else
    actionStr = GUILIB::GUIINFO::CGUIInfoLabel::GetLabel(actionStr, INFO::DEFAULT_CONTEXT);

  // user has asked for something to be executed
  if (CBuiltins::GetInstance().HasCommand(actionStr))
  {
    if (!CBuiltins::GetInstance().IsSystemPowerdownCommand(actionStr) ||
        CServiceBroker::GetPVRManager().Get<PVR::GUI::PowerManagement>().CanSystemPowerdown())
      CBuiltins::GetInstance().Execute(actionStr, item);
  }
  else
  {
    // try translating the action from our ButtonTranslator
    unsigned int actionID;
    if (ACTION::CActionTranslator::TranslateString(actionStr, actionID))
    {
      OnAction(CAction(actionID));
      return true;
    }
    CFileItem item(actionStr, false);
#ifdef HAS_PYTHON
    if (item.IsPythonScript())
    { // a python script
      CScriptInvocationManager::GetInstance().ExecuteAsync(item.GetPath());
    }
    else
#endif
        if (MUSIC::IsAudio(item) || VIDEO::IsVideo(item) || item.IsGame())
    { // an audio or video file
      PlayFile(item, "");
    }
    else
    {
      //At this point we have given up to translate, so even though
      //there may be insecure information, we log it.
      CLog::LogF(LOGDEBUG, "Tried translating, but failed to understand {}", in_actionStr);
      return false;
    }
  }
  return true;
}

void CApplication::ConfigureAndEnableAddons()
{
  if (!m_incompatibleAddons.empty())
  {
    // filter addons that are not dependencies
    std::vector<std::string> disabledAddonNames;
    for (const auto& addoninfo : m_incompatibleAddons)
    {
      if (!CAddonType::IsDependencyType(addoninfo->MainType()))
        disabledAddonNames.emplace_back(addoninfo->Name());
    }

    // migration (incompatible addons) dialog
    auto addonList = StringUtils::Join(disabledAddonNames, ", ");
    auto msg = StringUtils::Format(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24149), addonList);
    HELPERS::ShowOKDialogText(CVariant{24148}, CVariant{std::move(msg)});
    m_incompatibleAddons.clear();
  }

  std::vector<std::shared_ptr<IAddon>>
      disabledAddons; /*!< Installed addons, but not auto-enabled via manifest */

  auto& addonMgr = CServiceBroker::GetAddonMgr();

  if (addonMgr.GetDisabledAddons(disabledAddons) && !disabledAddons.empty())
  {
    // this applies to certain platforms only:
    // look at disabled addons with disabledReason == NONE, usually those are installed via package managers or manually.
    // also try to enable add-ons with disabledReason == INCOMPATIBLE at startup for all platforms.

    bool isConfigureAddonsAtStartupEnabled =
        m_ServiceManager->GetPlatform().IsConfigureAddonsAtStartupEnabled();

    for (const auto& addon : disabledAddons)
    {
      if (addonMgr.IsAddonDisabledWithReason(addon->ID(), ADDON::AddonDisabledReason::INCOMPATIBLE))
      {
        auto addonInfo = addonMgr.GetAddonInfo(addon->ID(), AddonType::UNKNOWN);
        if (addonInfo && addonMgr.IsCompatible(addonInfo))
        {
          CLog::Log(LOGDEBUG, "CApplication::{}: enabling the compatible version of [{}].",
                    __FUNCTION__, addon->ID());
          addonMgr.EnableAddon(addon->ID());
        }
        continue;
      }

      if (addonMgr.IsAddonDisabledExcept(addon->ID(), ADDON::AddonDisabledReason::NONE) ||
          CAddonType::IsDependencyType(addon->MainType()))
      {
        continue;
      }

      if (isConfigureAddonsAtStartupEnabled)
      {
        if (HELPERS::ShowYesNoDialogLines(CVariant{24039}, // Disabled add-ons
                                          CVariant{24059}, // Would you like to enable this add-on?
                                          CVariant{addon->Name()}) == DialogResponse::CHOICE_YES)
        {
          if (addon->CanHaveAddonOrInstanceSettings())
          {
            if (CGUIDialogAddonSettings::ShowForAddon(addon))
            {
              // only enable if settings dialog hasn't been cancelled
              addonMgr.EnableAddon(addon->ID());
            }
          }
          else
          {
            addonMgr.EnableAddon(addon->ID());
          }
        }
        else
        {
          // user chose not to configure/enable so we're not asking anymore
          addonMgr.UpdateDisabledReason(addon->ID(), ADDON::AddonDisabledReason::USER);
        }
      }
    }
  }
}

void CApplication::StartDeferredStartupVideoPlaybackIfReady()
{
  if (!m_deferredStartupVideoPlayback)
    return;
  if (m_bStop)
  {
    m_deferredStartupVideoPlayback = false;
    return;
  }

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
  {
    m_deferredStartupVideoPlayback = false;
    CLog::Log(LOGERROR,
              "STARTUP-PLAYBACK state=ABANDONED reason=WINDOW_SYSTEM_UNAVAILABLE");
    return;
  }
  const auto readiness = winSystem->GetInitialVideoPlaybackReadiness();
  if (readiness ==
      CWinSystemBase::InitialVideoPlaybackReadiness::WAITING_FOR_PHYSICAL_PRESENTATION)
    return;

  m_deferredStartupVideoPlayback = false;
  if (readiness != CWinSystemBase::InitialVideoPlaybackReadiness::READY)
  {
    CLog::Log(LOGERROR,
              "STARTUP-PLAYBACK state=ABANDONED reason=PHYSICAL_OWNER_UNAVAILABLE");
    return;
  }

  CLog::Log(LOGINFO,
            "STARTUP-PLAYBACK state=RESUMED reason=EXACT_PHYSICAL_OWNER_ACTIVE");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_PLAYLISTPLAYER_PLAY, -1);
}

void CApplication::Process()
{
  DispatchOwnerProcessWork(false);
}

void CApplication::DispatchOwnerProcessWork(bool notificationDriven)
{
  if (m_bStop)
    return;
  KODI::UTILS::FlightDiagnosticSpan processSpan(
      KODI::UTILS::FlightGuiPathReason::APPLICATION_PROCESS,
      {m_bStop, 0, 0, 0, 0, 0, 0, 0, 0});
  KODI::APPLICATION::ApplicationProcessIdentityScope processIdentityScope(
      processSpan.Identity());
  ProcessImmediateOwnerWork(notificationDriven);
  ServiceApplicationMaintenance();
  processSpan.SetResult(m_bStop ? 0 : 1);
}

void CApplication::ProcessImmediateOwnerWork(bool notificationDriven)
{
  using KODI::APPLICATION::ApplicationProcessTrace;
  using KODI::APPLICATION::ProcessOperation;

  const auto admitMessages = [&](std::optional<uint64_t>& serviced)
  {
    if (!notificationDriven || !m_pMsgHandling)
    {
      serviced.reset();
      return true;
    }
    constexpr auto reasons = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::MESSAGE);
    return KODI::APPLICATION::AdmitOwnerQueueService(
        serviced, m_pMsgHandling->WorkAvailable().SnapshotFor(reasons));
  };

  // These two window queues share the same notification domain and service
  // boundary. Messages raised during service remain visible on the next pass.
  if (admitMessages(m_ownerWindowMessagesServiced))
  {
    {
      ApplicationProcessTrace operation(ProcessOperation::WINDOW_MANAGER_THREAD_MESSAGES);
      CServiceBroker::GetGUI()->GetWindowManager().DispatchThreadMessages();
    }
    if (m_bStop)
      return;
    {
      ApplicationProcessTrace operation(ProcessOperation::MESSENGER_WINDOW_MESSAGES);
      CServiceBroker::GetAppMessenger()->ProcessWindowMessages();
    }
  }

  if (m_bStop)
    return;

  // Only a pending script cleanup or a waiting external caller needs this
  // handoff. Unknown language handlers retain their compatibility cadence.
  auto& scriptManager = CScriptInvocationManager::GetInstance();
  if (scriptManager.HasPendingOwnerWork() || m_WaitingExternalCalls != 0)
  {
    ApplicationProcessTrace contextHandoff(ProcessOperation::SCRIPT_PROCESS_CONTEXT_HANDOFF);
    // Allow processing of script threads to let them shut down properly.
    CSingleExit ex(CServiceBroker::GetWinSystem()->GetGfxContext());
    m_frameMoveGuard.unlock();
    {
      ApplicationProcessTrace scripts(ProcessOperation::SCRIPT_INVOCATION_PROCESS);
      scriptManager.Process();
    }
    {
      ApplicationProcessTrace guardReacquire(ProcessOperation::FRAME_MOVE_GUARD_REACQUIRE);
      m_frameMoveGuard.lock();
    }
  }

  // Reobserve the application queue after window messages and script cleanup:
  // either may publish a new application message during this same owner pass.
  if (admitMessages(m_ownerMessagesServiced))
  {
    ApplicationProcessTrace operation(ProcessOperation::MESSENGER_MESSAGES);
    CServiceBroker::GetAppMessenger()->ProcessMessages();
  }
  if (m_bStop)
    return; //we're done, everything has been unloaded

  // the main loop reaches this with no GUI message handler suspended on the stack, which
  // is what a deferred skin reload is waiting for
  {
    ApplicationProcessTrace operation(ProcessOperation::SKIN_PENDING_RELOAD);
    GetComponent<CApplicationSkinHandling>()->ProcessPendingSkinReload();
  }

  // Stereo notifications only publish pending work. A modal selection must
  // not hold a GUI_MSG_PLAYBACK_AVCHANGE broadcast recipient on the stack.
  if (!m_bStop)
  {
    if (auto* gui = CServiceBroker::GetGUI())
      gui->GetStereoscopicsManager().ProcessPendingStreamChange();
  }
}

bool CApplication::DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork operation,
                                           bool* nativeProgressed)
{
  using KODI::APPLICATION::OwnerNativeWork;
  if (m_bStop || !m_pMsgHandling)
    return false;
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return false;

  auto& work = m_pMsgHandling->WorkAvailable();
  if (work.IsClosed())
    return false;
  const auto start = KODI::UTILS::CAUSAL::Enabled() ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  CApplicationWakeSignal::ReasonMask observedReasons{};
  uint64_t* lastObserved{};
  if (start)
  {
    switch (operation)
    {
      case OwnerNativeWork::EXECUTION:
        observedReasons = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::GPU_COMPLETION);
        lastObserved = &m_lastOwnerExecutionNotification;
        break;
      case OwnerNativeWork::RENDERER_RETIREMENT:
        observedReasons = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::GPU_COMPLETION) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::PRESENTATION_CANDIDATE) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE);
        lastObserved = &m_lastOwnerRendererRetirementNotification;
        break;
      case OwnerNativeWork::PRESENTATION_FEEDBACK:
        observedReasons = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK);
        lastObserved = &m_lastOwnerFeedbackNotification;
        break;
      case OwnerNativeWork::VIDEO_PREPARATION:
        observedReasons = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
                          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
        lastObserved = &m_lastOwnerVideoPreparationNotification;
        break;
      default:
        break;
    }
  }
  const uint64_t lastObservedBefore = lastObserved ? *lastObserved : 0;
  const uint64_t wakeGenerationBefore = start ? work.Snapshot() : 0;
  const auto deadlines = start ? winSystem->GetOwnerPresentationDeadlines()
                               : OwnerPresentationDeadlines{};
  const uint64_t selectionDeadlineNs = deadlines.videoSelection
                                           ? KODI::UTILS::CAUSAL::Ns(*deadlines.videoSelection)
                                           : 0;
  const uint64_t presentationDeadlineNs = deadlines.presentationRelease
                                              ? KODI::UTILS::CAUSAL::Ns(*deadlines.presentationRelease)
                                              : 0;
  const uint64_t operationIdentity = start ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
  const uint64_t cpuStart = start ? KODI::UTILS::CAUSAL::CpuNs() : 0;
  if (start)
    KODI::UTILS::CAUSAL::Record(
        KODI::UTILS::CAUSAL::OWNER_OPERATION, KODI::UTILS::FlightEvent::SPAN_BEGIN, 0,
        {KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(operation),
         start, cpuStart, operationIdentity, observedReasons, lastObservedBefore,
         wakeGenerationBefore, selectionDeadlineNs, presentationDeadlineNs, 0, 0});
  const auto finish = [&](bool result) {
    if (start)
    {
      const uint64_t finishNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
      const uint64_t cpuFinish = KODI::UTILS::CAUSAL::CpuNs();
      const uint64_t lastObservedAfter = lastObserved ? *lastObserved : lastObservedBefore;
      const uint64_t wakeGenerationAfter = work.Snapshot();
      KODI::UTILS::CAUSAL::Record(
          KODI::UTILS::CAUSAL::OWNER_OPERATION, KODI::UTILS::FlightEvent::SPAN_END, result,
          {KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(operation),
           finishNs, cpuFinish, operationIdentity, lastObservedAfter, wakeGenerationAfter,
           0, 0, 0, 0, 0});
      for (std::size_t index = 1; index < static_cast<std::size_t>(ApplicationWakeReason::COUNT);
           ++index)
      {
        const auto reason = static_cast<ApplicationWakeReason>(index);
        if (!(observedReasons & CApplicationWakeSignal::ReasonBit(reason)))
          continue;
        const auto observation = work.ObserveExactReason(reason);
        if (!lastObserved || observation.generation <= lastObservedBefore ||
            observation.generation > lastObservedAfter)
          continue;
        KODI::UTILS::CAUSAL::Record(
            KODI::UTILS::CAUSAL::OWNER_OPERATION, KODI::UTILS::FlightEvent::STATE, result,
            {operationIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
             static_cast<uint64_t>(operation), static_cast<uint64_t>(reason),
             observation.generation, observation.relatedIdentity, observation.dependencyTrace,
             lastObservedBefore, lastObservedAfter, wakeGenerationBefore, wakeGenerationAfter});
      }
    }
    return result;
  };
  switch (operation)
  {
    case OwnerNativeWork::EXECUTION:
    {
      // Execution notifications are consumed at the owner boundary, independently of whether
      // the GUI is currently permitted to render.
      bool downstream = false;
      work.DispatchExactReasonSince(
          ApplicationWakeReason::GPU_COMPLETION, m_lastOwnerExecutionNotification,
          [&] {
            if (!m_bStop && !work.IsClosed())
            {
              bool selectedPublished = false;
              downstream = winSystem->ProgressOwnerExecutionCompletion(&selectedPublished);
              // Publication is distinct from the downstream-wait result. Preserve the
              // local progress witness even if the fallback publication is now a no-op.
              if (selectedPublished && nativeProgressed)
                *nativeProgressed = true;
              // Do not replace a distinct downstream dependency with unrelated
              // preparation. The owner arms execution completion after dispatch.
              if (!downstream && !m_bStop && !work.IsClosed() &&
                  GetComponent<CApplicationPlayer>()->UsesNativeOwnerMediaExecution())
              {
                static_cast<void>(winSystem->ProgressOwnerVideoPreparation());
                if (!m_bStop && !work.IsClosed() &&
                    winSystem->ProgressOwnerSelectedVideoPublication() && nativeProgressed)
                  *nativeProgressed = true;
              }
              if (!m_bStop && !work.IsClosed())
              {
                const auto appPlayer = GetComponent<CApplicationPlayer>();
                if (appPlayer->UsesNativeOwnerMediaExecution())
                  appPlayer->ProgressOwnerProcessingReexecution();
              }
            }
          });
      return finish(downstream);
    }
    case OwnerNativeWork::RENDERER_RETIREMENT:
    {
      constexpr auto reasons =
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::GPU_COMPLETION) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::PRESENTATION_CANDIDATE) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE);
      bool serviced = false;
      work.DispatchReasonsSince(reasons, m_lastOwnerRendererRetirementNotification, [&] {
        if (!m_bStop && !work.IsClosed())
        {
          // A matching wake is a hint, not retirement authority. Keep the reason
          // cursor current even when the exact retirement set is empty.
          serviced = GetComponent<CApplicationPlayer>()->ProgressOwnerRendererRetirement();
        }
      });
      return finish(serviced);
    }
    case OwnerNativeWork::PRESENTATION_FEEDBACK:
    {
      bool serviced = false;
      work.DispatchExactReasonSince(
          ApplicationWakeReason::PRESENTATION_FEEDBACK, m_lastOwnerFeedbackNotification,
          [&] {
            if (!m_bStop && !work.IsClosed())
              serviced = winSystem->ProgressOwnerPresentationFeedback();
          });
      return finish(serviced);
    }
    case OwnerNativeWork::WSI_FENCE_READINESS:
    {
      // The backend checks current accepted native ownership, not notification identity.
      // This also services a fence that signalled without a compositor callback.
      if (!m_bStop && !work.IsClosed())
        winSystem->ObserveOwnerWsiFenceReadiness();
      return finish(false); // A status observation does not authorize skipping other obligations.
    }
    case OwnerNativeWork::VIDEO_PREPARATION:
    {
      constexpr auto reasons =
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
          CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
      bool serviced = false;
      work.DispatchReasonsSince(reasons, m_lastOwnerVideoPreparationNotification, [&] {
        if (!m_bStop && !work.IsClosed())
        {
          serviced = winSystem->ProgressOwnerVideoPreparation();
          if (!m_bStop && !work.IsClosed())
          {
            const bool published = winSystem->ProgressOwnerSelectedVideoPublication();
            if (published && nativeProgressed)
              *nativeProgressed = true;
            serviced = published || serviced;
          }
        }
      });
      return finish(serviced);
    }
    case OwnerNativeWork::VIDEO_SELECTION:
    {
      const bool selected = winSystem->ProgressOwnerVideoSelection();
      if (selected && !m_bStop && !work.IsClosed())
      {
        const bool published = winSystem->ProgressOwnerSelectedVideoPublication();
        static_cast<void>(winSystem->ProgressOwnerPresentationFlip());
        // Consuming a selection deadline alone does not prove a new publication.
        // Only the exact selected-source publication admits reobservation here.
        if (nativeProgressed)
          *nativeProgressed = published;
      }
      return finish(selected);
    }
    case OwnerNativeWork::PRESENTATION_RELEASE:
      return finish(winSystem->ProgressOwnerPresentationRelease(nativeProgressed));
    case OwnerNativeWork::NONE:
      return finish(false);
  }
  return finish(false);
}

bool CApplication::DispatchOwnerPresentationWork(bool allowReadyRelease,
                                                  bool* nativeProgressed,
                                                  bool* selectedPublication)
{
  if (nativeProgressed)
    *nativeProgressed = false;
  if (selectedPublication)
    *selectedPublication = false;
  using KODI::APPLICATION::OwnerNativeWork;
  if (m_bStop || m_bInitializing || !m_pMsgHandling || m_WaitingExternalCalls != 0 ||
      !GetComponent<CApplicationPowerHandling>()->GetRenderGUI())
    return false;

  auto& work = m_pMsgHandling->WorkAvailable();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->UsesNativeOwnerMediaExecution() || work.IsClosed())
    return false;
  // Read-only display observations bound owner waiting, but do not revoke
  // otherwise qualified video deadlines. Outstanding native mutations still
  // require the ordinary lifecycle pass.
  if (winSystem->RequiresDisplayAdaptationPoll() &&
      winSystem->GetPhysicalDisplayAdaptationBackendStatus().transactionOutstanding)
    return false;

  // Observe at the dispatch boundary, not at the beginning of the outer pass:
  // earlier input, GUI or media servicing may itself have published notifications.
  // The original pass snapshot still governs the subsequent owner wait.
  const auto observedWork = work.Snapshot();

  // Preserve playback, diagnostics and nested-scope compatibility. GUI traversal,
  // skin identity, dirty controls and publication demand are not video authority.
  const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const bool independentPresentationAllowed = winSystem->GetGfxContext().IsFullScreenVideo();
  if (windowManager.IsNested() ||
      winSystem->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF ||
      winSystem->IsVideoOutputPresentationBlocked() || settings->m_guiSmartRedraw ||
      settings->m_guiVisualizeDirtyRegions || !appPlayer->IsPlayingVideo() ||
      appPlayer->IsPausedPlayback() || appPlayer->GetPlaySpeed() != 1.0f ||
      !appPlayer->IsRenderingVideoLayer() || appPlayer->IsCaching() || appPlayer->IsInMenu() ||
      appPlayer->GetSeekHandler().InProgress())
    return false;

  // A routine publication is an owner obligation, not a new output transition. Settle
  // only an exact unchanged requirement before observing the presentation frontier.
  // Retain the original work snapshot: any newly published work still blocks dispatch.
  if (independentPresentationAllowed && !allowReadyRelease && !m_bStop && !work.IsClosed())
    winSystem->ReconcileOwnerPresentationPublications();

  // Accepted native acquisition already owns its immutable output and permit. Resume it
  // before fresh media selection; a successful attempt consumes this pass's independent
  // presentation opportunity. The backend still checks exact readiness and callback authority.
  if (independentPresentationAllowed && !allowReadyRelease && !m_bStop && !work.IsClosed() &&
      observedWork == work.Snapshot() &&
      winSystem->ProgressOwnerAcceptedVideoAcquire(nativeProgressed))
    return true;

  const auto deadlines = winSystem->GetOwnerPresentationDeadlines();
  const auto now = std::chrono::steady_clock::now();
  if (m_bStop || work.IsClosed())
    return false;

  const auto operation = KODI::APPLICATION::SelectCurrentOwnerPresentationWork(
      deadlines, GetApplicationMaintenanceDeadline(), now, allowReadyRelease,
      observedWork == work.Snapshot(), independentPresentationAllowed);
  if (operation == OwnerNativeWork::NONE)
    return false;

  // Give an already completed output first refusal before admitting fresh GPU
  // composition. The ordinary presenter still owns all permit, callback, target
  // and acquire checks. No producer is blocked while fused execution is pending.
  if (allowReadyRelease && operation == OwnerNativeWork::PRESENTATION_RELEASE &&
      !deadlines.presentationRelease)
  {
    const auto progress = KODI::APPLICATION::DispatchReadyOwnerPresentationFirst(
        [&] { return DispatchOwnerNativeWork(operation, nativeProgressed); },
        [&] {
          if (m_bStop || work.IsClosed())
            return false;
          const auto current = winSystem->GetOwnerPresentationDeadlines();
          // A false presenter result may nevertheless have armed a release.
          // Recheck deadlines and wake authority before granting fresh work.
          return !current.presentationRelease &&
                 KODI::APPLICATION::SelectCurrentOwnerPresentationWork(
                     current, GetApplicationMaintenanceDeadline(),
                     std::chrono::steady_clock::now(), allowReadyRelease,
                     observedWork == work.Snapshot(), independentPresentationAllowed) ==
                     OwnerNativeWork::PRESENTATION_RELEASE;
        },
        [&] { return winSystem->ProgressOwnerVideoComposition(); });
    if (progress == KODI::APPLICATION::OwnerReadyReleaseProgress::COMPOSITION && nativeProgressed)
      *nativeProgressed = true;
    // Do not issue twice in the same opportunity, even if the presenter refused.
    return true;
  }

  // The backend revalidates exact runtime, media and native transaction authority.
  // An attempt (even refusal) ends this independent presentation dispatch; the
  // compatibility renderer may still handle its own outstanding obligations.
  static_cast<void>(DispatchOwnerNativeWork(operation, nativeProgressed));
  if (selectedPublication && nativeProgressed && operation == OwnerNativeWork::VIDEO_SELECTION)
    *selectedPublication = *nativeProgressed;
  return true;
}

std::optional<std::chrono::steady_clock::time_point> CApplication::GetApplicationMaintenanceDeadline() const
{
  const auto existing = KODI::APPLICATION::EarliestOwnerDeadline(
      m_slowTimer.GetRunningDeadline(500ms), m_restartPlayerTimer.GetRunningDeadline(3s));
  return KODI::APPLICATION::EarliestOwnerDeadline(
      existing, m_pMsgHandling ? m_pMsgHandling->PlaybackStartupDeadline() : std::nullopt);
}

void CApplication::ServiceApplicationMaintenance()
{
  if (m_bStop)
    return;

  // Startup indicators use the same owner deadline as other one-shot work.
  if (m_pMsgHandling)
    m_pMsgHandling->ServicePlaybackStartupIndicator();
  if (m_bStop)
    return;

  // Delayed restart is a one-shot owner deadline, not a periodic sweep.
  CheckDelayedPlayerRestart();
  if (m_bStop || !KODI::APPLICATION::OwnerMaintenanceDue(
                     m_slowTimer.GetRunningDeadline(500ms), std::chrono::steady_clock::now()))
    return;

  // Consume before calling services: a service may enter a nested owner loop.
  // Preserve the existing restart-on-service cadence, not a catch-up burst.
  m_slowTimer.Reset();
  KODI::APPLICATION::ApplicationProcessTrace operation(
      KODI::APPLICATION::ProcessOperation::PROCESS_SLOW);
  ProcessSlow();
}

// We get called every 500ms
void CApplication::ProcessSlow()
{
  // process skin resources (skin timers)
  GetComponent<CApplicationSkinHandling>()->ProcessSkin();

  CServiceBroker::GetPowerManager().ProcessEvents();

  // Temporarily pause pausable jobs when viewing video/picture
  int currentWindow = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
  if (VIDEO::IsVideo(CurrentFileItem()) || CurrentFileItem().IsPicture() ||
      currentWindow == WINDOW_FULLSCREEN_VIDEO || currentWindow == WINDOW_FULLSCREEN_GAME ||
      currentWindow == WINDOW_SLIDESHOW)
  {
    CServiceBroker::GetJobManager()->PauseJobs();
  }
  else
  {
    CServiceBroker::GetJobManager()->UnPauseJobs();
  }

  // Check if we need to activate the screensaver / DPMS.
  const auto appPower = GetComponent<CApplicationPowerHandling>();
  appPower->CheckScreenSaverAndDPMS();

  // Check if we need to shutdown (if enabled).
#if defined(TARGET_DARWIN)
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_POWERMANAGEMENT_SHUTDOWNTIME) &&
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreen)
#else
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_POWERMANAGEMENT_SHUTDOWNTIME))
#endif
  {
    appPower->CheckShutdown();
  }

#if defined(TARGET_POSIX)
  if (CPlatformPosix::TestQuitFlag())
  {
    CLog::Log(LOGINFO, "Quitting due to POSIX signal");
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);
  }
#endif

  //  check if we can unload any unreferenced dlls or sections
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  if (!appPlayer->IsPlayingVideo())
    CSectionLoader::UnloadDelayed();

#ifdef TARGET_ANDROID
  // Pass the slow loop to droid
  CXBMCApp::Get().ProcessSlow();
#endif

  // check for any idle curl connections
  g_curlInterface.CheckIdle();

  CServiceBroker::GetGUI()->GetLargeTextureManager().CleanupUnusedImages();

  CServiceBroker::GetGUI()->GetTextureManager().FreeUnusedTextures(5000);

#ifdef HAS_OPTICAL_DRIVE
  // checks whats in the DVD drive and tries to autostart the content (xbox games, dvd, cdda, avi files...)
  if (!appPlayer->IsPlayingVideo())
    m_Autorun->HandleAutorun();
#endif

  // update upnp server/renderer states
#ifdef HAS_UPNP
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_SERVICES_UPNP) &&
      UPNP::CUPnP::IsInstantiated())
    UPNP::CUPnP::GetInstance()->UpdateState();
#endif

#if defined(TARGET_POSIX) && defined(HAS_FILESYSTEM_SMB)
  smb.CheckIfIdle();
#endif

#ifdef HAS_FILESYSTEM_NFS
  gNfsConnection.CheckIfIdle();
#endif

  for (const auto& vfsAddon : CServiceBroker::GetVFSAddonCache().GetAddonInstances())
    vfsAddon->ClearOutIdle();

  CServiceBroker::GetMediaManager().ProcessEvents();

  // if we don't render the gui there's no reason to start the screensaver.
  // that way the screensaver won't kick in if we maximize the XBMC window
  // after the screensaver start time.
  if (!appPower->GetRenderGUI())
    appPower->ResetScreenSaverTimer();
}

void CApplication::DelayedPlayerRestart()
{
  m_restartPlayerTimer.StartZero();
}

void CApplication::CheckDelayedPlayerRestart()
{
  if (KODI::APPLICATION::OwnerMaintenanceDue(m_restartPlayerTimer.GetRunningDeadline(3s),
                                             std::chrono::steady_clock::now()))
  {
    m_restartPlayerTimer.Stop();
    m_restartPlayerTimer.Reset();
    Restart(true);
  }
}

void CApplication::Restart(bool bSamePosition)
{
  if (!IsPlaybackAdmissionOpen())
    return;

  // this function gets called when the user changes a setting (like noninterleaved)
  // and which means we gotta close & reopen the current playing file

  // first check if we're playing a file
  const auto appPlayer = GetComponent<CApplicationPlayer>();

  // Game clients output PCM and do not need a passthrough restart.
  if (appPlayer->IsPlayingGame())
    return;

  if (!appPlayer->IsPlayingVideo() && !appPlayer->IsPlayingAudio())
    return;

  if (!appPlayer->HasPlayer())
    return;

  // do we want to return to the current position in the file
  if (!bSamePosition)
  {
    // no, then just reopen the file and start at the beginning
    PlayFile(*m_itemCurrentFile, "", true);
    return;
  }

  // else get current position
  double time = GetTime();

  // get player state, needed for dvd's
  std::string state = appPlayer->GetPlayerState();

  // set the requested starttime
  m_itemCurrentFile->SetStartOffset(CUtil::ConvertSecsToMilliSecs(time));

  // reopen the file
  if (PlayFile(*m_itemCurrentFile, "", true))
    appPlayer->SetPlayerState(state);
}

const std::string& CApplication::CurrentFile()
{
  return m_itemCurrentFile->GetPath();
}

std::shared_ptr<CFileItem> CApplication::CurrentFileItemPtr()
{
  return m_itemCurrentFile;
}

CFileItem& CApplication::CurrentFileItem()
{
  return *m_itemCurrentFile;
}

const CFileItem& CApplication::CurrentUnstackedItem()
{
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (stackHelper->IsPlayingStack())
    return stackHelper->GetCurrentStackPart();
  else
    return *m_itemCurrentFile;
}

// Returns the total time in seconds of the current media.  Fractional
// portions of a second are possible - but not necessarily supported by the
// player class.  This returns a double to be consistent with GetTime() and
// SeekTime().
double CApplication::GetTotalTime(bool* notificationQualified) const
{
  double rc = 0.0;

  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying(notificationQualified))
  {
    if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
      rc = static_cast<double>(stackHelper->GetStackTotalTime().count()) / 1000.0;
    else
      rc = static_cast<double>(appPlayer->GetTotalTime()) / 1000.0;
  }

  return rc;
}

// Returns the current time in seconds of the currently playing media.
// Fractional portions of a second are possible.  This returns a double to
// be consistent with GetTotalTime() and SeekTime().
double CApplication::GetTime(bool* notificationQualified) const
{
  double rc = 0.0;

  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying(notificationQualified))
  {
    if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
    {
      uint64_t startOfCurrentFile =
          static_cast<uint64_t>(stackHelper->GetCurrentStackPartStartTime().count());
      rc = (startOfCurrentFile +
            appPlayer->GetTime(notificationQualified && *notificationQualified)) *
           0.001;
    }
    else
      rc = appPlayer->GetTime(notificationQualified && *notificationQualified) * 0.001;
  }

  return rc;
}

// Sets the current position of the currently playing media to the specified
// time in seconds.  Fractional portions of a second are valid.  The passed
// time is the time offset from the beginning of the file as opposed to a
// delta from the current position.  This method accepts a double to be
// consistent with GetTime() and GetTotalTime().
void CApplication::SeekTime(double dTime)
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying() && (dTime >= 0.0))
  {
    if (!appPlayer->CanSeek())
      return;

    if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
    {
      // find the item in the stack we are seeking to, and load the new
      // file if necessary, and calculate the correct seek within the new
      // file.  Otherwise, just fall through to the usual routine if the
      // time is higher than our total time.
      int partNumberToPlay = stackHelper->GetStackPartNumberAtTime(
          std::chrono::milliseconds(static_cast<int64_t>(dTime * 1000.0)));
      uint64_t startOfNewFile = stackHelper->GetStackPartStartTime(partNumberToPlay).count();
      if (partNumberToPlay == stackHelper->GetCurrentPartNumber())
        appPlayer->SeekTime(static_cast<int64_t>(dTime * 1000.0) -
                            static_cast<int64_t>(startOfNewFile));
      else
      {
        // seeking to a new file
        stackHelper->SetStackPartAsCurrent(partNumberToPlay);
        stackHelper->SetSeekingParts(true);
        CFileItem* item = new CFileItem(stackHelper->GetCurrentStackPart());
        item->SetStartOffset(static_cast<int64_t>(dTime * 1000.0) -
                             static_cast<int64_t>(startOfNewFile));
        // don't just call "PlayFile" here, as we are quite likely called from the
        // player thread, so we won't be able to delete ourselves.
        CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 1, 0, static_cast<void*>(item));
      }
      return;
    }
    // convert to milliseconds and perform seek
    appPlayer->SeekTime(static_cast<int64_t>(dTime * 1000.0));
  }
}

float CApplication::GetPercentage(bool* notificationQualified) const
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying(notificationQualified))
  {
    if (appPlayer->GetTotalTime() == 0 && appPlayer->IsPlayingAudio() &&
        m_itemCurrentFile->HasMusicInfoTag())
    {
      const CMusicInfoTag& tag = *m_itemCurrentFile->GetMusicInfoTag();
      if (tag.GetDuration() > 0)
      {
        bool timeQualified = false;
        const double time = GetTime(notificationQualified ? &timeQualified : nullptr);
        if (notificationQualified && !timeQualified)
          *notificationQualified = false;
        return static_cast<float>(time / tag.GetDuration() * 100);
      }
    }

    if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
    {
      bool durationQualified = false;
      double totalTime = GetTotalTime(notificationQualified ? &durationQualified : nullptr);
      if (notificationQualified && !durationQualified)
        *notificationQualified = false;
      if (totalTime > 0.0)
      {
        bool timeQualified = false;
        const double time = GetTime(notificationQualified ? &timeQualified : nullptr);
        if (notificationQualified && !timeQualified)
          *notificationQualified = false;
        return static_cast<float>(time / totalTime * 100);
      }
    }
    else
      return appPlayer->GetPercentage(notificationQualified && *notificationQualified);
  }
  return 0.0f;
}

float CApplication::GetCachePercentage(bool* notificationQualified) const
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying(notificationQualified))
  {
    if (notificationQualified && *notificationQualified)
    {
      const auto progress = CServiceBroker::GetDataCacheCore().AcquireGuiCacheProgressSnapshot();
      const float localProgress = progress.cacheProgress.value_or(progress.playbackPercentage);
      if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
      {
        const double stackTotalSeconds = GetTotalTime(notificationQualified);
        if (stackTotalSeconds > 0.0)
        {
          const double currentFileDurationSeconds =
              static_cast<double>(progress.playbackDuration.count()) / 1000.0;
          const double currentPartStartSeconds =
              static_cast<double>(stackHelper->GetCurrentStackPartStartTime().count()) / 1000.0;
          return static_cast<float>(std::clamp(
              (currentPartStartSeconds + currentFileDurationSeconds *
                                              static_cast<double>(localProgress) * 0.01) /
                  stackTotalSeconds * 100.0,
              0.0, 100.0));
        }
        return GetPercentage(notificationQualified);
      }
      // A missing cache offset is a qualified no-cache result. The coherent
      // snapshot observed both the visible percentage and absent cache state.
      return localProgress;
    }
    if (notificationQualified)
      *notificationQualified = false;
    // Note that the player returns a relative cache percentage and we want an absolute percentage
    if (stackHelper->IsPlayingRegularStack())
    {
      float stackedTotalTime = (float)GetTotalTime();
      // We need to take into account the stack's total time vs. currently playing file's total time
      if (stackedTotalTime > 0.0f)
        return std::min(100.0f,
                        GetPercentage() + (appPlayer->GetCachePercentage() *
                                           appPlayer->GetTotalTime() * 0.001f / stackedTotalTime));
    }
    else
      return std::min(100.0f, appPlayer->GetPercentage() + appPlayer->GetCachePercentage());
  }
  return 0.0f;
}

void CApplication::SeekPercentage(float percent)
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  const auto stackHelper = GetComponent<CApplicationStackHelper>();

  if (appPlayer->IsPlaying() && (percent >= 0.0f))
  {
    if (!appPlayer->CanSeek())
      return;
    if (stackHelper->IsPlayingRegularStack() || stackHelper->IsPlayingResolvedDiscStack())
      SeekTime(static_cast<double>(percent) * 0.01 * GetTotalTime());
    else
      appPlayer->SeekPercentage(percent);
  }
}

std::string CApplication::GetCurrentPlayer()
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  return appPlayer->GetCurrentPlayer();
}

void CApplication::UpdateLibraries()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_UPDATEONSTARTUP))
  {
    CLog::LogF(LOGINFO, "Starting video library startup scan");
    CVideoLibraryQueue::GetInstance().ScanLibrary(
        "", false, !settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_BACKGROUNDUPDATE));
  }

  if (settings->GetBool(CSettings::SETTING_MUSICLIBRARY_UPDATEONSTARTUP))
  {
    CLog::LogF(LOGINFO, "Starting music library startup scan");
    CMusicLibraryQueue::GetInstance().ScanLibrary(
        "", MUSIC_INFO::CMusicInfoScanner::SCAN_NORMAL,
        !settings->GetBool(CSettings::SETTING_MUSICLIBRARY_BACKGROUNDUPDATE));
  }
}

void CApplication::UpdateCurrentPlayArt()
{
  const auto appPlayer = GetComponent<CApplicationPlayer>();
  if (!appPlayer->IsPlayingAudio())
    return;
  //Clear and reload the art for the currently playing item to show updated art on OSD
  m_itemCurrentFile->ClearArt();
  CMusicThumbLoader loader;
  loader.LoadItem(m_itemCurrentFile.get());
  // Mirror changes to GUI item
  CServiceBroker::GetGUI()->GetInfoManager().SetCurrentItem(*m_itemCurrentFile);
}

bool CApplication::ProcessAndStartPlaylist(const std::string& strPlayList,
                                           PLAYLIST::CPlayList& playlist,
                                           PLAYLIST::Id playlistId,
                                           int track)
{
  if (!IsPlaybackAdmissionOpen())
    return false;

  CLog::Log(LOGDEBUG, "CApplication::ProcessAndStartPlaylist({}, {})", strPlayList,
            static_cast<int>(playlistId));

  // initial exit conditions
  // no songs in playlist just return
  if (playlist.size() == 0)
    return false;

  // illegal playlist
  if (playlistId == PLAYLIST::Id::TYPE_NONE || playlistId == PLAYLIST::Id::TYPE_PICTURE)
    return false;

  // setup correct playlist
  CServiceBroker::GetPlaylistPlayer().ClearPlaylist(playlistId);

  // if the playlist contains an internet stream, this file will be used
  // to generate a thumbnail for musicplayer.cover
  m_strPlayListFile = strPlayList;

  // add the items to the playlist player
  CServiceBroker::GetPlaylistPlayer().Add(playlistId, playlist);

  // if we have a playlist
  if (CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId).size())
  {
    // start playing it
    CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(playlistId);
    CServiceBroker::GetPlaylistPlayer().Reset();
    CServiceBroker::GetPlaylistPlayer().Play(track, "");
    return true;
  }
  return false;
}

bool CApplication::GetRenderGUI() const
{
  return GetComponent<CApplicationPowerHandling>()->GetRenderGUI();
}

bool CApplication::SetLanguage(const std::string& strLanguage)
{
  // nothing to be done if the language hasn't changed
  if (strLanguage == CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
                         CSettings::SETTING_LOCALE_LANGUAGE))
    return true;

  return CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
      CSettings::SETTING_LOCALE_LANGUAGE, strLanguage);
}

bool CApplication::LoadLanguage(bool reload)
{
  // load the configured language
  if (!g_langInfo.SetLanguage("", reload))
    return false;

  // set the proper audio and subtitle languages
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  g_langInfo.SetAudioLanguage(settings->GetString(CSettings::SETTING_LOCALE_AUDIOLANGUAGE));
  g_langInfo.SetSubtitleLanguage(settings->GetString(CSettings::SETTING_LOCALE_SUBTITLELANGUAGE));

  return true;
}

void CApplication::SetLoggingIn(bool switchingProfiles)
{
  // don't save skin settings on unloading when logging into another profile
  // because in that case we have already loaded the new profile and
  // would therefore write the previous skin's settings into the new profile
  // instead of into the previous one
  GetComponent<CApplicationSkinHandling>()->m_saveSkinOnUnloading = !switchingProfiles;
}

void CApplication::PrintStartupLog()
{
  CLog::Log(LOGINFO, "-----------------------------------------------------------------------");
  CLog::Log(LOGINFO, "Starting {} ({}). Platform: {} {} {}-bit", CSysInfo::GetAppName(),
            CSysInfo::GetVersion(), g_sysinfo.GetBuildTargetPlatformName(),
            g_sysinfo.GetBuildTargetCpuFamily(), g_sysinfo.GetXbmcBitness());

  std::string buildType;
#if defined(_DEBUG)
  buildType = "Debug";
#elif defined(NDEBUG)
  buildType = "Release";
#else
  buildType = "Unknown";
#endif

  CLog::Log(LOGINFO, "Using {} {} x{}", buildType, CSysInfo::GetAppName(),
            g_sysinfo.GetXbmcBitness());
  CLog::Log(LOGINFO, "{} compiled {} by {} for {} {} {}-bit {} ({})", CSysInfo::GetAppName(),
            CSysInfo::GetBuildDate(), g_sysinfo.GetUsedCompilerNameAndVer(),
            g_sysinfo.GetBuildTargetPlatformName(), g_sysinfo.GetBuildTargetCpuFamily(),
            g_sysinfo.GetXbmcBitness(), g_sysinfo.GetBuildTargetPlatformVersionDecoded(),
            g_sysinfo.GetBuildTargetPlatformVersion());

  std::string deviceModel(g_sysinfo.GetModelName());
  if (!g_sysinfo.GetManufacturerName().empty())
    deviceModel = g_sysinfo.GetManufacturerName() + " " +
                  (deviceModel.empty() ? std::string("device") : deviceModel);
  if (!deviceModel.empty())
    CLog::Log(LOGINFO, "Running on {} with {}, kernel: {} {} {}-bit version {}", deviceModel,
              g_sysinfo.GetOsPrettyNameWithVersion(), g_sysinfo.GetKernelName(),
              g_sysinfo.GetKernelCpuFamily(), g_sysinfo.GetKernelBitness(),
              g_sysinfo.GetKernelVersionFull());
  else
    CLog::Log(LOGINFO, "Running on {}, kernel: {} {} {}-bit version {}",
              g_sysinfo.GetOsPrettyNameWithVersion(), g_sysinfo.GetKernelName(),
              g_sysinfo.GetKernelCpuFamily(), g_sysinfo.GetKernelBitness(),
              g_sysinfo.GetKernelVersionFull());

  CLog::Log(LOGINFO, "FFmpeg version/source: {}", av_version_info());

  std::string cpuModel(CServiceBroker::GetCPUInfo()->GetCPUModel());
  if (!cpuModel.empty())
  {
    CLog::Log(LOGINFO, "Host CPU: {}, {} core{} available", cpuModel,
              CServiceBroker::GetCPUInfo()->GetCPUCount(),
              (CServiceBroker::GetCPUInfo()->GetCPUCount() == 1) ? "" : "s");
  }
  else
    CLog::Log(LOGINFO, "{} CPU core{} available", CServiceBroker::GetCPUInfo()->GetCPUCount(),
              (CServiceBroker::GetCPUInfo()->GetCPUCount() == 1) ? "" : "s");

  // Any system info logging that is unique to a platform
  m_ServiceManager->GetPlatform().PlatformSyslog();

#if defined(__arm__) || defined(__aarch64__)
  CLog::Log(LOGINFO, "ARM Features: Neon {}",
            (CServiceBroker::GetCPUInfo()->GetCPUFeatures() & CPU_FEATURE_NEON) ? "enabled"
                                                                                : "disabled");
#endif
  CSpecialProtocol::LogPaths();

#ifdef HAS_WEB_SERVER
  CLog::Log(LOGINFO, "Webserver extra whitelist paths: {}",
            StringUtils::Join(CCompileInfo::GetWebserverExtraWhitelist(), ", "));
#endif

  // Check, whether libkodi.so was reused (happens on Android, where the system does not unload
  // the lib on activity end, but keeps it loaded (as long as there is enough memory) and reuses
  // it on next activity start.
  static bool firstRun = true;

  CLog::Log(LOGINFO, "The executable running is: {}{}", CUtil::ResolveExecutablePath(),
            firstRun ? "" : " [reused]");

  firstRun = false;

  std::string hostname("[unknown]");
  m_ServiceManager->GetNetwork().GetHostName(hostname);
  CLog::Log(LOGINFO, "Local hostname: {}", hostname);
  std::string lowerAppName = CCompileInfo::GetAppName();
  StringUtils::ToLower(lowerAppName);
  CLog::Log(LOGINFO, "Log File is located: {}.log",
            CSpecialProtocol::TranslatePath("special://logpath/" + lowerAppName));
  CRegExp::LogCheckUtf8Support();
  CLog::Log(LOGINFO, "-----------------------------------------------------------------------");
}

void CApplication::CloseNetworkShares()
{
  CLog::Log(LOGDEBUG, "CApplication::CloseNetworkShares: Closing all network shares");

#if defined(HAS_FILESYSTEM_SMB) && !defined(TARGET_WINDOWS)
  smb.Deinit();
#endif

#ifdef HAS_FILESYSTEM_NFS
  gNfsConnection.Deinit();
#endif

  for (const auto& vfsAddon : CServiceBroker::GetVFSAddonCache().GetAddonInstances())
    vfsAddon->DisconnectAll();
}

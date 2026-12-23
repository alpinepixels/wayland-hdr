/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationSettingsHandling.h"

#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "addons/gui/GUIDialogAddonSettings.h"
#include "application/AppParams.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationSkinHandling.h"
#include "application/ApplicationVolumeHandling.h"
#include "application/ApplicationRendererSelection.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "dialogs/GUIDialogOK.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/SettingConditions.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "resources/ResourcesComponent.h"
#include "resources/LocalizeStrings.h"
#include "windowing/WinSystem.h"
#include "rendering/GraphicsSessionAuthority.h"
#include "rendering/vulkan/VulkanGuiLegacyAppearance.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "utils/StringUtils.h"

#if defined(TARGET_DARWIN_OSX)
#include "utils/StringUtils.h"
#endif

namespace
{
std::string Localize(int id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string RendererPreferenceLabel(std::string_view preference)
{
  if (preference == "auto" || preference.empty())
    return Localize(40901);
  if (preference == "vulkan")
    return Localize(40902);
  if (preference == "gl")
    return Localize(40903);
  return std::string(preference);
}

void PromptGraphicsRestart(const std::string& message)
{
  const auto response = KODI::MESSAGING::HELPERS::ShowYesNoDialogText(
      CVariant{Localize(40920)}, CVariant{message}, CVariant{Localize(40922)},
      CVariant{Localize(40923)});
  if (response == KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
}

void HandleRenderDevicePreferenceUpdate(const std::shared_ptr<const CSetting>& setting)
{
  if (!CSettingConditions::Check("integratedwaylandvulkan", "true", setting))
    return;

  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  if (!settings)
    return;

  if (!settings->Save())
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{Localize(40920)}, CVariant{Localize(40945)});
    return;
  }

  PromptGraphicsRestart(Localize(40944));
}

void HandleRendererPreferenceUpdate(std::string_view savedRendererPreference)
{
  if (!IsIntegratedWaylandRenderingSession())
    return;

  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  const auto authority = CServiceBroker::GetGraphicsSessionAuthority();
  const auto session = authority ? authority->Snapshot() : std::nullopt;
  const auto appParams = CServiceBroker::GetAppParams();
  if (!settings || !authority || !session || !authority->IsCurrent(*session) || !appParams)
    return;

  const auto action = ResolveRendererPreferenceChangeAction(
      savedRendererPreference, settings->GetString("videoplayer.decoderbackend"),
      session->Backend(), appParams->GetRendererCommandLineOverride());
  if (action == RendererPreferenceChangeAction::NONE)
    return;

  if (!settings->Save())
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{Localize(40920)}, CVariant{Localize(40927)});
    return;
  }

  const auto commandLineOverride = appParams->GetRendererCommandLineOverride();
  if (action == RendererPreferenceChangeAction::EXPLAIN_COMMAND_LINE_OVERRIDE)
  {
    const std::string overrideName = commandLineOverride
                                        ? RendererPreferenceLabel(
                                              *commandLineOverride == StartupRendererOverride::VULKAN
                                                  ? "vulkan"
                                                  : *commandLineOverride == StartupRendererOverride::GL
                                                        ? "gl"
                                                        : "auto")
                                        : std::string{};
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{Localize(40920)},
        CVariant{StringUtils::Format(Localize(40924),
                                     RendererPreferenceLabel(savedRendererPreference),
                                     overrideName)});
    return;
  }

  if (action == RendererPreferenceChangeAction::REQUIRE_DECODER_RESOLUTION)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{Localize(40920)},
        CVariant{StringUtils::Format(Localize(40925),
                                     RendererPreferenceLabel(savedRendererPreference))});
    return;
  }

  PromptGraphicsRestart(
      StringUtils::Format(Localize(40921), RendererPreferenceLabel(savedRendererPreference)));
}

bool IsPlaying(const std::string& condition,
               const std::string& value,
               const SettingConstPtr& setting)
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  return appPlayer ? appPlayer->IsPlaying() : false;
}
} // namespace

void CApplicationSettingsHandling::RegisterSettings()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CSettingsManager* settingsMgr = settings->GetSettingsManager();

  settingsMgr->RegisterSettingsHandler(this);

  settingsMgr->RegisterCallback(this, {CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_CONFIG,
                                       CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,
                                       CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,
                                       CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH,
                                       CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK,
                                       CSettings::SETTING_LOOKANDFEEL_SKIN,
                                       CSettings::SETTING_LOOKANDFEEL_SKINSETTINGS,
                                       CSettings::SETTING_LOOKANDFEEL_FONT,
                                       CSettings::SETTING_LOOKANDFEEL_SKINTHEME,
                                       CSettings::SETTING_LOOKANDFEEL_SKINCOLORS,
                                       CSettings::SETTING_LOOKANDFEEL_SKINZOOM,
                                       CSettings::SETTING_LOOKANDFEEL_CLASSICSKINCOLOURS,
                                       CSettings::SETTING_MUSICPLAYER_REPLAYGAINPREAMP,
                                       CSettings::SETTING_MUSICPLAYER_REPLAYGAINNOGAINPREAMP,
                                       CSettings::SETTING_MUSICPLAYER_REPLAYGAINTYPE,
                                       CSettings::SETTING_MUSICPLAYER_REPLAYGAINAVOIDCLIPPING,
                                       CSettings::SETTING_SCRAPERS_MUSICVIDEOSDEFAULT,
                                       CSettings::SETTING_SCREENSAVER_MODE,
                                       CSettings::SETTING_SCREENSAVER_PREVIEW,
                                       CSettings::SETTING_SCREENSAVER_SETTINGS,
                                       CSettings::SETTING_AUDIOCDS_SETTINGS,
                                       CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION,
                                       CSettings::SETTING_VIDEOSCREEN_GUIOUTPUTMODE,
                                       CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND,
                                       CSettings::SETTING_VIDEOSCREEN_VULKANRENDERDEVICE,
                                       CSettings::SETTING_VIDEOSCREEN_TESTPATTERN,
                                       CSettings::SETTING_VIDEOPLAYER_USEMEDIACODEC,
                                       CSettings::SETTING_VIDEOPLAYER_USEMEDIACODECSURFACE,
                                       CSettings::SETTING_VIDEOPLAYER_USEDECODERFILTER,
                                       CSettings::SETTING_AUDIOOUTPUT_VOLUMESTEPS,
                                       CSettings::SETTING_SOURCE_VIDEOS,
                                       CSettings::SETTING_SOURCE_MUSIC,
                                       CSettings::SETTING_SOURCE_PICTURES,
                                       CSettings::SETTING_VIDEOSCREEN_FAKEFULLSCREEN,
                                       CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND_ACTIVE,
                                       CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND_RESTART,
                                       CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS});

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!appPlayer)
    return;

  settingsMgr->RegisterCallback(
      &appPlayer->GetSeekHandler(),
      {CSettings::SETTING_VIDEOPLAYER_SEEKDELAY, CSettings::SETTING_VIDEOPLAYER_SEEKSTEPS,
       CSettings::SETTING_MUSICPLAYER_SEEKDELAY, CSettings::SETTING_MUSICPLAYER_SEEKSTEPS});

  settingsMgr->AddDynamicCondition("isplaying", IsPlaying);

  settings->RegisterSubSettings(this);
}

void CApplicationSettingsHandling::UnregisterSettings()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CSettingsManager* settingsMgr = settings->GetSettingsManager();
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!appPlayer)
    return;

  settings->UnregisterSubSettings(this);
  settingsMgr->RemoveDynamicCondition("isplaying");
  settingsMgr->UnregisterCallback(&appPlayer->GetSeekHandler());
  settingsMgr->UnregisterCallback(this);
  settingsMgr->UnregisterSettingsHandler(this);
}

void CApplicationSettingsHandling::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appSkin = components.GetComponent<CApplicationSkinHandling>();
  if (appSkin->OnSettingChanged(*setting))
    return;

  const auto appVolume = components.GetComponent<CApplicationVolumeHandling>();
  if (appVolume->OnSettingChanged(*setting))
    return;

  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  if (appPower->OnSettingChanged(*setting))
    return;

  const std::string& settingId = setting->GetId();

  if (settingId == CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND)
    HandleRendererPreferenceUpdate(
        std::static_pointer_cast<const CSettingString>(setting)->GetValue());
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_VULKANRENDERDEVICE)
    HandleRenderDevicePreferenceUpdate(setting);
  else if (settingId == CSettings::SETTING_LOOKANDFEEL_CLASSICSKINCOLOURS)
  {
    // The transform is applied when the completed GUI is composited, so the next
    // composition uses the new value. Republish the whole GUI so a quiet screen is
    // composited again; no swapchain, metadata or decoder change is involved.
    KODI::RENDERING::VULKAN::SetVulkanGuiLegacyAppearanceSetting(
        std::static_pointer_cast<const CSettingBool>(setting)->GetValue());
    auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    windowManager.MarkDirty();
    windowManager.RequestGuiPublication();
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_GUIOUTPUTMODE)
    ApplyGuiOutputModePreference();
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_FAKEFULLSCREEN)
  {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
      CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(
          CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution(), true);
  }
  else if (ClassifyPlaybackSettingChange(settingId) ==
           PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT)
  {
    const auto activeAE = CServiceBroker::GetActiveAE();
    const uint64_t generation = activeAE ? activeAE->BeginPassthroughSettingsChange() : 0;
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    if (appPlayer)
      appPlayer->OnAudioOutputSettingsChanged(generation);
  }
  else if (settingId == CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS)
  {
    // Versions flattening happens in the database, before caching the items list
    // Toggling flattening mode requires removal of obsolete cache files in order for the media
    // window to refresh and display according to the new mode.
    CUtil::DeleteVideoDatabaseDirectoryCache();
    CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  }
}

bool CApplicationSettingsHandling::ApplyGuiOutputModePreference(bool normalizeSavedPreference,
                                                                bool candidateNeedsAdoption)
{
  const auto winSystem = CServiceBroker::GetWinSystem();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  auto& components = CServiceBroker::GetAppComponents();
  const auto policy = components.GetComponent<CApplicationPresentationPolicy>();
  if (!winSystem || !settings || !policy)
    return false;

  const int stored = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_GUIOUTPUTMODE);
  const auto override = CServiceBroker::GetAppParams()->GetGuiOverride();
  const bool forced = override != StartupGuiOverride::UNSPECIFIED;
  const auto savedMode =
      stored == static_cast<int>(GuiOutputMode::HDR) ? GuiOutputMode::HDR : GuiOutputMode::SDR;
  const auto mode = CApplicationPresentationPolicy::ResolveStartupPreference(override, savedMode);
  const auto capability = winSystem->GetHDRGuiOutputCapability();
  if (forced && mode == GuiOutputMode::HDR &&
      capability == KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED)
  {
    CLog::Log(
        LOGERROR,
        "GUI-OUTPUT requested=HDR forced=true result=UNSUPPORTED capabilityAuthoritative=true");
    return false;
  }
  const auto update = policy->SetGuiOutputMode(mode, capability);
  if (!forced && normalizeSavedPreference && stored != static_cast<int>(update.normalizedGuiMode))
    settings->SetInt(CSettings::SETTING_VIDEOSCREEN_GUIOUTPUTMODE,
                     static_cast<int>(update.normalizedGuiMode));
  if (ShouldDispatchGuiOutputRequest(update.changed, candidateNeedsAdoption))
    winSystem->OnRuntimeOutputRequestChanged(update.request);

  if (mode == GuiOutputMode::HDR && capability == KODI::WINDOWING::HDRGuiOutputCapability::UNKNOWN)
  {
    CLog::Log(LOGINFO, "GUI-OUTPUT requested=HDR forced={} state=PREFERENCE_PUBLISHED", forced);
    CLog::Log(LOGINFO, "GUI-OUTPUT requested=HDR forced={} state=PENDING_CAPABILITY", forced);
    return true;
  }

  const char* requested = forced ? (mode == GuiOutputMode::HDR ? "HDR" : "SDR") : "SAVED";
  const char* resolved =
      update.request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR ? "PQ" : "SDR";
  CLog::Log(LOGINFO, "GUI-OUTPUT requested={} forced={} resolved={} result=ACCEPTED generation={}",
            requested, forced, resolved, update.request.generation);
  return true;
}

void CApplicationSettingsHandling::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  if (appPower->OnSettingAction(*setting))
    return;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND_RESTART)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    HandleRendererPreferenceUpdate(
        settings->GetString(CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND));
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND_ACTIVE)
  {
    const auto authority = CServiceBroker::GetGraphicsSessionAuthority();
    const auto session = authority ? authority->Snapshot() : std::nullopt;
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto localize = [](int id)
    { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };
    std::string active = "Unknown";
    if (session && authority->IsCurrent(*session))
    {
      if (session->Backend() == RenderBackend::VULKAN)
        active = localize(40902);
      else if (session->Backend() == RenderBackend::OPENGL)
        active = localize(40903);
    }

    const auto requestedValue = settings->GetString(CSettings::SETTING_VIDEOSCREEN_RENDERERBACKEND);
    std::string requested = requestedValue;
    if (requestedValue == "auto")
      requested = localize(40901);
    else if (requestedValue == "vulkan")
      requested = localize(40902);
    else if (requestedValue == "gl")
      requested = localize(40903);

    const auto message = StringUtils::Format(localize(40910), active, requested);
    CGUIDialogOK::ShowAndGetInput(CVariant{localize(40908)}, CVariant{message});
  }
  else if (settingId == CSettings::SETTING_LOOKANDFEEL_SKINSETTINGS)
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_SKIN_SETTINGS);
  else if (settingId == CSettings::SETTING_AUDIOCDS_SETTINGS)
  {
    ADDON::AddonPtr addon;
    if (CServiceBroker::GetAddonMgr().GetAddon(
            CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
                CSettings::SETTING_AUDIOCDS_ENCODER),
            addon, ADDON::AddonType::AUDIOENCODER, ADDON::OnlyEnabled::CHOICE_YES))
      CGUIDialogAddonSettings::ShowForAddon(addon);
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION)
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_SCREEN_CALIBRATION);
  else if (settingId == CSettings::SETTING_SOURCE_VIDEOS)
  {
    std::vector<std::string> params{"library://video/files.xml", "return"};
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_VIDEO_NAV, params);
  }
  else if (settingId == CSettings::SETTING_SOURCE_MUSIC)
  {
    std::vector<std::string> params{"library://music/files.xml", "return"};
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_MUSIC_NAV, params);
  }
  else if (settingId == CSettings::SETTING_SOURCE_PICTURES)
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_PICTURES);
}

bool CApplicationSettingsHandling::OnSettingUpdate(const std::shared_ptr<CSetting>& setting,
                                                   const char* oldSettingId,
                                                   const TiXmlNode* oldSettingNode)
{
  if (!setting)
    return false;

#if defined(TARGET_DARWIN_OSX)
  if (setting->GetId() == CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)
  {
    std::shared_ptr<CSettingString> audioDevice = std::static_pointer_cast<CSettingString>(setting);
    // Gotham and older didn't enumerate audio devices per stream on osx
    // add stream0 per default which should be ok for all old settings.
    if (!StringUtils::EqualsNoCase(audioDevice->GetValue(), "DARWINOSX:default") &&
        StringUtils::FindWords(audioDevice->GetValue().c_str(), ":stream") == std::string::npos)
    {
      std::string newSetting = audioDevice->GetValue();
      newSetting += ":stream0";
      return audioDevice->SetValue(newSetting);
    }
  }
#endif

  return false;
}

void CApplicationSettingsHandling::OnSettingsLoaded()
{
  // Settings are loaded (startup or profile switch): hand the current value to the
  // GUI compositor, which otherwise keeps the setting default.
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  if (settings)
    KODI::RENDERING::VULKAN::SetVulkanGuiLegacyAppearanceSetting(
        settings->GetBool(CSettings::SETTING_LOOKANDFEEL_CLASSICSKINCOLOURS));
}

bool CApplicationSettingsHandling::Load(const TiXmlNode* settings)
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appVolume = components.GetComponent<CApplicationVolumeHandling>();
  return appVolume->Load(settings);
}

bool CApplicationSettingsHandling::Save(TiXmlNode* settings) const
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appVolume = components.GetComponent<CApplicationVolumeHandling>();
  return appVolume->Save(settings);
}

PlaybackSettingChangeAction ClassifyPlaybackSettingChange(std::string_view settingId)
{
  if (settingId == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_CONFIG ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH ||
      settingId == CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK)
    return PlaybackSettingChangeAction::REEVALUATE_AUDIO_OUTPUT;

  return PlaybackSettingChangeAction::NONE;
}

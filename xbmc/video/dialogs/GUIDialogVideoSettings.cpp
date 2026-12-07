/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogVideoSettings.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogYesNo.h"
#include "input/actions/Action.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboScalerPresets.h"
#include "input/actions/ActionIDs.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/lib/SettingsManager.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/LangCodeExpander.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoStreamSelect.h"
#include "video/ViewModeSettings.h"
#include "windowing/WinSystem.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <utility>

#define SETTING_VIDEO_VIEW_MODE           "video.viewmode"
#define SETTING_VIDEO_ZOOM                "video.zoom"
#define SETTING_VIDEO_PIXEL_RATIO         "video.pixelratio"
#define SETTING_VIDEO_BRIGHTNESS          "video.brightness"
#define SETTING_VIDEO_CONTRAST            "video.contrast"
#define SETTING_VIDEO_GAMMA               "video.gamma"
#define SETTING_VIDEO_NONLIN_STRETCH      "video.nonlinearstretch"
#define SETTING_VIDEO_POSTPROCESS         "video.postprocess"
#define SETTING_VIDEO_VERTICAL_SHIFT      "video.verticalshift"
#define SETTING_VIDEO_TONEMAP_METHOD      "video.tonemapmethod"
#define SETTING_VIDEO_TONEMAP_PARAM       "video.tonemapparam"
#define SETTING_VIDEO_PEAK_DETECTION      "video.peakdetection"
#define SETTING_VIDEO_ORIENTATION         "video.orientation"

#define SETTING_VIDEO_VDPAU_NOISE         "vdpau.noise"
#define SETTING_VIDEO_VDPAU_SHARPNESS     "vdpau.sharpness"

#define SETTING_VIDEO_INTERLACEMETHOD     "video.interlacemethod"
#define SETTING_VIDEO_SCALINGMETHOD       "video.scalingmethod"
#define SETTING_VIDEO_DEBAND              "video.deband"

#define SETTING_VIDEO_STEREOSCOPICMODE    "video.stereoscopicmode"
#define SETTING_VIDEO_STEREOSCOPICINVERT  "video.stereoscopicinvert"

#define SETTING_VIDEO_MAKE_DEFAULT        "video.save"
#define SETTING_VIDEO_CALIBRATION         "video.calibration"
#define SETTING_VIDEO_STREAM              "video.stream"

namespace
{
constexpr const char* VIDEO_SETTINGS_CONTEXT_HELP_PROPERTY = "VideoSettings.ContextHelp";
constexpr const char* VIDEO_SETTINGS_CONTEXT_HELP_AVAILABLE_PROPERTY =
    "VideoSettings.ContextHelpAvailable";
constexpr const char* VIDEO_SETTINGS_CONTEXT_STATUS_AVAILABLE_PROPERTY =
    "VideoSettings.ContextStatusAvailable";

constexpr int CONTROL_VIDEO_SETTINGS_SOURCE_BADGE = 61;
constexpr int CONTROL_VIDEO_SETTINGS_CONTEXT_STATUS = 62;

std::string GetVideoSettingsSourceLabel(
    const KODI::VIDEO::VideoSettingsPlaybackState& state)
{
  using Source = KODI::VIDEO::VideoSettingsSourceKind;

  switch (state.source)
  {
    case Source::SDR:
      return "SDR";

    case Source::HDR10:
      return "HDR10";

    case Source::HDR10_PLUS:
      return "HDR10+";

    case Source::HLG:
      return "HLG";

    case Source::DOLBY_VISION_P5:
      return "Dolby Vision P5";

    case Source::DOLBY_VISION_P7:
      return "Dolby Vision P7";

    case Source::DOLBY_VISION_P7_FEL:
      return "Dolby Vision P7 FEL";

    case Source::DOLBY_VISION_P8_1:
      return "Dolby Vision P8.1";

    case Source::DOLBY_VISION_P8_4:
      return "Dolby Vision P8.4";

    case Source::DOLBY_VISION_OTHER:
      return state.dolbyVisionProfile > 0
                 ? StringUtils::Format(
                       "Dolby Vision P{}",
                       state.dolbyVisionProfile)
                 : "Dolby Vision";

    case Source::UNKNOWN:
    default:
      return {};
  }
}

void VideoViewModesOptionFiller(const std::shared_ptr<const CSetting>& setting,
                                std::vector<IntegerSettingOption>& list,
                                int& current)
{
  CViewModeSettings::ViewModesFiller(setting, list, current);

  const auto appPlayer =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto presentation = appPlayer ? appPlayer->GetVideoPresentationInfo()
                                      : KODI::VIDEO::VideoPresentationInfo{};
  std::erase_if(list, [&presentation](const IntegerSettingOption& option)
  {
    return !KODI::VIDEO::IsVideoViewModeOptionApplicable(option.value, presentation);
  });
}
}

CGUIDialogVideoSettings::CGUIDialogVideoSettings()
    : CGUIDialogSettingsManualBase(WINDOW_DIALOG_VIDEO_OSD_SETTINGS, "DialogSettings.xml")
{ }

CGUIDialogVideoSettings::~CGUIDialogVideoSettings() = default;

bool CGUIDialogVideoSettings::OnAction(const CAction& action)
{
  if (action.GetID() == ACTION_SHOW_INFO)
  {
    m_contextHelpVisible = !m_contextHelpVisible;
    SetProperty(VIDEO_SETTINGS_CONTEXT_HELP_PROPERTY, m_contextHelpVisible);
    return true;
  }

  return CGUIDialogSettingsManualBase::OnAction(action);
}

void CGUIDialogVideoSettings::FrameMove()
{
  CGUIDialogSettingsManualBase::FrameMove();
  RefreshVideoSettingsApplicability();
  UpdateContextPlaybackState();
}

void CGUIDialogVideoSettings::UpdateContextPlaybackState()
{
  std::string sourceLabel;
  std::string contextStatus;
  bool contextStatusAvailable = false;

  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer =
      components.GetComponent<CApplicationPlayer>();

  if (appPlayer && appPlayer->HasPlayer())
  {
    const auto playbackState =
        appPlayer->GetVideoSettingsPlaybackState();

    if (playbackState.valid)
    {
      sourceLabel =
          GetVideoSettingsSourceLabel(playbackState);

      const auto focusedControl =
          GetSettingControl(GetFocusedControlID());

      const bool peakDetectionFocused =
          focusedControl &&
          focusedControl->GetSetting() &&
          focusedControl->GetSetting()->GetId() ==
              SETTING_VIDEO_PEAK_DETECTION;

      if (peakDetectionFocused && !sourceLabel.empty())
      {
        const CVideoSettings videoSettings =
            appPlayer->GetVideoSettings();

        const auto& strings =
            CServiceBroker::GetResourcesComponent()
                .GetLocalizeStrings();

        int preferenceString = 16040;

        switch (videoSettings.m_PeakDetectionPreference)
        {
          case VS_PEAKDETECTION_OFF:
            preferenceString = 16039;
            break;

          case VS_PEAKDETECTION_ON:
            preferenceString = 16041;
            break;

          case VS_PEAKDETECTION_AUTO:
          default:
            preferenceString = 16040;
            break;
        }

        const int effectiveString =
            !playbackState.peakDetectionKnown
                ? 16055
                : playbackState.peakDetection ==
                          KODI::VIDEO::
                              VideoSettingsPeakDetectionEffective::
                                  ENABLED
                      ? 16053
                      : 16054;

        const int stateString =
            !playbackState.policyComparisonAvailable
                ? 16055
                : playbackState.policyCurrent
                      ? 16051
                      : 16052;

        contextStatus = StringUtils::Format(
            "{}[CR]{}: {}[CR]{}: {}[CR]{}: {}[CR]{}: {}",
            strings.Get(16046),
            strings.Get(16047),
            sourceLabel,
            strings.Get(16048),
            strings.Get(preferenceString),
            strings.Get(16049),
            strings.Get(effectiveString),
            strings.Get(16050),
            strings.Get(stateString));

        contextStatusAvailable = true;
      }
    }
  }

  if (sourceLabel != m_playbackSourceLabel)
  {
    m_playbackSourceLabel = sourceLabel;

    SetControlLabel(
        CONTROL_VIDEO_SETTINGS_SOURCE_BADGE,
        CVariant(m_playbackSourceLabel));
  }

  if (contextStatus != m_contextPlaybackStatus)
  {
    m_contextPlaybackStatus = contextStatus;

    SetControlLabel(
        CONTROL_VIDEO_SETTINGS_CONTEXT_STATUS,
        CVariant(m_contextPlaybackStatus));
  }

  if (contextStatusAvailable !=
      m_contextPlaybackStatusAvailable)
  {
    m_contextPlaybackStatusAvailable =
        contextStatusAvailable;

    SetProperty(
        VIDEO_SETTINGS_CONTEXT_STATUS_AVAILABLE_PROPERTY,
        m_contextPlaybackStatusAvailable);
  }
}

void CGUIDialogVideoSettings::RefreshVideoSettingsApplicability()
{
  const auto appPlayer =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!appPlayer)
    return;

  const auto presentation = appPlayer->GetVideoPresentationInfo();
  ApplyVideoSettingsApplicability(
      KODI::VIDEO::ResolveVideoSettingsCapabilities(presentation));
  RefreshVideoSettingOptions(presentation);
}

void CGUIDialogVideoSettings::ApplyVideoSettingsApplicability(
    const KODI::VIDEO::VideoSettingsCapabilities& capabilities)
{
  using KODI::VIDEO::VideoSettingAvailability;

  bool changed = false;
  const auto apply = [&](const char* id,
                         const KODI::VIDEO::VideoSettingApplicability& applicability)
  {
    const auto setting = GetSetting(id);
    if (!setting)
      return;

    bool visible = true;
    bool enabled = false;
    switch (applicability.availability)
    {
      case VideoSettingAvailability::AVAILABLE:
        enabled = true;
        break;
      case VideoSettingAvailability::UNAVAILABLE:
        break;
      case VideoSettingAvailability::HIDDEN:
        visible = false;
        break;
      case VideoSettingAvailability::UNKNOWN:
        break;
    }

    if (setting->GetVisible() != visible)
    {
      setting->SetVisible(visible);
      changed = true;
    }
    if (setting->GetEnabled() != enabled)
    {
      setting->SetEnabled(enabled);
      changed = true;
    }
  };

  apply(SETTING_VIDEO_STREAM, capabilities.videoStreamSelection);
  apply(SETTING_VIDEO_INTERLACEMETHOD, capabilities.deinterlace);
  apply(SETTING_VIDEO_SCALINGMETHOD, capabilities.scalingMethod);
  apply(SETTING_VIDEO_DEBAND, capabilities.deband);
  apply(SETTING_VIDEO_VIEW_MODE, capabilities.viewMode);
  apply(SETTING_VIDEO_ZOOM, capabilities.zoom);
  apply(SETTING_VIDEO_VERTICAL_SHIFT, capabilities.verticalShift);
  apply(SETTING_VIDEO_PIXEL_RATIO, capabilities.pixelRatio);
  apply(SETTING_VIDEO_ORIENTATION, capabilities.orientation);
  apply(SETTING_VIDEO_NONLIN_STRETCH, capabilities.nonLinearStretch);
  apply(SETTING_VIDEO_BRIGHTNESS, capabilities.brightness);
  apply(SETTING_VIDEO_CONTRAST, capabilities.contrast);
  apply(SETTING_VIDEO_TONEMAP_METHOD, capabilities.toneMapping);
  apply(SETTING_VIDEO_TONEMAP_PARAM, capabilities.toneMappingParameter);
  apply(SETTING_VIDEO_PEAK_DETECTION, capabilities.peakDetection);
  apply(SETTING_VIDEO_STEREOSCOPICMODE, capabilities.stereo);
  apply(SETTING_VIDEO_STEREOSCOPICINVERT, capabilities.stereoInvert);
  apply(SETTING_VIDEO_MAKE_DEFAULT, capabilities.saveDefaults);
  apply(SETTING_VIDEO_CALIBRATION, capabilities.calibration);

  if (changed)
  {
    const int focusedId = GetFocusedControlID();
    const auto focused = GetSettingControl(focusedId);
    const auto focusedSetting = focused ? focused->GetSetting() : nullptr;
    const bool focusWasHidden = focusedSetting && !focusedSetting->IsVisible();

    UpdateSettings();

    if (focusWasHidden)
    {
      const int focusedIndex = focusedId - CONTROL_SETTINGS_START_CONTROL;
      int replacement = -1;
      for (int distance = 1; distance <= static_cast<int>(m_settingControls.size()); ++distance)
      {
        const int following = focusedIndex + distance;
        const int preceding = focusedIndex - distance;
        if (replacement < 0 && following >= 0 &&
            following < static_cast<int>(m_settingControls.size()))
        {
          const auto setting = m_settingControls[following]->GetSetting();
          if (setting && setting->IsVisible() && setting->IsEnabled())
            replacement = CONTROL_SETTINGS_START_CONTROL + following;
        }
        if (replacement < 0 && preceding >= 0 &&
            preceding < static_cast<int>(m_settingControls.size()))
        {
          const auto setting = m_settingControls[preceding]->GetSetting();
          if (setting && setting->IsVisible() && setting->IsEnabled())
            replacement = CONTROL_SETTINGS_START_CONTROL + preceding;
        }
        if (replacement >= 0)
          break;
      }
      if (replacement >= 0)
      {
        if (auto* oldControl = GetControl(focusedId))
          oldControl->SetFocus(false);
        if (auto* newControl = GetControl(replacement))
          newControl->SetFocus(true);
      }
    }
  }
}

void CGUIDialogVideoSettings::RefreshVideoSettingOptions(
    const KODI::VIDEO::VideoPresentationInfo& presentation)
{
  const auto methods = presentation.IsCurrent()
                           ? presentation.rendererCapabilities.deinterlaceMethods
                           : std::nullopt;
  if (methods != m_lastDeinterlaceMethods)
  {
    m_lastDeinterlaceMethods = methods;
    UpdateSettingControl(SETTING_VIDEO_INTERLACEMETHOD);
  }

  const auto scalingMethods = presentation.IsCurrent()
                                  ? presentation.rendererCapabilities.scalingMethods
                                  : std::nullopt;
  if (scalingMethods != m_lastScalingMethods)
  {
    m_lastScalingMethods = scalingMethods;
    UpdateSettingControl(SETTING_VIDEO_SCALINGMETHOD);
  }

  const auto renderFeatures = presentation.IsCurrent()
                                  ? presentation.rendererCapabilities.renderFeatures
                                  : std::nullopt;
  if (renderFeatures != m_lastRenderFeatures)
  {
    m_lastRenderFeatures = renderFeatures;
    UpdateSettingControl(SETTING_VIDEO_VIEW_MODE);
  }

  const auto streamCount = presentation.IsCurrent()
                               ? presentation.selectableVideoStreamCount
                               : std::nullopt;
  if (streamCount != m_lastSelectableVideoStreamCount)
  {
    m_lastSelectableVideoStreamCount = streamCount;
    UpdateSettingControl(SETTING_VIDEO_STREAM);
  }

  int toneMapMethods = -1;
  if (presentation.IsCurrent() && presentation.rendererCapabilities.colorCapabilities &&
      presentation.rendererCapabilities.colorCapabilities->toneMapMethods)
    toneMapMethods = static_cast<int>(
        *presentation.rendererCapabilities.colorCapabilities->toneMapMethods);

  const auto appPlayer =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (appPlayer)
  {
    const auto videoSettings = appPlayer->GetVideoSettings();
    const float parameter = std::isfinite(videoSettings.m_ToneMapParam)
                                ? videoSettings.m_ToneMapParam
                                : -1.0F;
    const auto optionState = std::make_tuple(toneMapMethods,
                                             static_cast<int>(videoSettings.m_ToneMapMethod),
                                             parameter);
    if (optionState != m_lastToneMapOptionState)
    {
      m_lastToneMapOptionState = optionState;
      UpdateSettingControl(SETTING_VIDEO_TONEMAP_METHOD);
    }
  }
}

void CGUIDialogVideoSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == NULL)
    return;

  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  const std::string &settingId = setting->GetId();
  if (settingId == SETTING_VIDEO_INTERLACEMETHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_InterlaceMethod = static_cast<EINTERLACEMETHOD>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_SCALINGMETHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_ScalingMethod = static_cast<ESCALINGMETHOD>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_DEBAND)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_DebandPreset = static_cast<EDEBANDPRESET>(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STREAM)
  {
    m_videoStream = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    // only change the video stream if a different one has been asked for
    if (appPlayer->GetVideoStream() != m_videoStream)
    {
      appPlayer->SetVideoStream(m_videoStream); // Set the video stream to the one selected
      UpdateSettingControl(SETTING_VIDEO_STREAM);
    }
  }
  else if (settingId == SETTING_VIDEO_VIEW_MODE)
  {
    int value = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    const CVideoSettings vs = appPlayer->GetVideoSettings();

    appPlayer->SetRenderViewMode(value, vs.m_CustomZoomAmount, vs.m_CustomPixelRatio,
                                 vs.m_CustomVerticalShift, vs.m_CustomNonLinStretch);

    m_viewModeChanged = true;
    GetSettingsManager()->SetNumber(SETTING_VIDEO_ZOOM, static_cast<double>(vs.m_CustomZoomAmount));
    GetSettingsManager()->SetNumber(SETTING_VIDEO_PIXEL_RATIO,
                                    static_cast<double>(vs.m_CustomPixelRatio));
    GetSettingsManager()->SetNumber(SETTING_VIDEO_VERTICAL_SHIFT,
                                    static_cast<double>(vs.m_CustomVerticalShift));
    GetSettingsManager()->SetBool(SETTING_VIDEO_NONLIN_STRETCH, vs.m_CustomNonLinStretch);
    m_viewModeChanged = false;
  }
  else if (settingId == SETTING_VIDEO_ZOOM ||
           settingId == SETTING_VIDEO_VERTICAL_SHIFT ||
           settingId == SETTING_VIDEO_PIXEL_RATIO ||
           settingId == SETTING_VIDEO_NONLIN_STRETCH)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    if (settingId == SETTING_VIDEO_ZOOM)
      vs.m_CustomZoomAmount = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_VERTICAL_SHIFT)
      vs.m_CustomVerticalShift = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_PIXEL_RATIO)
      vs.m_CustomPixelRatio = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_NONLIN_STRETCH)
      vs.m_CustomNonLinStretch = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();

    // try changing the view mode to custom. If it already is set to custom
    // manually call the render manager
    if (GetSettingsManager()->GetInt(SETTING_VIDEO_VIEW_MODE) != ViewModeCustom)
      GetSettingsManager()->SetInt(SETTING_VIDEO_VIEW_MODE, ViewModeCustom);
    else
      appPlayer->SetRenderViewMode(vs.m_ViewMode, vs.m_CustomZoomAmount, vs.m_CustomPixelRatio,
                                   vs.m_CustomVerticalShift, vs.m_CustomNonLinStretch);
  }
  else if (settingId == SETTING_VIDEO_POSTPROCESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_PostProcess = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_BRIGHTNESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Brightness = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_CONTRAST)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Contrast = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_GAMMA)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Gamma = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_VDPAU_NOISE)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_NoiseReduction = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_VDPAU_SHARPNESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Sharpness = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_TONEMAP_METHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    const auto method = static_cast<KODI::VIDEO::VideoToneMapMethod>(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    vs.m_ToneMapMethod = static_cast<ETONEMAPMETHOD>(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    // A deliberate method change selects that method's canonical parameter.
    // Persisted values are not rewritten on load: in particular, legacy
    // Reinhard 1.0 remains visible as unsupported until the user changes it.
    if (method != KODI::VIDEO::VideoToneMapMethod::ACES &&
        !KODI::VIDEO::IsVideoToneMapParameterValid(method, vs.m_ToneMapParam))
      vs.m_ToneMapParam = static_cast<float>(
          KODI::VIDEO::GetDefaultVideoToneMapParameter(method));
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_TONEMAP_PARAM)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_ToneMapParam = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_PEAK_DETECTION)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_PeakDetectionPreference = static_cast<EPEAKDETECTIONPREFERENCE>(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_ORIENTATION)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Orientation = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STEREOSCOPICMODE)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_StereoMode = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STEREOSCOPICINVERT)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_StereoInvert = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
}

void CGUIDialogVideoSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == NULL)
    return;

  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  const std::string &settingId = setting->GetId();
  if (settingId == SETTING_VIDEO_CALIBRATION)
  {
    const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

    auto settingsComponent = CServiceBroker::GetSettingsComponent();
    if (!settingsComponent)
      return;

    auto settings = settingsComponent->GetSettings();
    if (!settings)
      return;

    auto calibsetting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION);
    if (!calibsetting)
    {
      CLog::Log(LOGERROR, "Failed to load setting for: {}",
                CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION);
      return;
    }

    // launch calibration window
    if (profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        g_passwordManager.CheckSettingLevelLock(calibsetting->GetLevel()))
      return;

    CServiceBroker::GetGUI()->GetWindowManager().ForceActivateWindow(WINDOW_SCREEN_CALIBRATION);
  }
  //! @todo implement
  else if (settingId == SETTING_VIDEO_MAKE_DEFAULT)
    Save();
}

bool CGUIDialogVideoSettings::Save()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
      !g_passwordManager.CheckSettingLevelLock(::SettingLevel::Expert))
    return true;

  // prompt user if they are sure
  if (CGUIDialogYesNo::ShowAndGetInput(CVariant(12376), CVariant(12377)))
  { // reset the settings
    CVideoDatabase db;
    if (!db.Open())
      return true;
    db.EraseAllVideoSettings();
    db.Close();

    const auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();

    CMediaSettings::GetInstance().GetDefaultVideoSettings() = appPlayer->GetVideoSettings();
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_SubtitleStream = -1;
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_AudioStream = -1;
    // Stereo interpretation is specific to the source, not a global default.
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_StereoMode = 0;
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_StereoInvert = false;
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
  }

  return true;
}

void CGUIDialogVideoSettings::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();

  RefreshVideoSettingsApplicability();

  m_contextHelpVisible = false;
  m_playbackSourceLabel.clear();
  m_contextPlaybackStatus.clear();
  m_contextPlaybackStatusAvailable = false;

  SetProperty(VIDEO_SETTINGS_CONTEXT_HELP_PROPERTY, false);
  SetProperty(VIDEO_SETTINGS_CONTEXT_HELP_AVAILABLE_PROPERTY, true);
  SetProperty(VIDEO_SETTINGS_CONTEXT_STATUS_AVAILABLE_PROPERTY, false);

  SetControlLabel(
      CONTROL_VIDEO_SETTINGS_SOURCE_BADGE,
      CVariant(""));
  SetControlLabel(
      CONTROL_VIDEO_SETTINGS_CONTEXT_STATUS,
      CVariant(""));


  SetHeading(13395);

  // DialogSettings.xml is shared by several dialogs. Video Settings uses
  // its own two-line header layout, so hide the inherited common heading
  // without changing the shared DialogBackgroundCommons implementation.
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_LABEL);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_OKAY_BUTTON);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_CUSTOM_BUTTON);
  SET_CONTROL_LABEL(CONTROL_SETTINGS_CANCEL_BUTTON, 15067);
}

void CGUIDialogVideoSettings::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();

  const std::shared_ptr<CSettingCategory> category = AddCategory("videosettings", -1);
  if (category == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }

  // get all necessary setting groups
  const std::shared_ptr<CSettingGroup> groupVideoStream = AddGroup(category);
  if (groupVideoStream == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupVideo = AddGroup(category);
  if (groupVideo == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupStereoscopic = AddGroup(category);
  if (groupStereoscopic == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupSaveAsDefault = AddGroup(category);
  if (groupSaveAsDefault == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }

  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  const bool usePopup = skin && skin->HasSkinFile("DialogSlider.xml");

  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  const CVideoSettings videoSettings = appPlayer->GetVideoSettings();

  const IntegerSettingOptionsFiller deinterlaceOptions =
      [](const std::shared_ptr<const CSetting>& /*setting*/, IntegerSettingOptions& options,
         int& /*current*/)
  {
    const auto appPlayer =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!appPlayer)
      return;
    const auto presentation = appPlayer->GetVideoPresentationInfo();
    if (!presentation.IsCurrent() || !presentation.rendererCapabilities.deinterlaceMethods)
      return;
    constexpr std::array<std::pair<int, EINTERLACEMETHOD>, 16> entries{{
        {16039, VS_INTERLACEMETHOD_NONE},
        {16019, VS_INTERLACEMETHOD_AUTO},
        {20131, VS_INTERLACEMETHOD_RENDER_BLEND},
        {20129, VS_INTERLACEMETHOD_RENDER_WEAVE},
        {16021, VS_INTERLACEMETHOD_RENDER_BOB},
        {16020, VS_INTERLACEMETHOD_DEINTERLACE},
        {16036, VS_INTERLACEMETHOD_DEINTERLACE_HALF},
        {16311, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL},
        {16310, VS_INTERLACEMETHOD_VDPAU_TEMPORAL},
        {16325, VS_INTERLACEMETHOD_VDPAU_BOB},
        {16318, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL_HALF},
        {16317, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_HALF},
        {16327, VS_INTERLACEMETHOD_VAAPI_BOB},
        {16328, VS_INTERLACEMETHOD_VAAPI_MADI},
        {16329, VS_INTERLACEMETHOD_VAAPI_MACI},
        {16320, VS_INTERLACEMETHOD_DXVA_AUTO}}};
    for (const auto& entry : entries)
    {
      const auto method = static_cast<std::size_t>(entry.second);
      if (method < presentation.rendererCapabilities.deinterlaceMethods->size() &&
          presentation.rendererCapabilities.deinterlaceMethods->test(method))
        options.emplace_back(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(entry.first),
            static_cast<int>(entry.second));
    }
  };

  const IntegerSettingOptionsFiller scalingOptions =
      [](const std::shared_ptr<const CSetting>& /*setting*/, IntegerSettingOptions& options,
         int& /*current*/)
  {
    const auto appPlayer =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!appPlayer)
      return;
    const auto presentation = appPlayer->GetVideoPresentationInfo();
    if (!presentation.IsCurrent() || !presentation.rendererCapabilities.scalingMethods)
      return;
    constexpr std::array<std::pair<int, ESCALINGMETHOD>, 19> entries{{
        {16301, VS_SCALINGMETHOD_NEAREST},
        {16302, VS_SCALINGMETHOD_LINEAR},
        {16303, VS_SCALINGMETHOD_CUBIC_B_SPLINE},
        {16314, VS_SCALINGMETHOD_CUBIC_MITCHELL},
        {16321, VS_SCALINGMETHOD_CUBIC_CATMULL},
        {16326, VS_SCALINGMETHOD_CUBIC_0_075},
        {16330, VS_SCALINGMETHOD_CUBIC_0_1},
        {16304, VS_SCALINGMETHOD_LANCZOS2},
        {16323, VS_SCALINGMETHOD_SPLINE36_FAST},
        {16315, VS_SCALINGMETHOD_LANCZOS3_FAST},
        {16322, VS_SCALINGMETHOD_SPLINE36},
        {16305, VS_SCALINGMETHOD_LANCZOS3},
        {16306, VS_SCALINGMETHOD_SINC8},
        {16307, VS_SCALINGMETHOD_BICUBIC_SOFTWARE},
        {16308, VS_SCALINGMETHOD_LANCZOS_SOFTWARE},
        {16309, VS_SCALINGMETHOD_SINC_SOFTWARE},
        {13120, VS_SCALINGMETHOD_VDPAU_HARDWARE},
        {16319, VS_SCALINGMETHOD_DXVA_HARDWARE},
        {16316, VS_SCALINGMETHOD_AUTO}}};
    for (const auto& entry : entries)
    {
      const auto method = static_cast<std::size_t>(entry.second);
      if (method < presentation.rendererCapabilities.scalingMethods->size() &&
          presentation.rendererCapabilities.scalingMethods->test(method))
        options.emplace_back(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(entry.first),
            static_cast<int>(entry.second));
    }
  };

  AddSpinner(groupVideo, SETTING_VIDEO_INTERLACEMETHOD, 16038, SettingLevel::Basic,
             static_cast<int>(videoSettings.m_InterlaceMethod), deinterlaceOptions);
  // On a scaler-preset renderer a stored method without a preset (Kodi's
  // per-file default is LINEAR) executes the qualified default, so show Auto.
  int scalingValue = static_cast<int>(videoSettings.m_ScalingMethod);
  if (const auto appPlayer =
          CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>())
  {
    const auto presentation = appPlayer->GetVideoPresentationInfo();
    if (presentation.IsCurrent() && presentation.rendererCapabilities.colorCapabilities &&
        presentation.rendererCapabilities.colorCapabilities->scalerPresets &&
        !KODI::VIDEO::LIBPLACEBO::IsLibplaceboScalerPresetMethod(videoSettings.m_ScalingMethod))
      scalingValue = static_cast<int>(VS_SCALINGMETHOD_AUTO);
  }
  AddSpinner(groupVideo, SETTING_VIDEO_SCALINGMETHOD, 16300, SettingLevel::Basic, scalingValue,
             scalingOptions);
  {
    TranslatableIntegerSettingOptions debandEntries;
    debandEntries.emplace_back(36650, VS_DEBAND_OFF);
    debandEntries.emplace_back(36651, VS_DEBAND_LOW);
    debandEntries.emplace_back(36652, VS_DEBAND_MEDIUM);
    debandEntries.emplace_back(36653, VS_DEBAND_HIGH);
    AddSpinner(groupVideo, SETTING_VIDEO_DEBAND, 36649, SettingLevel::Basic,
               static_cast<int>(videoSettings.m_DebandPreset), debandEntries);
  }

  AddVideoStreams(groupVideoStream, SETTING_VIDEO_STREAM);

  AddList(groupVideo, SETTING_VIDEO_VIEW_MODE, 629, SettingLevel::Basic, videoSettings.m_ViewMode,
          VideoViewModesOptionFiller, 629);
  AddSlider(groupVideo, SETTING_VIDEO_ZOOM, 216, SettingLevel::Basic,
            videoSettings.m_CustomZoomAmount, "{:2.2f}", 0.5f, 0.01f, 2.0f, 216, usePopup);
  AddSlider(groupVideo, SETTING_VIDEO_VERTICAL_SHIFT, 225, SettingLevel::Basic,
            videoSettings.m_CustomVerticalShift, "{:2.2f}", -2.0f, 0.01f, 2.0f, 225, usePopup);
  AddSlider(groupVideo, SETTING_VIDEO_PIXEL_RATIO, 217, SettingLevel::Basic,
            videoSettings.m_CustomPixelRatio, "{:2.2f}", 0.5f, 0.01f, 2.0f, 217, usePopup);

  AddList(groupVideo, SETTING_VIDEO_ORIENTATION, 21843, SettingLevel::Basic, videoSettings.m_Orientation, CGUIDialogVideoSettings::VideoOrientationFiller, 21843);

  if (appPlayer->Supports(RENDERFEATURE_POSTPROCESS))
    AddToggle(groupVideo, SETTING_VIDEO_POSTPROCESS, 16400, SettingLevel::Basic, videoSettings.m_PostProcess);
  if (appPlayer->Supports(RENDERFEATURE_BRIGHTNESS))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_BRIGHTNESS, 464, SettingLevel::Basic, static_cast<int>(videoSettings.m_Brightness), 14047, 1, 464, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_CONTRAST))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_CONTRAST, 465, SettingLevel::Basic, static_cast<int>(videoSettings.m_Contrast), 14047, 1, 465, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_GAMMA))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_GAMMA, 466, SettingLevel::Basic, static_cast<int>(videoSettings.m_Gamma), 14047, 1, 466, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_NOISE))
    AddSlider(groupVideo, SETTING_VIDEO_VDPAU_NOISE, 16312, SettingLevel::Basic,
              videoSettings.m_NoiseReduction, "{:2.2f}", 0.0f, 0.01f, 1.0f, 16312, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_SHARPNESS))
    AddSlider(groupVideo, SETTING_VIDEO_VDPAU_SHARPNESS, 16313, SettingLevel::Basic,
              videoSettings.m_Sharpness, "{:2.2f}", -1.0f, 0.02f, 1.0f, 16313, usePopup);
  AddToggle(groupVideo, SETTING_VIDEO_NONLIN_STRETCH, 659, SettingLevel::Basic,
            videoSettings.m_CustomNonLinStretch);

  // Keep global/default and per-video values intact. The active renderer filters methods it
  // cannot execute; an unsupported saved selection remains visible with an explicit warning.
  const IntegerSettingOptionsFiller toneMapOptions =
      [](const std::shared_ptr<const CSetting>& /*setting*/, IntegerSettingOptions& options,
         int& current)
  {
    const auto appPlayer =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!appPlayer)
      return;

    const auto presentation = appPlayer->GetVideoPresentationInfo();
    KODI::VIDEO::RendererColorCapabilities renderer;
    if (presentation.IsCurrent() && presentation.rendererCapabilities.colorCapabilities)
      renderer = *presentation.rendererCapabilities.colorCapabilities;

    const auto videoSettings = appPlayer->GetVideoSettings();
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    const std::array<std::pair<int, KODI::VIDEO::VideoToneMapMethod>, 6> entries{{
        {36554, KODI::VIDEO::VideoToneMapMethod::OFF},
        {36647, KODI::VIDEO::VideoToneMapMethod::SPLINE},
        {36648, KODI::VIDEO::VideoToneMapMethod::BT2390},
        {36555, KODI::VIDEO::VideoToneMapMethod::REINHARD},
        {36558, KODI::VIDEO::VideoToneMapMethod::HABLE},
        {36557, KODI::VIDEO::VideoToneMapMethod::ACES},
    }};
    bool currentMethodKnown = false;
    for (const auto& [labelId, method] : entries)
    {
      const int value = static_cast<int>(method);
      const bool methodSupported = KODI::VIDEO::IsVideoToneMapMethodSupported(renderer, method);
      const bool currentParameterUnsupported =
          value == current &&
          !KODI::VIDEO::IsVideoToneMapParameterValid(method, videoSettings.m_ToneMapParam);
      const bool unsupported = !methodSupported || currentParameterUnsupported;
      if (value == current)
        currentMethodKnown = true;
      if (unsupported && value != current)
        continue;

      std::string label = strings.Get(labelId);
      if (unsupported)
        label += " (" + strings.Get(36559) + ")";
      options.emplace_back(std::move(label), value);
    }

    if (!currentMethodKnown)
      options.emplace_back(strings.Get(36559), current);
  };
  AddSpinner(groupVideo, SETTING_VIDEO_TONEMAP_METHOD, 36553, SettingLevel::Basic,
             videoSettings.m_ToneMapMethod, toneMapOptions);
  AddSlider(groupVideo, SETTING_VIDEO_TONEMAP_PARAM, 36556, SettingLevel::Basic,
            videoSettings.m_ToneMapParam, "{:1.3f}", 0.001f, 0.001f, 5.0f, 36556, usePopup);

  // HDR source peak detection. The raw preference is always exposed here;
  // source safety and renderer capability remain authoritative in color policy.
  TranslatableIntegerSettingOptions entries;
  entries.clear();
  entries.emplace_back(16039, VS_PEAKDETECTION_OFF);
  entries.emplace_back(16040, VS_PEAKDETECTION_AUTO);
  entries.emplace_back(16041, VS_PEAKDETECTION_ON);
  AddSpinner(groupVideo, SETTING_VIDEO_PEAK_DETECTION, 16042, SettingLevel::Basic,
             static_cast<int>(videoSettings.m_PeakDetectionPreference), entries, false, true,
             16043);

  // stereoscopic settings
  entries.clear();
  entries.emplace_back(16316, static_cast<int>(RenderStereoMode::OFF));
  entries.emplace_back(36503, static_cast<int>(RenderStereoMode::SPLIT_HORIZONTAL));
  entries.emplace_back(36504, static_cast<int>(RenderStereoMode::SPLIT_VERTICAL));
  AddSpinner(groupStereoscopic, SETTING_VIDEO_STEREOSCOPICMODE, 36535, SettingLevel::Basic, videoSettings.m_StereoMode, entries);
  AddToggle(groupStereoscopic, SETTING_VIDEO_STEREOSCOPICINVERT, 36536, SettingLevel::Basic, videoSettings.m_StereoInvert);

  // general settings
  AddButton(groupSaveAsDefault, SETTING_VIDEO_MAKE_DEFAULT, 12376, SettingLevel::Basic);
  AddButton(groupSaveAsDefault, SETTING_VIDEO_CALIBRATION, 214, SettingLevel::Basic);
}

void CGUIDialogVideoSettings::AddVideoStreams(const std::shared_ptr<CSettingGroup>& group,
                                              const std::string& settingId)
{
  if (group == NULL || settingId.empty())
    return;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  m_videoStream = appPlayer->GetVideoStream();
  if (m_videoStream < 0)
    m_videoStream = 0;

  AddList(group, settingId, 38031, SettingLevel::Basic, m_videoStream, VideoStreamsOptionFiller, 38031);
}

void CGUIDialogVideoSettings::VideoStreamsOptionFiller(
    const std::shared_ptr<const CSetting>& setting,
    std::vector<IntegerSettingOption>& list,
    int& current)
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  if (appPlayer != nullptr)
  {
    using namespace KODI::VIDEO;
    const std::vector<VideoStreamInfoExt> streams =
        CVideoStreamSelect::GetVideoStreams(appPlayer.get());
    const int streamCount = streams.size();

    // cycle through each video stream and add it to our list control
    for (int i = 0; i < streamCount; ++i)
    {
      const VideoStreamInfoExt& info = streams[i];

      std::string strItem;

      if (!info.name.empty())
      {
        if (!info.languageDesc.empty())
          strItem = StringUtils::Format("{} - {}", info.languageDesc, info.name);
        else
          strItem = info.name;
      }
      else if (!info.languageDesc.empty())
      {
        strItem = info.languageDesc;
      }

      if (info.codecName.empty())
        strItem += StringUtils::Format(" ({}x{}", info.width, info.height);
      else
        strItem += StringUtils::Format(" ({}, {}x{}", info.codecName, info.width, info.height);

      if (info.bitrate)
        strItem += StringUtils::Format(", {} bps)", info.bitrate);
      else
        strItem += ")";

      strItem += FormatFlags(info.flags);
      strItem += StringUtils::Format(" ({}/{})", i + 1, streamCount);
      list.emplace_back(strItem, info.streamId);
    }
  }
  else
  {
    CLog::LogF(LOGERROR, "No application player.");
  }

  if (list.empty())
  {
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(231), -1);
    current = -1;
  }
}

void CGUIDialogVideoSettings::VideoOrientationFiller(
    const std::shared_ptr<const CSetting>& /*setting*/,
    std::vector<IntegerSettingOption>& list,
    int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(687), 0);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35229), 90);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35230), 180);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35231), 270);
}

std::string CGUIDialogVideoSettings::FormatFlags(StreamFlags flags)
{
  std::vector<std::string> localizedFlags;
  if (flags & StreamFlags::FLAG_DEFAULT)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39105));
  if (flags & StreamFlags::FLAG_FORCED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39106));
  if (flags & StreamFlags::FLAG_HEARING_IMPAIRED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39107));
  if (flags &  StreamFlags::FLAG_VISUAL_IMPAIRED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39108));

  std::string formated = StringUtils::Join(localizedFlags, ", ");

  if (!formated.empty())
    formated = StringUtils::Format(" [{}]", formated);

  return formated;
}

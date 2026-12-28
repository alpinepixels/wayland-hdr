/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIWindowManager.h"

#include "GUIAudioManager.h"
#include "GUIControlProfiler.h"
#include "GUIDialog.h"
#include "GUIInfoManager.h"
#include "GUIPassword.h"
#include "GUITexture.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "WindowIDs.h"
#include "addons/Skin.h"
#include "addons/gui/GUIWindowAddonBrowser.h"
#include "addons/interfaces/gui/Window.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "events/windows/GUIWindowEventLog.h"
#include "favourites/GUIWindowFavourites.h"
#include "guilib/GUITextureVulkan.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "music/dialogs/GUIDialogInfoProviderSettings.h"
#include "music/dialogs/GUIDialogMusicInfo.h"
#include "music/windows/GUIWindowMusicNav.h"
#include "music/windows/GUIWindowMusicPlaylist.h"
#include "music/windows/GUIWindowMusicPlaylistEditor.h"
#include "music/windows/GUIWindowVisualisation.h"
#include "pictures/GUIWindowPictures.h"
#include "pictures/GUIWindowSlideShow.h"
#include "profiles/windows/GUIWindowSettingsProfile.h"
#include "programs/GUIWindowPrograms.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "settings/windows/GUIWindowSettings.h"
#include "settings/windows/GUIWindowSettingsCategory.h"
#include "settings/windows/GUIWindowSettingsScreenCalibration.h"
#include "threads/SingleLock.h"
#include "utils/FlightRecorder.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"
#include "utils/log.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "video/dialogs/GUIDialogVideoManagerExtras.h"
#include "video/dialogs/GUIDialogVideoManagerVersions.h"
#include "video/dialogs/GUIDialogVideoOSD.h"
#include "video/windows/GUIWindowFullScreen.h"
#include "video/windows/GUIWindowVideoNav.h"
#include "video/windows/GUIWindowVideoPlaylist.h"
#include "weather/GUIWindowWeather.h"
#include "windowing/WinSystem.h"
#include "windows/GUIWindowDebugInfo.h"
#include "windows/GUIWindowFileManager.h"
#include "windows/GUIWindowHome.h"
#include "windows/GUIWindowLoginScreen.h"
#include "windows/GUIWindowPointer.h"
#include "windows/GUIWindowScreensaver.h"
#include "windows/GUIWindowScreensaverDim.h"
#include "windows/GUIWindowSplash.h"
#include "windows/GUIWindowStartup.h"
#include "windows/GUIWindowSystemInfo.h"

#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <typeinfo>
#include <utility>

// Dialog includes
#include "music/dialogs/GUIDialogMusicOSD.h"
#include "music/dialogs/GUIDialogVisualisationPresetList.h"
#include "dialogs/GUIDialogTextViewer.h"
#include "network/GUIDialogNetworkSetup.h"
#include "dialogs/GUIDialogMediaSource.h"
#if defined(HAS_GL) || defined(HAS_DX)
#include "video/dialogs/GUIDialogCMSSettings.h"
#endif
#include "addons/gui/GUIDialogAddonInfo.h"
#include "addons/gui/GUIDialogAddonSettings.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogBusyNoCancel.h"
#include "dialogs/GUIDialogButtonMenu.h"
#include "dialogs/GUIDialogColorPicker.h"
#include "dialogs/GUIDialogContextMenu.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "dialogs/GUIDialogGamepad.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogKeyboardGeneric.h"
#include "dialogs/GUIDialogKeyboardTouch.h"
#include "dialogs/GUIDialogNumeric.h"
#include "dialogs/GUIDialogOK.h"
#include "dialogs/GUIDialogPlayerControls.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogSeekBar.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogSmartPlaylistEditor.h"
#include "dialogs/GUIDialogSmartPlaylistRule.h"
#include "dialogs/GUIDialogSubMenu.h"
#include "dialogs/GUIDialogVolumeBar.h"
#include "dialogs/GUIDialogYesNo.h"
#include "music/dialogs/GUIDialogSongInfo.h"
#include "pictures/GUIDialogPictureInfo.h"
#include "profiles/dialogs/GUIDialogLockSettings.h"
#include "profiles/dialogs/GUIDialogProfileSettings.h"
#include "settings/dialogs/GUIDialogContentSettings.h"
#include "settings/dialogs/GUIDialogLibExportSettings.h"
#include "video/dialogs/GUIDialogAudioSettings.h"
#include "video/dialogs/GUIDialogSubtitleSettings.h"
#include "video/dialogs/GUIDialogVideoBookmarks.h"
#include "video/dialogs/GUIDialogVideoSettings.h"

/* PVR related include Files */
#include "dialogs/GUIDialogSlider.h"
#include "pvr/dialogs/GUIDialogPVRChannelGuide.h"
#include "pvr/dialogs/GUIDialogPVRChannelManager.h"
#include "pvr/dialogs/GUIDialogPVRChannelsOSD.h"
#include "pvr/dialogs/GUIDialogPVRClientPriorities.h"
#include "pvr/dialogs/GUIDialogPVRGroupManager.h"
#include "pvr/dialogs/GUIDialogPVRGuideControls.h"
#include "pvr/dialogs/GUIDialogPVRGuideInfo.h"
#include "pvr/dialogs/GUIDialogPVRGuideSearch.h"
#include "pvr/dialogs/GUIDialogPVRRadioRDSInfo.h"
#include "pvr/dialogs/GUIDialogPVRRecordingInfo.h"
#include "pvr/dialogs/GUIDialogPVRRecordingSettings.h"
#include "pvr/dialogs/GUIDialogPVRTimerSettings.h"
#include "pvr/windows/GUIWindowPVRChannels.h"
#include "pvr/windows/GUIWindowPVRGuide.h"
#include "pvr/windows/GUIWindowPVRProviders.h"
#include "pvr/windows/GUIWindowPVRRecordings.h"
#include "pvr/windows/GUIWindowPVRSearch.h"
#include "pvr/windows/GUIWindowPVRTimerRules.h"
#include "pvr/windows/GUIWindowPVRTimers.h"
#include "video/dialogs/GUIDialogTeletext.h"
#ifdef HAS_OPTICAL_DRIVE
#include "dialogs/GUIDialogPlayEject.h"
#endif
#include "dialogs/GUIDialogMediaFilter.h"
#include "video/dialogs/GUIDialogSubtitles.h"

#include "peripherals/dialogs/GUIDialogPeripherals.h"
#include "peripherals/dialogs/GUIDialogPeripheralSettings.h"

/* Game related include files */
#include "cores/RetroPlayer/guiwindows/GameWindowFullScreen.h"
#include "games/agents/windows/GUIAgentWindow.h"
#include "games/cheats/dialogs/DialogGameCheats.h"
#include "games/controllers/windows/GUIControllerWindow.h"
#include "games/dialogs/disc/DialogGameDiscManager.h"
#include "games/dialogs/osd/DialogGameAchievements.h"
#include "games/dialogs/osd/DialogGameAdvancedSettings.h"
#include "games/dialogs/osd/DialogGameIndicators.h"
#include "games/dialogs/osd/DialogGameLeaderboardEntries.h"
#include "games/dialogs/osd/DialogGameLeaderboards.h"
#include "games/dialogs/osd/DialogGameOSD.h"
#include "games/dialogs/osd/DialogGameSaves.h"
#include "games/dialogs/osd/DialogGameStretchMode.h"
#include "games/dialogs/osd/DialogGameVideoFilter.h"
#include "games/dialogs/osd/DialogGameVideoRotation.h"
#include "games/dialogs/osd/DialogGameVolume.h"
#include "games/dialogs/osd/DialogInGameSaves.h"
#include "games/ports/windows/GUIPortWindow.h"
#include "games/windows/GUIWindowGames.h"

using namespace KODI;
using namespace PVR;
using namespace PERIPHERALS;

namespace
{
void NotifyWindowInformationChanged()
{
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

bool PreValidateMessage(CGUIMessage& message, CGUIWindow& window)
{
  // Click message: check that the underlying control hasn't been disabled by core code.
  // note: the "regular" enabled status is modified by skin conditions > use a different function.
  if (message.GetMessage() == GUI_MSG_CLICKED && window.HasID(message.GetControlId()))
  {
    // @todo: if this is not enough to locate the control, maybe borrow more from SendControlMessage
    if (CGUIControl * ctrl{window.GetControl(message.GetSenderId(), nullptr)};
        ctrl != nullptr && ctrl->IsDisabled())
    {
      CLog::Log(LOGWARNING,
                "Window manager: Blocked an attempt to click a disabled control "
                "(control {} window {})",
                message.GetSenderId(), message.GetControlId());
      return false;
    }
  }
  return true;
}

template<typename Mutex>
struct CRestoreUniqueLock
{
  explicit CRestoreUniqueLock(std::unique_lock<Mutex>& value) : lock(value) {}
  ~CRestoreUniqueLock()
  {
    if (!lock.owns_lock())
      lock.lock();
  }
  std::unique_lock<Mutex>& lock;
};
} // namespace

struct CGUIWindowManager::MsgTargetRegistration
{
  explicit MsgTargetRegistration(IMsgTargetCallback* callback) : target(callback) {}

  bool TryEnter()
  {
    std::lock_guard lock(mutex);
    if (!registered || !target)
      return false;
    ++active;
    ++activeByThread[std::this_thread::get_id()];
    ++threadLocalActive[this];
    return true;
  }

  void Leave()
  {
    std::lock_guard lock(mutex);
    const auto thread = std::this_thread::get_id();
    auto threadIt = activeByThread.find(thread);
    if (threadIt != activeByThread.end() && --threadIt->second == 0)
      activeByThread.erase(threadIt);
    --active;
    auto localIt = threadLocalActive.find(this);
    if (localIt != threadLocalActive.end() && --localIt->second == 0)
      threadLocalActive.erase(localIt);
    condition.notify_all();
  }

  void Revoke()
  {
    std::lock_guard lock(mutex);
    registered = false;
  }

  void WaitForQuiescence()
  {
    std::unique_lock lock(mutex);
    const auto threadIt = activeByThread.find(std::this_thread::get_id());
    const size_t onCallingThread = threadIt == activeByThread.end() ? 0 : threadIt->second;
    condition.wait(lock, [&] { return active <= onCallingThread; });
  }

  void RetireAndWait()
  {
    Revoke();
    WaitForQuiescence();
  }

  IMsgTargetCallback* const target;

private:
  std::mutex mutex;
  std::condition_variable condition;
  bool registered{true};
  size_t active{0};
  std::unordered_map<std::thread::id, size_t> activeByThread;
  inline static thread_local std::unordered_map<const MsgTargetRegistration*, size_t>
      threadLocalActive;
};

CGUIWindowManager::CGUIWindowManager()
{
  m_pCallback = nullptr;
  m_iNested = 0;
  m_initialized = false;
}

CGUIWindowManager::~CGUIWindowManager()
{
  RetireAllMsgTargets();
  // Messages still queued at shutdown will never be dispatched.
  for (const auto& entry : m_vecThreadMessages)
    delete entry.first;
  m_vecThreadMessages.clear();
}

void CGUIWindowManager::Initialize()
{
  m_tracker.SelectAlgorithm();

  m_initialized = true;

  LoadNotOnDemandWindows();

  CServiceBroker::GetAppMessenger()->RegisterReceiver(this);
}

void CGUIWindowManager::CreateWindows()
{
  Add(new CGUIWindowHome);
  Add(new CGUIWindowPrograms);
  Add(new CGUIWindowPictures);
  Add(new CGUIWindowFileManager);
  Add(new CGUIWindowSettings);
  Add(new CGUIWindowSystemInfo);
  Add(new CGUIWindowSettingsScreenCalibration);
  Add(new CGUIWindowSettingsCategory);
  Add(new CGUIWindowVideoNav);
  Add(new CGUIWindowVideoPlaylist);
  Add(new CGUIWindowLoginScreen);
  Add(new CGUIWindowSettingsProfile);
  Add(new CGUIWindow(WINDOW_SKIN_SETTINGS, "SkinSettings.xml"));
  Add(new CGUIWindowAddonBrowser);
  Add(new CGUIWindowScreensaverDim);
  Add(new CGUIWindowDebugInfo);
  Add(new CGUIWindowPointer);
  Add(new CGUIDialogYesNo);
  Add(new CGUIDialogProgress);
  Add(new CGUIDialogExtendedProgressBar);
  Add(new CGUIDialogKeyboardGeneric);
  Add(new CGUIDialogKeyboardTouch);
  Add(new CGUIDialogVolumeBar);
  Add(new CGUIDialogSeekBar);
  Add(new CGUIDialogSubMenu);
  Add(new CGUIDialogContextMenu);
  Add(new CGUIDialogKaiToast);
  Add(new CGUIDialogNumeric);
  Add(new CGUIDialogGamepad);
  Add(new CGUIDialogButtonMenu);
  Add(new CGUIDialogPlayerControls);
  Add(new CGUIDialogPlayerProcessInfo);
  Add(new CGUIDialogSlider);
  Add(new CGUIDialogMusicOSD);
  Add(new CGUIDialogVisualisationPresetList);
#if defined(HAS_GL) || defined(HAS_DX)
  Add(new CGUIDialogCMSSettings);
#endif
  Add(new CGUIDialogVideoSettings);
  Add(new CGUIDialogAudioSettings);
  Add(new CGUIDialogSubtitleSettings);
  Add(new CGUIDialogVideoBookmarks);
  // Don't add the filebrowser dialog - it's created and added when it's needed
  Add(new CGUIDialogNetworkSetup);
  Add(new CGUIDialogMediaSource);
  Add(new CGUIDialogProfileSettings);
  Add(new CGUIDialogSongInfo);
  Add(new CGUIDialogSmartPlaylistEditor);
  Add(new CGUIDialogSmartPlaylistRule);
  Add(new CGUIDialogBusy);
  Add(new CGUIDialogBusyNoCancel);
  Add(new CGUIDialogPictureInfo);
  Add(new CGUIDialogAddonInfo);
  Add(new CGUIDialogAddonSettings);

  Add(new CGUIDialogLockSettings);

  Add(new CGUIDialogContentSettings);

  Add(new CGUIDialogLibExportSettings);

  Add(new CGUIDialogInfoProviderSettings);

#ifdef HAS_OPTICAL_DRIVE
  Add(new CGUIDialogPlayEject);
#endif

  Add(new CGUIDialogPeripherals);
  Add(new CGUIDialogPeripheralSettings);

  Add(new CGUIDialogMediaFilter);
  Add(new CGUIDialogSubtitles);

  Add(new CGUIWindowMusicPlayList);
  Add(new CGUIWindowMusicNav);
  Add(new CGUIWindowMusicPlaylistEditor);

  /* Load PVR related Windows and Dialogs */
  Add(new CGUIDialogTeletext);
  Add(new CGUIWindowPVRTVChannels);
  Add(new CGUIWindowPVRTVRecordings);
  Add(new CGUIWindowPVRTVGuide);
  Add(new CGUIWindowPVRTVTimers);
  Add(new CGUIWindowPVRTVTimerRules);
  Add(new CGUIWindowPVRTVSearch);
  Add(new CGUIWindowPVRTVProviders);
  Add(new CGUIWindowPVRRadioChannels);
  Add(new CGUIWindowPVRRadioRecordings);
  Add(new CGUIWindowPVRRadioGuide);
  Add(new CGUIWindowPVRRadioTimers);
  Add(new CGUIWindowPVRRadioTimerRules);
  Add(new CGUIWindowPVRRadioSearch);
  Add(new CGUIWindowPVRRadioProviders);
  Add(new CGUIDialogPVRRadioRDSInfo);
  Add(new CGUIDialogPVRGuideInfo);
  Add(new CGUIDialogPVRRecordingInfo);
  Add(new CGUIDialogPVRTimerSettings);
  Add(new CGUIDialogPVRGroupManager);
  Add(new CGUIDialogPVRChannelManager);
  Add(new CGUIDialogPVRGuideSearch);
  Add(new CGUIDialogPVRChannelsOSD);
  Add(new CGUIDialogPVRChannelGuide);
  Add(new CGUIDialogPVRRecordingSettings);
  Add(new CGUIDialogPVRClientPriorities);
  Add(new CGUIDialogPVRGuideControls);

  Add(new CGUIDialogSelect);
  Add(new CGUIDialogColorPicker);
  Add(new CGUIDialogMusicInfo);
  Add(new CGUIDialogOK);
  Add(new CGUIDialogVideoInfo);
  Add(new CGUIDialogVideoManagerVersions);
  Add(new CGUIDialogVideoManagerExtras);
  Add(new CGUIDialogSelect(WINDOW_DIALOG_SELECT_VIDEO_STREAM));
  Add(new CGUIDialogSelect(WINDOW_DIALOG_SELECT_AUDIO_STREAM));
  Add(new CGUIDialogSelect(WINDOW_DIALOG_SELECT_SUBTITLE_STREAM));

  Add(new CGUIDialogTextViewer);
  Add(new CGUIWindowFullScreen);
  Add(new CGUIWindowVisualisation);
  Add(new CGUIWindowSlideShow);

  Add(new CGUIDialogVideoOSD);
  Add(new CGUIWindowScreensaver);
  Add(new CGUIWindowWeather);
  Add(new CGUIWindowStartup);
  Add(new CGUIWindowSplash);

  Add(new CGUIWindowEventLog);

  Add(new CGUIWindowFavourites);

  Add(new GAME::CGUIControllerWindow);
  Add(new GAME::CGUIPortWindow);
  Add(new GAME::CGUIWindowGames);
  Add(new GAME::CDialogGameOSD);
  Add(new GAME::CDialogGameSaves);
  Add(new GAME::CDialogGameVideoFilter);
  Add(new GAME::CDialogGameStretchMode);
  Add(new GAME::CDialogGameVolume);
  Add(new GAME::CDialogGameAdvancedSettings);
  Add(new GAME::CDialogGameVideoRotation);
  Add(new GAME::CDialogInGameSaves);
  Add(new GAME::CGUIAgentWindow);
  Add(new GAME::CDialogGameDiscManager);
  Add(new GAME::CDialogGameAchievements);
  Add(new GAME::CDialogGameLeaderboards);
  Add(new GAME::CDialogGameLeaderboardEntries);
  Add(new GAME::CDialogGameIndicators);
  Add(new GAME::CDialogGameCheats);
  Add(new RETRO::CGameWindowFullScreen);
}

bool CGUIWindowManager::DestroyWindows()
{
  try
  {
    DestroyWindow(WINDOW_SPLASH);
    DestroyWindow(WINDOW_MUSIC_PLAYLIST);
    DestroyWindow(WINDOW_MUSIC_PLAYLIST_EDITOR);
    DestroyWindow(WINDOW_MUSIC_NAV);
    DestroyWindow(WINDOW_DIALOG_MUSIC_INFO);
    DestroyWindow(WINDOW_DIALOG_VIDEO_INFO);
    DestroyWindow(WINDOW_DIALOG_MANAGE_VIDEO_EXTRAS);
    DestroyWindow(WINDOW_DIALOG_MANAGE_VIDEO_VERSIONS);
    DestroyWindow(WINDOW_VIDEO_PLAYLIST);
    DestroyWindow(WINDOW_VIDEO_NAV);
    DestroyWindow(WINDOW_FILES);
    DestroyWindow(WINDOW_DIALOG_YES_NO);
    DestroyWindow(WINDOW_DIALOG_PROGRESS);
    DestroyWindow(WINDOW_DIALOG_NUMERIC);
    DestroyWindow(WINDOW_DIALOG_GAMEPAD);
    DestroyWindow(WINDOW_DIALOG_SUB_MENU);
    DestroyWindow(WINDOW_DIALOG_BUTTON_MENU);
    DestroyWindow(WINDOW_DIALOG_CONTEXT_MENU);
    DestroyWindow(WINDOW_DIALOG_PLAYER_CONTROLS);
    DestroyWindow(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
    DestroyWindow(WINDOW_DIALOG_MUSIC_OSD);
    DestroyWindow(WINDOW_DIALOG_VIS_PRESET_LIST);
    DestroyWindow(WINDOW_DIALOG_SELECT);
    DestroyWindow(WINDOW_DIALOG_OK);
    DestroyWindow(WINDOW_DIALOG_KEYBOARD);
    DestroyWindow(WINDOW_DIALOG_KEYBOARD_TOUCH);
    DestroyWindow(WINDOW_FULLSCREEN_VIDEO);
    DestroyWindow(WINDOW_DIALOG_PROFILE_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_LOCK_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_NETWORK_SETUP);
    DestroyWindow(WINDOW_DIALOG_MEDIA_SOURCE);
    DestroyWindow(WINDOW_DIALOG_CMS_OSD_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_VIDEO_OSD_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_AUDIO_OSD_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_SUBTITLE_OSD_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_VIDEO_BOOKMARKS);
    DestroyWindow(WINDOW_DIALOG_CONTENT_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_INFOPROVIDER_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_LIBEXPORT_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_SONG_INFO);
    DestroyWindow(WINDOW_DIALOG_SMART_PLAYLIST_EDITOR);
    DestroyWindow(WINDOW_DIALOG_SMART_PLAYLIST_RULE);
    DestroyWindow(WINDOW_DIALOG_BUSY);
    DestroyWindow(WINDOW_DIALOG_BUSY_NOCANCEL);
    DestroyWindow(WINDOW_DIALOG_PICTURE_INFO);
    DestroyWindow(WINDOW_DIALOG_ADDON_INFO);
    DestroyWindow(WINDOW_DIALOG_ADDON_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_SLIDER);
    DestroyWindow(WINDOW_DIALOG_MEDIA_FILTER);
    DestroyWindow(WINDOW_DIALOG_SUBTITLES);
    DestroyWindow(WINDOW_DIALOG_SELECT_VIDEO_STREAM);
    DestroyWindow(WINDOW_DIALOG_SELECT_AUDIO_STREAM);
    DestroyWindow(WINDOW_DIALOG_SELECT_SUBTITLE_STREAM);
    DestroyWindow(WINDOW_DIALOG_COLOR_PICKER);

    /* Delete PVR related windows and dialogs */
    DestroyWindow(WINDOW_TV_CHANNELS);
    DestroyWindow(WINDOW_TV_RECORDINGS);
    DestroyWindow(WINDOW_TV_GUIDE);
    DestroyWindow(WINDOW_TV_TIMERS);
    DestroyWindow(WINDOW_TV_TIMER_RULES);
    DestroyWindow(WINDOW_TV_SEARCH);
    DestroyWindow(WINDOW_TV_PROVIDERS);
    DestroyWindow(WINDOW_RADIO_CHANNELS);
    DestroyWindow(WINDOW_RADIO_RECORDINGS);
    DestroyWindow(WINDOW_RADIO_GUIDE);
    DestroyWindow(WINDOW_RADIO_TIMERS);
    DestroyWindow(WINDOW_RADIO_TIMER_RULES);
    DestroyWindow(WINDOW_RADIO_SEARCH);
    DestroyWindow(WINDOW_RADIO_PROVIDERS);
    DestroyWindow(WINDOW_DIALOG_PVR_GUIDE_INFO);
    DestroyWindow(WINDOW_DIALOG_PVR_RECORDING_INFO);
    DestroyWindow(WINDOW_DIALOG_PVR_TIMER_SETTING);
    DestroyWindow(WINDOW_DIALOG_PVR_GROUP_MANAGER);
    DestroyWindow(WINDOW_DIALOG_PVR_CHANNEL_MANAGER);
    DestroyWindow(WINDOW_DIALOG_PVR_GUIDE_SEARCH);
    DestroyWindow(WINDOW_DIALOG_PVR_CHANNEL_SCAN);
    DestroyWindow(WINDOW_DIALOG_PVR_RADIO_RDS_INFO);
    DestroyWindow(WINDOW_DIALOG_PVR_UPDATE_PROGRESS);
    DestroyWindow(WINDOW_DIALOG_PVR_OSD_CHANNELS);
    DestroyWindow(WINDOW_DIALOG_PVR_CHANNEL_GUIDE);
    DestroyWindow(WINDOW_DIALOG_OSD_TELETEXT);
    DestroyWindow(WINDOW_DIALOG_PVR_RECORDING_SETTING);
    DestroyWindow(WINDOW_DIALOG_PVR_CLIENT_PRIORITIES);
    DestroyWindow(WINDOW_DIALOG_PVR_GUIDE_CONTROLS);

    DestroyWindow(WINDOW_DIALOG_TEXT_VIEWER);
#ifdef HAS_OPTICAL_DRIVE
    DestroyWindow(WINDOW_DIALOG_PLAY_EJECT);
#endif
    DestroyWindow(WINDOW_STARTUP_ANIM);
    DestroyWindow(WINDOW_LOGIN_SCREEN);
    DestroyWindow(WINDOW_VISUALISATION);
    DestroyWindow(WINDOW_SETTINGS_MENU);
    DestroyWindow(WINDOW_SETTINGS_PROFILES);
    DestroyWindow(WINDOW_SCREEN_CALIBRATION);
    DestroyWindow(WINDOW_SYSTEM_INFORMATION);
    DestroyWindow(WINDOW_SCREENSAVER);
    DestroyWindow(WINDOW_DIALOG_VIDEO_OSD);
    DestroyWindow(WINDOW_SLIDESHOW);
    DestroyWindow(WINDOW_ADDON_BROWSER);
    DestroyWindow(WINDOW_SKIN_SETTINGS);

    DestroyWindow(WINDOW_HOME);
    DestroyWindow(WINDOW_PROGRAMS);
    DestroyWindow(WINDOW_PICTURES);
    DestroyWindow(WINDOW_WEATHER);
    DestroyWindow(WINDOW_DIALOG_GAME_CONTROLLERS);
    DestroyWindow(WINDOW_DIALOG_GAME_PORTS);
    DestroyWindow(WINDOW_GAMES);
    DestroyWindow(WINDOW_DIALOG_GAME_OSD);
    DestroyWindow(WINDOW_DIALOG_GAME_SAVES);
    DestroyWindow(WINDOW_DIALOG_GAME_VIDEO_FILTER);
    DestroyWindow(WINDOW_DIALOG_GAME_STRETCH_MODE);
    DestroyWindow(WINDOW_DIALOG_GAME_VOLUME);
    DestroyWindow(WINDOW_DIALOG_GAME_ADVANCED_SETTINGS);
    DestroyWindow(WINDOW_DIALOG_GAME_VIDEO_ROTATION);
    DestroyWindow(WINDOW_DIALOG_IN_GAME_SAVES);
    DestroyWindow(WINDOW_DIALOG_GAME_AGENTS);
    DestroyWindow(WINDOW_DIALOG_GAME_DISC_MANAGER);
    DestroyWindow(WINDOW_DIALOG_GAME_LEADERBOARDS);
    DestroyWindow(WINDOW_DIALOG_GAME_LEADERBOARD_ENTRIES);
    DestroyWindow(WINDOW_DIALOG_GAME_INDICATORS);
    DestroyWindow(WINDOW_DIALOG_GAME_ACHIEVEMENTS);
    DestroyWindow(WINDOW_DIALOG_GAME_CHEATS);
    DestroyWindow(WINDOW_FULLSCREEN_GAME);

    Remove(WINDOW_SETTINGS_SERVICE);
    Remove(WINDOW_SETTINGS_MYPVR);
    Remove(WINDOW_SETTINGS_PLAYER);
    Remove(WINDOW_SETTINGS_MEDIA);
    Remove(WINDOW_SETTINGS_INTERFACE);
    Remove(WINDOW_SETTINGS_MYGAMES);
    DestroyWindow(WINDOW_SETTINGS_SYSTEM);  // all the settings categories

    Remove(WINDOW_DIALOG_KAI_TOAST);
    Remove(WINDOW_DIALOG_SEEK_BAR);
    Remove(WINDOW_DIALOG_VOLUME_BAR);

    DestroyWindow(WINDOW_EVENT_LOG);

    DestroyWindow(WINDOW_FAVOURITES);

    DestroyWindow(WINDOW_DIALOG_PERIPHERALS);
    DestroyWindow(WINDOW_DIALOG_PERIPHERAL_SETTINGS);

    // Window deletion is normally deferred until FrameMove() so that windows
    // are not destroyed while the window manager is nested in GUI processing.
    // Once application shutdown has left the main GUI loop there may be no
    // subsequent FrameMove(), so explicitly complete any pending deletions
    // while the GUI service and graphics context are still valid.
    if (!m_deleteWindows.empty())
    {
      std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

      for (const auto& window : m_deleteWindows)
        window->FreeResources(true);

      m_deleteWindows.clear();
    }
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Exception in CGUIWindowManager::DestroyWindows()");
    return false;
  }

  return true;
}

void CGUIWindowManager::DestroyWindow(int id)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  auto it = m_mapWindows.find(id);
  if (it != m_mapWindows.end())
  {
    std::shared_ptr<CGUIWindow> pWindow = it->second;
    Remove(id);
    pWindow->FreeResources(true);
  }
}

bool CGUIWindowManager::SendMessage(int message, int senderID, int destID, int param1, int param2)
{
  CGUIMessage msg(message, senderID, destID, param1, param2);
  return SendMessage(msg);
}

namespace
{
bool IsCurrentPlaybackMessage(const PlaybackRequestIdentity& request)
{
  if (!request)
    return true;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlaybackNotificationCurrent(request);
}
} // namespace

bool CGUIWindowManager::SendMessage(CGUIMessage& message)
{
  const auto request = message.GetPlaybackRequestIdentity();
  if (!IsCurrentPlaybackMessage(request))
    return true; // Consume obsolete notifications without delivering them.

  struct CDialogRecipient
  {
    std::shared_ptr<CGUIWindow> window;
    std::shared_ptr<const std::uint8_t> identity;
  };
  struct CWindowRecipient
  {
    int id;
    std::shared_ptr<CGUIWindow> window;
  };

  bool handled = false;
  std::vector<std::shared_ptr<MsgTargetRegistration>> msgTargets;
  std::vector<CDialogRecipient> activeDialogs;
  std::vector<CWindowRecipient> windows;
  int activeWindowID = WINDOW_INVALID;
  std::shared_ptr<CGUIWindow> activeWindow;
  {
    std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
    activeWindowID = GetActiveWindow();
    std::lock_guard targetLock(m_msgTargetMutex);
    msgTargets = m_vecMsgTargets;
    activeDialogs.reserve(m_activeDialogs.size());
    for (const auto& dialog : m_activeDialogs)
      activeDialogs.push_back({dialog, dialog->m_dialogRegistrationIdentity});
    windows.reserve(m_mapWindows.size());
    for (const auto& [id, window] : m_mapWindows)
      windows.push_back({id, window});
    const auto it = m_mapWindows.find(activeWindowID);
    if (it != m_mapWindows.end())
      activeWindow = it->second;
  }

  // Preserve registration order and duplicates from dispatch entry. Each
  // recipient is pinned immediately before its callback so retirement can
  // revoke entries already present in this snapshot.
  for (const auto& registration : msgTargets)
  {
    if (!registration->TryEnter())
      continue;

    struct CDispatchLease
    {
      std::shared_ptr<MsgTargetRegistration> registration;
      ~CDispatchLease() { registration->Leave(); }
    } lease{registration};

    if (!IsCurrentPlaybackMessage(request))
      return true;
    if (registration->target->OnMessage(message))
      handled = true;
  }

  if (message.GetMessage() == GUI_MSG_NOTIFY_ALL)
  {
    std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
    for (auto it = activeDialogs.rbegin(); it != activeDialogs.rend(); ++it)
    {
      if (!IsDialogRegistrationCurrent(it->window, it->identity))
        continue;
      CGUIWindow::ScopedDispatch dispatch(*it->window);
      if (!IsCurrentPlaybackMessage(request))
        return true;
      it->window->OnMessage(message);
    }

    // The traversal was fixed at entry. A replacement registration remains
    // eligible for nested dispatch, but cannot be spliced into this broadcast.
    for (const auto& recipient : windows)
    {
      const auto it = m_mapWindows.find(recipient.id);
      if (it == m_mapWindows.end() || it->second != recipient.window)
        continue;
      CGUIWindow::ScopedDispatch dispatch(*recipient.window);
      if (!IsCurrentPlaybackMessage(request))
        return true;
      recipient.window->OnMessage(message);
    }
    return true;
  }

  bool hasModalDialog(false);
  bool modalAcceptedMessage(false);
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  size_t topWindow = activeDialogs.size();
  while (topWindow)
  {
    const auto& recipient = activeDialogs[--topWindow];
    const auto& dialog = recipient.window;
    if (!IsDialogRegistrationCurrent(dialog, recipient.identity) ||
        !PreValidateMessage(message, *dialog))
      continue;

    if (!modalAcceptedMessage && dialog->IsModalDialog())
    {
      hasModalDialog = true;
      CGUIWindow::ScopedDispatch dispatch(*dialog);
      if (!IsCurrentPlaybackMessage(request))
        return true;
      if (dialog->OnMessage(message))
        modalAcceptedMessage = handled = true;
    }
    else if (!dialog->IsModalDialog())
    {
      CGUIWindow::ScopedDispatch dispatch(*dialog);
      if (!IsCurrentPlaybackMessage(request))
        return true;
      if (dialog->OnMessage(message))
        handled = true;
    }
  }

  if (activeWindow && GetActiveWindow() == activeWindowID)
  {
    const auto it = m_mapWindows.find(activeWindowID);
    if (it != m_mapWindows.end() && it->second == activeWindow &&
        PreValidateMessage(message, *activeWindow))
    {
      if (!hasModalDialog || message.GetSenderId() == activeWindow->GetID() ||
          message.GetControlId() == activeWindow->GetID() || message.GetSenderId() == 0)
      {
        CGUIWindow::ScopedDispatch dispatch(*activeWindow);
        if (!IsCurrentPlaybackMessage(request))
          return true;
        if (activeWindow->OnMessage(message))
          handled = true;
      }
    }
  }
  return handled;
}

bool CGUIWindowManager::SendMessage(CGUIMessage& message, int window)
{
  if (window == 0)
    return SendMessage(message);

  const auto request = message.GetPlaybackRequestIdentity();
  if (!IsCurrentPlaybackMessage(request))
    return true;

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const auto it = m_mapWindows.find(window);
  if (it == m_mapWindows.end())
    return false;
  auto pWindow = it->second;
  CGUIWindow::ScopedDispatch dispatch(*pWindow);
  CRestoreUniqueLock restoreLock{lock};
  lock.unlock();
  const bool handled = !IsCurrentPlaybackMessage(request) || pWindow->OnMessage(message);
  lock.lock();
  return handled;
}

void CGUIWindowManager::AddUniqueInstance(CGUIWindow *window)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  // increment our instance (upper word of windowID)
  // until we get a window we don't have
  int instance = 0;
  while (GetWindow(window->GetID()))
    window->SetID(window->GetID() + (++instance << 16));
  Add(window);
}

bool CGUIWindowManager::Add(CGUIWindow* pWindow)
{
  if (!pWindow)
  {
    CLog::Log(LOGERROR, "Attempted to add a NULL window pointer to the window manager.");
    return false;
  }
  // push back all the windows if there are more than one covered by this class
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  std::shared_ptr<CGUIWindow> windowPtr(pWindow);

  for (int id : pWindow->GetIDRange())
  {
    auto it = m_mapWindows.find(id);
    if (it != m_mapWindows.end())
    {
      CLog::Log(LOGERROR,
                "Error, trying to add a second window with id {} "
                "to the window manager",
                id);
      return false;
    }

    {
      std::lock_guard registryLock(m_windowRegistryMutex);
      m_mapWindows.insert(std::make_pair(id, windowPtr));
    }
    m_processWindowSnapshot.reset();
    NotifyWindowInformationChanged();
  }
  return true;
}

void CGUIWindowManager::AddCustomWindow(CGUIWindow* pWindow)
{
  if (!pWindow)
    return;

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  int windowId = pWindow->GetID(); // Get ID before Add() takes ownership
  if (!Add(pWindow))
    return; // Add() failed, window was deleted

  auto it = m_mapWindows.find(windowId);
  if (it != m_mapWindows.end())
    m_vecCustomWindows.emplace_back(it->second);
}

void CGUIWindowManager::RegisterDialog(CGUIWindow* dialog)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  // only add the window if it does not exists
  for (const auto& window : m_activeDialogs)
  {
    if (window->GetID() == dialog->GetID())
      return;
  }
  auto it = m_mapWindows.find(dialog->GetID());
  if (it != m_mapWindows.end())
  {
    it->second->m_dialogRegistrationIdentity =
        std::make_shared<const std::uint8_t>(0);
    m_activeDialogs.emplace_back(it->second);
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
    const bool wasUnrendered = m_unrenderedGuiChanges.exchange(true, std::memory_order_acq_rel);
    if (!wasUnrendered && KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INVALIDATION_LATCH),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           KODI::UTILS::CurrentFlightApplicationIteration(), 1, 1, 1,
           static_cast<uint64_t>(static_cast<int64_t>(dialog->GetID())), 0, 0, 0, 0, 0, 0});
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_LIFECYCLE),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           static_cast<uint64_t>(static_cast<int64_t>(dialog->GetID())),
           static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())),
           m_activeDialogs.size(), 1, KODI::UTILS::CurrentFlightApplicationIteration(),
           0, 0, 0, 0, 0});
  }
}

void CGUIWindowManager::Remove(int id)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  auto it = m_mapWindows.find(id);
  if (it != m_mapWindows.end())
  {
    CGUIWindow* window = it->second.get();
    m_windowHistory.erase(std::remove_if(m_windowHistory.begin(),
                                         m_windowHistory.end(),
                                         [id](int winId){ return winId == id; }),
                          m_windowHistory.end());
    const auto wasActiveDialog = std::any_of(
        m_activeDialogs.begin(), m_activeDialogs.end(),
        [window](const std::shared_ptr<CGUIWindow>& w) { return w.get() == window; });
    m_activeDialogs.erase(std::remove_if(m_activeDialogs.begin(), m_activeDialogs.end(),
                                         [window](const std::shared_ptr<CGUIWindow>& w)
                                         { return w.get() == window; }),
                          m_activeDialogs.end());
    if (wasActiveDialog)
      it->second->m_dialogRegistrationIdentity.reset();
    // Release the cached snapshot before dropping map ownership.
    // An in-progress Process call independently retains its snapshot.
    m_processWindowSnapshot.reset();
    std::shared_ptr<CGUIWindow> retired;
    {
      std::lock_guard registryLock(m_windowRegistryMutex);
      retired = std::move(it->second);
      m_mapWindows.erase(it);
    }
    PublishWindowConditionState();
    // Release registry ownership outside the narrow lock, on the original owner.
    retired.reset();
    NotifyWindowInformationChanged();
  }
  else
  {
    CLog::Log(LOGWARNING,
              "Attempted to remove window {} "
              "from the window manager when it didn't exist",
              id);
  }
}

// Removes and deletes the window. Should only be called
// from the class that created the window and transferred
// ownership to CGUIWindowManager via Add.
void CGUIWindowManager::Delete(int id)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  auto it = m_mapWindows.find(id);
  if (it != m_mapWindows.end())
  {
    std::shared_ptr<CGUIWindow> pWindow = it->second;
    Remove(id);
    const bool firstPendingDeletion = m_deleteWindows.empty();
    m_deleteWindows.emplace_back(std::move(pWindow));
    if (firstPendingDeletion)
    {
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    }
  }
}

void CGUIWindowManager::PreviousWindow()
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (!m_dispatchingWindowTransition &&
      (m_waitingForWindowClose || !m_pendingWindowTransitions.empty()))
  {
    PendingWindowTransition transition;
    transition.kind = PendingWindowTransition::Kind::PREVIOUS;
    m_pendingWindowTransitions.emplace_back(std::move(transition));
    return;
  }
  PreviousWindow_Internal();
}

void CGUIWindowManager::PreviousWindow_Internal()
{
  // deactivate any window
  CLog::Log(LOGDEBUG,"CGUIWindowManager::PreviousWindow: Deactivate");
  int currentWindow = GetActiveWindow();
  auto pCurrentWindow = GetWindowShared(currentWindow);
  if (!pCurrentWindow)
    return;     // no windows or window history yet

  // check to see whether our current window has a <previouswindow> tag
  if (pCurrentWindow->GetPreviousWindow() != WINDOW_INVALID)
  {
    //! @todo we may need to test here for the
    //!       whether our history should be changed

    // don't reactivate the previouswindow if it is ourselves.
    if (currentWindow != pCurrentWindow->GetPreviousWindow())
      ActivateWindow(pCurrentWindow->GetPreviousWindow());
    return;
  }
  // get the previous window in our stack
  if (m_windowHistory.size() < 2)
  {
    // no previous window history yet - check if we should just activate home
    if (GetActiveWindow() != WINDOW_INVALID && GetActiveWindow() != WINDOW_HOME)
    {
      auto homeWindow = GetWindowShared(WINDOW_HOME);
      if (!BeginWindowClose(pCurrentWindow.get()))
      {
        DeferPreviousWindow(currentWindow, WINDOW_INVALID, homeWindow);
        return;
      }
      if (GetActiveWindow() != currentWindow || !IsWindowRegistered(homeWindow))
      {
        CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);
        return;
      }
      ClearWindowHistory();
      ActivateWindow(WINDOW_HOME);
    }
    return;
  }
  const int previousWindow = m_windowHistory[m_windowHistory.size() - 2];

  auto pNewWindow = GetWindowShared(previousWindow);
  if (!pNewWindow)
  {
    CLog::Log(LOGERROR, "Unable to activate the previous window");
    auto homeWindow = GetWindowShared(WINDOW_HOME);
    if (!BeginWindowClose(pCurrentWindow.get()))
    {
      DeferPreviousWindow(currentWindow, previousWindow, homeWindow);
      return;
    }
    if (GetActiveWindow() != currentWindow || !IsWindowRegistered(homeWindow) ||
        m_windowHistory.size() < 2 || m_windowHistory[m_windowHistory.size() - 2] != previousWindow)
    {
      CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);
      return;
    }
    ClearWindowHistory();
    ActivateWindow(WINDOW_HOME);
    return;
  }

  // ok to go to the previous window now

  // tell our info manager which window we are going to
  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(previousWindow);

  // deinitialize our window
  if (!BeginWindowClose(pCurrentWindow.get(), previousWindow))
  {
    DeferPreviousWindow(currentWindow, previousWindow, pNewWindow);
    return;
  }

  if (GetActiveWindow() != currentWindow || m_windowHistory.size() < 2 ||
      m_windowHistory[m_windowHistory.size() - 2] != previousWindow ||
      !IsWindowRegistered(pNewWindow))
  {
    CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);
    return;
  }

  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);
  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetPreviousWindow(currentWindow);

  // remove the current window off our window stack
  m_windowHistory.pop_back();
  PublishWindowConditionState();
  NotifyWindowInformationChanged();

  // ok, initialize the new window
  CLog::Log(LOGDEBUG,"CGUIWindowManager::PreviousWindow: Activate new");
  CGUIMessage msg2(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_INVALID, GetActiveWindow());
  CGUIWindow::ScopedDispatch dispatch(*pNewWindow);
  pNewWindow->OnMessage(msg2);

  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetPreviousWindow(WINDOW_INVALID);
}

void CGUIWindowManager::ChangeActiveWindow(int newWindow, const std::string& strPath)
{
  std::vector<std::string> params;
  if (!strPath.empty())
    params.emplace_back(strPath);
  ActivateWindow(newWindow, params, true);
}

void CGUIWindowManager::ActivateWindow(int iWindowID, const std::string& strPath)
{
  std::vector<std::string> params;
  if (!strPath.empty())
    params.emplace_back(strPath);
  ActivateWindow(iWindowID, params, false);
}

void CGUIWindowManager::ForceActivateWindow(int iWindowID, const std::string& strPath)
{
  std::vector<std::string> params;
  if (!strPath.empty())
    params.emplace_back(strPath);
  ActivateWindow(iWindowID, params, false, true);
}

void CGUIWindowManager::ActivateWindow(int iWindowID, const std::vector<std::string>& params, bool swappingWindows /* = false */, bool force /* = false */)
{
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    // make sure graphics lock is not held
    CSingleExit leaveIt(CServiceBroker::GetWinSystem()->GetGfxContext());
    CServiceBroker::GetAppMessenger()->SendMsg(TMSG_GUI_ACTIVATE_WINDOW, iWindowID,
                                               swappingWindows ? 1 : 0, nullptr, "", params);
  }
  else if (!m_dispatchingWindowTransition &&
           (m_waitingForWindowClose || !m_pendingWindowTransitions.empty()))
  {
    PendingWindowTransition transition;
    transition.kind = PendingWindowTransition::Kind::ACTIVATE;
    transition.windowID = iWindowID;
    transition.params = params;
    transition.swappingWindows = swappingWindows;
    transition.force = force;
    m_pendingWindowTransitions.emplace_back(std::move(transition));
  }
  else
  {
    std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
    ActivateWindow_Internal(iWindowID, params, swappingWindows, force);
  }
}

void CGUIWindowManager::ActivateWindow_Internal(int iWindowID, const std::vector<std::string>& params, bool swappingWindows, bool force /* = false */)
{
  // translate virtual windows
  if (iWindowID == WINDOW_START)
  { // virtual start window
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (skin)
      iWindowID = skin->GetStartWindow();
  }

  // debug
  CLog::Log(LOGDEBUG, "Activating window ID: {}", iWindowID);

  // make sure we check mediasources from home
  if (GetActiveWindow() == WINDOW_HOME)
  {
    g_passwordManager.SetMediaSourcePath(!params.empty() ? params[0] : "");
  }
  else
  {
    g_passwordManager.SetMediaSourcePath("");
  }

  if (!g_passwordManager.CheckMenuLock(iWindowID))
  {
    CLog::Log(LOGERROR,
              "MasterCode or MediaSource-code is wrong: Window with id {} will not be loaded! "
              "Enter a correct code!",
              iWindowID);
    if (GetActiveWindow() == WINDOW_INVALID && iWindowID != WINDOW_HOME)
      ActivateWindow(WINDOW_HOME);
    return;
  }

  // first check existence of the window we wish to activate.
  auto pNewWindow = GetWindowShared(iWindowID);
  if (!pNewWindow)
  { // nothing to see here - move along
    CLog::Log(LOGERROR, "Unable to locate window with id {}.  Check skin files",
              iWindowID - WINDOW_HOME);
    if (IsWindowActive(WINDOW_STARTUP_ANIM))
      ActivateWindow(WINDOW_HOME);
    return ;
  }
  else if (!pNewWindow->CanBeActivated())
  {
    if (IsWindowActive(WINDOW_STARTUP_ANIM))
      ActivateWindow(WINDOW_HOME);
    return;
  }
  else if (pNewWindow->IsDialog())
  { // if we have a dialog, we do a DoModal() rather than activate the window
    if (!pNewWindow->IsDialogRunning())
    {
      CSingleExit exitit(CServiceBroker::GetWinSystem()->GetGfxContext());
      static_cast<CGUIDialog*>(pNewWindow.get())->Open(!params.empty() ? params[0] : "");
      // Invalidate underlying windows after closing a modal dialog
      MarkDirty();
    }
    return;
  }

  // don't activate a window if there are active modal dialogs of type MODAL
  if (!force && HasModalDialog(true))
  {
    CLog::Log(LOGINFO, "Activate of window '{}' refused because there are active modal dialogs",
              iWindowID);
    CServiceBroker::GetGUI()->GetAudioManager().PlayActionSound(CAction(ACTION_ERROR));
    return;
  }

  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(iWindowID);

  // deactivate any window
  int currentWindow = GetActiveWindow();
  auto pWindow = GetWindowShared(currentWindow);
  if (pWindow)
  {
    if (!BeginWindowClose(pWindow.get(), iWindowID))
    {
      DeferActivation(iWindowID, params, swappingWindows, force, currentWindow, pNewWindow);
      return;
    }
  }
  if (GetActiveWindow() != currentWindow ||
      (!m_windowHistory.empty() && m_windowHistory.back() != currentWindow) ||
      !IsWindowRegistered(pNewWindow))
  {
    CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);
    return;
  }
  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetNextWindow(WINDOW_INVALID);

  // Add window to the history list (we must do this before we activate it,
  // as all messages done in WINDOW_INIT will want to be sent to the new
  // topmost window).  If we are swapping windows, we pop the old window
  // off the history stack
  if (swappingWindows && !m_windowHistory.empty())
  {
    m_windowHistory.pop_back();
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
  }
  AddToWindowHistory(iWindowID);

  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetPreviousWindow(currentWindow);
  // Send the init message
  CGUIMessage msg(GUI_MSG_WINDOW_INIT, 0, 0, currentWindow, iWindowID);
  msg.SetStringParams(params);
  CGUIWindow::ScopedDispatch dispatch(*pNewWindow);
  pNewWindow->OnMessage(msg);
  // The new window may draw nothing over what the previous one drew (fullscreen video), so its
  // own dirty regions cannot be relied on to replace it. Invalidate, as closing a modal does.
  MarkDirty();
//  CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider().SetPreviousWindow(WINDOW_INVALID);
}

void CGUIWindowManager::CloseDialogs(bool forceClose) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  //This is to avoid an assert about out of bounds iterator
  //when m_activeDialogs happens to be empty
  if (m_activeDialogs.empty())
    return;

  auto activeDialogs = m_activeDialogs;
  for (const auto& window : activeDialogs)
  {
    if (window->IsModalDialog())
      window->Close(forceClose);
  }
}

void CGUIWindowManager::CloseInternalModalDialogs(bool forceClose) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (m_activeDialogs.empty())
    return;

  auto activeDialogs = m_activeDialogs;
  for (const auto& window : activeDialogs)
  {
    if (window->IsModalDialog() && !IsAddonWindow(window->GetID()) && !IsPythonWindow(window->GetID()))
      window->Close(forceClose);
  }
}

// SwitchToFullScreen() returns true if a switch is made, else returns false
bool CGUIWindowManager::SwitchToFullScreen(bool force /* = false */)
{
  // don't switch if the slideshow is active
  if (IsWindowActive(WINDOW_SLIDESHOW))
    return false;

  // if playing from the video info window, close it first!
  if (IsModalDialogTopmost(WINDOW_DIALOG_VIDEO_INFO))
  {
    CGUIDialogVideoInfo* pDialog = GetWindow<CGUIDialogVideoInfo>(WINDOW_DIALOG_VIDEO_INFO);
    if (pDialog)
      pDialog->Close(true);
  }

  // if playing from the album info window, close it first!
  if (IsModalDialogTopmost(WINDOW_DIALOG_MUSIC_INFO))
  {
    CGUIDialogVideoInfo* pDialog = GetWindow<CGUIDialogVideoInfo>(WINDOW_DIALOG_MUSIC_INFO);
    if (pDialog)
      pDialog->Close(true);
  }

  // if playing from the song info window, close it first!
  if (IsModalDialogTopmost(WINDOW_DIALOG_SONG_INFO))
  {
    CGUIDialogVideoInfo* pDialog = GetWindow<CGUIDialogVideoInfo>(WINDOW_DIALOG_SONG_INFO);
    if (pDialog)
      pDialog->Close(true);
  }

  const int activeWindowID = GetActiveWindow();
  int windowID = WINDOW_INVALID;

  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  // See if we're playing a game
  if (activeWindowID != WINDOW_FULLSCREEN_GAME && appPlayer->IsPlayingGame())
    windowID = WINDOW_FULLSCREEN_GAME;

  // See if we're playing a video
  else if (activeWindowID != WINDOW_FULLSCREEN_VIDEO && appPlayer->IsPlayingVideo())
    windowID = WINDOW_FULLSCREEN_VIDEO;

  // See if we're playing an audio song
  if (activeWindowID != WINDOW_VISUALISATION && appPlayer->IsPlayingAudio())
    windowID = WINDOW_VISUALISATION;

  if (windowID != WINDOW_INVALID && (force || windowID != activeWindowID))
  {
    if (force)
      ForceActivateWindow(windowID);
    else
      ActivateWindow(windowID);

    return true;
  }

  return false;
}

void CGUIWindowManager::OnApplicationMessage(ThreadMessage* pMsg)
{
  switch (pMsg->dwMessage)
  {
  case TMSG_GUI_DIALOG_OPEN:
  {
    if (pMsg->lpVoid)
      static_cast<CGUIDialog*>(pMsg->lpVoid)->Open(pMsg->param2, pMsg->strParam);
    else
    {
      CGUIDialog* pDialog = static_cast<CGUIDialog*>(GetWindow(pMsg->param1));
      if (pDialog)
        pDialog->Open(pMsg->strParam);
    }
  }
  break;

  case TMSG_GUI_WINDOW_CLOSE:
  {
    CGUIWindow *window = static_cast<CGUIWindow *>(pMsg->lpVoid);
    if (window)
      window->Close((pMsg->param1 & 0x1) ? true : false, pMsg->param1, (pMsg->param1 & 0x2) ? true : false);
  }
  break;

  case TMSG_GUI_ACTIVATE_WINDOW:
  {
    ActivateWindow(pMsg->param1, pMsg->params, pMsg->param2 > 0);
  }
  break;

  case TMSG_GUI_PREVIOUS_WINDOW:
  {
    PreviousWindow();
  }
  break;

  case TMSG_GUI_ADDON_DIALOG:
  {
    if (pMsg->lpVoid)
    {
      static_cast<ADDON::CGUIAddonWindowDialog*>(pMsg->lpVoid)->Show_Internal(pMsg->param2 > 0);
    }
  }
  break;

#ifdef HAS_PYTHON
  case TMSG_GUI_PYTHON_DIALOG:
  {
    // This hack is not much better but at least I don't need to make ApplicationMessenger
    //  know about Addon (Python) specific classes.
    CAction caction(pMsg->param1);
    static_cast<CGUIWindow*>(pMsg->lpVoid)->OnAction(caction);
  }
  break;
#endif

  case TMSG_GUI_ACTION:
  {
    if (pMsg->lpVoid)
    {
      CAction *action = static_cast<CAction *>(pMsg->lpVoid);
      if (pMsg->param1 == WINDOW_INVALID)
        g_application.OnAction(*action);
      else
      {
        auto pWindow = GetWindowShared(pMsg->param1);
        if (pWindow)
        {
          CGUIWindow::ScopedDispatch dispatch(*pWindow);
          pWindow->OnAction(*action);
        }
        else
          CLog::Log(LOGWARNING, "Failed to get window with ID {} to send an action to",
                    pMsg->param1);
      }
      if (pMsg->sharedPayload.get() != action)
        delete action;
    }
  }
  break;

  case TMSG_GUI_MESSAGE:
    if (pMsg->lpVoid)
    {
      CGUIMessage *message = static_cast<CGUIMessage *>(pMsg->lpVoid);
      SendMessage(*message, pMsg->param1);
      delete message;
    }
    break;

  case TMSG_GUI_DIALOG_YESNO:
  {

    if (!pMsg->lpVoid && pMsg->param1 < 0 && pMsg->param2 < 0)
      return;

    auto dialog = static_cast<CGUIDialogYesNo*>(GetWindow(WINDOW_DIALOG_YES_NO));
    if (!dialog)
      return;

    if (pMsg->lpVoid)
      pMsg->SetResult(dialog->ShowAndGetInput(*static_cast<HELPERS::DialogYesNoMessage*>(pMsg->lpVoid)));
    else
    {
      HELPERS::DialogYesNoMessage options;
      options.heading = pMsg->param1;
      options.text = pMsg->param2;
      pMsg->SetResult(dialog->ShowAndGetInput(options));
    }

  }
  break;

  case TMSG_GUI_DIALOG_OK:
  {

    if (!pMsg->lpVoid && pMsg->param1 < 0 && pMsg->param2 < 0)
      return;

    auto dialogOK = static_cast<CGUIDialogOK*>(GetWindow(WINDOW_DIALOG_OK));
    if (!dialogOK)
      return;

    if (pMsg->lpVoid)
      dialogOK->ShowAndGetInput(*static_cast<HELPERS::DialogOKMessage*>(pMsg->lpVoid));
    else
    {
      HELPERS::DialogOKMessage options;
      options.heading = pMsg->param1;
      options.text = pMsg->param2;
      dialogOK->ShowAndGetInput(options);
    }
    pMsg->SetResult(static_cast<int>(dialogOK->IsConfirmed()));
  }
  break;
  }
}

int CGUIWindowManager::GetMessageMask()
{
  return TMSG_MASK_WINDOWMANAGER;
}

bool CGUIWindowManager::OnAction(const CAction &action) const
{
  // Input is an explicit change: whatever it does to the GUI should be drawn in this pass, even
  // when this frame time has already been rendered (see HasPendingInvalidation).
  m_pendingInvalidation.store(true, std::memory_order_release);

  auto actionId = action.GetID();
  if (actionId == ACTION_GESTURE_BEGIN)
  {
    m_touchGestureActive = true;
  }

  bool ret;
  if (!m_inhibitTouchGestureEvents || !action.IsGesture())
  {
    ret = HandleAction(action);
  }
  else
  {
    // We swallow the event, so it is handled
    ret = true;
    CLog::Log(LOGDEBUG, "Swallowing touch action {} due to inhibition on window switch", actionId);
  }

  if (actionId == ACTION_GESTURE_END || actionId == ACTION_GESTURE_ABORT)
  {
    m_touchGestureActive = false;
    m_inhibitTouchGestureEvents = false;
  }

  return ret;
}

bool CGUIWindowManager::HandleAction(CAction const& action) const
{
  struct CDialogRecipient
  {
    std::shared_ptr<CGUIWindow> window;
    std::shared_ptr<const std::uint8_t> identity;
  };

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const int activeWindowID = GetActiveWindow();
  const auto activeWindowIt = m_mapWindows.find(activeWindowID);
  const std::shared_ptr<CGUIWindow> activeWindow =
      activeWindowIt == m_mapWindows.end() ? nullptr : activeWindowIt->second;
  std::vector<CDialogRecipient> activeDialogs;
  activeDialogs.reserve(m_activeDialogs.size());
  for (const auto& dialog : m_activeDialogs)
    activeDialogs.push_back({dialog, dialog->m_dialogRegistrationIdentity});

  const auto dispatchAction = [&lock](const std::shared_ptr<CGUIWindow>& window,
                                      const CAction& dispatchedAction)
  {
    CGUIWindow::ScopedDispatch dispatch(*window);
    CRestoreUniqueLock restoreLock{lock};
    lock.unlock();
    const bool handled = window->OnAction(dispatchedAction);
    lock.lock();
    return handled;
  };

  for (auto it = activeDialogs.rbegin(); it != activeDialogs.rend(); ++it)
  {
    const auto& dialog = it->window;
    if (!IsDialogRegistrationCurrent(dialog, it->identity) || !dialog->IsModalDialog())
      continue;

    if (!dialog->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
    {
      const bool fallThrough = dialog->GetID() == WINDOW_DIALOG_FULLSCREEN_INFO;
      if (dispatchAction(dialog, action))
        return true;
      if (fallThrough)
        break;
      return false;
    }
    CLog::Log(LOGWARNING,
              "CGUIWindowManager - {} - ignoring action {}, because topmost modal dialog closing "
              "animation is running",
              __FUNCTION__, action.GetID());
    return true;
  }

  if (activeWindow && GetActiveWindow() == activeWindowID &&
      IsWindowRegistered(activeWindow))
    return dispatchAction(activeWindow, action);
  return false;
}

bool RenderOrderSortFunction(const std::shared_ptr<CGUIWindow>& first,
                             const std::shared_ptr<CGUIWindow>& second)
{
  return first->GetRenderOrder() < second->GetRenderOrder();
}

void RenderDialogWithOsdDiagnostic(CGUIWindow& window, const char* pass)
{
  if (window.GetID() != WINDOW_DIALOG_VIDEO_OSD)
  {
    window.DoRender();
    return;
  }

  const auto before = CRenderSystemBase::m_GUIElementCount;
  CGUITextureVulkan::BeginDrawDiagnosticCapture();
  window.DoRender();
  const auto after = CRenderSystemBase::m_GUIElementCount;
  const auto draw = CGUITextureVulkan::EndDrawDiagnosticCapture();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-GUI-OSD phase=DIALOG_RENDER dialogId={} pass={} running={} "
      "drawItemsSubmitted={} quads={} vertices={} missingTexture={} diffuse={} clipped={} "
      "accumulatorBlend={} opaqueBlend={} hdrBlend={} alphaZero={} alphaPartial={} "
      "boundsValid={} bounds=({},{} .. {},{}) guiElementCountBefore={} "
      "guiElementCountAfter={}",
      window.GetID(), pass, window.IsDialogRunning(), draw.items, draw.quads, draw.vertices,
      draw.missingTexture, draw.diffuse, draw.clipped, draw.accumulatorBlend, draw.opaqueBlend,
      draw.hdrBlend, draw.alphaZero, draw.alphaPartial, draw.hasBounds, draw.minX, draw.minY,
      draw.maxX, draw.maxY, before, after);
}

bool CGUIWindowManager::IsRetainedVideoOsdEnabled()
{
  // Native Wayland Vulkan and a qualified Wayland composite can retain the
  // GUI publication. Direct framebuffer paths must keep ordinary production.
  // Preserve the explicit override for comparison flights.
  static const auto overrideEnabled = []() -> std::optional<bool>
  {
    const char* value = std::getenv("KODI_GUI_RETAIN_CLEAN_OSD");
    if (!value)
      return std::nullopt;
    return value[0] == '1' && value[1] == '\0';
  }();
  if (overrideEnabled)
    return *overrideEnabled;

  auto* const winSystem = CServiceBroker::GetWinSystem();
  return winSystem &&
         (winSystem->GetName() == "wayland-vulkan" ||
          (winSystem->GetName() == "wayland" && winSystem->CanRetainGuiForVideo()));
}

bool CGUIWindowManager::HasUnrenderedGuiChanges() const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  // The home composition has its own active control tree and publication gate.
  // A dormant fullscreen window or OSD cannot certify or invalidate it.
  // Keep the existing fullscreen diagnostic path for all other scopes.
  if (GetActiveWindow() == WINDOW_HOME &&
      !CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo())
    return !CanRetainGuiOnlyWindow();

  constexpr uint64_t LATCH_EVALUATED = 1U << 0;
  constexpr uint64_t DIRTY_REGION_LIST_EVALUATED = 1U << 1;
  constexpr uint64_t PENDING_INVALIDATION_EVALUATED = 1U << 2;
  constexpr uint64_t FULLSCREEN_LOOKUP_EVALUATED = 1U << 3;
  constexpr uint64_t OSD_LOOKUP_EVALUATED = 1U << 4;
  constexpr uint64_t FULLSCREEN_DIRTY_EVALUATED = 1U << 5;
  constexpr uint64_t OSD_DIRTY_EVALUATED = 1U << 6;
  constexpr uint64_t COMPANION_DIALOGS_EVALUATED = 1U << 7;
  uint64_t evaluated = LATCH_EVALUATED;
  uint64_t pendingInvalidation = 2; // Not evaluated along the production short-circuit path.
  uint64_t unrenderedLatch = 2;
  uint64_t fullscreenState = 3; // Not looked up.
  uint64_t osdState = 3;
  uint64_t companionDialogState = 3;
  uint64_t companionDialogsExamined = 0;
  int rejectingWindow = 0;
  size_t dirtyRegionCount = 0;

  const auto recordDecision = [&](KODI::UTILS::FlightGuiUnrenderedReason reason)
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(reason),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_UNRENDERED_CHECK),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(reason),
         static_cast<uint64_t>(static_cast<int64_t>(rejectingWindow)), evaluated,
         pendingInvalidation, unrenderedLatch,
         dirtyRegionCount, fullscreenState, osdState, companionDialogState,
         companionDialogsExamined});
  };

  unrenderedLatch = m_unrenderedGuiChanges.load(std::memory_order_acquire);
  if (unrenderedLatch)
  {
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::UNRENDERED_LATCH);
    return true;
  }

  evaluated |= DIRTY_REGION_LIST_EVALUATED;
  dirtyRegionCount = m_dirtyregions.size();
  if (dirtyRegionCount != 0)
  {
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::DIRTY_REGION_LIST);
    return true;
  }

  evaluated |= PENDING_INVALIDATION_EVALUATED;
  pendingInvalidation = HasPendingInvalidation();
  if (pendingInvalidation)
  {
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::PENDING_INVALIDATION);
    return true;
  }

  // FrameMove and input may dirty a control after Process collected its list.
  // Do not skip the producer on those observations.
  const auto* fullscreen = GetWindow(WINDOW_FULLSCREEN_VIDEO);
  evaluated |= FULLSCREEN_LOOKUP_EVALUATED;
  if (!fullscreen)
  {
    fullscreenState = 0;
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::MISSING_FULLSCREEN_WINDOW);
    return true;
  }

  const auto* osd = GetWindow(WINDOW_DIALOG_VIDEO_OSD);
  evaluated |= OSD_LOOKUP_EVALUATED;
  if (!osd)
  {
    osdState = 0;
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::MISSING_STANDARD_OSD_WINDOW);
    return true;
  }

  evaluated |= FULLSCREEN_DIRTY_EVALUATED;
  fullscreenState = fullscreen->IsControlDirty() ? 2 : 1;
  if (fullscreenState == 2)
  {
    rejectingWindow = WINDOW_FULLSCREEN_VIDEO;
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::FULLSCREEN_WINDOW_DIRTY);
    return true;
  }

  evaluated |= OSD_DIRTY_EVALUATED;
  osdState = osd->IsControlDirty() ? 2 : 1;
  // An inactive OSD may retain local dirty state without participating
  // in the current GUI. Opening and removal retain their independent
  // global invalidation obligations.
  if (osdState == 2 && osd->IsDialogRunning())
  {
    rejectingWindow = WINDOW_DIALOG_VIDEO_OSD;
    recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::STANDARD_OSD_DIRTY);
    return true;
  }

  // Every running dialog participates in the GUI composition.
  // FrameMove or input may invalidate a companion dialog after Process.
  for (const auto& dialog : m_activeDialogs)
  {
    ++companionDialogsExamined;
    if (dialog->IsDialogRunning() && dialog->IsControlDirty())
    {
      evaluated |= COMPANION_DIALOGS_EVALUATED;
      companionDialogState = 1;
      rejectingWindow = dialog->GetID();
      recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::COMPANION_DIALOG_DIRTY);
      return true;
    }
  }

  evaluated |= COMPANION_DIALOGS_EVALUATED;
  companionDialogState = 2;
  recordDecision(KODI::UTILS::FlightGuiUnrenderedReason::CLEAN);
  return false;
}

bool CGUIWindowManager::CanRetainGuiOnlyWindow() const
{
  return CanUseGuiOnlyWindow(false);
}

bool CGUIWindowManager::HasQualifiedGuiOnlyPublicationWork() const
{
  return CanUseGuiOnlyWindow(true);
}

bool CGUIWindowManager::CanUseGuiOnlyWindow(bool requirePublicationWork) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  // Window rendering capability and the current control tree replace the ID allowlist.
  // Backend publication authority remains an independent requirement.
  const int activeWindow = GetActiveWindow();
  if (IsNested() || m_waitingForWindowClose || !m_pendingWindowTransitions.empty() ||
      CGUIControlProfiler::IsRunning())
    return false;

  const bool publicationWork = HasPendingGuiPublication() ||
      m_unrenderedGuiChanges.load(std::memory_order_acquire) || !m_dirtyregions.empty() ||
      HasPendingInvalidation();
  if (!requirePublicationWork && publicationWork)
    return false;

  auto* window = GetWindow(activeWindow);
  if (!window || window->IsDialog() || window->IsCustom() ||
      !window->SupportsGuiOnlyRetention() || !window->HasProcessed() ||
      window->IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
      window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
    return false;

  const bool controlDirty = window->IsControlDirty();
  if (requirePublicationWork ? !(publicationWork || controlDirty) : controlDirty)
    return false;

  // Inactive dialogs do not participate in the current composition.
  // Running dialogs require separate qualification.
  for (const auto& dialog : m_activeDialogs)
  {
    if (dialog->IsDialogRunning())
      return false;
  }

  return window->CanRetainGuiOnlyControl();
}

bool CGUIWindowManager::HasStableVideoOsd(bool allowEmpty, bool allowCompanionsOnly) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO || m_waitingForWindowClose ||
      !m_pendingWindowTransitions.empty())
    return false;

  auto* fullscreen = GetWindow(WINDOW_FULLSCREEN_VIDEO);
  if (!fullscreen || !fullscreen->HasProcessed() ||
      fullscreen->IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
      fullscreen->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
    return false;

  return (allowEmpty && m_activeDialogs.empty()) ||
         HasQualifiedVideoDialogs(false, allowEmpty, allowCompanionsOnly);
}

bool CGUIWindowManager::CanPublishVideoOsdOffscreen() const
{
  // On the native video route the video producer owns presentation, including the frame
  // callback. A GUI change there is published into the producer's GUI pool rather than drawn
  // through a separate compatibility present that has to win that callback. Publication renders
  // the live control tree, so it does not need the retention qualification of
  // HasStableVideoOsd(): an animating dialog or the pointer is drawn as it currently is.
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (IsNested() || GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO || m_waitingForWindowClose ||
      !m_pendingWindowTransitions.empty())
    return false;

  auto* fullscreen = GetWindow(WINDOW_FULLSCREEN_VIDEO);
  if (!fullscreen || !fullscreen->HasProcessed() ||
      fullscreen->IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
      fullscreen->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
    return false;

  // A dialog added since the last traversal is published after its first Process.
  for (const auto& dialog : m_activeDialogs)
  {
    if (!dialog->HasProcessed())
      return false;
  }
  return true;
}

bool CGUIWindowManager::CanObserveRetainedVideoComposition(bool requireQuietGui) const
{
  // Processed ordinary OSD / Process Info and their already qualified companions
  // share the same GUI lifecycle contract as an empty fullscreen window. Opening,
  // closing, unknown and nested dialogs retain the ordinary rendering path.
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (IsNested() || !HasStableVideoOsd(true))
    return false;

  if (!requireQuietGui)
    return true;

  if (HasPendingGuiPublication() || HasPendingInvalidation() || HasUnrenderedGuiChanges())
    return false;

  // SetInvalid() can invalidate a visible control before Process turns that
  // invalidation into dirty-region work. Qualify the live dialog control tree
  // as well as the published dirty state before reusing a composition.
  // Keep the established dialog-free fullscreen admission unchanged.
  for (const auto& dialog : m_activeDialogs)
  {
    if (dialog->IsDialogRunning() && !dialog->CanRetainGuiOnlyControl())
      return false;
  }

  return true;
}

bool CGUIWindowManager::HasQualifiedVideoDialogs(bool forProcessing,
                                                 bool allowPointerOnly,
                                                 bool allowCompanionsOnly) const
{
  // The caller holds the graphics lock and has qualified the fullscreen window.
  // Publication retention accepts the ordinary OSD; processing deferral accepts
  // the built-in Process Info dialog and a separately observed native pointer.
  // A pointer alone must not qualify an otherwise unsupported companion.
  const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  const bool estuary = skin && skin->ID() == "skin.estuary";
  constexpr int ESTUARY_TOP_BAR_OVERLAY = 11109;
  bool foundOsd = false;
  bool foundMediaInfo = false;
  bool foundPointer = false;
  bool foundCompanion = false;
  for (const auto& dialog : m_activeDialogs)
  {
    if (!dialog->IsDialogRunning())
    {
      if (forProcessing)
        return false;
      continue;
    }

    if (!dialog->HasProcessed() ||
        dialog->IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
        dialog->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
      return false;

    const int id = dialog->GetID();
    if (id == WINDOW_DIALOG_VIDEO_OSD)
    {
      if (forProcessing || foundOsd)
        return false;
      foundOsd = true;
    }
    else if (id == WINDOW_DIALOG_PLAYER_PROCESS_INFO && !dialog->IsCustom())
    {
      if (foundMediaInfo)
        return false;
      foundMediaInfo = true;
    }
    else if (id == WINDOW_DIALOG_POINTER)
    {
      const auto* pointer = dynamic_cast<const CGUIWindowPointer*>(dialog.get());
      // Compatibility GL still processes pointer visibility and controls on
      // every owner pass. It needs a settled composition, not the stronger
      // notification/deadline observation required to defer native processing.
      auto* const win = CServiceBroker::GetWinSystem();
      const auto* const render = win->GetRenderSystem();
      const bool processedCompatibilityPointer =
          !forProcessing && !win->UsesNativeOwnerMediaExecution() &&
          win->GetName() == "wayland" && render &&
          render->GetRenderBackend() == RenderBackend::OPENGL && win->CanRetainGuiForVideo();
      if (foundPointer || !pointer || pointer->IsCustom() || pointer->IsModalDialog() ||
          (!processedCompatibilityPointer && !pointer->HasCompleteDeferredProcessingObservation()) ||
          !pointer->HasSettledVisibilityProcessingState() || !pointer->CanRetainGuiOnlyControl())
        return false;
      foundPointer = true;
    }
    else
    {
      const bool companion = estuary && !dialog->IsModalDialog() &&
          (id == WINDOW_DIALOG_SEEK_BAR ||
           (id == ESTUARY_TOP_BAR_OVERLAY && dialog->IsCustom() &&
            StringUtils::EqualsNoCase(
                URIUtils::GetFileName(dialog->GetProperty("xmlfile").asString()),
                "Custom_1109_TopBarOverlay.xml")));
      if (!companion)
        return false;
      foundCompanion = true;
    }

    // Retention has its own unrendered-content gate. Processing additionally
    // requires the current control hierarchy to qualify for deferral.
    if (forProcessing && (dialog->IsControlDirty() || !dialog->CanRetainGuiOnlyControl()))
      return false;
  }

  return foundMediaInfo || (!forProcessing && foundOsd) ||
         (allowPointerOnly && foundPointer && !foundCompanion) ||
         (allowCompanionsOnly && !forProcessing && foundCompanion && !foundPointer);
}

bool CGUIWindowManager::CanDeferFullscreenVideoProcessing(bool requireProcessInfo) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO || IsNested() || m_waitingForWindowClose ||
      !m_pendingWindowTransitions.empty() ||
      !m_processWindowSnapshot || CGUIControlProfiler::IsRunning() ||
      m_unrenderedGuiChanges.load(std::memory_order_acquire) || HasDirtyRegions())
    return false;

  auto* const fullscreen = GetWindow(WINDOW_FULLSCREEN_VIDEO);
  if (!fullscreen || fullscreen->IsCustom() || !fullscreen->HasProcessed() ||
      fullscreen->IsControlDirty() || fullscreen->IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
      fullscreen->IsAnimating(ANIM_TYPE_WINDOW_CLOSE) || !fullscreen->CanRetainGuiOnlyControl())
    return false;

  // Rendering a completed publication does not itself create control work.
  // The owner still requires a complete, quiet traversal and a live deadline.
  if (m_activeDialogs.empty())
    return !requireProcessInfo;

  return HasQualifiedVideoDialogs(true, !requireProcessInfo);
}

bool CGUIWindowManager::CanDeferRenderDepth(const CGUIWindow* window) const
{
  // Keep the existing processing lifecycle on other backends and special GUI
  // paths. Some depth overrides (e.g. the PVR grid) also maintain resources.
  auto* winSystem = CServiceBroker::GetWinSystem();
  auto* renderSystem = winSystem->GetRenderSystem();
  if (!renderSystem || renderSystem->GetRenderBackend() != RenderBackend::VULKAN ||
      winSystem->GetName() != "wayland-vulkan" ||
      winSystem->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF ||
      IsNested() || m_waitingForWindowClose || !m_pendingWindowTransitions.empty() ||
      CGUIControlProfiler::IsRunning())
    return false;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (settings->m_guiSmartRedraw || settings->m_guiVisualizeDirtyRegions || !window ||
      window->IsCustom() || window->IsDialog() || !window->HasProcessed())
    return false;

  const bool fullscreen = window->GetID() == WINDOW_FULLSCREEN_VIDEO;
  if (fullscreen)
  {
    // Native fullscreen can publish a new GUI image (e.g. a subtitle change)
    // without another Process traversal. Depth must belong to that publication,
    // not the previous traversal whose range AfterRender has already reset.
    if (!HasStableVideoOsd(true))
      return false;
  }
  else if (!window->SupportsGuiOnlyRetention())
    return false;

  for (const auto& dialog : m_activeDialogs)
  {
    if (dialog->IsDialogRunning() &&
        (!fullscreen || !dialog->CanRetainGuiOnlyControl()))
      return false;
  }

  // The ordinary control contract excludes independently rendered and
  // unqualified controls, including the PVR grid and RSS reader.
  return window->CanRetainGuiOnlyControl();
}

void CGUIWindowManager::AssignRenderDepth(CGUIWindow* window)
{
  if (window)
    window->AssignDepth();

  auto activeDialogs = m_activeDialogs;
  stable_sort(activeDialogs.begin(), activeDialogs.end(), RenderOrderSortFunction);
  for (const auto& dialog : activeDialogs)
  {
    if (dialog->IsDialogRunning())
      dialog->AssignDepth();
  }
}

bool CGUIWindowManager::CanObserveCompleteInformationDependencies(int windowId) const
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->UsesNativeOwnerMediaExecution())
    return false;

  const auto* window = GetWindow(windowId);
  if (!window || window->IsCustom() || window->IsDialog())
    return false;

  // Only the audited native traversal implementations can start a complete
  // observation. The controls, providers and dialogs actually visited may
  // revoke that completeness. Neither a skin ID nor recording is authority.
  return (windowId == WINDOW_FULLSCREEN_VIDEO &&
          dynamic_cast<const CGUIWindowFullScreen*>(window) != nullptr) ||
         (windowId == WINDOW_HOME && typeid(*window) == typeid(CGUIWindowHome));
}

KODI::GUILIB::GUIProcessingObservation CGUIWindowManager::Process(unsigned int currentTime)
{
  KODI::UTILS::FlightDiagnosticSpan processSpan(
      KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_PROCESS,
      {currentTime, static_cast<uint64_t>(GetActiveWindow()), m_dirtyregions.size(), 0, 0, 0, 0, 0, 0});
  assert(CServiceBroker::GetAppMessenger()->IsProcessThread());
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  // Native AV information is serviced by the application owner before deciding
  // whether a control traversal is due. Refresh boolean dependencies only when
  // controls are actually processed; retain other backends' established path.
  auto* const winSystem = CServiceBroker::GetWinSystem();
  std::optional<std::chrono::steady_clock::time_point> nextAnimationDeadline;
  if (winSystem->GetName() == "wayland-vulkan")
  {
    CServiceBroker::GetGUI()->GetInfoManager().ResetCache();
    const auto now = std::chrono::steady_clock::now();
    if (const auto phase = winSystem->GetPresentationRefreshPhase();
        phase && phase->refreshNs > 0 && phase->sinceVblankNs >= 0 &&
        phase->sinceVblankNs < phase->refreshNs)
      nextAnimationDeadline = now +
          std::chrono::nanoseconds(phase->refreshNs - phase->sinceVblankNs);
  }
  // Collect the same dependency witness in production and diagnostic runs.
  // Incomplete information, cadence and skipped/nested traversal continue to
  // be handled by the existing maintenance deadline and generation policy.
  KODI::GUILIB::GUIProcessingObservationScope processingObservation(
      nextAnimationDeadline, CanObserveCompleteInformationDependencies(GetActiveWindow()));
  m_dirtyregions.clear();
  const bool recordDiagnostics = KODI::UTILS::FlightRecorderIsEnabled();
  uint64_t inactiveDialogCalls = 0;
  uint64_t inactiveDialogZeroContributionCalls = 0;
  uint64_t inactiveDialogContributingCalls = 0;
  uint64_t inactiveDialogDirtyRegions = 0;
  const auto recordContribution = [this, currentTime, &inactiveDialogCalls,
                                   &inactiveDialogZeroContributionCalls,
                                   &inactiveDialogContributingCalls,
                                   &inactiveDialogDirtyRegions](int windowId, bool isDialog,
                                                               bool dialogRunning, size_t before)
  {
    const size_t after = m_dirtyregions.size();
    const size_t contributionCount = after - before;
    if (isDialog && !dialogRunning)
    {
      ++inactiveDialogCalls;
      if (contributionCount == 0)
      {
        ++inactiveDialogZeroContributionCalls;
        return;
      }
      ++inactiveDialogContributingCalls;
      inactiveDialogDirtyRegions += contributionCount;
    }
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    if (after != before)
    {
      x1 = m_dirtyregions[before].x1;
      y1 = m_dirtyregions[before].y1;
      x2 = m_dirtyregions[before].x2;
      y2 = m_dirtyregions[before].y2;
      for (size_t i = before + 1; i < after; ++i)
      {
        x1 = std::min(x1, m_dirtyregions[i].x1);
        y1 = std::min(y1, m_dirtyregions[i].y1);
        x2 = std::max(x2, m_dirtyregions[i].x2);
        y2 = std::max(y2, m_dirtyregions[i].y2);
      }
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, after - before,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_DIRTY_CONTRIBUTION),
        {KODI::UTILS::NextFlightDiagnosticIdentity(), currentTime, static_cast<uint64_t>(windowId),
         dialogRunning, before, after, static_cast<uint64_t>(static_cast<int64_t>(x1)),
         static_cast<uint64_t>(static_cast<int64_t>(y1)),
         static_cast<uint64_t>(static_cast<int64_t>(x2)),
         static_cast<uint64_t>(static_cast<int64_t>(y2)), 0,
         KODI::UTILS::CurrentFlightApplicationIteration()});
  };

  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
  {
    const size_t before = recordDiagnostics ? m_dirtyregions.size() : 0;
    pWindow->DoProcess(currentTime, m_dirtyregions);
    if (recordDiagnostics)
      recordContribution(pWindow->GetID(), false, false, before);
  }

  // Reuse the immutable registry snapshot until registration changes.
  // Keep a local owner so callbacks can add/remove windows or enter a
  // nested processing pass without invalidating this iteration.
  if (!m_processWindowSnapshot)
  {
    auto snapshot = std::make_shared<WindowProcessingSnapshot>();
    snapshot->reserve(m_mapWindows.size());
    for (const auto& entry : m_mapWindows)
      snapshot->emplace_back(entry.second);

    m_processWindowSnapshot = std::move(snapshot);
  }

  const auto windows = m_processWindowSnapshot;

  for (const auto& window : *windows)
  {
    // Evaluate eligibility at dispatch, not while taking the lifetime
    // snapshot: an earlier dialog may open or close another dialog.
    if (window && window->IsDialog() && window->NeedsDialogProcessing())
    {
      // Exact base dialogs have no independent DoProcess work beyond the
      // observed control traversal and visibility/close/timer lifecycle.
      // SeekBar's active FrameMove and all other derived implementations
      // retain their independent conservative qualification.
      const auto* dialog = dynamic_cast<const CGUIDialog*>(window.get());
      const bool ordinary = dialog && typeid(*dialog) == typeid(CGUIDialog);
      const bool visibilityOnly = dialog &&
          (ordinary || typeid(*dialog) == typeid(CGUIDialogSeekBar)) &&
          dialog->HasDormantVisibilityOnlyState();
      const bool settled = ordinary && dialog->HasSettledVisibilityProcessingState();
      const bool completeObservation = dialog && dialog->HasCompleteDeferredProcessingObservation();
      const auto observeOpaque = [&]()
      {
        KODI::GUILIB::GUIProcessingObservationScope::ObserveUnnotifiedInformation();
        if (KODI::GUILIB::GUIProcessingObservationScope::IsInformationCandidate() &&
            KODI::UTILS::CAUSAL::Enabled())
          KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GUI_MAINTENANCE,
              KODI::UTILS::FlightEvent::STATE, 5,
              {KODI::UTILS::CurrentFlightApplicationIteration(),
               static_cast<uint64_t>(window->GetID()), window->IsDialogRunning()});
      };
      if (!visibilityOnly && !settled && !completeObservation)
        observeOpaque();
      const size_t before = recordDiagnostics ? m_dirtyregions.size() : 0;
      // Python dialogs outside the active dialog registry may continue to
      // process controls (including animations) without taking part in the
      // rendered composition. Keep their processing and dependency observations,
      // but do not turn private dirty regions into screen publication demand.
      // Native dialogs retain their explicit final close-region contract.
      const auto detachedPythonDialog = [&]()
      {
        return !dialog && IsPythonWindow(window->GetID()) && !IsNested() &&
               window->GetID() != GetActiveWindow() && !window->m_dialogRegistrationIdentity &&
               !window->IsDialogRunning() && !window->IsWindowClosing();
      };
      if (detachedPythonDialog())
      {
        CDirtyRegionList privateDirtyRegions;
        window->DoProcess(currentTime, privateDirtyRegions);
        // Visibility callbacks can register or activate a dialog while it is
        // being processed. Preserve all contributions in that case. Explicit
        // invalidation and registration/removal still have their own latches.
        if (!detachedPythonDialog())
          m_dirtyregions.insert(m_dirtyregions.end(), privateDirtyRegions.begin(),
                                privateDirtyRegions.end());
      }
      else
        window->DoProcess(currentTime, m_dirtyregions);
      if ((visibilityOnly && !dialog->HasDormantVisibilityOnlyState()) ||
          (settled && !dialog->HasSettledVisibilityProcessingState()) ||
          (completeObservation && !dialog->HasCompleteDeferredProcessingObservation()))
        observeOpaque();
      // IsDialogRunning may dispatch into an add-on implementation. Only
      // query it here when the recorder will consume the observation.
      if (recordDiagnostics)
        recordContribution(window->GetID(), true, window->IsDialogRunning(), before);
    }
  }

  if (inactiveDialogCalls != 0 && recordDiagnostics)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(inactiveDialogCalls),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INACTIVE_DIALOG_PROCESS_SUMMARY),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), inactiveDialogCalls,
         inactiveDialogZeroContributionCalls, inactiveDialogContributingCalls,
         inactiveDialogDirtyRegions, 0, 0, 0, 0, 0, 0});

  // Processing and reconstruction need not run at the same frequency.
  // Keep the original eager path for anything outside the qualified contract.
  const bool sameWindow = pWindow == GetWindow(GetActiveWindow());
  if (!pWindow || !sameWindow)
    KODI::GUILIB::GUIProcessingObservationScope::ObserveSkippedTraversal();

  const bool deferDepth = sameWindow && CanDeferRenderDepth(pWindow);
  if (!deferDepth)
  {
    if (m_renderDepthDeferred)
      CServiceBroker::GetWinSystem()->GetGfxContext().ResetDepth();
    AssignRenderDepth(pWindow);
  }
  m_renderDepthDeferred = deferDepth;

  // A processing contribution is not necessarily a pixel invalidation. Match
  // the dirty-region tracker's admission rule before publishing GUI work:
  // empty regions (including those from inactive or animated controls) cannot
  // require a new image. Keep control traversal, prior unrendered work and
  // explicit publication/invalidation requests independent of this filter.
  m_dirtyregions.erase(std::remove_if(m_dirtyregions.begin(), m_dirtyregions.end(),
                                     [](const CDirtyRegion& region) { return region.IsEmpty(); }),
                       m_dirtyregions.end());

  if (!m_dirtyregions.empty())
  {
    const bool wasUnrendered = m_unrenderedGuiChanges.exchange(true, std::memory_order_acq_rel);
    if (!wasUnrendered && recordDiagnostics)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INVALIDATION_LATCH),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           KODI::UTILS::CurrentFlightApplicationIteration(), 1, 1, 2,
           static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), m_dirtyregions.size(),
           0, 0, 0, 0, 0});
  }
  for (auto& itr : m_dirtyregions)
    m_tracker.MarkDirtyRegion(itr);
  processSpan.SetFact(2, m_dirtyregions.size());
  processSpan.SetResult(m_dirtyregions.empty() ? 0 : 1);
  return processingObservation.GetObservation();
}

void CGUIWindowManager::RequestGuiPublication()
{
  auto* winSystem = CServiceBroker::GetWinSystem();
  auto* renderSystem = winSystem->GetRenderSystem();
  if (renderSystem && renderSystem->GetRenderBackend() == RenderBackend::VULKAN &&
      winSystem->GetName() == "wayland-vulkan" && winSystem->GetBufferAge() == 0)
  {
    m_guiPublicationRequested = true;
    return;
  }
  MarkDirty();
}

void CGUIWindowManager::MarkDirty()
{
  MarkDirty(CRect(0, 0, float(CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth()), float(CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight())));
}

void CGUIWindowManager::MarkDirty(const CRect& rect)
{
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_DIRTY_INVALIDATION),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(),
         static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())),
         KODI::UTILS::CurrentFlightInputIdentity(), 1, 0, 0, 0, 0, 0, 0, 0});
  }
  m_tracker.MarkDirtyRegion(CDirtyRegion(rect));
  const bool hadPendingInvalidation = m_pendingInvalidation.exchange(true, std::memory_order_acq_rel);
  if (!hadPendingInvalidation && KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INVALIDATION_LATCH),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), 2, 1, 3,
         static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), 0,
         static_cast<uint64_t>(static_cast<int64_t>(rect.x1)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.y1)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.x2)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.y2)), 0});

  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_CONTROL_PROCESS_CAUSE),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), 0, 0,
         static_cast<uint64_t>(static_cast<int64_t>(rect.x1)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.y1)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.x2)),
         static_cast<uint64_t>(static_cast<int64_t>(rect.y2)),
         KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0,
         0x47554950524f50ULL});
    pWindow->MarkDirtyRegion();
  }

  // make copy of vector as we may remove items from it as we go
  auto activeDialogs = m_activeDialogs;
  for (const auto& window : activeDialogs)
    if (window->IsDialogRunning())
    {
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_CONTROL_PROCESS_CAUSE),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())),
           static_cast<uint64_t>(static_cast<int64_t>(window->GetID())), 1,
           static_cast<uint64_t>(static_cast<int64_t>(rect.x1)),
           static_cast<uint64_t>(static_cast<int64_t>(rect.y1)),
           static_cast<uint64_t>(static_cast<int64_t>(rect.x2)),
           static_cast<uint64_t>(static_cast<int64_t>(rect.y2)),
           KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0,
           0x47554950524f50ULL});
      window->MarkDirtyRegion();
    }

  // Explicit invalidation owns a servicing wake even when the control tree
  // cannot propagate one (for example a newly allocated or absent window).
  if (!hadPendingInvalidation)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

void CGUIWindowManager::RenderPass() const
{
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiFrontToBackRendering)
    RenderPassDual();
  else
    RenderPassSingle();
}

void CGUIWindowManager::RenderPassSingle() const
{
  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
  {
    pWindow->ClearBackground();
    pWindow->DoRender();
  }

  // we render the dialogs based on their render order.
  auto renderList = m_activeDialogs;
  stable_sort(renderList.begin(), renderList.end(), RenderOrderSortFunction);

  for (const auto& window : renderList)
  {
    if (window->IsDialogRunning())
      RenderDialogWithOsdDiagnostic(*window, "SINGLE");
  }
}

void CGUIWindowManager::RenderPassDual() const
{
  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
    pWindow->ClearBackground();

  auto renderList = m_activeDialogs;
  stable_sort(renderList.begin(), renderList.end(), RenderOrderSortFunction);

  // first the opaque pass, rendering from front to back
  CServiceBroker::GetWinSystem()->GetGfxContext().SetRenderOrder(RENDER_ORDER_FRONT_TO_BACK);
  for (auto it = renderList.rbegin(); it != renderList.rend(); ++it)
  {
    if ((*it)->IsDialogRunning())
      RenderDialogWithOsdDiagnostic(**it, "FRONT_TO_BACK");
  }

  if (pWindow)
    pWindow->DoRender();

  // now we render all elements with transparency back to front
  CServiceBroker::GetWinSystem()->GetGfxContext().SetRenderOrder(RENDER_ORDER_BACK_TO_FRONT);
  if (pWindow)
  {
    pWindow->DoRender();
  }

  for (const auto& window : renderList)
  {
    if (window->IsDialogRunning())
      RenderDialogWithOsdDiagnostic(*window, "BACK_TO_FRONT");
  }
}

void CGUIWindowManager::RenderEx() const
{
  const int activeWindow = GetActiveWindow();
  CGUIWindow* pWindow = GetWindow(activeWindow);
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool fullscreenVideo = CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo();
  if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
          KODI::UTILS::VulkanBackgroundVideoTraceSite::WINDOW_MANAGER, activeWindow,
          fullscreenVideo))
  {
    CLog::Log(LOGDEBUG,
              "VULKAN-BACKGROUND-VIDEO stage=WINDOW_RENDEREX window={} fullscreenVideo={} "
              "playingVideo={} backgroundVideoEligible={} windowRenderEx={}",
              activeWindow, fullscreenVideo, appPlayer->IsPlayingVideo(),
              appPlayer->IsPlayingVideo() && activeWindow != WINDOW_FULLSCREEN_VIDEO,
              pWindow != nullptr);
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGDEBUG, "VULKAN-FRAME-DISPATCH WINDOW_RENDEREX activeWindow={} windowPresent={}",
      activeWindow, pWindow != nullptr);
  if (pWindow)
    pWindow->RenderEx();

  // We don't call RenderEx for now on dialogs since it is used
  // to trigger non gui video rendering. We can activate it later at any time.
  /*
  vector<CGUIWindow *> &activeDialogs = m_activeDialogs;
  for (iDialog it = activeDialogs.begin(); it != activeDialogs.end(); ++it)
  {
    if ((*it)->IsDialogRunning())
      (*it)->RenderEx();
  }
  */
}

bool CGUIWindowManager::Render()
{
  KODI::UTILS::FlightDiagnosticSpan renderSpan(
      KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_RENDER,
      {static_cast<uint64_t>(GetActiveWindow()), m_dirtyregions.size(), 0, 0, 0, 0, 0, 0, 0});
  assert(CServiceBroker::GetAppMessenger()->IsProcessThread());
  CSingleExit lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  int bufferAge = CServiceBroker::GetWinSystem()->GetBufferAge();
  bool visualizeDirtyRegions =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiVisualizeDirtyRegions;
  if (visualizeDirtyRegions)
    bufferAge = 20;
  if (bufferAge)
    m_tracker.CleanMarkedRegions(bufferAge + 1);
  else
    m_tracker.CleanMarkedRegions(10);

  CDirtyRegionList dirtyRegions = m_tracker.GetDirtyRegions();
  // Consume only after a render pass has actually been admitted. A request
  // raised during rendering is left pending for the next pass.
  const bool publicationRequested = std::exchange(m_guiPublicationRequested, false);
  const bool hadPendingInvalidation = m_pendingInvalidation.exchange(false, std::memory_order_acq_rel);
  if (hadPendingInvalidation && KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INVALIDATION_LATCH),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), 2, 0, 4,
         static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), dirtyRegions.size(),
         0, 0, 0, 0, 0});

  const auto* videoOsd = GetDialog(WINDOW_DIALOG_VIDEO_OSD);
  const bool videoOsdVisible = videoOsd && videoOsd->IsDialogRunning();
  const auto guiElementCountBefore = CRenderSystemBase::m_GUIElementCount;
  if (videoOsdVisible)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-OSD phase=GUI_FRAME osdVisible=true activeWindow={} bufferAge={} "
        "dirtyRegionCount={} guiElementCountBefore={}",
        GetActiveWindow(), bufferAge, dirtyRegions.size(), guiElementCountBefore);
  }

  const bool previouslyUnrendered =
      m_unrenderedGuiChanges.exchange(false, std::memory_order_acq_rel);
  // A zero-age native producer redraws the entire target. The Process list
  // has already been copied into the tracker and its obligation was just
  // consumed. Do not expose that old list as new work to the next owner
  // dispatch. Clear before callbacks so new processing or invalidation
  // remains visible. Partial-redraw and nested paths retain their contract.
  if (bufferAge == 0 && !IsNested() &&
      CServiceBroker::GetWinSystem()->GetName() == "wayland-vulkan")
    m_dirtyregions.clear();
  bool hasRendered = false;
  const auto renderPreparedPass = [&]()
  {
    if (!hasRendered &&
        (m_renderDepthDeferred ||
         (GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO &&
          CServiceBroker::GetWinSystem()->GetName() == "wayland-vulkan")))
    {
      auto& context = CServiceBroker::GetWinSystem()->GetGfxContext();
      std::unique_lock depthLock(context);
      auto* const window = GetWindow(GetActiveWindow());
      // A fullscreen publication may be admitted after the last traversal's
      // eager depth assignment has already been consumed. Requalify this scope
      // at the actual draw, rather than relying solely on a traversal flag.
      if (m_renderDepthDeferred ||
          (window && window->GetID() == WINDOW_FULLSCREEN_VIDEO &&
           CanDeferRenderDepth(window)))
      {
        context.ResetDepth();
        AssignRenderDepth(window);
      }
    }
    RenderPass();
  };
  // If we visualize the regions we will always render the entire viewport
  // If the buffer age is zero, the current content is undefined and has to be rendered
  if (publicationRequested || visualizeDirtyRegions || bufferAge == 0 ||
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiAlgorithmDirtyRegions ==
          DIRTYREGION_SOLVER_FILL_VIEWPORT_ALWAYS)
  {
    renderPreparedPass();
    hasRendered = true;
  }
  else if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiAlgorithmDirtyRegions == DIRTYREGION_SOLVER_FILL_VIEWPORT_ON_CHANGE)
  {
    if (!dirtyRegions.empty())
    {
      renderPreparedPass();
      hasRendered = true;
    }
  }
  else
  {
    for (const auto& i : dirtyRegions)
    {
      if (i.IsEmpty())
        continue;

      if (!hasRendered)
        CServiceBroker::GetWinSystem()->SetDirtyRegions(dirtyRegions);

      CServiceBroker::GetWinSystem()->GetGfxContext().SetScissors(i);
      renderPreparedPass();
      hasRendered = true;
    }
    CServiceBroker::GetWinSystem()->GetGfxContext().ResetScissors();
  }

  if (visualizeDirtyRegions)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().SetRenderingResolution(CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(), false);
    const CDirtyRegionList &markedRegions  = m_tracker.GetMarkedRegions();
    for (const auto& i : markedRegions)
      CGUITexture::DrawQuad(i, 0x0fff0000);
    for (const auto& i : dirtyRegions)
      CGUITexture::DrawQuad(i, 0x4c00ff00);
  }

  if (videoOsdVisible)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-OSD phase=GUI_FRAME_END osdVisible=true activeWindow={} "
        "rendered={} dirtyRegionCount={} drawItemsSubmitted={} guiElementCountAfter={}",
        GetActiveWindow(), hasRendered, dirtyRegions.size(),
        CRenderSystemBase::m_GUIElementCount - guiElementCountBefore,
        CRenderSystemBase::m_GUIElementCount);
  }

  if (!hasRendered && previouslyUnrendered)
  {
    const bool wasUnrendered = m_unrenderedGuiChanges.exchange(true, std::memory_order_acq_rel);
    if (!wasUnrendered && KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_INVALIDATION_LATCH),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           KODI::UTILS::CurrentFlightApplicationIteration(), 1, 1, 5,
           static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), 0, 0, 0, 0, 0, 0});
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        hasRendered ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_RECONSTRUCTION_DISPOSITION),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), previouslyUnrendered, hasRendered,
         !hasRendered && previouslyUnrendered, static_cast<uint64_t>(bufferAge),
         dirtyRegions.size(), static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())),
         videoOsdVisible, 0, 0});
  renderSpan.SetResult(hasRendered ? 1 : 0);
  renderSpan.SetFact(1, dirtyRegions.size());
  renderSpan.SetFact(2, bufferAge);
  return hasRendered;
}

void CGUIWindowManager::AfterRender()
{
  CServiceBroker::GetWinSystem()->GetGfxContext().ResetDepth();
  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
  {
    pWindow->AfterRender();
    if (m_waitingForWindowClose && !m_pendingWindowTransitions.empty() &&
        m_pendingWindowTransitions.front().closingWindowID == pWindow->GetID() &&
        !pWindow->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
    {
      m_waitingForWindowClose = false;
      // The exact close completion makes the queued continuation actionable.
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    }
  }

  // make copy of vector as we may remove items from it as we go
  auto activeDialogs = m_activeDialogs;
  for (const auto& window : activeDialogs)
  {
    if (window->IsDialogRunning())
    {
      window->AfterRender();
      // Smart redraw can skip processing of a clean underlying window.
      if (pWindow && window->IsControlDirty() &&
          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiSmartRedraw)
      {
        const auto sourceDirtyState = window->GetControlDirtyState();
        static const bool traceDirty = []
        {
          const char* value = std::getenv("KODI_GUI_DIRTY_ORIGINS");
          return value && value[0] == '1' && value[1] == '\0';
        }();
        if (traceDirty && pWindow->GetID() == WINDOW_FULLSCREEN_VIDEO)
          CLog::Log(LOGDEBUG,
                    "GUI-DIRTY-PROPAGATION source=after-render dialog={} target={}",
                    window->GetID(), pWindow->GetID());

        pWindow->MarkDirtyRegion();
        if (KODI::UTILS::FlightRecorderIsEnabled())
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::GUI_APPLICATION,
              KODI::UTILS::FlightEvent::STATE, 1,
              static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                        GUI_DIALOG_AFTER_RENDER_PROPAGATION),
              {KODI::UTILS::NextFlightDiagnosticIdentity(),
               KODI::UTILS::CurrentFlightApplicationIteration(),
               static_cast<uint64_t>(static_cast<int64_t>(window->GetID())),
               static_cast<uint64_t>(static_cast<int64_t>(pWindow->GetID())),
               sourceDirtyState, pWindow->GetControlDirtyState(), 0, 0, 0, 0, 0, 0});
      }
    }
  }
}

void CGUIWindowManager::FrameMove()
{
  ServiceOwnerFrameMove(false);
}

void CGUIWindowManager::ServiceOwnerFrameMove(bool retainedProcessing)
{
  assert(CServiceBroker::GetAppMessenger()->IsProcessThread());
  auto* const winSystem = CServiceBroker::GetWinSystem();
  std::unique_lock lock(winSystem->GetGfxContext());
  KODI::UTILS::FlightDiagnosticSpan frameMoveSpan(
      KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_FRAME_MOVE,
      {static_cast<uint64_t>(GetActiveWindow()), m_activeDialogs.size(), 0, 0, 0, 0, 0, 0, 0});

  // Deferred deletions belong to the outer GUI owner, not to a control traversal.
  // Detach the accepted batch before invoking window code; any later enqueue keeps
  // its own wake and remains pending for another outer pass.
  if (m_iNested == 0 && !m_deleteWindows.empty())
  {
    auto deletions = std::exchange(m_deleteWindows, {});
    for (const auto& window : deletions)
      window->FreeResources(true);
  }

  // Recheck the scope after servicing deletions. A nested caller, transition or
  // unqualified backend must retain the established per-frame window contract.
  const bool deferred = retainedProcessing && winSystem->UsesNativeOwnerMediaExecution() &&
                        m_iNested == 0 && GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO &&
                        !m_waitingForWindowClose && m_pendingWindowTransitions.empty();
  CGUIWindow* const window = GetWindow(GetActiveWindow());
  const bool moveWindow = window && (!deferred || window->NeedsFrameMoveDuringDeferredProcessing());

  frameMoveSpan.SetFact(2, deferred);
  frameMoveSpan.SetFact(3, moveWindow);
  if (moveWindow)
    window->FrameMove();

  // Preserve a lifetime snapshot for callbacks that can close or open dialogs.
  // Do not copy retained no-op dialogs merely to call their empty FrameMove.
  std::vector<std::shared_ptr<CGUIWindow>> dialogs;
  if (deferred && m_iNested == 0 && GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO &&
      !m_waitingForWindowClose && m_pendingWindowTransitions.empty())
  {
    for (const auto& dialog : m_activeDialogs)
    {
      if (dialog->NeedsFrameMoveDuringDeferredProcessing())
        dialogs.emplace_back(dialog);
    }
  }
  else
    dialogs = m_activeDialogs;
  frameMoveSpan.SetFact(4, dialogs.size());
  for (const auto& dialog : dialogs)
    dialog->FrameMove();

  // Close continuation is a separate lifecycle obligation. Retain exact close
  // completion and history validation; never advance it from a nested GUI pass.
  if (m_iNested == 0 && (m_waitingForWindowClose || !m_pendingWindowTransitions.empty()))
    AdvancePendingWindowTransitions();

  if (winSystem->GetName() != "wayland-vulkan")
    CServiceBroker::GetGUI()->GetInfoManager().UpdateAVInfo();
}

CGUIDialog* CGUIWindowManager::GetDialog(int id) const
{
  CGUIWindow *window = GetWindow(id);
  if (window && window->IsDialog())
    return dynamic_cast<CGUIDialog*>(window);
  return nullptr;
}

CGUIWindow* CGUIWindowManager::GetWindow(int id) const
{
  if (id == 0 || id == WINDOW_INVALID)
    return nullptr;

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  auto it = m_mapWindows.find(id);
  if (it != m_mapWindows.end())
    return it->second.get();
  return nullptr;
}

CGUIWindow* CGUIWindowManager::GetWindowForInformationObservation(int contextWindow) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  // Match GUIINFO::GetWindow (the unfiltered GetWindowWithCondition route).
  // An existing explicit context takes precedence over any active dialog.
  if (auto* window = GetWindow(contextWindow))
    return window->GetID() == contextWindow ? window : nullptr;

  // Native CGUIDialog modality is final and changes through its publishing
  // setter. Foreign dialogs can change modality independently of registration.
  // Even a currently modeless foreign dialog could intercept a later query.
  if (std::any_of(m_activeDialogs.begin(), m_activeDialogs.end(), [](const auto& dialog)
                  { return !dynamic_cast<const CGUIDialog*>(dialog.get()); }))
    return nullptr;

  const int modalId = GetTopmostModalDialog();
  if (auto* window = GetWindow(modalId))
    return window->GetID() == modalId ? window : nullptr;

  const int activeId = GetActiveWindow();
  auto* window = GetWindow(activeId);
  return window && window->GetID() == activeId ? window : nullptr;
}

std::shared_ptr<CGUIWindow> CGUIWindowManager::GetWindowShared(int id) const
{
  if (id == 0 || id == WINDOW_INVALID)
    return {};

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const auto it = m_mapWindows.find(id);
  return it != m_mapWindows.end() ? it->second : std::shared_ptr<CGUIWindow>{};
}

bool CGUIWindowManager::IsWindowRegistered(const std::shared_ptr<CGUIWindow>& window) const
{
  if (!window)
    return false;

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const auto it = m_mapWindows.find(window->GetID());
  return it != m_mapWindows.end() && !it->second.owner_before(window) &&
         !window.owner_before(it->second);
}

bool CGUIWindowManager::IsDialogRegistrationCurrent(
    const std::shared_ptr<CGUIWindow>& dialog,
    const std::shared_ptr<const std::uint8_t>& identity) const
{
  if (!dialog || !identity || !IsWindowRegistered(dialog) ||
      dialog->m_dialogRegistrationIdentity != identity)
    return false;

  return std::any_of(m_activeDialogs.begin(), m_activeDialogs.end(),
                     [&dialog](const std::shared_ptr<CGUIWindow>& active)
                     { return active == dialog; });
}

std::weak_ptr<CGUIWindow> CGUIWindowManager::GetWindowIdentity(int id) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const auto it = m_mapWindows.find(id);
  return it != m_mapWindows.end() ? std::weak_ptr<CGUIWindow>{it->second}
                                 : std::weak_ptr<CGUIWindow>{};
}

bool CGUIWindowManager::TryGetRegisteredWindowProperty(
    int id, const std::weak_ptr<CGUIWindow>& identity, const std::string& key, CVariant& value) const
{
  // A caller may own a language lock: neither lock may block. Keep the map
  // owner in place until the copied property is complete, without taking
  // another shared owner that could destroy a GUI window on this thread.
  std::unique_lock registryLock(m_windowRegistryMutex, std::try_to_lock);
  if (!registryLock.owns_lock())
    return false;

  const auto it = m_mapWindows.find(id);
  if (it == m_mapWindows.end() || identity.owner_before(it->second) ||
      it->second.owner_before(identity))
    return false;

  return it->second->TryGetProperty(key, value);
}

template<typename Mutation>
bool CGUIWindowManager::TryMutateRegisteredWindowProperties(
    int id, const std::weak_ptr<CGUIWindow>& identity, Mutation mutation)
{
  bool changed;
  {
    // As with the property read, do not wait for either native lock while
    // retaining the language lock, or acquire another native window owner.
    std::unique_lock registryLock(m_windowRegistryMutex, std::try_to_lock);
    if (!registryLock.owns_lock())
      return false;

    const auto it = m_mapWindows.find(id);
    if (it == m_mapWindows.end() || identity.owner_before(it->second) ||
        it->second.owner_before(identity))
      return false;

    std::unique_lock<CCriticalSection> propertyLock(*it->second, std::try_to_lock);
    if (!propertyLock.owns_lock())
      return false;
    changed = mutation(*it->second);
  }

  // The property is already committed. Publish the same level-change hint
  // as the blocking native path, outside both locks and without dereferencing
  // the window again. Retirement may proceed on its original owner thread.
  if (changed)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  return true;
}

bool CGUIWindowManager::TrySetRegisteredWindowProperty(
    int id, const std::weak_ptr<CGUIWindow>& identity, const std::string& key, const CVariant& value)
{
  return TryMutateRegisteredWindowProperties(id, identity, [&](CGUIWindow& window)
                                            { return window.SetPropertyLocked(key, value); });
}

bool CGUIWindowManager::TryClearRegisteredWindowProperties(
    int id, const std::weak_ptr<CGUIWindow>& identity)
{
  return TryMutateRegisteredWindowProperties(id, identity, [](CGUIWindow& window)
                                            { return window.ClearPropertiesLocked(); });
}

bool CGUIWindowManager::ProcessRenderLoop(bool renderOnly)
{
  bool renderGui = true;

  if (CServiceBroker::GetAppMessenger()->IsProcessThread() && m_pCallback)
  {
    renderGui = m_pCallback->GetRenderGUI();
    m_iNested++;
    const uint64_t pass = m_pCallback->BeginRenderLoopPass();
    if (!renderOnly)
      m_pCallback->Process();
    {
      CSingleExit leaveIt(CServiceBroker::GetWinSystem()->GetGfxContext());
      m_pCallback->FrameMove(!renderOnly);
    }
    m_pCallback->RenderLoopPassRender(pass, !renderOnly);
    m_iNested--;
  }
  if (g_application.m_bStop || !renderGui)
    return false;
  else
    return true;
}

void CGUIWindowManager::SetCallback(IWindowManagerCallback& callback)
{
  m_pCallback = &callback;
}

void CGUIWindowManager::DeInitialize()
{
  RetireAllMsgTargets();
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  // Need a copy because addon-dialogs removes itself on Close()
  // Copy shared_ptrs to keep windows alive during cleanup
  std::vector<std::shared_ptr<CGUIWindow>> windowsCopy;
  windowsCopy.reserve(m_mapWindows.size());
  for (const auto& entry : m_mapWindows)
    windowsCopy.emplace_back(entry.second);

  for (const auto& pWindow : windowsCopy)
  {
    if (IsWindowActive(pWindow->GetID(), false))
    {
      pWindow->DisableAnimations();
      pWindow->Close(true);
    }
    pWindow->ResetControlStates();
    pWindow->FreeResources(true);
  }
  UnloadNotOnDemandWindows();

  // destroy our custom windows...
  for (const auto& pWindow : m_vecCustomWindows)
  {
    RemoveFromWindowHistory(pWindow->GetID());
    Remove(pWindow->GetID());
  }

  // clear our vectors of windows
  m_vecCustomWindows.clear();
  if (!m_activeDialogs.empty())
  {
    for (const auto& dialog : m_activeDialogs)
      dialog->m_dialogRegistrationIdentity.reset();
    m_activeDialogs.clear();
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
  }

  // FrameMove is the only other drain and stops running at shutdown
  for (const auto& window : m_deleteWindows)
    window->FreeResources(true);
  m_deleteWindows.clear();

  m_pendingWindowTransitions.clear();
  m_waitingForWindowClose = false;
  m_dispatchingWindowTransition = false;
  m_renderDepthDeferred = false;

  m_initialized = false;
}

/// \brief Unroute window
/// \param id ID of the window routed
void CGUIWindowManager::RemoveDialog(int id)
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (const auto& dialog : m_activeDialogs)
  {
    if (dialog->GetID() == id)
      dialog->m_dialogRegistrationIdentity.reset();
  }
  const auto removed =
      std::remove_if(m_activeDialogs.begin(), m_activeDialogs.end(),
                     [id](const std::shared_ptr<CGUIWindow>& dialog)
                     { return dialog->GetID() == id; });
  if (removed == m_activeDialogs.end())
    return;
  m_activeDialogs.erase(removed, m_activeDialogs.end());
  PublishWindowConditionState();
  NotifyWindowInformationChanged();
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_WINDOW_LIFECYCLE),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         static_cast<uint64_t>(static_cast<int64_t>(id)),
         static_cast<uint64_t>(static_cast<int64_t>(GetActiveWindow())), m_activeDialogs.size(),
         0, KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0, 0, 0, 0});

  // A removed dialog no longer takes part in Process, so nothing else invalidates the area it
  // last drew. Invalidate here, on every close path (the ActivateWindow modal path also does this
  // after Open returns).
  MarkDirty();
}

void CGUIWindowManager::PublishWindowConditionState()
{
  auto state = std::make_shared<WindowConditionState>();
  state->activeWindow = GetActiveWindow();
  state->visibleDialogs.reserve(m_activeDialogs.size());
  bool unknownModal = false;
  bool activeModal = false;
  for (const auto& window : m_activeDialogs)
  {
    state->visibleDialogs.push_back(window->GetID() & WINDOW_ID_MASK);
    // Native dialogs use the close/animation/modality producers. Other
    // implementations may have independent modal semantics: do not certify
    // absence of an active modal when such an implementation is registered.
    if (!dynamic_cast<const CGUIDialog*>(window.get()))
      unknownModal = true;
    else if (window->IsDialog() && window->IsModalDialog() &&
             !window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
      activeModal = true;
  }
  state->activeModal = activeModal ? std::optional<bool>{true}
                                 : unknownModal ? std::nullopt : std::optional<bool>{false};
  m_windowConditionState.store(std::move(state), std::memory_order_release);
}

bool CGUIWindowManager::ObserveWindowVisible(int id) const
{
  const auto state = m_windowConditionState.load(std::memory_order_acquire);
  id &= WINDOW_ID_MASK;
  return (state->activeWindow & WINDOW_ID_MASK) == id ||
         std::ranges::find(state->visibleDialogs, id) != state->visibleDialogs.end();
}

std::optional<bool> CGUIWindowManager::ObserveActiveModalDialog() const
{
  return m_windowConditionState.load(std::memory_order_acquire)->activeModal;
}

bool CGUIWindowManager::HasModalDialog(bool ignoreClosing) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (const auto& window : m_activeDialogs)
  {
    if (window->IsDialog() &&
        window->IsModalDialog() &&
        (!ignoreClosing || !window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE)))
    {
      return true;
    }
  }
  return false;
}

bool CGUIWindowManager::HasVisibleModalDialog() const
{
  return HasModalDialog(false);
}

int CGUIWindowManager::GetTopmostDialog(bool modal, bool ignoreClosing) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (auto it = m_activeDialogs.rbegin(); it != m_activeDialogs.rend(); ++it)
  {
    if ((!modal || (*it)->IsModalDialog()) &&
        (!ignoreClosing || !(*it)->IsAnimating(ANIM_TYPE_WINDOW_CLOSE)))
      return (*it)->GetID();
  }
  return WINDOW_INVALID;
}

int CGUIWindowManager::GetTopmostDialog(bool ignoreClosing /*= false*/) const
{
  return GetTopmostDialog(false, ignoreClosing);
}

int CGUIWindowManager::GetTopmostModalDialog(bool ignoreClosing /*= false*/) const
{
  return GetTopmostDialog(true, ignoreClosing);
}

void CGUIWindowManager::SendThreadMessage(const CGUIMessage& message, int window /*= 0*/)
{
  std::unique_lock lock(m_critSection);

  auto msg = std::make_unique<CGUIMessage>(message);
  m_vecThreadMessages.emplace_back(msg.get(), window);
  msg.release();
  lock.unlock();
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::MESSAGE);
}

void CGUIWindowManager::DispatchThreadMessages()
{
  // This method only be called in the xbmc main thread.

  // XXX: for more info of this method
  //      check the pr here: https://github.com/xbmc/xbmc/pull/2253

  // As a thread message queue service, it should follow these rules:
  // 1. [Must] Thread safe, message can be pushed into queue in arbitrary thread context.
  // 2. Messages [must] be processed in dispatch message thread context with the same
  //    order as they be pushed into the queue.
  // 3. Dispatch function [must] support call itself during message process procedure,
  //    and do not break other rules listed here. to make it clear: in the
  //    SendMessage(), it could start another xbmc main thread loop, calling
  //    DispatchThreadMessages() in it's internal loop, this must be supported.
  // 4. During DispatchThreadMessages() processing, any new pushed message [should] not
  //    be processed by the current loop in DispatchThreadMessages(), prevent dead loop.
  // 5. If possible, queued messages can be removed by certain filter condition
  //    and not break above.

  std::unique_lock lock(m_critSection);

  while (!m_vecThreadMessages.empty())
  {
    // pop up one message per time to make messages be processed by order.
    // this will ensure rule No.2 & No.3
    std::unique_ptr<CGUIMessage> pMsg(m_vecThreadMessages.front().first);
    int window = m_vecThreadMessages.front().second;
    m_vecThreadMessages.pop_front();

    lock.unlock();

    // XXX: during SendMessage(), there could be a deeper 'xbmc main loop' inited by e.g. doModal
    //      which may loop there and callback to DispatchThreadMessages() multiple times.
    if (window)
      SendMessage( *pMsg, window );
    else
      SendMessage( *pMsg );
    pMsg.reset();

    lock.lock();
  }
}

int CGUIWindowManager::RemoveThreadMessageByMessageIds(const int* pMessageIDList)
{
  std::unique_lock lock(m_critSection);
  int removedMsgCount = 0;
  for (std::list < std::pair<CGUIMessage*,int> >::iterator it = m_vecThreadMessages.begin();
       it != m_vecThreadMessages.end();)
  {
    CGUIMessage *pMsg = it->first;
    const int* pMsgID;
    for(pMsgID = pMessageIDList; *pMsgID != 0; ++pMsgID)
      if (pMsg->GetMessage() == *pMsgID)
        break;
    if (*pMsgID)
    {
      it = m_vecThreadMessages.erase(it);
      delete pMsg;
      ++removedMsgCount;
    }
    else
    {
      ++it;
    }
  }
  return removedMsgCount;
}

void CGUIWindowManager::AddMsgTarget(IMsgTargetCallback* pMsgTarget)
{
  if (!pMsgTarget)
    return;
  auto registration = std::make_shared<MsgTargetRegistration>(pMsgTarget);
  std::lock_guard lock(m_msgTargetMutex);
  m_vecMsgTargets.emplace_back(std::move(registration));
}

void CGUIWindowManager::RemoveMsgTarget(IMsgTargetCallback* pMsgTarget)
{
  std::vector<std::shared_ptr<MsgTargetRegistration>> retired;
  {
    std::lock_guard lock(m_msgTargetMutex);
    auto it = std::remove_if(m_vecMsgTargets.begin(), m_vecMsgTargets.end(),
                             [pMsgTarget, &retired](const auto& registration)
                             {
                               if (registration->target != pMsgTarget)
                                 return false;
                               registration->Revoke();
                               retired.emplace_back(registration);
                               return true;
                             });
    m_vecMsgTargets.erase(it, m_vecMsgTargets.end());
  }
  for (const auto& registration : retired)
    registration->RetireAndWait();
}

void CGUIWindowManager::RetireAllMsgTargets()
{
  std::vector<std::shared_ptr<MsgTargetRegistration>> retired;
  {
    std::lock_guard lock(m_msgTargetMutex);
    retired.swap(m_vecMsgTargets);
    for (const auto& registration : retired)
      registration->Revoke();
  }
  for (const auto& registration : retired)
    registration->WaitForQuiescence();
}

int CGUIWindowManager::GetActiveWindow() const
{
  if (!m_windowHistory.empty())
    return m_windowHistory.back();
  return WINDOW_INVALID;
}

int CGUIWindowManager::GetActiveWindowOrDialog() const
{
  // if there is a dialog active get the dialog id instead
  int iWin = GetTopmostModalDialog() & WINDOW_ID_MASK;
  if (iWin != WINDOW_INVALID)
    return iWin;

  // get the currently active window
  return GetActiveWindow() & WINDOW_ID_MASK;
}

bool CGUIWindowManager::IsWindowActive(int id, bool ignoreClosing /* = true */,
                                       bool* notificationQualified) const
{
  // Numeric activity of an absent dialog or the active history entry is
  // covered by registration/history notifications. Visibility (ignoreClosing
  // false) also depends only on membership. Exact built-in dialog types use
  // CGUIWindow's published close state; unknown implementations remain opaque.
  id &= WINDOW_ID_MASK;
  if (!notificationQualified && (GetActiveWindow() & WINDOW_ID_MASK) == id)
    return true;
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  if (notificationQualified)
    *notificationQualified = true;
  if ((GetActiveWindow() & WINDOW_ID_MASK) == id)
    return true;
  // run through the dialogs
  for (const auto& window : m_activeDialogs)
  {
    if ((window->GetID() & WINDOW_ID_MASK) != id)
      continue;
    if (notificationQualified && ignoreClosing &&
        typeid(*window) != typeid(CGUIDialog) &&
        typeid(*window) != typeid(CGUIDialogPlayerProcessInfo) &&
        typeid(*window) != typeid(CGUIDialogSeekBar))
      *notificationQualified = false;
    if (!ignoreClosing || !window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
      return true;
  }
  return false; // window isn't active
}

bool CGUIWindowManager::IsWindowActive(const std::string &xmlFile,
                                       bool ignoreClosing /* = true */,
                                       bool* notificationQualified) const
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  // Window history, dialog membership and xmlfile property changes already
  // publish GUI work. Closing animation authority must also be established
  // for a matching dialog, just as for numeric activity queries.
  if (notificationQualified)
    *notificationQualified = true;
  CGUIWindow *window = GetWindow(GetActiveWindow());
  if (window && StringUtils::EqualsNoCase(URIUtils::GetFileName(window->GetProperty("xmlfile").asString()), xmlFile))
    return true;
  // run through the dialogs
  for (const auto& window : m_activeDialogs)
  {
    if (!StringUtils::EqualsNoCase(
            URIUtils::GetFileName(window->GetProperty("xmlfile").asString()), xmlFile))
      continue;
    if (notificationQualified && ignoreClosing &&
        typeid(*window) != typeid(CGUIDialog) &&
        typeid(*window) != typeid(CGUIDialogPlayerProcessInfo) &&
        typeid(*window) != typeid(CGUIDialogSeekBar))
      *notificationQualified = false;
    if (!ignoreClosing || !window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE))
      return true;
  }
  return false; // window isn't active
}

bool CGUIWindowManager::IsWindowVisible(int id) const
{
  return IsWindowActive(id, false);
}

bool CGUIWindowManager::IsWindowVisible(const std::string &xmlFile) const
{
  return IsWindowActive(xmlFile, false);
}

void CGUIWindowManager::LoadNotOnDemandWindows()
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (const auto& entry : m_mapWindows)
  {
    const auto& pWindow = entry.second;
    if (pWindow->GetLoadType() == CGUIWindow::LOAD_ON_GUI_INIT)
    {
      pWindow->FreeResources(true);
      pWindow->Initialize();
    }
  }
}

void CGUIWindowManager::UnloadNotOnDemandWindows()
{
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (const auto& entry : m_mapWindows)
  {
    const auto& pWindow = entry.second;
    if (pWindow->GetLoadType() == CGUIWindow::LOAD_ON_GUI_INIT ||
        pWindow->GetLoadType() == CGUIWindow::KEEP_IN_MEMORY)
    {
      pWindow->FreeResources(true);
    }
  }
}

void CGUIWindowManager::AddToWindowHistory(int newWindowID)
{
  const int previous = GetActiveWindow();
  // Check the window stack to see if this window is in our history,
  // and if so, pop all the other windows off the stack so that we
  // always have a predictable "Back" behaviour for each window
  std::deque<int> history = m_windowHistory;
  while (!history.empty())
  {
    if (history.back() == newWindowID)
      break;
    history.pop_back();
  }
  if (!history.empty())
  { // found window in history
    m_windowHistory.swap(history);
  }
  else
  {
    // didn't find window in history - add it to the stack
    m_windowHistory.emplace_back(newWindowID);
  }
  if (previous != GetActiveWindow())
  {
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
  }
}

void CGUIWindowManager::RemoveFromWindowHistory(int windowID)
{
  std::deque<int> history = m_windowHistory;

  // pop windows from stack until we found the window
  while (!history.empty())
  {
    if (history.back() == windowID)
      break;
    history.pop_back();
  }

  // found window in history
  if (!history.empty())
  {
    history.pop_back(); // remove window from stack
    m_windowHistory.swap(history);
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
  }
}

bool CGUIWindowManager::IsModalDialogTopmost(int id) const
{
  return IsDialogTopmost(id, true);
}

bool CGUIWindowManager::IsModalDialogTopmost(const std::string &xmlFile) const
{
  return IsDialogTopmost(xmlFile, true);
}

bool CGUIWindowManager::IsDialogTopmost(int id, bool modal /* = false */) const
{
  CGUIWindow *topmost = GetWindow(GetTopmostDialog(modal, false));
  if (topmost && (topmost->GetID() & WINDOW_ID_MASK) == id)
    return true;
  return false;
}

bool CGUIWindowManager::IsDialogTopmost(const std::string &xmlFile, bool modal /* = false */) const
{
  CGUIWindow *topmost = GetWindow(GetTopmostDialog(modal, false));
  if (topmost && StringUtils::EqualsNoCase(URIUtils::GetFileName(topmost->GetProperty("xmlfile").asString()), xmlFile))
    return true;
  return false;
}

bool CGUIWindowManager::HasVisibleControls()
{
  CSingleExit lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  if (m_activeDialogs.empty())
  {
    CGUIWindow *window(GetWindow(GetActiveWindow()));
    return !window || window->HasVisibleControls();
  }
  else
    return true;
}

void CGUIWindowManager::ClearWindowHistory()
{
  if (!m_windowHistory.empty())
  {
    m_windowHistory.clear();
    PublishWindowConditionState();
    NotifyWindowInformationChanged();
  }
}

bool CGUIWindowManager::BeginWindowClose(CGUIWindow* window, int nextWindowID)
{
  if (!window)
    return true;

  CGUIWindow::ScopedDispatch dispatch(*window);

  // Abort touch action if active
  if (m_touchGestureActive && !m_inhibitTouchGestureEvents)
  {
    CLog::Log(LOGDEBUG, "Closing window {} with active touch gesture, sending gesture abort event",
              window->GetID());
    window->OnAction({ACTION_GESTURE_ABORT});
    // Don't send any mid-gesture events to next window until new touch starts
    m_inhibitTouchGestureEvents = true;
  }

  window->Close(false, nextWindowID);
  return !window->IsAnimating(ANIM_TYPE_WINDOW_CLOSE);
}

void CGUIWindowManager::DeferActivation(int windowID,
                                       const std::vector<std::string>& params,
                                       bool swappingWindows,
                                       bool force,
                                       int closingWindowID,
                                       const std::shared_ptr<CGUIWindow>& destination)
{
  PendingWindowTransition transition;
  transition.kind = PendingWindowTransition::Kind::ACTIVATE;
  transition.windowID = windowID;
  transition.params = params;
  transition.swappingWindows = swappingWindows;
  transition.force = force;
  transition.closingWindowID = closingWindowID;
  transition.destinationIdentity = destination;
  m_pendingWindowTransitions.emplace_front(std::move(transition));
  m_waitingForWindowClose = true;
}

void CGUIWindowManager::DeferPreviousWindow(
    int closingWindowID, int expectedHistoryWindowID,
    const std::shared_ptr<CGUIWindow>& destination)
{
  PendingWindowTransition transition;
  transition.kind = PendingWindowTransition::Kind::PREVIOUS;
  transition.closingWindowID = closingWindowID;
  transition.expectedHistoryWindowID = expectedHistoryWindowID;
  transition.windowID = destination ? destination->GetID() : WINDOW_INVALID;
  transition.destinationIdentity = destination;
  m_pendingWindowTransitions.emplace_front(std::move(transition));
  m_waitingForWindowClose = true;
}

void CGUIWindowManager::AdvancePendingWindowTransitions()
{
  if (m_waitingForWindowClose)
  {
    if (m_pendingWindowTransitions.empty() ||
        GetActiveWindow() != m_pendingWindowTransitions.front().closingWindowID ||
        !GetWindow(m_pendingWindowTransitions.front().closingWindowID))
    {
      // The exact window whose close animation authorized the deferred transition disappeared
      // or was superseded. Drop that continuation rather than applying it to another window.
      m_waitingForWindowClose = false;
      if (!m_pendingWindowTransitions.empty())
        m_pendingWindowTransitions.pop_front();
      CServiceBroker::GetGUI()
          ->GetInfoManager()
          .GetInfoProviders()
          .GetGUIControlsInfoProvider()
          .SetNextWindow(WINDOW_INVALID);
    }
    else
      return;
  }
  if (m_pendingWindowTransitions.empty())
    return;

  PendingWindowTransition transition = std::move(m_pendingWindowTransitions.front());
  m_pendingWindowTransitions.pop_front();
  if (transition.closingWindowID != WINDOW_INVALID &&
      GetActiveWindow() != transition.closingWindowID)
  {
    // The close completion no longer belongs to the current window-history head. Reject this
    // obsolete continuation rather than applying its target to a different active window.
    if (m_pendingWindowTransitions.empty())
      CServiceBroker::GetGUI()
          ->GetInfoManager()
          .GetInfoProviders()
          .GetGUIControlsInfoProvider()
          .SetNextWindow(WINDOW_INVALID);
    return;
  }

  m_dispatchingWindowTransition = true;
  if (transition.kind == PendingWindowTransition::Kind::ACTIVATE)
  {
    const auto destination = transition.destinationIdentity.lock();
    if (destination && IsWindowRegistered(destination))
      ActivateWindow_Internal(transition.windowID, transition.params,
                              transition.swappingWindows, transition.force);
    else
      CServiceBroker::GetGUI()
          ->GetInfoManager()
          .GetInfoProviders()
          .GetGUIControlsInfoProvider()
          .SetNextWindow(WINDOW_INVALID);
  }
  else
  {
    const int currentHistoryWindowID =
        m_windowHistory.size() >= 2 ? m_windowHistory[m_windowHistory.size() - 2] : WINDOW_INVALID;
    const auto destination = transition.destinationIdentity.lock();
    if (currentHistoryWindowID == transition.expectedHistoryWindowID && destination &&
        destination->GetID() == transition.windowID && IsWindowRegistered(destination))
      PreviousWindow_Internal();
    else
      CServiceBroker::GetGUI()
          ->GetInfoManager()
          .GetInfoProviders()
          .GetGUIControlsInfoProvider()
          .SetNextWindow(WINDOW_INVALID);
  }
  m_dispatchingWindowTransition = false;
}

#ifdef _DEBUG
void CGUIWindowManager::DumpTextureUse()
{
  CGUIWindow* pWindow = GetWindow(GetActiveWindow());
  if (pWindow)
    pWindow->DumpTextureUse();

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());
  for (const auto& window : m_activeDialogs)
  {
    if (window->IsDialogRunning())
      window->DumpTextureUse();
  }
}
#endif

/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/ApplicationComponents.h"
#include "application/ApplicationEnums.h"
#include "application/ApplicationPlayerCallback.h"
#include "application/ApplicationSettingsHandling.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/IMsgTargetCallback.h"
#include "guilib/IWindowManagerCallback.h"
#include "messaging/IMessageTarget.h"
#include "playlists/PlayListTypes.h"
#include "threads/SystemClock.h"
#include "utils/GlobalsHandling.h"
#include "utils/Stopwatch.h"
#include "windowing/Resolution.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CAction;
class CApplicationMessageHandling;
class CApplicationPlayer;
class CBookmark;
class CFileItem;
class CFileItemList;
class CGUIComponent;
class CInertialScrollingHandler;
class CKey;
class CSeekHandler;
class CServiceManager;
class CSettingsComponent;
class CSplash;
class CWinSystemBase;
namespace KODI::UTILS
{
class CRefreshPassBudgetSamples;
}
namespace KODI::VIDEO
{
class SystemNeutralOutputCompletionLedger;
}

namespace ADDON
{
class CSkinInfo;
class IAddon;
typedef std::shared_ptr<IAddon> AddonPtr;
class CAddonInfo;
} // namespace ADDON

namespace ANNOUNCEMENT
{
class CAnnouncementManager;
}

namespace MEDIA_DETECT
{
class CAutorun;
}

namespace KODI::PLAYLIST
{
class CPlayList;
}

namespace ActiveAE
{
class CActiveAE;
}

namespace KODI::VIDEO
{
class CVideoInfoScanner;
}

namespace KODI::RENDERING
{
class CGraphicsSessionAuthority;
}

namespace MUSIC_INFO
{
class CMusicInfoScanner;
}

class CApplication : public IWindowManagerCallback,
                     public IMsgTargetCallback,
                     public KODI::MESSAGING::IMessageTarget,
                     public CApplicationComponents,
                     public CApplicationPlayerCallback,
                     public CApplicationSettingsHandling
{
  friend class CApplicationMessageHandling;

public:
  // If playback time of current item is greater than this value, ACTION_PREV_ITEM will seek to start
  // of currently playing item, otherwise it will seek to start of the previous item in playlist
  static const unsigned int ACTION_PREV_ITEM_THRESHOLD = 3; // seconds;

  CApplication(void);
  ~CApplication(void) override;

  bool Create();
  bool Initialize();
  int Run();
  bool Cleanup();

  void FrameMove(bool processEvents, bool processGUI = true) override;
  void Render() override;
  uint64_t BeginRenderLoopPass() override;
  void RenderLoopPassRender(uint64_t pass) override;

  bool IsInitialized() const { return !m_bInitializing; }
  void DoneInitializing() { m_bInitializing = false; }
  bool IsStopping() const { return m_bStop; }

  bool CreateGUI();
  bool InitWindow(RESOLUTION res = RES_INVALID, bool rendererCandidate = false);

  bool Stop(int exitCode);
  const std::string& CurrentFile();
  CFileItem& CurrentFileItem();
  std::shared_ptr<CFileItem> CurrentFileItemPtr();
  const CFileItem& CurrentUnstackedItem();
  bool OnMessage(CGUIMessage& message) override;
  std::string GetCurrentPlayer();

  int GetMessageMask() override;
  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg) override;

  bool PlayMedia(CFileItem& item, const std::string& player, KODI::PLAYLIST::Id playlistId);
  bool ProcessAndStartPlaylist(const std::string& strPlayList,
                               KODI::PLAYLIST::CPlayList& playlist,
                               KODI::PLAYLIST::Id playlistId,
                               int track = 0);
  bool PlayFile(CFileItem item, const std::string& player, bool bRestart = false);
  void StopPlaying();
  void Restart(bool bSamePosition = true);
  void DelayedPlayerRestart();
  void CheckDelayedPlayerRestart();
  bool IsPlayingFullScreenVideo() const;
  bool IsFullScreen();
  bool OnAction(const CAction& action);
  void CloseNetworkShares();

  void ConfigureAndEnableAddons();
  void ShowAppMigrationMessage();
  void Process() override;
  void ProcessSlow();
  /*!
   \brief Returns the total time in fractional seconds of the currently playing media

   Beware that this method returns fractional seconds whereas IPlayer::GetTotalTime() returns milliseconds.
   */
  double GetTotalTime() const;
  /*!
   \brief Returns the current time in fractional seconds of the currently playing media

   Beware that this method returns fractional seconds whereas IPlayer::GetTime() returns milliseconds.
   */
  double GetTime() const;
  float GetPercentage() const;

  // Get the percentage of data currently cached/buffered (aq/vq + FileCache) from the input stream if applicable.
  float GetCachePercentage() const;

  void SeekPercentage(float percent);
  void SeekTime(double dTime = 0.0);

  void UpdateLibraries();

  void UpdateCurrentPlayArt();

  bool ExecuteXBMCAction(std::string action, const std::shared_ptr<CGUIListItem>& item = NULL);

  bool WasPlaybackCancelled() const { return m_cancelPlayback; }

#ifdef HAS_OPTICAL_DRIVE
  std::unique_ptr<MEDIA_DETECT::CAutorun> m_Autorun;
#endif

  std::string m_strPlayListFile;

  bool IsAppFocused() const { return m_AppFocused; }

  bool GetRenderGUI() const override;

  bool SetLanguage(const std::string& strLanguage);
  bool LoadLanguage(bool reload);

  void SetLoggingIn(bool switchingProfiles);

  std::unique_ptr<CServiceManager> m_ServiceManager;

  /*!
  \brief Locks calls from outside kodi (e.g. python) until framemove is processed.
  */
  void LockFrameMoveGuard();

  /*!
  \brief Unlocks calls from outside kodi (e.g. python).
  */
  void UnlockFrameMoveGuard();

protected:
  bool OnSettingsSaving() const override;
  void PlaybackCleanup();

  void SetCurrentFileItem(std::shared_ptr<CFileItem> item) { m_itemCurrentFile = std::move(item); }

  void ResetPlayerEvent() { m_playerEvent.Reset(); }

  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_pAnnouncementManager;
  std::unique_ptr<CGUIComponent> m_pGUI;
  std::unique_ptr<CWinSystemBase> m_pWinSystem;
  std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger>
      m_systemNeutralOutputCompletionLedger;
  std::shared_ptr<KODI::RENDERING::CGraphicsSessionAuthority> m_graphicsSessionAuthority;
  std::unique_ptr<ActiveAE::CActiveAE> m_pActiveAE;
  std::shared_ptr<CApplicationMessageHandling> m_pMsgHandling;

  // timer information
  CStopWatch m_restartPlayerTimer;
  CStopWatch m_frameTime;
  CStopWatch m_slowTimer;
  XbmcThreads::EndTime<> m_guiRefreshTimer;

  std::string m_prevMedia;
  bool m_bInitializing = true;

  int m_nextPlaylistItem = -1;
  bool m_cancelPlayback{false};

  std::chrono::time_point<std::chrono::steady_clock> m_lastRenderTime;
  //! When a render pass last drew GUI content. While the GUI keeps changing, the owner loop must
  //! keep running passes during a presentation-feedback wait: they produce its next frame.
  std::chrono::time_point<std::chrono::steady_clock> m_lastGuiRenderExecutionTime;
  //! The active window when the window manager last processed the GUI; see RenderFrame().
  int m_lastProcessedActiveWindow{-1};
  std::optional<KODI::GUILIB::GUIProcessingObservation> m_guiProcessingObservation;
  // A previous complete traversal may bound maintenance, but is never reused
  // as the current pass's GUI processing observation.
  std::optional<std::chrono::steady_clock::time_point> m_fullscreenGuiProcessDeadline;
  uint64_t m_fullscreenGuiWorkGeneration{0};
  uint64_t m_guiWorkAtPassStart{0};
  //! GUI frame time of the last executed GUI render; see the same-frame-time skip in FrameMove.
  std::optional<unsigned int> m_lastGuiRenderedFrameTime;
  bool m_skipGuiRender = false;
  bool m_lastGuiRenderHadVideoGuiWork{true};

  std::unique_ptr<MUSIC_INFO::CMusicInfoScanner> m_musicInfoScanner;

  std::unique_ptr<CInertialScrollingHandler> m_pInertialScrollingHandler;

  std::vector<std::shared_ptr<ADDON::CAddonInfo>>
      m_incompatibleAddons; /*!< Result of addon migration (incompatible addon infos) */

public:
  bool m_bStop{false};
  bool m_AppFocused{true};

private:
  void StartDeferredStartupVideoPlaybackIfReady();

  enum class RenderIterationResult
  {
    FRAME_CALLBACK_PENDING,
    PROGRESSED,
    //! The render path ran but the backend submitted nothing and had no
    //! presentation state to advance. The owner may wait for application work
    //! instead of immediately running the path again. The two results differ
    //! in what ends the wait: see IdlePresentWait.
    AWAITING_OUTPUT,
    AWAITING_PRESENTATION_FEEDBACK,
    //! Same feedback wait, with a clean native GUI publication qualified in this pass.
    AWAITING_PRESENTATION_FEEDBACK_RETAINED_GUI,
    //! An output is held until a known time; see IdlePresentWait::PRESENTATION_RELEASE.
    AWAITING_PRESENTATION_RELEASE,
    //! The backend refused to begin a frame while in steady state, so nothing was rendered or
    //! presented. What it waits for is owner-progressed backend state (GPU completion,
    //! retirement), not the next frame, so the wait is a short GPU-progress wait.
    AWAITING_RENDER_ADMISSION,
    AWAITING_VIDEO_ADMISSION,
    AWAITING_SETTLED_GUI,
    AWAITING_VIDEO_SELECTION,
    //! Exact selection deadline and a clean native GUI publication from this pass.
    AWAITING_VIDEO_SELECTION_RETAINED_GUI,
    //! A successful native present already established the next callback gate.
    AWAITING_POST_PRESENTATION_CALLBACK,
  };

  [[nodiscard]] RenderIterationResult RenderFrame();

  //! What a render pass left for its owner to wait for.
  struct RenderPassOpportunity
  {
    bool frameCallbackPending{false};
    bool idlePresentPass{false};
    bool idleAwaitingOutput{false};
    bool idleAwaitingAdmission{false};
    bool idleAwaitingRelease{false};
    uint64_t pendingFrameCallbackIdentity{0};
    bool idleAwaitingVideoAdmission{false};
    bool retainedGuiWait{false};
    bool settledGui{false};
    bool idleAwaitingVideoSelection{false};
    bool postPresentationCallback{false};
  };
  //! Idle-wait counters reported by the owner loop's periodic summary.
  struct RenderPassIdleCounters
  {
    uint64_t idleOutputWaits{0};
    uint64_t idleOutputWaitsProgressed{0};
    uint64_t idleOutputPollFallbacks{0};
    uint64_t idleFeedbackWaits{0};
    uint64_t idleFeedbackWaitsNotified{0};
    uint64_t idleFeedbackWaitsGuiIdle{0};
    uint64_t idleReleaseWaits{0};
    uint64_t idleOutputWaitsToSelectionStep{0};
    uint64_t idleAdmissionWaits{0};
    uint64_t idleVideoAdmissionWaits{0};
    uint64_t idleVideoAdmissionWaitsNotified{0};
    uint64_t idleVideoSelectionWaits{0};
    uint64_t idleVideoSelectionWaitsNotified{0};
  };
  [[nodiscard]] static RenderPassOpportunity ClassifyRenderPass(RenderIterationResult result);
  //! The single owner of the wait after a render pass: GPU progress for a held output, then the
  //! application work signal (input, messages, frame callback, presentation feedback). Used by
  //! Run() and by every ProcessRenderLoop() pass, so a pass that presented nothing never re-runs
  //! the render path before the event it is waiting for.
  void WaitForRenderOpportunity(const RenderPassOpportunity& pass,
                                uint64_t appIteration,
                                uint64_t wakeGeneration,
                                RenderPassIdleCounters* counters,
                                KODI::UTILS::CRefreshPassBudgetSamples* outputWaitNs,
                                const std::optional<KODI::GUILIB::GUIProcessingObservation>&
                                    ownerObservation = std::nullopt,
                                std::optional<std::chrono::steady_clock::time_point>
                                    ownerMaintenanceDeadline = std::nullopt);
  bool CanMaintainFullscreenGuiProcessing(CApplicationPlayer& appPlayer,
                                         bool requireProcessInfo = false);
  void RetireGraphicsSessionAuthority();
  void PrintStartupLog();
  void ResetCurrentItem();

  mutable CCriticalSection
      m_critSection; /*!< critical section for all changes to this class, except for changes to triggers */

  CCriticalSection
      m_frameMoveGuard; /*!< critical section for synchronizing GUI actions from inside and outside (python) */
  std::atomic_uint
      m_WaitingExternalCalls; /*!< counts threads which are waiting to be processed in FrameMove */
  unsigned int m_ProcessedExternalCalls =
      0; /*!< counts calls which are processed during one "door open" cycle in FrameMove */
  unsigned int m_ProcessedExternalDecay =
      0; /*!< counts to close door after a few frames of no python activity */
  int m_ExitCode{EXITCODE_QUIT};
  std::shared_ptr<CFileItem> m_itemCurrentFile; //!< Currently playing file
  CEvent m_playerEvent;
  bool m_deferredStartupVideoPlayback{};
};

XBMC_GLOBAL_REF(CApplication, g_application);
#define g_application XBMC_GLOBAL_USE(CApplication)

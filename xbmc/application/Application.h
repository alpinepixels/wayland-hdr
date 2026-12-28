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
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <tuple>
#include <vector>

class CAction;
class CApplicationMessageHandling;
class CApplicationPlayer;
struct CPlaybackMimePreparation;
class CPlaybackMimePreparationAuthority;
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
struct OwnerPresentationDeadlines;
namespace KODI::APPLICATION
{
struct OwnerRenderPassOpportunity;
struct GlRetainedCompositionWitness;
enum class OwnerNativeWork;

// Acknowledgement of one external guard acquisition (or withdrawal), not a
// grant to access graphics. The existing frame-move guard still owns that grant.
class ExternalFrameMoveAdmission
{
public:
  // Only a positively qualified read may omit the admission wake, and only
  // when the existing guard has actually granted access. Mutating/unknown
  // callers retain their wake even if the lock would have been available.
  template<typename Guard, typename Notify>
  static void AcquireGuard(Guard& guard, bool readOnly, Notify&& notify)
  {
    if (readOnly && guard.try_lock())
      return;
    notify();
    guard.lock();
  }

  void Register()
  {
    std::lock_guard lock(m_mutex);
    ++m_pending;
  }

  void Settle()
  {
    {
      std::lock_guard lock(m_mutex);
      --m_pending;
      ++m_generation;
    }
    m_changed.notify_all();
  }

  [[nodiscard]] std::optional<std::uint64_t> ObservePending()
  {
    std::lock_guard lock(m_mutex);
    if (m_pending == 0)
      return std::nullopt;
    return m_generation;
  }

  void WaitForAdmission(std::uint64_t observed)
  {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [&] { return m_generation != observed; });
  }

private:
  std::mutex m_mutex;
  std::condition_variable m_changed;
  unsigned int m_pending{0};
  std::uint64_t m_generation{0};
};
}
namespace KODI::UTILS
{
class CRefreshPassBudgetSamples;
class FlightDiagnosticSpan;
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
  void RenderLoopPassRender(uint64_t pass, bool processed) override;

  bool IsInitialized() const { return !m_bInitializing; }
  void DoneInitializing() { m_bInitializing = false; }
  bool IsStopping() const { return m_bStop; }
  [[nodiscard]] bool IsPlaybackAdmissionOpen() const;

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
  void PlayPostedFile(const CFileItem& item, bool windowed);
  void CompletePlaybackMimePreparation(const std::shared_ptr<CPlaybackMimePreparation>& request);
  void CancelPendingPlaybackMimePreparation();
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
  double GetTotalTime(bool* notificationQualified = nullptr) const;
  /*!
   \brief Returns the current time in fractional seconds of the currently playing media

   Beware that this method returns fractional seconds whereas IPlayer::GetTime() returns milliseconds.
   */
  double GetTime(bool* notificationQualified = nullptr) const;
  float GetPercentage(bool* notificationQualified = nullptr) const;

  // Get the percentage of data currently cached/buffered (aq/vq + FileCache) from the input stream if applicable.
  float GetCachePercentage(bool* notificationQualified = nullptr) const;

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
  void LockFrameMoveGuard(bool readOnly = false,
                          std::source_location publisher = std::source_location::current());

  /*!
  \brief Unlocks calls from outside kodi (e.g. python).
  */
  void UnlockFrameMoveGuard();

  // Immediate read admission only. On success pair with UnlockFrameMoveGuard().
  [[nodiscard]] bool TryLockFrameMoveGuardForRead();

  // Event-only owner handoff. Do not access GUI/application state until it returns.
  bool WaitForEventWithExternalCalls(CEvent& event, std::chrono::milliseconds timeout);

  // Run an operation that exclusively touches private request state while the
  // application owner guards are released. The operation must revalidate its
  // publication authority before publishing any result.
  bool RunWithExternalCalls(const std::function<bool()>& operation);

protected:
  bool OnSettingsSaving() const override;
  void PlaybackCleanup();

  void SetCurrentFileItem(std::shared_ptr<CFileItem> item) { m_itemCurrentFile = std::move(item); }

  void ResetLegacyPlayerEvent() { m_legacyPlayerEvent.Reset(); }
  void CompletePlaybackStartupWait(const PlaybackRequestIdentity& request,
                                   CPlaybackRequestIdentity::StartupCompletion completion)
  {
    if (request)
      request->ResolveStartupWait(completion);
    else
      m_legacyPlayerEvent.Set();
  }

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
  //! The active window when the window manager last processed the GUI; see RenderFrame().
  int m_lastProcessedActiveWindow{-1};
  std::optional<KODI::GUILIB::GUIProcessingObservation> m_guiProcessingObservation;
  // The observation and its absolute maintenance boundary belong to the same
  // completed traversal. Unrelated owner wakes do not renew that boundary.
  bool m_guiProcessingDeferred{false};
  bool m_nestedPausedHoldIdle{false}; // diagnostic transition key only
  std::optional<std::chrono::steady_clock::time_point> m_fullscreenGuiProcessDeadline;
  std::optional<uint64_t> m_fullscreenGuiWorkGeneration;
  uint64_t m_guiWorkAtPassStart{0};
  // Owner-local cursor for execution hints, independent of the all-work wait snapshot.
  uint64_t m_lastOwnerExecutionNotification{0};
  uint64_t m_lastOwnerRendererRetirementNotification{0};
  uint64_t m_lastOwnerFeedbackNotification{0};
  uint64_t m_lastOwnerVideoPreparationNotification{0};
  uint64_t m_lastOwnerVideoAdmissionNotification{0};
  uint64_t m_lastOwnerVideoReplenishmentNotification{0};
  uint64_t m_lastOwnerMediaMaintenanceNotification{0};
  // Independent queue witnesses; window and application message queues may
  // publish to one another while their dispatch is in progress.
  std::optional<uint64_t> m_ownerWindowMessagesServiced;
  std::optional<uint64_t> m_ownerMessagesServiced;
  std::optional<uint64_t> m_ownerInputServiced;
  std::optional<int> m_ownerInputWindow;
  //! GUI frame time of the last executed GUI render; see the same-frame-time skip in FrameMove.
  std::optional<unsigned int> m_lastGuiRenderedFrameTime;
  // Completed startup GUI recording: window, GUI frame clock and GUI work generation.
  std::optional<std::tuple<int, unsigned int, uint64_t>> m_lastStartupGuiFrame;
  std::optional<uint64_t> m_lastOwnerGuiPublicationWork;
  bool m_skipGuiRender = false;
  bool m_lastGuiRenderHadVideoGuiWork{true};
  std::unique_ptr<KODI::APPLICATION::GlRetainedCompositionWitness> m_lastGlComposition;
  std::unique_ptr<KODI::APPLICATION::GlRetainedCompositionWitness>
  ObserveGlRetainedComposition(bool requireQuietGui);


  std::unique_ptr<MUSIC_INFO::CMusicInfoScanner> m_musicInfoScanner;

  std::unique_ptr<CInertialScrollingHandler> m_pInertialScrollingHandler;

  std::vector<std::shared_ptr<ADDON::CAddonInfo>>
      m_incompatibleAddons; /*!< Result of addon migration (incompatible addon infos) */

public:
  bool m_bStop{false};
  bool m_AppFocused{true};

private:
  bool PlayFilePrepared(CFileItem item, const std::string& player, bool restart,
                        const CPlaybackMimePreparation* preparation,
                        std::optional<bool> windowed);
  std::unique_ptr<CPlaybackMimePreparationAuthority> m_playbackMimePreparation;
  void StartDeferredStartupVideoPlaybackIfReady();
  void DispatchOwnerProcessWork(bool notificationDriven);
  void ProcessImmediateOwnerWork(bool notificationDriven);
  void ServiceApplicationMaintenance();
  bool DispatchOwnerNativeWork(KODI::APPLICATION::OwnerNativeWork operation,
                               bool* nativeProgressed = nullptr);
  bool DispatchOwnerFrameWork(bool processEvents, bool processGUI, bool notificationDriven,
                              bool* nativeProgressed = nullptr,
                              bool* selectedPublication = nullptr);
  void ResetOwnerGuiProcessingObservation();
  std::optional<KODI::GUILIB::GUIProcessingObservation> CurrentOwnerGuiObservation() const;
  void DispatchOwnerInputWork(bool processEvents, bool processGUI,
                              bool notificationDriven = false);
  void DispatchOwnerGuiWork(bool processEvents,
                            bool processGUI,
                            bool notificationDriven,
                            KODI::UTILS::FlightDiagnosticSpan& frameMoveSpan);
  // True means the owner considered a qualified scope, not GPU completion.
  bool DispatchOwnerGuiPublication();
  void DispatchOwnerMediaWork(bool notificationDriven, bool deadlineWorkAttempted,
                              bool* nativeProgressed);
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
  GetApplicationMaintenanceDeadline() const;

  using RenderPassOpportunity = KODI::APPLICATION::OwnerRenderPassOpportunity;
  [[nodiscard]] RenderPassOpportunity DispatchOwnerRenderWork(
      bool notificationDriven, bool deadlineWorkAttempted, bool nativeProgressed,
      bool selectedPublication);
  void ResetOwnerGuiInfoCache();
  [[nodiscard]] RenderPassOpportunity DispatchCompatibilityRender(
      bool ownerGuiConsidered = false, std::optional<bool> ownerPermission = std::nullopt,
      bool allowGlRetention = false);
  [[nodiscard]] RenderPassOpportunity RenderFrame(bool ownerGuiConsidered, bool allowGlRetention);
  //! The owner's producer-idle wait for a ProcessRenderLoop() pass over a settled paused hold,
  //! with the GUI observation that bounds it. See DescribeNestedPausedHoldWait.
  struct NestedPausedHoldWait;
  [[nodiscard]] std::optional<NestedPausedHoldWait> ObserveNestedPausedHoldWait(
      const RenderPassOpportunity& compatibilityPass, uint64_t pass, bool processed);
  bool DispatchOwnerPresentationWork(bool allowReadyRelease,
                                     bool* nativeProgressed = nullptr,
                                     bool* selectedPublication = nullptr);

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
  //! Common owner wait boundary. A null render pass retains non-rendering compatibility
  //! servicing; nested render loops retain their existing exact backend wait scope.
  void WaitForOwnerOpportunity(const RenderPassOpportunity* renderPass,
                               std::chrono::steady_clock::time_point passStart,
                               uint64_t appIteration,
                               uint64_t wakeGeneration,
                               RenderPassIdleCounters* counters,
                               KODI::UTILS::CRefreshPassBudgetSamples* outputWaitNs,
                               const std::optional<KODI::GUILIB::GUIProcessingObservation>&
                                   ownerObservation = std::nullopt,
                               std::optional<std::chrono::steady_clock::time_point>
                                   ownerMaintenanceDeadline = std::nullopt,
                               bool scopedRenderLoop = false);
  // WaitForOwnerOpportunity wait primitives (state and requests in ApplicationOwnerWait.h).
  struct OwnerWaitScope;
  struct OwnerPortWait;
  struct OwnerWorkWait;
  template <typename Wait>
  auto AdmitScriptThreadsDuring(Wait&& wait);
  auto WaitOnOwnerPort(const OwnerWaitScope& scope, const OwnerPortWait& wait);
  [[nodiscard]] bool IsOwnerGuiActive(OwnerWaitScope& scope);
  auto WaitForOwnerWork(OwnerWaitScope& scope, const OwnerWorkWait& wait);
  // Native owner wait helpers and continuations.
  struct NativeOwnerWait;
  struct OwnerWaitTrace;
  struct OwnerFeedbackContinuation;
  struct OwnerPreparationContinuation;
  [[nodiscard]] bool HasQuietNativeMediaGui(OwnerWaitScope& scope);
  [[nodiscard]] bool IsQuietNativeMediaWait(OwnerWaitScope& scope);
  [[nodiscard]] std::chrono::steady_clock::time_point BoundNativeOwnerWait(
      const OwnerWaitScope& scope, const OwnerPresentationDeadlines& current,
      std::chrono::steady_clock::time_point bounded, std::chrono::steady_clock::time_point boundNow);
  void TraceNativeOwnerWait(const OwnerWaitScope& scope, const OwnerPresentationDeadlines& current,
                            const OwnerWaitTrace& trace);
  bool ContinueOwnerReleaseAdmission(OwnerWaitScope& scope, NativeOwnerWait& native);
  void ContinueOwnerFeedback(OwnerWaitScope& scope, NativeOwnerWait& native,
                             const OwnerFeedbackContinuation& request);
  bool ContinueOwnerQueuedPreparation(OwnerWaitScope& scope, NativeOwnerWait& native,
                                      const OwnerPreparationContinuation& request);
  bool ContinueOwnerPqCallback(OwnerWaitScope& scope, NativeOwnerWait& native);
  bool ContinueOwnerDirectCallback(OwnerWaitScope& scope, NativeOwnerWait& native);
  bool CanMaintainFullscreenGuiProcessing(CApplicationPlayer& appPlayer);
  bool CanMaintainIdleHomeGuiProcessing(const CApplicationPlayer& appPlayer) const;
  void RetireGraphicsSessionAuthority();
  void PrintStartupLog();
  void ResetCurrentItem();
  [[nodiscard]] bool DrainPlaybackDisplayAdaptationForShutdown();
  void CloseAppInboundPort();

  mutable CCriticalSection
      m_critSection; /*!< critical section for all changes to this class, except for changes to triggers */

  CCriticalSection
      m_frameMoveGuard; /*!< critical section for synchronizing GUI actions from inside and outside (python) */
  std::atomic_uint
      m_WaitingExternalCalls; /*!< counts threads which are waiting to be processed in FrameMove */
  KODI::APPLICATION::ExternalFrameMoveAdmission m_externalFrameMoveAdmission;
  int m_ExitCode{EXITCODE_QUIT};
  std::shared_ptr<CFileItem> m_itemCurrentFile; //!< Currently playing file
  CEvent m_legacyPlayerEvent; // Unmigrated player cores only.
  bool m_deferredStartupVideoPlayback{};
};

XBMC_GLOBAL_REF(CApplication, g_application);
#define g_application XBMC_GLOBAL_USE(CApplication)

/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "SeekHandler.h"
#include "application/IApplicationComponent.h"
#include "cores/IPlayer.h"
#include "cores/MenuType.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoSettingsPlaybackState.h"
#include "playlists/PlayListTypes.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "windowing/DisplayAdaptation.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class CAction;
class CPlayerCoreFactory;
class CPlayerOptions;
class CStreamDetails;

struct AudioStreamInfo;
struct VideoStreamInfo;
struct SubtitleStreamInfo;
struct TextCacheStruct_t;

class CApplicationPlayer : public IApplicationComponent
{
public:
  CApplicationPlayer();

  // player management
  // Terminal application shutdown admission. Closing this
  // does not retire the existing player or its renderer.
  void ClosePlaybackAdmission() noexcept
  {
    // Use the same sequentially consistent order as activation's exchange and
    // admission check. A racing activation either observes closure itself or
    // is observed here, so its waiter cannot be stranded by shutdown.
    m_playbackAdmissionOpen.store(false);
    if (const auto request = m_notificationRequest.load())
      request->ResolveStartupWait(CPlaybackRequestIdentity::StartupCompletion::ADMISSION_CLOSED);
  }

  [[nodiscard]] bool IsPlaybackAdmissionOpen() const noexcept
  {
    return m_playbackAdmissionOpen.load(std::memory_order_acquire);
  }

  // Notification authority follows actual producer activation, not preparation admission.
  // Null is the legacy-core contract; it invalidates prior qualified notifications.
  void ActivatePlaybackNotificationRequest(const PlaybackRequestIdentity& request) noexcept
  {
    const auto previous = m_notificationRequest.exchange(request);
    if (previous && previous != request)
      previous->ResolveStartupWait(CPlaybackRequestIdentity::StartupCompletion::SUPERSEDED);
    if (request && !m_playbackAdmissionOpen.load())
      request->ResolveStartupWait(CPlaybackRequestIdentity::StartupCompletion::ADMISSION_CLOSED);
  }
  [[nodiscard]] bool IsPlaybackNotificationCurrent(const PlaybackRequestIdentity& request) const noexcept
  {
    return !request || request == m_notificationRequest.load(std::memory_order_acquire);
  }

  // Non-owning identity for owner-side interactions that can outlive playback.
  [[nodiscard]] PlaybackRequestIdentity GetPlaybackNotificationRequest() const noexcept
  {
    return m_notificationRequest.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::weak_ptr<const IPlayer> GetPlaybackPlayerIdentity() const
  {
    return GetInternal();
  }

  bool ClosePlayer();
  void ResetPlayer();
  std::string GetCurrentPlayer() const;
  float GetPlaySpeed() const;
  float GetPlayTempo() const;
  bool HasPlayer() const;
  bool OpenFile(const CFileItem& item, const CPlayerOptions& options,
                const CPlayerCoreFactory &factory,
                const std::string &playerName, IPlayerCallback& callback);
  void OpenNext(const CPlayerCoreFactory &factory);
  void SetPlaySpeed(float speed);
  void SetTempo(float tempo);
  void FrameAdvance(int frames);

  void FrameMove();
  //! True only when the active VideoPlayer can use the native Vulkan owner execution path.
  [[nodiscard]] bool UsesNativeOwnerMediaExecution() const;
  //! Restore video GUI admission on an explicit queue-replenishment notification.
  void ProgressOwnerVideoAdmission();
  bool ProgressOwnerReadyVideoSelection();
  //! Progress renderer configuration and media-maintenance obligations on the application owner.
  void ProgressOwnerVideoConfiguration();
  void ProgressOwnerMediaMaintenance();
  //! Reconcile paused processing-only reexecution after a settings or GPU-completion event.
  void ProgressOwnerProcessingReexecution();
  //! Progress exact renderer-retirement obligations on the application owner.
  // True only when a pending retirement obligation admits a service attempt.
  // A true result does not imply physical release completed.
  bool ProgressOwnerRendererRetirement();
  //! Shutdown-only progression on the application owner, followed by an exact drain assessment.
  [[nodiscard]] KODI::WINDOWING::PlaybackDisplayShutdownAssessment
  ProgressPlaybackDisplayAdaptationForShutdown();
  //! Worker-safe value publication; selection and native intent publication run in FrameMove.
  void PublishPlaybackDisplayAdaptationEvidence(
      KODI::WINDOWING::PlaybackVideoContentEvidence evidence, bool itemBoundary, bool stopped);
  void RequestPlaybackDisplayAdaptationEvaluation() noexcept;
  void Render(bool clear, uint32_t alpha = 255, bool gui = true);
  bool FlushRenderer(bool saveBuffers = true);
  bool FlushRenderer(const RenderFlushRequest& request);
  void SetRenderViewMode(int mode, float zoom, float par, float shift, bool stretch);
  float GetRenderAspectRatio() const;
  bool GetRects(CRect& source, CRect& dest, CRect& view) const;
  unsigned int GetOrientation() const;
  void TriggerUpdateResolution();
  bool IsRenderingVideo() const;
  bool IsRenderingGuiLayer() const;
  bool IsRenderingVideoLayer() const;
  bool HasVisibleOverlay() const;
  //! No player is a vacuous success: there is no player-side GUI work to service.
  //! Does not qualify video playback or backend publication reuse.
  [[nodiscard]] bool CanSkipPlayerGuiPassForRetainedVideo(bool* subtitleWork = nullptr) const;
  bool Supports(EINTERLACEMETHOD method) const;
  EINTERLACEMETHOD GetDeinterlacingMethodDefault() const;

  bool Supports(ESCALINGMETHOD method) const;
  bool Supports(ERENDERFEATURE feature) const;
  int GetActiveRenderMethod() const;

  unsigned int RenderCaptureAlloc();
  void RenderCapture(unsigned int captureId, unsigned int width, unsigned int height, int flags = 0);
  void RenderCaptureRelease(unsigned int captureId);
  bool RenderCaptureGetPixels(unsigned int captureId, unsigned int millis, uint8_t *buffer, unsigned int size);
  bool IsExternalPlaying() const;
  bool IsRemotePlaying() const;

  /*!
   * \brief Get the name of the player in use
   * \return the player name if a player is active, otherwise it returns an empty string
   */
  std::string GetName() const;

  // proxy calls
  void AddSubtitle(const std::string& strSubPath);
  bool CanPause(bool* notificationQualified = nullptr) const;
  bool CanSeek(bool* notificationQualified = nullptr) const;
  int GetAudioDelay() const;
  void GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const;
  int GetAudioStream();
  int GetAudioStreamCount() const;
  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const;
  std::vector<std::chrono::milliseconds> GetBookmarks() const;
  int GetCacheLevel(bool* notificationQualified = nullptr) const;
  float GetCachePercentage() const;
  int GetChapterCount(bool* notificationQualified = nullptr) const;
  int GetChapter(bool* notificationQualified = nullptr) const;
  void GetChapterName(std::string& strChapterName, int chapterIdx = -1,
                      bool* notificationQualified = nullptr) const;
  int64_t GetChapterPos(int chapterIdx = -1) const;
  float GetPercentage(bool observeGuiPercentage = false) const;
  std::string GetPlayerState();
  KODI::PLAYLIST::Id GetPreferredPlaylist() const;
  int GetSubtitleDelay() const;
  int GetSubtitle();
  void GetSubtitleCapabilities(std::vector<IPlayerSubtitleCaps>& caps) const;
  int GetSubtitleCount() const;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const;
  bool GetSubtitleVisible() const;
  bool HasTeletextCache() const;
  std::shared_ptr<TextCacheStruct_t> GetTeletextCache();
  int64_t GetTime(bool observeGuiSeconds = false) const;
  int64_t GetMinTime() const;
  int64_t GetMaxTime() const;
  time_t GetStartTime() const;
  int64_t GetTotalTime() const;
  int GetVideoStream();
  int GetVideoStreamCount() const;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const;
  int GetPrograms(std::vector<ProgramInfo>& programs);
  void SetProgram(int progId);
  int GetProgramsCount() const;
  bool HasAudio() const;

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() const;

  bool HasVideo() const;
  bool HasGame() const;
  bool HasRDS() const;
  bool IsCaching(bool* notificationQualified = nullptr) const;
  bool IsInMenu() const;
  bool IsPaused() const;
  bool IsPausedPlayback(bool* notificationQualified = nullptr) const;
  bool IsPassthrough() const;
  bool IsPlaying(bool* notificationQualified = nullptr) const;
  bool IsPlayingAudio(bool* notificationQualified = nullptr) const;
  bool IsPlayingVideo(bool* notificationQualified = nullptr) const;
  bool IsPlayingGame(bool* notificationQualified = nullptr) const;
  bool IsPlayingRDS() const;
  bool IsLiveStream(bool* notificationQualified = nullptr) const;
  bool IsStreaming() const;
  void LoadPage(int p, int sp, unsigned char* buffer);
  bool OnAction(const CAction &action);
  void OnNothingToQueueNotify();
  void Pause();
  bool QueueNextFile(const CFileItem &file);
  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false);
  int SeekChapter(int iChapter);
  void SeekPercentage(float fPercent = 0);
  bool SeekScene(Direction seekDirection);
  void SeekTime(int64_t iTime = 0);
  void SeekTimeRelative(int64_t iTime = 0);
  void SetAudioStream(int iStream);
  void SetAVDelay(float fValue = 0.0f);
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks);
  void SetDynamicRangeCompression(long drc);
  void OnAudioOutputSettingsChanged(uint64_t generation = 0);
  void SetMute(bool bOnOff);
  bool SetPlayerState(const std::string& state);
  void SetSubtitle(int iStream);
  void SetSubTitleDelay(float fValue = 0.0f);
  void SetSubtitleVisible(bool bVisible);

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save);

  void SetTime(int64_t time);
  void SetTotalTime(int64_t time);
  void SetVideoStream(int iStream);
  void SetVolume(float volume);
  void SetSpeed(float speed);
  bool SupportsTempo(bool* notificationQualified = nullptr) const;

  CVideoSettings GetVideoSettings() const;
  KODI::VIDEO::VideoSettingsPlaybackState
  GetVideoSettingsPlaybackState() const;
  KODI::VIDEO::VideoPresentationInfo GetVideoPresentationInfo() const;
  void SetVideoSettings(CVideoSettings& settings);

  CSeekHandler& GetSeekHandler();
  const CSeekHandler& GetSeekHandler() const;

  void SetUpdateStreamDetails();

  /*!
   * \copydoc IPlayer::HasGameAgent
   */
  bool HasGameAgent() const;

  /*!
   * \copydoc IPlayer::SupportsDiscControl
   */
  bool SupportsDiscControl() const;

  /*!
   * \copydoc IPlayer::IsDiscEjected
   */
  bool IsDiscEjected() const;

  /*!
   * \copydoc IPlayer::DiscLabel
   */
  std::string DiscLabel() const;

  /*!
   * \copydoc IPlayer::IsTrayEmpty
   */
  bool IsTrayEmpty() const;

private:
  friend class CTestRenderManagerFlushAccess;
  struct AdaptationMailboxEntry
  {
    KODI::WINDOWING::PlaybackVideoContentEvidence evidence;
    bool itemBoundary{};
    bool stopped{};
  };
  struct LatestPublishedAdaptationIdentity
  {
    KODI::WINDOWING::PlaybackSessionIdentity session;
    KODI::WINDOWING::PlaybackContentRevision contentRevision;
  };
  struct TrackedAdaptationRequest
  {
    KODI::WINDOWING::PhysicalDisplayModeIntent intent;
    KODI::WINDOWING::PlaybackSessionIdentity session;
    KODI::WINDOWING::PlaybackSessionIdentity displaySession;
    bool restorationRequired{};
    std::optional<KODI::WINDOWING::PhysicalDisplayTransactionOutcomeKind> lastObservedOutcome;
    KODI::WINDOWING::PlaybackEvidenceFact<KODI::WINDOWING::ExactPositiveRational> cadence;
    bool initialRefreshOpportunityConsumed{};
  };
  struct PhysicalAuthorityKey
  {
    std::optional<KODI::WINDOWING::PhysicalOutputSurfaceAssociation> association;
    std::optional<KODI::WINDOWING::PhysicalModeCatalogueIdentity> catalogue;
    std::optional<KODI::WINDOWING::PhysicalDisplayObservationIdentity> observation;
    std::optional<KODI::WINDOWING::PhysicalDisplayMode> mode;
    std::optional<KODI::WINDOWING::BackendScopedDisplayIdentity> nativeMode;
    KODI::WINDOWING::DisplayQualificationState state{
        KODI::WINDOWING::DisplayQualificationState::UNKNOWN};
    bool operator==(const PhysicalAuthorityKey&) const = default;
  };
  void ProgressPlaybackDisplayAdaptation();
  void WithdrawUnsubmittedPlaybackIntent();
  void WithdrawUnsubmittedRestorationIntent();

  std::shared_ptr<const IPlayer> GetInternal() const;
  std::shared_ptr<IPlayer> GetInternal();
  void CreatePlayer(const CPlayerCoreFactory &factory, const std::string &player, IPlayerCallback& callback);
  bool CloseFile(const std::shared_ptr<IPlayer>& player, bool reopen = false);
  bool ReleasePlayer(const std::shared_ptr<IPlayer>& player, bool close);

  std::atomic<bool> m_playbackAdmissionOpen{true};
  std::atomic<PlaybackRequestIdentity> m_notificationRequest{};

  std::shared_ptr<IPlayer> m_pPlayer;
  mutable CCriticalSection m_playerLock;
  std::chrono::steady_clock::time_point m_nextTerminalRendererRetry{}; // application owner
  CSeekHandler m_seekHandler;

  // cache player state
  XbmcThreads::EndTime<> m_audioStreamUpdate;
  int m_iAudioStream;
  XbmcThreads::EndTime<> m_videoStreamUpdate;
  int m_iVideoStream;
  XbmcThreads::EndTime<> m_subtitleStreamUpdate;
  int m_iSubtitleStream;

  struct SNextItem
  {
    std::shared_ptr<CFileItem> pItem;
    CPlayerOptions options = {};
    std::string playerName;
    IPlayerCallback *callback = nullptr;
  } m_nextItem;

  // The application-player component is the long-lived owner. Player and video workers publish
  // only immutable value snapshots through this mailbox.
  mutable std::mutex m_adaptationMailboxMutex;
  std::optional<AdaptationMailboxEntry> m_adaptationMailbox;
  LatestPublishedAdaptationIdentity m_latestPublishedAdaptationIdentity;
  bool m_latestPublishedAdaptationStopped{};
  std::atomic<bool> m_adaptationEvaluationRequested{false};
  std::optional<KODI::WINDOWING::PlaybackVideoContentEvidence> m_adaptationEvidence;
  KODI::WINDOWING::PlaybackSessionIdentity m_adaptationSession{};
  KODI::WINDOWING::PlaybackContentRevision m_adaptationItemStartRevision{};
  bool m_adaptationItemStartPending{};
  bool m_adaptationPlaybackStopped{};
  bool m_lastAdaptationPlaybackStopped{};
  bool m_lastQueuedNextItem{};
  bool m_lastRestorationObligation{};
  KODI::WINDOWING::PlaybackDisplayRestorationDisposition m_lastRestorationDisposition{
      KODI::WINDOWING::PlaybackDisplayRestorationDisposition::NOT_REQUIRED};
  std::optional<KODI::WINDOWING::DisplayAdaptationPolicyRevision> m_lastAdaptationPolicyRevision;
  std::optional<PhysicalAuthorityKey> m_lastAdaptationAuthority;
  std::optional<KODI::WINDOWING::PhysicalDisplayAdaptationBackendStatus>
      m_lastAdaptationBackendStatus;
  std::optional<KODI::WINDOWING::PlaybackVideoContentEvidence> m_lastAdaptationEvidence;
  bool m_lastItemStartPending{};
  bool m_lastFullscreenVideo{};
  bool m_lastFullscreenRoot{};
  std::optional<KODI::WINDOWING::PhysicalDisplayModeSelectionDecision> m_lastAdaptationDecision;
  std::optional<KODI::WINDOWING::PhysicalDisplayTransactionOutcome> m_lastReconciledOutcome;
  std::optional<KODI::WINDOWING::DisplayModeRequestIdentity> m_pendingAdaptationRequest;
  std::vector<TrackedAdaptationRequest> m_trackedAdaptationRequests;
  std::uint64_t m_adaptationIssuerLifetime{};
  std::uint64_t m_adaptationRequestSequence{};
  std::uint64_t m_restorationIssuerLifetime{};
  std::uint64_t m_restorationRequestSequence{};
  KODI::WINDOWING::PlaybackSessionIdentity m_displaySessionIdentity{};
  std::optional<KODI::WINDOWING::DisplayModeRequestIdentity> m_pendingRestorationRequest;
  std::optional<KODI::WINDOWING::PhysicalDisplayModeObservation> m_originalPhysicalBaseline;
  std::optional<KODI::WINDOWING::KodiVerifiedPhysicalDisplayMode> m_lastKodiVerifiedMode;
  std::optional<KODI::WINDOWING::PlaybackDisplaySessionContract> m_displaySessionContract;
  bool m_restorationObligation{};
  bool m_hasKodiOwnedModeChange{};
  bool m_externalOwnershipSuperseded{};
  KODI::WINDOWING::PlaybackDisplayRestorationDisposition m_restorationDisposition{
      KODI::WINDOWING::PlaybackDisplayRestorationDisposition::NOT_REQUIRED};
};

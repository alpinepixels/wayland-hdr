/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlayerCallback.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationStackHelper.h"
#ifdef HAVE_LIBBLURAY
#include "filesystem/BlurayDirectory.h"
#endif
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/python/XBPython.h"
#include "jobs/JobManager.h"
#include "music/MusicFileItemClassify.h"
#include "network/NetworkFileItemClassify.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "utils/SaveFileStateJob.h"
#include "utils/GpuTelemetryService.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"

#include <chrono>
#include <memory>

using namespace KODI;
using namespace std::chrono_literals;

CApplicationPlayerCallback::~CApplicationPlayerCallback()
{
  DrainPlaybackStatePersistence();
}

namespace
{
bool IsCurrentPlaybackNotification(const PlaybackRequestIdentity& request)
{
  if (!request)
    return true; // Unmigrated player cores retain the legacy notification contract.
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlaybackNotificationCurrent(request);
}
} // namespace

void CApplicationPlayerCallback::OnPlaybackRequestActivated(const PlaybackRequestIdentity& request)
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player)
  {
    player->ActivatePlaybackNotificationRequest(request);
    // Supersession can resolve the old request before its successor posts a
    // start notification. Wake the owner to retire the old busy lease.
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

void CApplicationPlayerCallback::OnPlayBackEnded()
{
  OnPlayBackEndedForRequest({});
}

void CApplicationPlayerCallback::OnPlayBackEndedForRequest(const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  CLog::Log(LOGDEBUG, "CApplicationPlayerCallback::OnPlayBackEnded(request): call");
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().StopPlaybackSession();

  CGUIMessage msg(GUI_MSG_PLAYBACK_ENDED, 0, 0);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlaybackDisplayAdaptationEvidence(
    KODI::WINDOWING::PlaybackVideoContentEvidence evidence,
    bool itemBoundary,
    bool stopped)
{
  // This callback may originate on the VideoPlayer worker. ApplicationPlayer only copies the
  // value into a bounded mailbox; policy and native work stay on the application owner.
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (appPlayer)
    appPlayer->PublishPlaybackDisplayAdaptationEvidence(std::move(evidence), itemBoundary, stopped);
}

namespace
{
bool ShouldUpdateStreamDetails(const CFileItem& file)
{
  // If a title/playlist hasn't been selected for a bluray/dvds then the stream details may not be known
  const bool isDiscOrStream{VIDEO::IsBDFile(file) || VIDEO::IsDVDFile(file) || file.IsDiscImage() ||
                            URIUtils::IsBlurayMenuPath(file.GetDynPath()) ||
                            NETWORK::IsInternetStream(file)};

  // Stream details may be already set from a previous playback or nfo
  const bool hasNoStreamDetails{!file.HasVideoInfoTag() ||
                                !file.GetVideoInfoTag()->HasStreamDetails()};

  return hasNoStreamDetails && isDiscOrStream;
}
} // namespace

void CApplicationPlayerCallback::OnPlayBackStarted(const CFileItem& file)
{
  OnPlaybackRequestActivated({});
  OnPlayBackStartedForRequest(file, {});
}

void CApplicationPlayerCallback::OnPlayBackStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  CLog::Log(LOGDEBUG, "CApplicationPlayerCallback::OnPlayBackStarted(request): call");
  static_cast<void>(KODI::UTILS::GpuTelemetrySamplingService::GetInstance().StartPlaybackSession());
  std::shared_ptr<CFileItem> itemCurrentFile;

  // check if VideoPlayer should set file item stream details from its current streams
  if (ShouldUpdateStreamDetails(file))
  {
    auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    appPlayer->SetUpdateStreamDetails();
  }

  auto& components = CServiceBroker::GetAppComponents();
  const auto stackHelper = components.GetComponent<CApplicationStackHelper>();

  if (stackHelper->IsPlayingStack())
  {
    if (const auto part{stackHelper->GetStack(file)}; part)
      itemCurrentFile = std::make_shared<CFileItem>(*part);
    else
    {
      CLog::LogF(LOGERROR, "Stack part {} not found in stack", file.GetPath());
      return;
    }
  }
  else
    itemCurrentFile = std::make_shared<CFileItem>(file);

  /* When playing video pause any low priority jobs, they will be unpaused  when playback stops.
   * This should speed up player startup for files on internet filesystems (eg. webdav) and
   * increase performance on low powered systems (Atom/ARM).
   */
  if (VIDEO::IsVideo(file) || file.IsGame())
  {
    CServiceBroker::GetJobManager()->PauseJobs();
  }

  stackHelper->OnPlayBackStarted();

  CGUIMessage msg(GUI_MSG_PLAYBACK_STARTED, 0, 0, 0, 0, itemCurrentFile);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

namespace
{
#ifdef HAVE_LIBBLURAY
void UpdateRemovableBlurayPath(CFileItem& fileItem, bool updateStreamDetails)
{
  if (fileItem.HasVideoInfoTag())
  {
    const std::string dynPath{fileItem.GetDynPath()};
    if (URIUtils::IsBlurayPath(dynPath))
    {
      const CURL fileUrl{dynPath};
      CURL url;
      if (fileItem.GetVideoInfoTag()->m_strFileNameAndPath.starts_with("bluray://removable"))
      {
        // Played through Disc node
        url.Parse(fileItem.GetVideoInfoTag()->m_strFileNameAndPath);
      }
      else
      {
#ifdef HAS_OPTICAL_DRIVE
        // Played through Video->Files or Movie/TV Shows etc..
        // GetDiskUniqueId() returns a bluray://... URL for physical Blu-ray media; it may return
        // an empty string (or a non-bluray URL) for other media / failure cases.
        url.Parse(CServiceBroker::GetMediaManager().GetDiskUniqueId(fileUrl.GetHostName()));
        if (!url.IsProtocol("bluray")) // Not a bluray (ie. a DVD or CD)
          url.Reset();
#endif
      }
      // Will be empty if not a physical/mounted disc (ie. a mounted ISO file)
      if (!url.Get().empty())
      {
        url.SetFileName(fileUrl.GetFileName());
        fileItem.SetPath(url.Get());
        fileItem.SetDynPath("");
#ifdef HAS_OPTICAL_DRIVE
        CServiceBroker::GetMediaManager().ResetBlurayPlaylistStatus();
#endif
      }

      // Get streamdetails from file
      if (updateStreamDetails)
      {
        XFILE::CBlurayDirectory dir;
        CFileItemList items;
        dir.GetDirectory(CURL(fileItem.GetDynPath()), items);
        if (items.Size() == 1 && items.Get(0)->HasVideoInfoTag())
        {
          fileItem.GetVideoInfoTag()->m_streamDetails =
              items.Get(0)->GetVideoInfoTag()->m_streamDetails;
        }
      }
    }
  }
}
#endif

bool WithinPercentOfEnd(const CBookmark& bookmark, float ignorePercentAtEnd)
{
  return ignorePercentAtEnd > 0.0f &&
         (bookmark.totalTimeInSeconds - bookmark.timeInSeconds) <
             (static_cast<double>(ignorePercentAtEnd) * bookmark.totalTimeInSeconds / 100.0);
}

bool IsFinished(double timeInSeconds, double totalTimeInSeconds)
{
  // If the total time is unknown then we can't determine if finished
  constexpr double FINISH_THRESHOLD{1.0}; // 1 second from end is considered finished
  return totalTimeInSeconds > 0.0 && (totalTimeInSeconds - timeInSeconds) <= FINISH_THRESHOLD;
}

bool UpdatePlayCount(const CFileItem& fileItem, const CBookmark& bookmark)
{
  if (bookmark.timeInSeconds < 0.0)
    return true; // Finished

  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const float percent{static_cast<float>(bookmark.timeInSeconds / bookmark.totalTimeInSeconds) *
                      100.0f};

  if (MUSIC::IsAudio(fileItem) && advancedSettings->m_audioPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_audioPlayCountMinimumPercent)
    return true;

  if (VIDEO::IsVideo(fileItem) && advancedSettings->m_videoPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_videoPlayCountMinimumPercent)
    return true;

  return false;
}
} // namespace

void CApplicationPlayerCallback::OnPlayerCloseFile(const CFileItem& file,
                                                   const CBookmark& bookmarkParam)
{
  OnPlayerCloseFile(file, bookmarkParam, {});
}

void CApplicationPlayerCallback::OnPlayerCloseFile(
    const CFileItem& file,
    const CBookmark& bookmarkParam,
    const std::shared_ptr<const CPlaybackCloseContext>& context)
{
  const auto admission{m_playbackStatePersistence.TryAdmit()};
  if (!admission)
    return;

  auto& components{CServiceBroker::GetAppComponents()};
  const auto stackHelper{components.GetComponent<CApplicationStackHelper>()};
  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  CFileItem fileItem{file};
  CBookmark bookmark{bookmarkParam};
  CApplicationStackHelper::Timeline timeline;
  CApplicationStackHelper::StackFileIdentity stackIdentity;

  // Make sure we don't reset existing bookmark etc. on eg. player start failure
  if (bookmark.timeInSeconds == 0.0)
    return;

  if (VIDEO::IsVideo(fileItem))
  {
#ifdef HAVE_LIBBLURAY
    // Adjust paths of new fileItem for physical/removable blurays
    // DynPath contains the mpls (playlist) played
    // VideoInfoTag()->m_strFileNameAndPath contains the removable:// path (if played through Disc node)
    // otherwise if played through Video->Files we need to retrieve the removable:// path
    // We need to update DynPath with the removable:// path (for the database), keeping the playlist
    // Also flag if we need to update stream details from the played file
    UpdateRemovableBlurayPath(fileItem, file.GetProperty("update_stream_details").asBoolean(false));
#endif

    // Resolve stack persistence before the asynchronous lane owns the payload.
    auto prepared{stackHelper->PreparePlaybackClose(
        context.get(), file, fileItem, bookmark,
        IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds))};
    if (prepared.disposition == CApplicationStackHelper::CloseDisposition::LEGACY_DISC)
      prepared = stackHelper->PrepareLegacyDiscClose(file, fileItem, bookmark);
    if (prepared.disposition == CApplicationStackHelper::CloseDisposition::RETIRED)
      return;
    stackIdentity = prepared.identity;
    timeline = prepared.timeline;

    if (WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd) ||
        IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds))
    {
      bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
    }
    else if (bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
    {
      bookmark.timeInSeconds = 0.0; // Not played enough to bookmark (bookmark cleared)
    }
  }
  else if (MUSIC::IsAudio(fileItem))
  {
    if (IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds))
    {
      bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
    }
  }

  if (CServiceBroker::GetSettingsComponent()
          ->GetProfileManager()
          ->GetCurrentProfile()
          .canWriteDatabases())
  {
    const bool isVideo{VIDEO::IsVideo(fileItem)};
    const std::string databaseFolder{
        timeline ? CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetDatabaseFolder()
                 : std::string{}};
    const bool pendingTimeline{
        timeline && stackHelper->PublishPendingTimeline(databaseFolder, timeline)};
    uint64_t pendingGeneration{0};
    const bool hasPendingResume{
        isVideo && CSaveFileState::PublishPendingResume(fileItem, bookmark, pendingGeneration)};
    const std::string trackingPath{CSaveFileState::GetProgressTrackingFile(fileItem)};
    const bool updatePlayCount{UpdatePlayCount(fileItem, bookmark)};
    // Path rewrites must not reorder stack progress or cancelled handover bookmarks.
    const auto laneKey{CPlaybackStatePersistence::LaneKey(trackingPath, stackIdentity.stackItem != nullptr)};
    m_playbackStatePersistence.Submit(
        laneKey,
        [fileItem = std::move(fileItem), bookmark = std::move(bookmark), updatePlayCount,
         trackingPath, pendingGeneration, hasPendingResume, isVideo, stackHelper,
         stackIdentity, timeline, databaseFolder, pendingTimeline]() mutable -> bool {
          bool persisted{false};
          try
          {
            if (timeline)
            {
              const auto profiles{CServiceBroker::GetSettingsComponent()->GetProfileManager()};
              if (profiles->GetDatabaseFolder() != databaseFolder ||
                  !profiles->GetCurrentProfile().canWriteDatabases())
              {
                if (pendingTimeline)
                  stackHelper->RetirePendingTimeline(databaseFolder, timeline);
                if (hasPendingResume)
                  CSaveFileState::CompletePendingResume(trackingPath, pendingGeneration, false);
                return false;
              }
              CVideoDatabase database;
              const bool timelinePersisted{database.Open() &&
                  database.SetStackTimes(timeline->path, timeline->times)};
              database.Close();
              if (pendingTimeline)
                stackHelper->RetirePendingTimeline(databaseFolder, timeline);
              if (!timelinePersisted)
              {
                CLog::LogF(LOGERROR, "Unable to persist disc stack timeline");
                // Do not publish a resume that requires a timeline which failed to commit.
                if (hasPendingResume)
                  CSaveFileState::CompletePendingResume(trackingPath, pendingGeneration, false);
                return false;
              }
            }
            persisted = CSaveFileState::DoWork(fileItem, bookmark, updatePlayCount,
                                              hasPendingResume ? pendingGeneration : 0);
          }
          catch (...)
          {
            if (pendingTimeline)
              stackHelper->RetirePendingTimeline(databaseFolder, timeline);
            // The lane catches exceptions to preserve execution of subsequent writes. Retire
            // this exact publication lease before allowing that handler to consume the failure.
            if (hasPendingResume)
              CSaveFileState::CompletePendingResume(trackingPath, pendingGeneration, false);
            throw;
          }
          if (hasPendingResume)
            CSaveFileState::CompletePendingResume(trackingPath, pendingGeneration, persisted);

          if (persisted && isVideo && fileItem.HasVideoInfoTag())
            stackHelper->SetStackFileIds(stackIdentity, fileItem.GetVideoInfoTag()->m_iFileId);
          return persisted;
        }, (isVideo && !hasPendingResume) || (timeline && !pendingTimeline));
  }
}

void CApplicationPlayerCallback::PersistNextStackPartBookmark(const std::string& path)
{
  const auto admission{m_playbackStatePersistence.TryAdmit()};
  if (!admission)
    return;
  if (path.empty() || !CServiceBroker::GetSettingsComponent()
                           ->GetProfileManager()->GetCurrentProfile().canWriteDatabases())
    return;

  CBookmark bookmark;
  const auto stackHelper{CServiceBroker::GetAppComponents().GetComponent<CApplicationStackHelper>()};
  if (!stackHelper->GetNextPartBookmark(bookmark))
    return;

  CFileItem item{path, false};
  uint64_t generation{0};
  const bool pending{CSaveFileState::PublishPendingResume(item, bookmark, generation)};
  m_playbackStatePersistence.Submit(
      CPlaybackStatePersistence::LaneKey(path, true),
      [path, bookmark, pending, generation]() -> bool {
        bool persisted{false};
        try
        {
          CVideoDatabase db;
          if (db.Open())
          {
            const auto prepared{db.PreparePlaybackFile(path)};
            if (prepared && !db.InTransaction())
            {
              db.BeginTransaction();
              if (db.InTransaction())
              {
                persisted = db.AddBookMarkToFile(path, bookmark, CBookmark::RESUME, &*prepared) &&
                            db.CommitPlaybackStateTransaction();
                if (!persisted && db.InTransaction())
                  db.RollbackTransaction();
              }
            }
          }
        }
        catch (...)
        {
          if (pending)
            CSaveFileState::CompletePendingResume(path, generation, false);
          throw;
        }
        if (pending)
          CSaveFileState::CompletePendingResume(path, generation, persisted);
        return persisted;
      }, !pending);
}

CPlaybackStatePersistence::ProfileTransition
CApplicationPlayerCallback::BeginPlaybackPersistenceProfileTransition()
{
  auto transition{m_playbackStatePersistence.CloseAdmissionAndDrain()};
  if (transition)
  {
    // No old producer can publish after the drain. Failed intents are diagnostic only and
    // must not follow the user into a different profile, even one sharing the same database.
    CSaveFileState::ClearPendingResumes();
    const auto stackHelper{CServiceBroker::GetAppComponents().GetComponent<CApplicationStackHelper>()};
    stackHelper->ClearPendingTimelines();
    stackHelper->Clear();
  }
  return transition;
}

void CApplicationPlayerCallback::DrainPlaybackStatePersistence()
{
  m_playbackStatePersistence.Drain();
}

void CApplicationPlayerCallback::OnPlayBackPaused()
{
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetPlaybackActivity(
      KODI::UTILS::ResourcePlaybackActivity::PAUSED);
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackPaused();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_PAUSED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackResumed()
{
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetPlaybackActivity(
      KODI::UTILS::ResourcePlaybackActivity::PLAYING);
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackResumed();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_RESUMED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackBuffering(bool buffering)
{
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetPlaybackBuffering(buffering);
}

void CApplicationPlayerCallback::OnPlayBackStopped()
{
  OnPlayBackStoppedForRequest({});
}

void CApplicationPlayerCallback::OnPlayBackStoppedForRequest(const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  CLog::Log(LOGDEBUG, "CApplicationPlayerCallback::OnPlayBackStopped(request): call");
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().StopPlaybackSession();

  CGUIMessage msg(GUI_MSG_PLAYBACK_STOPPED, 0, 0);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackError()
{
  OnPlayBackErrorForRequest({});
}

void CApplicationPlayerCallback::OnPlayBackErrorForRequest(const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  //@todo Playlists can be continued by calling OnPlaybackEnded instead
  // open error dialog
  CGUIMessage msg(GUI_MSG_PLAYBACK_ERROR, 0, 0);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  OnPlayBackStoppedForRequest(request);
}

void CApplicationPlayerCallback::OnQueueNextItem()
{
  CLog::LogF(LOGDEBUG, "call");

  // informs python script currently running that we are requesting the next track
  // (does nothing if python is not loaded)
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnQueueNextItem(); // currently unimplemented
#endif

  CGUIMessage msg(GUI_MSG_QUEUE_NEXT_ITEM, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeek(int64_t iTime, int64_t seekOffset)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeek(static_cast<int>(iTime),
                                               static_cast<int>(seekOffset));
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SEEKED, 0, 0, iTime, seekOffset);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeekChapter(int iChapter)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeekChapter(iChapter);
#endif
}

void CApplicationPlayerCallback::OnPlayBackSpeedChanged(int iSpeed)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSpeedChanged(iSpeed);
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SPEED_CHANGED, 0, 0, iSpeed);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVChange()
{
  OnAVChangeForRequest({});
}

void CApplicationPlayerCallback::OnAVChangeForRequest(const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  CLog::Log(LOGDEBUG, "CApplicationPlayerCallback::OnAVChange(request): call");

  // The outbound player job must never wait for a GUI interaction: the GUI
  // owner can retire the player (and drain this job) from a modal loop.
  CGUIMessage msg(GUI_MSG_PLAYBACK_AVCHANGE, 0, 0);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVStarted(const CFileItem& file)
{
  OnAVStartedForRequest(file, {});
}

void CApplicationPlayerCallback::OnAVStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request)
{
  if (!IsCurrentPlaybackNotification(request))
    return;

  CLog::Log(LOGDEBUG, "CApplicationPlayerCallback::OnAVStarted(request): call");

  CGUIMessage msg(GUI_MSG_PLAYBACK_AVSTARTED, 0, 0);
  msg.SetPlaybackRequestIdentity(request);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::RequestVideoSettings(const CFileItem& fileItem)
{
  const auto admission{m_playbackStatePersistence.TryAdmit()};
  if (!admission)
    return;
  CVideoDatabase dbs;
  if (dbs.Open())
  {
    CLog::Log(LOGDEBUG, "Loading settings for {}", CURL::GetRedacted(fileItem.GetPath()));

    // Load stored settings if they exist, otherwise use default
    CVideoSettings vs;
    if (!dbs.GetVideoSettings(fileItem, vs))
      vs = CMediaSettings::GetInstance().GetDefaultVideoSettings();

    auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    appPlayer->SetVideoSettings(vs);

    dbs.Close();
  }
}

void CApplicationPlayerCallback::StoreVideoSettings(const CFileItem& fileItem,
                                                    const CVideoSettings& vs)
{
  const auto admission{m_playbackStatePersistence.TryAdmit()};
  if (!admission)
    return;
  CVideoDatabase dbs;
  if (dbs.Open())
  {
    if (vs != CMediaSettings::GetInstance().GetDefaultVideoSettings())
    {
      dbs.SetVideoSettings(fileItem, vs);
    }
    else
    {
      dbs.EraseVideoSettings(fileItem);
    }
    dbs.Close();
  }
}

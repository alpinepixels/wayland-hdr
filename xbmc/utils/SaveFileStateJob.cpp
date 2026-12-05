/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SaveFileStateJob.h"

#include "FileItem.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URIUtils.h"
#include "URL.h"
#include "Util.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "log.h"
#include "music/MusicDatabase.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "network/upnp/UPnP.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/Variant.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <unordered_map>

using namespace KODI;
using namespace KODI::VIDEO;

namespace
{
enum class ResumeState
{
  PENDING,
  FAILED
};

struct PendingResume
{
  uint64_t generation;
  CBookmark bookmark;
  ResumeState state{ResumeState::PENDING};
};

std::mutex g_pendingResumeMutex;
std::unordered_map<std::string, PendingResume> g_pendingResume;
std::atomic_uint64_t g_nextPendingResumeGeneration{1};
constexpr size_t MAX_PENDING_RESUME_ENTRIES{256};
} // namespace

std::string CSaveFileState::GetProgressTrackingFile(const CFileItem& item)
{
  std::string progressTrackingFile = item.GetPath();
  if (CUtil::UseDynPathForAddOrUpdate(item))
  {
    progressTrackingFile = item.GetDynPath();
  }
  else if (item.HasVideoInfoTag() && IsVideoDb(item))
  {
    progressTrackingFile =
        item.GetVideoInfoTag()
            ->m_strFileNameAndPath; // we need the file url of the video db item to create the bookmark
  }
  else if (item.HasProperty("original_listitem_url"))
  {
    // only use original_listitem_url for Python, UPnP and Bluray sources
    std::string original = item.GetProperty("original_listitem_url").asString();
    if (URIUtils::IsPlugin(original) || URIUtils::IsUPnP(original) ||
        URIUtils::IsBlurayPath(item.GetPath()))
      progressTrackingFile = original;
  }
  return progressTrackingFile;
}

bool CSaveFileState::PublishPendingResume(const CFileItem& item,
                                          const CBookmark& bookmark,
                                          uint64_t& generation)
{
  const std::string path{GetProgressTrackingFile(item)};
  if (path.empty())
    return false;

  std::unique_lock lock(g_pendingResumeMutex);
  auto it{g_pendingResume.find(path)};
  if (it == g_pendingResume.end() && g_pendingResume.size() >= MAX_PENDING_RESUME_ENTRIES)
  {
    // Failed intent is diagnostic, not a live publication lease. Reclaim the oldest failed
    // entry under pressure, but never evict a write that still owns pending publication.
    auto oldestFailed = g_pendingResume.end();
    for (auto entry = g_pendingResume.begin(); entry != g_pendingResume.end(); ++entry)
    {
      if (entry->second.state == ResumeState::FAILED &&
          (oldestFailed == g_pendingResume.end() ||
           entry->second.generation < oldestFailed->second.generation))
        oldestFailed = entry;
    }
    if (oldestFailed == g_pendingResume.end())
      return false;
    g_pendingResume.erase(oldestFailed);
  }

  generation = g_nextPendingResumeGeneration.fetch_add(1, std::memory_order_relaxed);
  g_pendingResume.insert_or_assign(path, PendingResume{generation, bookmark});
  return true;
}

bool CSaveFileState::GetPendingResume(const std::string& path, CBookmark& bookmark)
{
  std::unique_lock lock(g_pendingResumeMutex);
  const auto it{g_pendingResume.find(path)};
  if (it == g_pendingResume.end() || it->second.state != ResumeState::PENDING)
    return false;
  bookmark = it->second.bookmark;
  return true;
}

bool CSaveFileState::GetFailedResume(const std::string& path, CBookmark& bookmark)
{
  std::unique_lock lock(g_pendingResumeMutex);
  const auto it{g_pendingResume.find(path)};
  if (it == g_pendingResume.end() || it->second.state != ResumeState::FAILED)
    return false;
  bookmark = it->second.bookmark;
  return true;
}

void CSaveFileState::CompletePendingResume(const std::string& path,
                                          uint64_t generation,
                                          bool persisted)
{
  {
    std::unique_lock lock(g_pendingResumeMutex);
    const auto it{g_pendingResume.find(path)};
    if (it == g_pendingResume.end() || it->second.generation != generation ||
        it->second.state != ResumeState::PENDING)
      return;

    if (persisted)
    {
      g_pendingResume.erase(it);
      return;
    }
    it->second.state = ResumeState::FAILED;
  }
  CLog::Log(LOGWARNING, "Playback resume persistence failed for generation {}; "
                        "retired pending publication authority for {}",
            generation, CURL::GetRedacted(path));
}

bool CSaveFileState::DoWork(CFileItem& item, CBookmark& bookmark, bool updatePlayCount)
{
  const std::string progressTrackingFile{GetProgressTrackingFile(item)};
  bool resumePersisted{true};

  if (!progressTrackingFile.empty())
  {
#ifdef HAS_UPNP
    // checks if UPnP server of this file is available and supports updating
    if (URIUtils::IsUPnP(progressTrackingFile)
        && UPNP::CUPnP::SaveFileState(item, bookmark, updatePlayCount))
    {
      if (auto* gui = CServiceBroker::GetGUI())
      {
        CFileItem updatedItem(item);
        if (updatedItem.HasVideoInfoTag())
          updatedItem.GetVideoInfoTag()->SetResumePoint(bookmark);
        if (updatedItem.HasProperty("original_listitem_url"))
          updatedItem.SetPath(updatedItem.GetProperty("original_listitem_url").asString());
        else
          updatedItem.SetPath(
              progressTrackingFile); // fallback to progressTrackingFile which should be the upnp path

        CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0,
                            std::make_shared<CFileItem>(updatedItem));
        gui->GetWindowManager().SendThreadMessage(message);
      }
      return true;
    }
#endif
    if (IsVideo(item))
    {
      std::string redactPath = CURL::GetRedacted(progressTrackingFile);
      CLog::Log(LOGDEBUG, "{} - Saving file state for video item {}", __FUNCTION__, redactPath);

      CVideoDatabase videodatabase;
      if (!videodatabase.Open())
      {
        resumePersisted = false;
        CLog::Log(LOGWARNING, "{} - Unable to open video database. Can not save file state!",
                  __FUNCTION__);
      }
      else
      {
        if (URIUtils::IsPlugin(progressTrackingFile) && !(item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId >= 0))
        {
          // FileItem from plugin can lack information, make sure all needed fields are set
          CVideoInfoTag *tag = item.GetVideoInfoTag();
          CStreamDetails streams = tag->m_streamDetails;
          if (videodatabase.LoadVideoInfo(progressTrackingFile, *tag))
          {
            item.SetPath(progressTrackingFile);
            item.ClearProperty("original_listitem_url");
            tag->m_streamDetails = streams;
          }
        }

        const auto beginFileState = [&videodatabase] {
          // If a preceding transaction could not be retired, do not reuse its authority.
          if (videodatabase.InTransaction())
            return false;
          videodatabase.BeginTransaction();
          return videodatabase.InTransaction();
        };
        const auto finishFileState = [&videodatabase](bool prepared) {
          if (prepared)
            return videodatabase.CommitPlaybackStateTransaction();
          if (videodatabase.InTransaction())
            videodatabase.RollbackTransaction();
          return false;
        };

        bool updateListing = false;
        // No resume & watched status for livetv
        if (!item.IsLiveTV())
        {
          if (updatePlayCount)
          {
            // no watched for not yet finished pvr recordings
            if (!item.IsInProgressPVRRecording())
            {
              CLog::Log(LOGDEBUG, "{} - Marking video item {} as watched", __FUNCTION__,
                        redactPath);

              // consider this item as played
              const auto preparedFile = videodatabase.PreparePlayCountFile(item);
              const bool admitted = preparedFile && beginFileState();
              CDateTime newLastPlayed;
              if (admitted)
                newLastPlayed = videodatabase.IncrementPlayCount(item, &*preparedFile);
              const bool committed = admitted && finishFileState(newLastPlayed.IsValid());
              if (!committed)
              {
                CLog::LogF(LOGERROR, "Unable to commit watched state");
              }
              else
              {
                item.SetOverlayImage(CGUIListItem::ICON_OVERLAY_WATCHED);
                updateListing = true;

                if (item.HasVideoInfoTag())
                {
                  if (item.GetVideoInfoTag()->IncrementPlayCount())
                    item.SetProperty("playcount_incremented", CVariant{true});

                  item.GetVideoInfoTag()->m_lastPlayed = newLastPlayed;

                  CVariant data;
                  data["id"] = item.GetVideoInfoTag()->m_iDbId;
                  data["type"] = item.GetVideoInfoTag()->m_type;
                  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::VideoLibrary,
                                                                     "OnUpdate", data);
                }
              }
            }
          }
          else
          {
            const auto preparedFile = videodatabase.PreparePlayCountFile(item);
            const bool admitted = preparedFile && beginFileState();
            CDateTime newLastPlayed;
            if (admitted)
              newLastPlayed = videodatabase.UpdateLastPlayed(item, &*preparedFile);
            const bool committed = admitted && finishFileState(newLastPlayed.IsValid());
            if (!committed)
            {
              CLog::LogF(LOGERROR, "Unable to commit last-played state");
            }
            else if (item.HasVideoInfoTag())
              item.GetVideoInfoTag()->m_lastPlayed = newLastPlayed;
          }

          if (!item.HasVideoInfoTag() ||
              item.GetVideoInfoTag()->GetResumePoint().timeInSeconds != bookmark.timeInSeconds)
          {
            const bool clearResume = bookmark.timeInSeconds <= 0.0;
            const auto preparedFile = clearResume
                                          ? std::nullopt
                                          : videodatabase.PreparePlaybackFile(progressTrackingFile);
            const bool admitted = (clearResume || preparedFile) &&
                                  beginFileState();
            bool success{false};
            if (admitted)
            {
              if (bookmark.timeInSeconds <= 0.0)
                success = videodatabase.ClearBookMarksOfFile(progressTrackingFile, CBookmark::RESUME);
              else
                success = videodatabase.AddBookMarkToFile(progressTrackingFile, bookmark,
                                                          CBookmark::RESUME, &*preparedFile);
            }
            success = admitted && finishFileState(success);
            resumePersisted = success;
            if (!success)
              CLog::LogF(LOGERROR, "Unable to commit resume state");

            if (item.HasVideoInfoTag() && success)
              item.GetVideoInfoTag()->SetResumePoint(bookmark);

            // UPnP announce resume point changes to clients
            // however not if playcount is modified as that already announces
            if (success && item.HasVideoInfoTag() && !updatePlayCount)
            {
              CVariant data;
              data["id"] = item.GetVideoInfoTag()->m_iDbId;
              data["type"] = item.GetVideoInfoTag()->m_type;
              CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::VideoLibrary,
                                                                 "OnUpdate", data);
            }

            updateListing |= success;
          }
        }

        if (item.HasVideoInfoTag() && item.GetVideoInfoTag()->HasStreamDetails() &&
            !item.IsLiveTV())
        {
          CFileItem dbItem(item);

          // Check whether the item's db streamdetails need updating
          if (!videodatabase.GetStreamDetails(dbItem) ||
              (dbItem.GetVideoInfoTag()->m_streamDetails !=
                   item.GetVideoInfoTag()->m_streamDetails &&
               dbItem.GetVideoInfoTag()->m_streamDetails.ShouldUpdateWithNewDetails(
                   item.GetVideoInfoTag()->m_streamDetails)))
          {
            const auto preparedFile = videodatabase.PreparePlaybackFile(progressTrackingFile);
            const bool admitted = preparedFile && beginFileState();
            const bool prepared = admitted &&
                videodatabase.SetStreamDetailsForFile(item.GetVideoInfoTag()->m_streamDetails,
                                                     progressTrackingFile, &*preparedFile);
            if (admitted && finishFileState(prepared))
            {
              updateListing = true;
            }
            else
            {
              CLog::LogF(LOGERROR, "Unable to commit stream details");
            }
          }
        }

        // See if idFile of library item needs updating
        const CVideoInfoTag* tag{item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr};

        const bool updateNeeded{
            [&item, &tag]
            {
              if (!tag || tag->m_iFileId < 0)
                return false; // No tag or file to update
              if (tag->m_iDbId < 0 && item.GetVideoContentType() != VideoDbContentType::UNKNOWN)
                return false; // No video db item to update
              if (URIUtils::IsBlurayPath(item.GetDynPath()) &&
                  !URIUtils::IsStack(tag->m_strFileNameAndPath) &&
                  tag->m_strFileNameAndPath != item.GetDynPath())
                return true; // Bluray path to update
              if (item.GetProperty("new_playlist_path").asBoolean(false))
                return true; // Bluray playlist replaced by user selection
              if (item.GetProperty("new_stack_path").asBoolean(false))
                return true; // Stack path to update
              return false;
            }()};

        int replacedFileId{-1};
        if (updateNeeded)
        {
          const bool admitted = beginFileState();
          // tag->m_iFileId contains the idFile originally played and may be different to the idFile
          // in the movie table entry if it's a non-default video version
          const int oldFileId{tag->m_iFileId};
          int newFileId{-1};
          if (admitted)
          {
            newFileId = videodatabase.SetFileForMedia(
                progressTrackingFile, item.GetVideoContentType(), tag->m_iDbId,
                CVideoDatabase::FileRecord{.m_idFile = oldFileId,
                                           .m_playCount = tag->GetPlayCount(),
                                           .m_lastPlayed = tag->m_lastPlayed,
                                           .m_dateAdded = tag->m_dateAdded});
          }
          if (admitted && finishFileState(newFileId > 0))
          {
            item.GetVideoInfoTag()->m_iFileId = newFileId;
            if (newFileId != oldFileId)
            {
              CLog::LogF(LOGDEBUG, "{} {} now uses file {} ({}) instead of file {}", tag->m_type,
                         tag->m_iDbId, newFileId, redactPath, oldFileId);
              replacedFileId = oldFileId;
              updateListing = true;
            }
          }
          else
          {
            CLog::LogF(LOGERROR, "Unable to commit replacement file identity");
          }
        }

        if (updateListing)
        {
          {
            const KODI::UTILS::CAUSAL::DatabaseOperationSpan span(
                KODI::UTILS::CAUSAL::DatabaseOperation::VIDEO_CACHE_INVALIDATION);
            CUtil::DeleteVideoDatabaseDirectoryCache();
          }
          CFileItemPtr msgItem(new CFileItem(item));
          if (item.HasProperty("original_listitem_url"))
            msgItem->SetPath(item.GetProperty("original_listitem_url").asString());
          if (replacedFileId > 0)
            msgItem->SetProperty("replaced_file_id", replacedFileId);

          // This is a broadcast, not a message from the active window. In particular, the
          // persistence worker must not read the application-owned window history deque.
          if (auto* gui = CServiceBroker::GetGUI())
          {
            CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0, msgItem);
            gui->GetWindowManager().SendThreadMessage(message);
          }

          // Widgets reload on the announcement, which must follow the file change
          if (replacedFileId > 0)
            CVideoDatabase::AnnounceUpdate(tag->m_type, tag->m_iDbId);
        }

        CLog::LogF(LOGDEBUG, "Finished saving file state for video item {} (listing update {})",
                   redactPath, updateListing ? "sent" : "not needed");

        videodatabase.Close();
      }
    }

    if (MUSIC::IsAudio(item))
    {
      std::string redactPath = CURL::GetRedacted(progressTrackingFile);
      CLog::Log(LOGDEBUG, "{} - Saving file state for audio item {}", __FUNCTION__, redactPath);

      CMusicDatabase musicdatabase;
      if (!musicdatabase.Open())
      {
        resumePersisted = false;
        CLog::LogF(LOGWARNING, "Unable to open music database. Can not save file state!");
      }
      else
      {
        bool updated{false};
        if (updatePlayCount)
        {
          // consider this item as played
          CLog::LogF(LOGDEBUG, "Marking audio item {} as listened", redactPath);
          musicdatabase.IncrementPlayCount(item);
          updated = true;
        }

        if (MUSIC::IsAudioBook(item) && item.GetEndOffset() > 0) // Audio file with chapters
        {
          int bookmarkMs;
          if (bookmark.timeInSeconds > 0.0)
            bookmarkMs = static_cast<int>(item.GetStartOffset() +
                                          CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds));
          else
            bookmarkMs = 0; // bookmarkMs of <= 0 clears the bookmark

          CLog::LogF(LOGDEBUG, "Setting resume point at {} for audio item {}", bookmarkMs,
                     redactPath);
          musicdatabase.SetResumeBookmarkForAudioBook(item, bookmarkMs);
          updated = true;
        }

        musicdatabase.Close();

        // UPnP announce resume point changes to clients
        // however not if playcount is modified as that already announces
        if (updated && MUSIC::IsMusicDb(item))
        {
          CVariant data;
          data["id"] = item.GetMusicInfoTag()->GetDatabaseId();
          data["type"] = item.GetMusicInfoTag()->GetType();
          CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::AudioLibrary, "OnUpdate",
                                                             data);
        }
      }
    }
  }
  return resumePersisted;
}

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
#include "video/VideoLibraryQueue.h"

#include <atomic>
#include <cmath>
#include <limits>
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

void CSaveFileState::ClearPendingResumes()
{
  std::unique_lock lock(g_pendingResumeMutex);
  g_pendingResume.clear();
  // Keep generation allocation monotonic across profile transitions.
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

bool CSaveFileState::DoWork(CFileItem& item, CBookmark& bookmark, bool updatePlayCount,
                            uint64_t pendingGeneration)
{
  const std::string progressTrackingFile{GetProgressTrackingFile(item)};
  bool resumePersisted{true};
  const auto retireResume = [&](bool persisted) {
    if (pendingGeneration != 0)
      CompletePendingResume(progressTrackingFile, pendingGeneration, persisted);
  };

  if (!progressTrackingFile.empty())
  {
#ifdef HAS_UPNP
    // checks if UPnP server of this file is available and supports updating
    if (URIUtils::IsUPnP(progressTrackingFile)
        && UPNP::CUPnP::SaveFileState(item, bookmark, updatePlayCount))
    {
      retireResume(true);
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
        int replacedFileId{-1};
        // No resume & watched status for livetv
        if (!item.IsLiveTV())
        {
          const auto progress = videodatabase.SavePlaybackProgress(
              item, progressTrackingFile, bookmark, updatePlayCount);
          // Relinquish this exact overlay before clients can observe the committed state.
          // The caller still retires it on exceptional exits; duplicate completion is harmless.
          retireResume(progress.has_value());
          if (!progress)
          {
            CLog::LogF(LOGERROR, "Unable to commit playback progress");
            return false;
          }

          const bool watched = updatePlayCount && progress->playCount.has_value();
          if (watched)
            item.SetOverlayImage(CGUIListItem::ICON_OVERLAY_WATCHED);
          replacedFileId = progress->replacedFileId;
          updateListing = watched || progress->resumeChanged || replacedFileId > 0;
          if (item.HasVideoInfoTag())
          {
            auto* tag = item.GetVideoInfoTag();
            if (item.IsStack())
              tag->m_iFileId = progress->fileId;
            CVariant data;
            if (progress->playCount)
            {
              const int oldCount = tag->GetPlayCount();
              if (watched && oldCount != *progress->playCount)
                item.SetProperty("playcount_incremented", CVariant{true});
              tag->SetPlayCount(*progress->playCount);
              tag->m_lastPlayed = progress->lastPlayed;
              if (oldCount != *progress->playCount)
                data["playcount"] = *progress->playCount;
            }
            tag->SetResumePoint(bookmark);
            // Retain both the existing explicit id/type payload and library-item payload.
            // Neither is emitted until the joined progress transaction is durable.
            if (watched || progress->resumeChanged)
            {
              data["id"] = tag->m_iDbId;
              data["type"] = tag->m_type;
            }
            if (auto manager = CServiceBroker::GetAnnouncementManager(); manager)
            {
              if (progress->playCount && tag->m_iDbId > 0)
              {
                if (CVideoLibraryQueue::GetInstance().IsScanningLibrary())
                  data["transaction"] = true;
                manager->Announce(ANNOUNCEMENT::VideoLibrary, "OnUpdate",
                                  std::make_shared<CFileItem>(item), data);
              }
              else if (watched || progress->resumeChanged)
                manager->Announce(ANNOUNCEMENT::VideoLibrary, "OnUpdate", data);
            }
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
              if (item.IsStack() || !tag || tag->m_iFileId < 0)
                return false; // Stack identity was resolved in the joined progress transaction.
              if (tag->m_iDbId < 0 && item.GetVideoContentType() != VideoDbContentType::UNKNOWN)
                return false; // No video db item to update
              if (URIUtils::IsBlurayPath(item.GetDynPath()) &&
                  !URIUtils::IsStack(tag->m_strFileNameAndPath) &&
                  tag->m_strFileNameAndPath != item.GetDynPath())
                return true; // Bluray path to update
              if (item.GetProperty("new_playlist_path").asBoolean(false))
                return true; // Bluray playlist replaced by user selection
              return false;
            }()};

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
        std::optional<int> bookmarkMs;
        if (MUSIC::IsAudioBook(item) && item.GetEndOffset() > 0)
        {
          // Validate before converting seconds or adding the chapter offset.
          const double time = bookmark.timeInSeconds;
          const auto offset = item.GetStartOffset();
          if (!std::isfinite(time) || offset < 0 ||
              (time > 0 && (offset > std::numeric_limits<int>::max() ||
                            time * 1000.0 > std::numeric_limits<int>::max() - offset)))
            return false;
          bookmarkMs = time > 0 ? static_cast<int>(offset + CUtil::ConvertSecsToMilliSecs(time)) : 0;
        }

        const auto progress = musicdatabase.SavePlaybackProgress(item, updatePlayCount, bookmarkMs);
        musicdatabase.Close();
        if (!progress)
        {
          CLog::LogF(LOGERROR, "Unable to commit audio playback progress");
          return false;
        }

        if ((progress->playCountChanged || progress->resumeChanged) && MUSIC::IsMusicDb(item) &&
            item.HasMusicInfoTag())
        {
          CVariant data;
          data["id"] = item.GetMusicInfoTag()->GetDatabaseId();
          data["type"] = item.GetMusicInfoTag()->GetType();
          if (auto manager = CServiceBroker::GetAnnouncementManager(); manager)
            manager->Announce(ANNOUNCEMENT::AudioLibrary, "OnUpdate", data);
        }
      }
    }
  }
  return resumePersisted;
}

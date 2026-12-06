/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationStackHelper.h"

#include "ApplicationWakeSignal.h"
#include "AppInboundProtocol.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "filesystem/Directory.h"
#include "filesystem/StackDirectory.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoUtils.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

using namespace XFILE;
using namespace std::chrono_literals;

void CApplicationStackHelper::Clear()
{
  std::unique_lock stackLock(m_critSection);
  const bool changed = !m_stackMap.empty() || !m_stackPaths.empty() ||
                       !m_originalStackItems.IsEmpty() || !m_oldStackPath.empty() ||
                       m_stackTotalTime != 0ms || m_currentStackPosition != 0 ||
                       m_knownStackParts != 0 || m_wasDiscStack || m_partFinished ||
                       m_seekingParts;
  m_currentStackPosition = 0;
  m_stackTotalTime = 0ms;
  m_knownStackParts = 0;
  m_stackPaths.clear();
  m_originalStackItems.Clear();
  m_oldStackPath.clear();
  ++m_stackPathGeneration;
  m_stackMap.clear();
  m_timelineDirty = false;
  m_wasDiscStack = false;
  m_partFinished = false;
  m_seekingParts = false;
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
}

void CApplicationStackHelper::NotifyGuiStateChanged() const
{
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

void CApplicationStackHelper::OnPlayBackStarted()
{
  m_partFinished = false;
  m_seekingParts = false;
}

bool CApplicationStackHelper::InitializeStack(const CFileItem& item)
{
  std::unique_lock stackLock(m_critSection);

  Clear();

  // Get a FileItem for each part of the stack
  // (note this just populates m_strPath of the FileItem)
  // Assumes item.GetDynPath() is the stack:// path
  CStackDirectory dir;
  CURL stackPath{item.GetDynPath()};
  if (!dir.GetDirectory(stackPath, m_originalStackItems) || m_originalStackItems.IsEmpty())
    return false;

  // Populate stack map
  // Key is the path of each part (derived from stack:// above)
  const auto stack{std::make_shared<CFileItem>(item)};
  for (int i = 0; const auto& file : m_originalStackItems)
  {
    const std::string& path{file->GetPath()};
    const auto& part{GetOrCreateStackPartInformation(path)};
    part->stackItem = stack;
    part->partNumber = i++;
    m_stackPaths.emplace_back(path);
    CLog::LogF(LOGDEBUG, "Populating stack with {} (part number {})", path, part->partNumber);
  }

  // Now see what times we have for each part
  CVideoDatabase db;
  std::vector<std::chrono::milliseconds> times;
  bool haveTimes{false};

  const auto profiles{CServiceBroker::GetSettingsComponent()->GetProfileManager()};
  const auto pending{GetPendingTimeline(profiles->GetDatabaseFolder(), item.GetDynPath())};
  if (pending)
  {
    times = pending->times;
    haveTimes = true;
    // Retry idempotently if this stack is closed before the earlier write completes.
    m_timelineDirty = true;
  }
  else if (db.Open())
    haveTimes = db.GetStackTimes(item.GetDynPath(), times);

  // Partial timelines are valid only for disc stacks with unresolved parts.
  if (haveTimes && (times.size() > static_cast<size_t>(m_originalStackItems.Size()) ||
                    (!IsPlayingDiscStack() &&
                     times.size() != static_cast<size_t>(m_originalStackItems.Size()))))
  {
    times.clear();
    haveTimes = false;
  }

  // Times from database, otherwise derive below as
  // fallback for a stack scanned before they were recorded
  const bool timesFromDatabase{haveTimes};

  // If no times and is a regular (file) stack then get times from files
  // Not possible for BD/DVD (folder) stacks due as the playlist/title not known yet
  if (!haveTimes && !IsPlayingDiscStack())
  {
    std::chrono::milliseconds totalTime{0ms};
    for (int i = 0; i < m_originalStackItems.Size(); ++i)
    {
      const auto& part{m_originalStackItems.Get(i)};
      const std::string& partPath{part->GetDynPath()};

      std::chrono::milliseconds partTime{0ms};
      if (URIUtils::IsBlurayPath(partPath))
      {
        CFileItemList parts;
        if (CDirectory::GetDirectory(partPath, parts, "", DIR_FLAG_DEFAULTS) && !parts.IsEmpty() &&
            parts[0]->HasVideoInfoTag())
          partTime = std::chrono::seconds{parts[0]->GetVideoInfoTag()->GetDuration()};
      }
      else if (int duration{0}; CDVDFileInfo::GetFileDuration(partPath, duration))
        partTime = std::chrono::milliseconds{duration};

      if (partTime <= 0ms)
      {
        Clear();
        CLog::LogF(LOGERROR, "Unable to get file duration from {}", partPath);
        return false;
      }
      totalTime += partTime;
      times.emplace_back(totalTime);
    }
    if (profiles->GetCurrentProfile().canWriteDatabases() && db.IsOpen() &&
        !db.SetStackTimes(item.GetDynPath(), times))
      CLog::LogF(LOGERROR, "Unable to persist measured stack times");
    haveTimes = true;
  }

  db.Close();

  // If now have times (saved or found above) then update stack items in stackmap
  if (haveTimes)
  {
    const std::chrono::milliseconds totalTime{times.back()};
    for (int i = 0; i < static_cast<int>(times.size()); ++i)
    {
      const auto& part{GetStackPartInformation(*m_originalStackItems.Get(i))};
      part->stackItem->SetEndOffset(times[i].count());
      part->endTime = times[i];
      part->startTime = i == 0 ? 0ms : times[i - 1];
      CLog::LogF(LOGDEBUG, "Stack part {} runs from {}ms to {}ms", i, part->startTime.count(),
                 times[i].count());
    }
    SetStackTotalTime(totalTime); // Set total time
    m_knownStackParts = static_cast<int>(times.size());
    CLog::LogF(LOGDEBUG, "Initialized stack with {} (known) parts and total time {}ms (times {})",
               m_knownStackParts, totalTime.count(),
               pending ? "pending persistence" :
               timesFromDatabase ? "from the database" : "derived from the parts");
  }

  // Remember if this was a disc stack
  m_wasDiscStack = HasDiscParts();

  stackLock.unlock();
  NotifyGuiStateChanged();
  return true;
}

bool CApplicationStackHelper::ProcessNextPartInBookmark(CFileItem& item, CBookmark& bookmark)
{
  std::unique_lock stackLock(m_critSection);

  if (std::optional<int> nextPart{KODI::VIDEO::UTILS::GetNextPartFromBookmark(bookmark)}; nextPart)
  {
    // This updates the FileItem with the next part in the stack
    item = SetStackPartAsCurrent(*nextPart);
    bookmark.timeInSeconds = 0.0;
    bookmark.playerState.clear();
    CLog::LogF(LOGDEBUG, "Next part in stack is {}", item.GetDynPath());
    return true;
  }
  return false;
}

static constexpr std::chrono::milliseconds STARTOFFSET_RESUME_MS{-1ms};

void CApplicationStackHelper::GetStackPartAndOptions(CFileItem& item,
                                                     CPlayerOptions& options,
                                                     bool restart)
{
  std::unique_lock stackLock(m_critSection);
  const int previousPosition = m_currentStackPosition;

  std::chrono::milliseconds start{0ms};
  bool updated{false};

  std::string path{item.GetDynPath()}; // stack:// path
  if (item.HasProperty("original_listitem_url") &&
      URIUtils::IsPlugin(item.GetProperty("original_listitem_url").asString()))
    path = item.GetProperty("original_listitem_url").asString();

  if (restart)
  {
    m_currentStackPosition = 0;
    options = {};
  }
  else
  {
    // If resume then find start time in bookmark
    start = std::chrono::milliseconds(item.GetStartOffset());
    if (start == STARTOFFSET_RESUME_MS)
    {
      CVideoDatabase db;
      if (db.Open())
      {
        CBookmark bookmark;
        if (db.GetResumeBookMark(path, bookmark))
        {
          updated = ProcessNextPartInBookmark(item, bookmark);
          start = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::duration<double>(bookmark.timeInSeconds));
          options.starttime = bookmark.timeInSeconds;
          options.state = bookmark.playerState;
          item.SetStartOffset(STARTOFFSET_RESUME);
        }
        db.Close();
      }
    }
  }

  // Find stack part at this absolute time
  if (!updated)
  {
    m_currentStackPosition = GetStackPartNumberAtTime(start);
    item = *m_originalStackItems.Get(m_currentStackPosition);
    options.starttime =
        std::chrono::duration<double>(start - GetStackPartStartTime(m_currentStackPosition))
            .count(); // Relative time in seconds
  }

  CLog::LogF(LOGDEBUG, "Returning stack part {} ({}) with start time {}ms", m_currentStackPosition,
             item.GetDynPath(), static_cast<int>(options.starttime * 1000));

  options.fullscreen =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreenOnMovieStart &&
      !CMediaSettings::GetInstance().DoesMediaStartWindowed();
  const bool changed = previousPosition != m_currentStackPosition;
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
}

CApplicationStackHelper::Timeline CApplicationStackHelper::CaptureDiscStackTimeline(
    const CFileItem& playedFile)
{
  std::unique_lock stackLock(m_critSection);
  const auto part{GetStackPartInformation(playedFile)};
  if (!m_wasDiscStack || !part || part->partNumber != m_currentStackPosition)
    return {};

  std::vector<std::chrono::milliseconds> times;
  std::chrono::milliseconds previous{0ms};
  for (const auto& path : m_stackPaths)
  {
    const auto info{GetStackPartInformation(path)};
    if (!info || info->startTime != previous || info->endTime <= previous)
      break;
    previous = info->endTime;
    times.emplace_back(previous);
  }

  // Blu-ray supplies exact offsets during playlist selection. DVD may initially supply no
  // duration. Only extend a contiguous prefix, never invent timing for skipped discs.
  bool changed{false};
  if (part->partNumber == static_cast<int>(times.size()) &&
      part->partNumber < m_knownStackParts && playedFile.HasVideoInfoTag() &&
      !playedFile.GetProperty("no_main_title").asBoolean(false))
  {
    const auto duration{playedFile.GetVideoInfoTag()->m_streamDetails.GetVideoDuration() * 1000ms};
    if (duration > 0ms &&
        previous.count() <= std::numeric_limits<int64_t>::max() - duration.count())
    {
      part->startTime = previous;
      part->endTime = previous + duration;
      times.emplace_back(part->endTime);
      m_stackTotalTime = part->endTime;
      part->stackItem->SetEndOffset(part->endTime.count());
      m_timelineDirty = true;
      changed = true;
    }
  }

  Timeline snapshot;
  if (m_timelineDirty && !times.empty())
    snapshot = std::make_shared<const DiscStackTimeline>(
        DiscStackTimeline{part->stackItem->GetDynPath(), std::move(times)});

  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
  return snapshot;
}

bool CApplicationStackHelper::PublishPendingTimeline(const std::string& databaseFolder,
                                                     const Timeline& timeline)
{
  if (!timeline || timeline->path.empty() || timeline->times.empty())
    return false;
  std::chrono::milliseconds previous{0ms};
  for (const auto end : timeline->times)
  {
    if (end <= previous)
      return false;
    previous = end;
  }
  std::unique_lock stackLock(m_critSection);
  const auto key{std::make_pair(databaseFolder, timeline->path)};
  // Existing FIFO lanes bound accepted work. Bound pre-admission overlay publication as well.
  if (!m_pendingTimelines.contains(key) && m_pendingTimelines.size() >= 256)
    return false;
  m_pendingTimelines.insert_or_assign(key, timeline);
  return true;
}

CApplicationStackHelper::Timeline CApplicationStackHelper::GetPendingTimeline(
    const std::string& databaseFolder, const std::string& path) const
{
  std::unique_lock stackLock(m_critSection);
  const auto it{m_pendingTimelines.find({databaseFolder, path})};
  return it == m_pendingTimelines.end() ? Timeline{} : it->second;
}

void CApplicationStackHelper::ClearPendingTimelines()
{
  std::unique_lock stackLock(m_critSection);
  m_pendingTimelines.clear();
  m_closeProfileAuthority = std::make_shared<const CloseProfileAuthority>();
}

void CApplicationStackHelper::RetirePendingTimeline(const std::string& databaseFolder,
                                                    const Timeline& timeline)
{
  if (!timeline)
    return;
  std::unique_lock stackLock(m_critSection);
  const auto it{m_pendingTimelines.find({databaseFolder, timeline->path})};
  if (it != m_pendingTimelines.end() && it->second == timeline)
    m_pendingTimelines.erase(it);
}

bool CApplicationStackHelper::GetNextPartBookmark(CBookmark& bookmark) const
{
  std::unique_lock stackLock(m_critSection);
  if (GetCurrentPartNumber() <= 0 || GetCurrentPartNumber() >= GetTotalPartNumbers())
    return false;

  // Capture the unresolved next part without holding the stack lock during persistence.
  bookmark = CBookmark{};
  bookmark.timeInSeconds = GetCurrentPartNumber();
  bookmark.totalTimeInSeconds = GetTotalPartNumbers();
  bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", GetCurrentPartNumber());
  return true;
}

bool CApplicationStackHelper::IsPlayingStack() const
{
  return !m_stackMap.empty();
}

bool CApplicationStackHelper::IsPlayingDiscStack() const
{
  return !m_stackMap.empty() && !IsPlayingRegularStack();
}

bool CApplicationStackHelper::IsPlayingRegularStack() const
{
  return !m_stackMap.empty() && !HasDiscParts();
}

bool CApplicationStackHelper::IsPlayingResolvedDiscStack() const
{
  if (m_stackMap.empty() || !m_wasDiscStack)
    return false;

  for (int i = 0; i <= m_currentStackPosition; ++i)
  {
    const std::string path{m_stackPaths[i]};
    if (URIUtils::IsDiscImage(path) || URIUtils::IsDVDFile(path) || URIUtils::IsBDFile(path))
      return false; // Stack part not resolved
  }

  // All parts of stack up to the current have been resolved
  return true;
}

bool CApplicationStackHelper::HasDiscParts() const
{
  return std::ranges::any_of(m_stackPaths,
                             [](const std::string& path) {
                               return URIUtils::IsDiscImage(path) || URIUtils::IsDVDFile(path) ||
                                      URIUtils::IsBDFile(path);
                             });
}

bool CApplicationStackHelper::HasNextStackPartFileItem() const
{
  return m_currentStackPosition < static_cast<int>(m_stackMap.size()) - 1;
}

bool CApplicationStackHelper::IsPlayingLastStackPart() const
{
  return m_currentStackPosition == static_cast<int>(m_stackMap.size()) - 1;
}

CFileItem& CApplicationStackHelper::SetNextStackPartAsCurrent()
{
  std::unique_lock stackLock(m_critSection);

  ++m_currentStackPosition;
  stackLock.unlock();
  NotifyGuiStateChanged();
  return GetCurrentStackPart();
}

CFileItem& CApplicationStackHelper::SetStackPartAsCurrent(int partNumber)
{
  std::unique_lock stackLock(m_critSection);

  const bool changed = m_currentStackPosition != partNumber;
  m_currentStackPosition = partNumber;
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
  return GetCurrentStackPart();
}

CFileItem& CApplicationStackHelper::GetCurrentStackPart() const
{
  return *m_originalStackItems.Get(m_currentStackPosition);
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartEndTime(int partNumber) const
{
  if (partNumber >= 0 && partNumber < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[partNumber])}; part)
      return part->endTime;
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartStartTime(int partNumber) const
{
  if (partNumber >= 0 && partNumber < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[partNumber])}; part)
      return part->startTime;
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetCurrentStackPartStartTime() const
{
  if (m_currentStackPosition < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[m_currentStackPosition])}; part)
      return part->startTime;
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackTotalTime() const
{
  return m_stackTotalTime;
}

int CApplicationStackHelper::GetStackPartNumberAtTime(std::chrono::milliseconds msecs) const
{
  std::unique_lock stackLock(m_critSection);
  std::chrono::milliseconds previous{0ms};
  if (msecs > 0ms)
  {
    for (int i = 0; i < m_knownStackParts; ++i)
    {
      const auto startTime{GetStackPartStartTime(i)};
      const auto endTime{GetStackPartEndTime(i)};
      if (startTime != previous || endTime <= previous)
        break; // No absolute seek authority beyond an unmeasured part.
      if (msecs >= startTime && msecs < endTime)
        return i;
      previous = endTime;
    }
  }
  return 0;
}

std::shared_ptr<const CFileItem> CApplicationStackHelper::GetStack(const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->stackItem;
  return nullptr;
}

bool CApplicationStackHelper::IsInStack(const CFileItem& item) const
{
  auto it{m_stackMap.find(item.GetPath())};
  if (it == m_stackMap.end())
    it = m_stackMap.find(item.GetDynPath());
  return it != m_stackMap.end() && it->second != nullptr;
}

int CApplicationStackHelper::GetStackPartNumber(const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->partNumber;
  return 0;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartStartTime(
    const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->startTime;
  return 0ms;
}

CApplicationStackHelper::StackFileIdentity CApplicationStackHelper::CaptureStackFileIdentity(
    const CFileItem& item, CFileItem& snapshot) const
{
  std::unique_lock stackLock(m_critSection);
  const auto part{GetStackPartInformation(item)};
  if (!part || !part->stackItem)
    return {};
  snapshot = *part->stackItem;
  return {part->stackItem, m_stackPathGeneration, m_oldStackPath};
}

std::shared_ptr<const CPlaybackCloseContext> CApplicationStackHelper::CapturePlaybackCloseContext(
    const CFileItem& file) const
{
  std::unique_lock stackLock(m_critSection);
  if (m_wasDiscStack)
    return {}; // Disc playlist paths and durations remain mutable during playback.

  CPlaybackCloseContext context;
  context.profile = m_closeProfileAuthority;
  if (!m_stackMap.empty())
  {
    const auto part{GetStackPartInformation(file)};
    if (!part || !part->stackItem || part->partNumber != m_currentStackPosition)
      return {}; // Unresolved or inconsistent stack membership is not authority.
    context.identity = {part->stackItem, m_stackPathGeneration, m_oldStackPath};
    context.stackSnapshot = std::make_shared<const CFileItem>(*part->stackItem);
    context.start = part->startTime;
    context.total = m_stackTotalTime;
    context.part = part->partNumber;
  }
  return std::make_shared<const CPlaybackCloseContext>(std::move(context));
}

CApplicationStackHelper::PreparedClose CApplicationStackHelper::PreparePlaybackClose(
    const CPlaybackCloseContext* context,
    const CFileItem& file,
    CFileItem& snapshot,
    CBookmark& bookmark,
    bool finished)
{
  std::unique_lock stackLock(m_critSection);
  if (context && context->profile != m_closeProfileAuthority)
    return {CloseDisposition::RETIRED, {}};
  if (context)
  {
    if (!context->stackSnapshot)
      return {}; // Explicitly ordinary playback, regardless of the successor stack.

    const auto part{GetStackPartInformation(file)};
    const bool sameStack{part && part->stackItem == context->identity.stackItem &&
                         m_stackPathGeneration == context->identity.pathGeneration};
    snapshot = sameStack ? *part->stackItem : *context->stackSnapshot;
    if (sameStack && part->partNumber == context->part &&
        m_currentStackPosition == context->part)
      m_partFinished = finished;
    bookmark.timeInSeconds += std::chrono::duration<double>(context->start).count();
    bookmark.totalTimeInSeconds = std::chrono::duration<double>(context->total).count();
    return {CloseDisposition::PREPARED, context->identity};
  }
  // Legacy callers, including disc navigation, retain the existing contract.
  if (m_wasDiscStack)
    return {CloseDisposition::LEGACY_DISC, {}};
  const auto part{GetStackPartInformation(file)};
  if (!part || !part->stackItem)
    return {};
  snapshot = *part->stackItem;
  m_partFinished = finished;
  bookmark.timeInSeconds += std::chrono::duration<double>(part->startTime).count();
  bookmark.totalTimeInSeconds = std::chrono::duration<double>(m_stackTotalTime).count();
  return {CloseDisposition::PREPARED,
          {part->stackItem, m_stackPathGeneration, m_oldStackPath}};
}

bool CApplicationStackHelper::SetStackFileIds(const StackFileIdentity& identity, int fileId)
{
  if (!identity.stackItem || fileId <= 0)
    return false;

  std::unique_lock stackLock(m_critSection);
  if (identity.pathGeneration != m_stackPathGeneration || m_stackMap.empty())
    return false;
  const auto& item{m_stackMap.begin()->second->stackItem};
  if (item != identity.stackItem)
    return false;
  item->GetVideoInfoTag()->m_iFileId = fileId;
  return true;
}

void CApplicationStackHelper::SetStackPartStreamDetails(const CFileItem& item)
{
  std::unique_lock stackLock(m_critSection);

  if (const auto part{GetStackPartInformation(item)}; part)
  {
    CVideoInfoTag* tag{part->stackItem->GetVideoInfoTag()};
    if (tag && item.HasVideoInfoTag())
      tag->m_streamDetails = item.GetVideoInfoTag()->m_streamDetails;
  }
}

void CApplicationStackHelper::SetStackPartStartTime(const CFileItem& item,
                                                    std::chrono::milliseconds startTime) const
{
  std::unique_lock stackLock(m_critSection);

  if (const auto part{GetStackPartInformation(item)}; part)
  {
    const bool changed = part->startTime != startTime;
    part->startTime = startTime;
    if (changed)
      m_timelineDirty = true;
    stackLock.unlock();
    if (changed)
      NotifyGuiStateChanged();
  }
}

void CApplicationStackHelper::SetStackDynPaths(const std::string& newPath)
{
  std::unique_lock stackLock(m_critSection);
  if (m_stackMap.empty() || m_stackMap.begin()->second->stackItem->GetDynPath() == newPath)
    return;
  ++m_stackPathGeneration;
  for (const auto& stackMapItem : m_stackMap | std::views::values)
    stackMapItem->stackItem->SetDynPath(newPath);
}

void CApplicationStackHelper::SetStackPartPath(const CFileItem& item)
{
  std::unique_lock stackLock(m_critSection);

  if (m_stackMap.empty())
    return;

  // Get the current stack:// path and separate into individual paths
  std::vector<std::string> paths{};
  std::string stackedPath{m_stackMap.begin()->second->stackItem->GetDynPath()};
  CStackDirectory::GetPaths(stackedPath, paths);

  // Find the stack part to update
  auto it{std::ranges::find(paths, item.GetPath())};
  if (it == paths.end())
  {
    CLog::LogF(LOGERROR, "Item {} not found in stack {}", item.GetPath(), stackedPath);
    return;
  }
  const int partNumber{static_cast<int>(std::ranges::distance(paths.begin(), it))};

  const std::string& newPath{item.GetDynPath()};
  const std::string oldPath{m_stackPaths[partNumber]};
  if (newPath == oldPath)
    return;
  if (m_stackMap.contains(newPath))
    return; // Do not collapse two distinct parts into one map entry.

  // Save current (old) stack:// path
  m_oldStackPath = stackedPath;

  // Update the stack map with the new path for this part
  // Update the key (the path) in the map
  auto node{m_stackMap.extract(oldPath)};
  node.key() = newPath;
  node.mapped()->stackItem->SetPath(newPath);
  m_stackMap.insert(std::move(node));

  // Update stack paths and file item
  m_stackPaths[partNumber] = newPath;
  m_originalStackItems[partNumber]->SetPath(newPath);

  // Generate new stack:// path
  paths[partNumber] = newPath;
  CStackDirectory::ConstructStackPath(paths, stackedPath);
  SetStackDynPaths(stackedPath);
  m_timelineDirty = true;
  stackLock.unlock();
  NotifyGuiStateChanged();
}

std::string CApplicationStackHelper::GetStackDynPath() const
{
  return !m_stackMap.empty() ? m_stackMap.begin()->second->stackItem->GetDynPath() : std::string{};
}

std::string CApplicationStackHelper::GetOldStackDynPath() const
{
  return m_oldStackPath;
}

void CApplicationStackHelper::SetStackTotalTime(const std::chrono::milliseconds totalTime)
{
  std::unique_lock stackLock(m_critSection);

  const bool changed = m_stackTotalTime != totalTime;
  m_stackTotalTime = totalTime;
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
}

void CApplicationStackHelper::SetStackPartOffsets(const CFileItem& item,
                                                  const std::chrono::milliseconds startOffset,
                                                  const std::chrono::milliseconds endOffset) const
{
  std::unique_lock stackLock(m_critSection);

  if (const auto it{m_stackMap.find(item.GetPath())}; it != m_stackMap.end())
  {
    auto stackItem{it->second->stackItem};
    const bool changed = it->second->startTime != startOffset ||
                         it->second->endTime != endOffset;
    it->second->startTime = startOffset;
    it->second->endTime = endOffset;
    if (changed)
      m_timelineDirty = true;
    stackItem->SetStartOffset(startOffset.count());
    stackItem->SetEndOffset(endOffset.count());
    stackLock.unlock();
    if (changed)
      NotifyGuiStateChanged();
  }
}

void CApplicationStackHelper::IncreaseKnownStackParts()
{
  std::unique_lock stackLock(m_critSection);

  m_knownStackParts += 1;
  m_oldStackPath.clear();
  stackLock.unlock();
  NotifyGuiStateChanged();
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetOrCreateStackPartInformation(const std::string& key)
{
  if (!m_stackMap.contains(key))
    m_stackMap[key] = std::make_shared<StackPartInformation>();
  return m_stackMap[key];
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetStackPartInformation(const std::string& key) const
{
  if (const auto it{m_stackMap.find(key)}; it != m_stackMap.end())
    return it->second;
  return nullptr;
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetStackPartInformation(const CFileItem& item) const
{
  auto it{m_stackMap.find(item.GetPath())};
  if (it == m_stackMap.end())
    it = m_stackMap.find(item.GetDynPath());

  return (it != m_stackMap.end() && it->second) ? it->second : nullptr;
}

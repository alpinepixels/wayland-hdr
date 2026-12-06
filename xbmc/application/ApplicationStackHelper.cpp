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
#include "video/VideoInfoTag.h"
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
  const bool changed = ClearStackLocked();
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
}

bool CApplicationStackHelper::ClearStackLocked()
{
  const bool changed = !m_stackMap.empty() || !m_stackPaths.empty() ||
                       !m_originalStackItems->IsEmpty() || !m_oldStackPath.empty() ||
                       m_stackTotalTime != 0ms || m_currentStackPosition != 0 ||
                       m_knownStackParts != 0 || m_wasDiscStack || m_partFinished ||
                       m_seekingParts;
  m_discMutationContext.reset();
  if (m_discCloseLease)
  {
    m_discCloseLease->retired = std::make_unique<DiscCloseState>(CaptureDiscCloseState());
    m_discCloseLease.reset();
  }
  m_currentStackPosition = 0;
  m_stackTotalTime = 0ms;
  m_knownStackParts = 0;
  m_stackPaths.clear();
  m_originalStackItems->Clear();
  m_oldStackPath.clear();
  ++m_stackPathGeneration;
  m_stackMap.clear();
  m_timelineDirty = false;
  m_wasDiscStack = false;
  m_partFinished = false;
  m_seekingParts = false;
  return changed;
}

std::unique_ptr<CApplicationStackHelper> CApplicationStackHelper::BeginPreparation()
{
  auto prepared = std::make_unique<CApplicationStackHelper>();
  std::unique_lock stackLock(m_critSection);
  prepared->m_preparationOwner = this;
  prepared->m_closeProfileAuthority = m_closeProfileAuthority;
  prepared->m_preparationAuthority = std::make_shared<const PreparationAuthority>();
  m_latestPreparation = prepared->m_preparationAuthority;
  return prepared;
}

void CApplicationStackHelper::SupersedePreparation()
{
  std::unique_lock stackLock(m_critSection);
  m_latestPreparation.reset();
}

bool CApplicationStackHelper::PromotePreparation(CApplicationStackHelper& prepared)
{
  // Preparation is owned exclusively by the calling application operation. No worker
  // may consume it before this handoff. Pending durable intents remain with this helper.
  std::unique_lock stackLock(m_critSection);
  if (prepared.m_preparationOwner != this || !prepared.m_preparationAuthority ||
      m_latestPreparation.lock() != prepared.m_preparationAuthority ||
      prepared.m_closeProfileAuthority != m_closeProfileAuthority ||
      prepared.m_discCloseLease)
    return false;

  const bool changed = ClearStackLocked() || !prepared.m_stackMap.empty();
  m_stackMap = std::move(prepared.m_stackMap);
  m_stackPaths = std::move(prepared.m_stackPaths);
  m_originalStackItems.swap(prepared.m_originalStackItems);
  m_stackTotalTime = prepared.m_stackTotalTime;
  m_currentStackPosition = prepared.m_currentStackPosition;
  m_knownStackParts = prepared.m_knownStackParts;
  m_oldStackPath = std::move(prepared.m_oldStackPath);
  m_timelineDirty = prepared.m_timelineDirty;
  m_wasDiscStack = prepared.m_wasDiscStack;
  m_partFinished = prepared.m_partFinished;
  m_seekingParts = prepared.m_seekingParts;
  m_latestPreparation.reset();
  prepared.m_preparationAuthority.reset();
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
  return true;
}

void CApplicationStackHelper::NotifyGuiStateChanged() const
{
  if (m_preparationOwner)
    return;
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
  if (!dir.GetDirectory(stackPath, *m_originalStackItems) || m_originalStackItems->IsEmpty())
    return false;

  // Populate stack map
  // Key is the path of each part (derived from stack:// above)
  const auto stack{std::make_shared<CFileItem>(item)};
  for (int i = 0; const auto& file : *m_originalStackItems)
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
  if (haveTimes && (times.size() > static_cast<size_t>(m_originalStackItems->Size()) ||
                    (!IsPlayingDiscStack() &&
                     times.size() != static_cast<size_t>(m_originalStackItems->Size()))))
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
    for (int i = 0; i < m_originalStackItems->Size(); ++i)
    {
      const auto& part{m_originalStackItems->Get(i)};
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
      const auto& part{GetStackPartInformation(*m_originalStackItems->Get(i))};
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
    item = *m_originalStackItems->Get(m_currentStackPosition);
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

CApplicationStackHelper::DiscCloseState CApplicationStackHelper::CaptureDiscCloseState() const
{
  return {m_stackMap, m_stackPaths, m_stackTotalTime, m_currentStackPosition,
          m_knownStackParts, m_oldStackPath, m_stackPathGeneration, m_timelineDirty,
          m_partFinished, m_seekingParts};
}

void CApplicationStackHelper::ApplyDiscCloseState(const DiscCloseState& state)
{
  // The part objects are shared with the live map. Only scalar close results need publication.
  m_stackTotalTime = state.m_stackTotalTime;
  m_timelineDirty = state.m_timelineDirty;
  m_partFinished = state.m_partFinished;
}

CApplicationStackHelper::Timeline CApplicationStackHelper::CaptureDiscStackTimeline(
    const CFileItem& playedFile)
{
  std::unique_lock stackLock(m_critSection);
  const auto part{GetStackPartInformation(playedFile)};
  if (!m_wasDiscStack || !part || part->partNumber != m_currentStackPosition)
    return {};
  bool changed{false};
  auto state = CaptureDiscCloseState();
  auto timeline = CaptureDiscTimeline(state, part, playedFile, changed);
  ApplyDiscCloseState(state);
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
  return timeline;
}

CApplicationStackHelper::Timeline CApplicationStackHelper::CaptureDiscTimeline(
    DiscCloseState& state,
    const std::shared_ptr<StackPartInformation>& part,
    const CFileItem& file,
    bool& changed)
{
  std::vector<std::chrono::milliseconds> times;
  std::chrono::milliseconds previous{0ms};
  for (const auto& path : state.m_stackPaths)
  {
    const auto it{state.m_stackMap.find(path)};
    const auto info{it == state.m_stackMap.end() ? nullptr : it->second};
    if (!info || info->startTime != previous || info->endTime <= previous)
      break;
    previous = info->endTime;
    times.emplace_back(previous);
  }

  // Blu-ray supplies exact offsets during playlist selection. DVD may initially supply no
  // duration. Only extend a contiguous prefix, never invent timing for skipped discs.
  if (part->partNumber == static_cast<int>(times.size()) &&
      part->partNumber < state.m_knownStackParts && file.HasVideoInfoTag() &&
      !file.GetProperty("no_main_title").asBoolean(false))
  {
    const auto duration{file.GetVideoInfoTag()->m_streamDetails.GetVideoDuration() * 1000ms};
    if (duration > 0ms &&
        previous.count() <= std::numeric_limits<int64_t>::max() - duration.count())
    {
      part->startTime = previous;
      part->endTime = previous + duration;
      times.emplace_back(part->endTime);
      state.m_stackTotalTime = part->endTime;
      part->stackItem->SetEndOffset(part->endTime.count());
      state.m_timelineDirty = true;
      changed = true;
    }
  }

  Timeline snapshot;
  if (state.m_timelineDirty && !times.empty())
    snapshot = std::make_shared<const DiscStackTimeline>(
        DiscStackTimeline{part->stackItem->GetDynPath(), std::move(times)});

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
  if (m_preparationOwner)
    return m_preparationOwner->GetPendingTimeline(databaseFolder, path);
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
  return *m_originalStackItems->Get(m_currentStackPosition);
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
  if (m_preparationOwner)
    return {};
  CPlaybackCloseContext context;
  context.profile = m_closeProfileAuthority;
  if (!m_stackMap.empty())
  {
    const auto part{GetStackPartInformation(file)};
    if (!part || !part->stackItem || part->partNumber != m_currentStackPosition)
      return {}; // Unresolved or inconsistent stack membership is not authority.
    context.identity = {part->stackItem, m_stackPathGeneration, m_oldStackPath};
    if (m_wasDiscStack)
    {
      if (!m_discCloseLease)
        m_discCloseLease = std::make_shared<DiscCloseLease>();
      context.discLease = m_discCloseLease;
    }
    context.stackSnapshot = std::make_shared<const CFileItem>(*part->stackItem);
    context.start = part->startTime;
    context.total = m_stackTotalTime;
    context.part = part->partNumber;
  }
  auto captured = std::make_shared<const CPlaybackCloseContext>(std::move(context));
  if (captured->discLease)
    m_discMutationContext = captured;
  return captured;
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
    if (context->discLease)
    {
      bool changed{false};
      if (context->discLease->retired)
        return PrepareDiscClose(*context->discLease->retired, context->part, file, snapshot,
                                bookmark, changed);
      if (context->discLease != m_discCloseLease)
        return {CloseDisposition::RETIRED, {}};
      auto state = CaptureDiscCloseState();
      auto result = PrepareDiscClose(state, context->part, file, snapshot, bookmark, changed);
      ApplyDiscCloseState(state);
      stackLock.unlock();
      if (changed)
        NotifyGuiStateChanged();
      return result;
    }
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
  // Legacy callers without a captured context retain their existing contract.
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

namespace
{
bool WithinPercentOfEnd(const CBookmark& bookmark, float ignorePercentAtEnd)
{
  return ignorePercentAtEnd > 0.0f &&
         (bookmark.totalTimeInSeconds - bookmark.timeInSeconds) <
             (static_cast<double>(ignorePercentAtEnd) * bookmark.totalTimeInSeconds / 100.0);
}
} // namespace

CApplicationStackHelper::PreparedClose CApplicationStackHelper::PrepareLegacyDiscClose(
    const CFileItem& file, CFileItem& snapshot, CBookmark& bookmark)
{
  std::unique_lock stackLock(m_critSection);
  const auto part{GetStackPartInformation(file)};
  if (!m_wasDiscStack || !part)
    return {};
  bool changed{false};
  auto state = CaptureDiscCloseState();
  auto result = PrepareDiscClose(state, part->partNumber, file, snapshot, bookmark, changed);
  ApplyDiscCloseState(state);
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
  return result;
}

CApplicationStackHelper::PreparedClose CApplicationStackHelper::PrepareDiscClose(
    DiscCloseState& state,
    int partNumber,
    const CFileItem& file,
    CFileItem& snapshot,
    CBookmark& bookmark,
    bool& changed)
{
  // Called with m_critSection held. Resolve by originating part number, not a successor path.
  if (partNumber < 0 || partNumber >= static_cast<int>(state.m_stackPaths.size()))
    return {CloseDisposition::RETIRED, {}};
  const auto it{state.m_stackMap.find(state.m_stackPaths[partNumber])};
  if (it == state.m_stackMap.end() || !it->second || !it->second->stackItem)
    return {CloseDisposition::RETIRED, {}};
  const auto& part{it->second};
  Timeline timeline;
  // A cross-part close cannot extend an unrelated current part's measured prefix.
  if (partNumber == state.m_currentStackPosition)
    timeline = CaptureDiscTimeline(state, part, file, changed);
  snapshot = *part->stackItem;
  const StackFileIdentity identity{part->stackItem, state.m_stackPathGeneration,
                                   partNumber == state.m_currentStackPosition
                                       ? state.m_oldStackPath : std::string{}};
  if (file.GetProperty("update_stream_details").asBoolean(false) && file.HasVideoInfoTag())
    snapshot.GetVideoInfoTag()->m_streamDetails = file.GetVideoInfoTag()->m_streamDetails;
  if (!identity.oldPath.empty())
  {
    snapshot.SetProperty("new_stack_path", true);
    snapshot.SetProperty("old_stack_path", identity.oldPath);
  }
  snapshot.GetVideoInfoTag()->m_streamDetails.SetVideoDuration(
      0, static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(state.m_stackTotalTime)
                              .count()));
  const bool keepDetails = [&]() -> bool {
    const std::shared_ptr<CAdvancedSettings> advancedSettings{
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

    // Define finished as all parts have been played to end and overall stack has been played to within
    // videoIgnorePercentAtEnd of the end (if defined)
    const bool finished{
        [&]
        {
          if (partNumber != static_cast<int>(state.m_stackPaths.size()) - 1)
            return false; // Not finished if not playing last part
          if (!state.m_seekingParts &&
              !file.GetProperty("stopped_before_end").asBoolean(false))
            return true; // For disc stacks, if not flagged then we have not stopped early (decision made in InputStream unless seeking cross-parts)
          if (WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd))
            return true; // Within videoIgnorePercentAtEnd of the end so consider watched
          return false;
        }()};

    const bool currentPartFinished{!file.GetProperty("stopped_before_end").asBoolean(false)};
    const bool allStackPartsPlayed{partNumber == static_cast<int>(state.m_stackPaths.size()) - 1};
    const bool noMainTitle{file.GetProperty("no_main_title").asBoolean(false)};

    bookmark.partNumber = partNumber;
    if (partNumber == state.m_currentStackPosition)
      state.m_partFinished = currentPartFinished;
    if (currentPartFinished)
    {
      if (noMainTitle)
      {
        if (partNumber > 0)
        {
          // Not played main title of this part yet
          bookmark.timeInSeconds = bookmark.partNumber;
          bookmark.totalTimeInSeconds = static_cast<int>(state.m_stackPaths.size());
          bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
        }
        else
        {
          // Not played anything yet
          bookmark.timeInSeconds = bookmark.totalTimeInSeconds = 0;
          return false;
        }
      }
      else
      {
        if (finished)
        {
          // Finished entire stack
          bookmark.timeInSeconds = -1.0;
        }
        else
        {
          // Ended in menu (or non-main title) with part(s) still to play
          // Set the bookmark as a fraction
          // (eg. played parts 1 and 2 of 4 = 2/4 - so the progress will show as 50% in the library)
          bookmark.partNumber += 1;
          bookmark.timeInSeconds = bookmark.partNumber;
          bookmark.totalTimeInSeconds = static_cast<int>(state.m_stackPaths.size());
          bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
        }
      }
    }
    else
    {
      // Not finished current part
      if (allStackPartsPlayed &&
          WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd))
        bookmark.timeInSeconds = -1.0;
      else if (partNumber == 0 &&
               bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
        bookmark.timeInSeconds = 0.0;
      else
      {
        bookmark.timeInSeconds += std::chrono::duration<double>(part->startTime).count();
        bookmark.totalTimeInSeconds = std::chrono::duration<double>(state.m_stackTotalTime).count();
      }
    }
    return true;
  }();
  if (!keepDetails)
    snapshot.GetVideoInfoTag()->m_streamDetails.Reset();
  return {CloseDisposition::PREPARED, identity, timeline};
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
  const bool changed = SetStackPartPathLocked(item);
  stackLock.unlock();
  if (changed)
    NotifyGuiStateChanged();
}

bool CApplicationStackHelper::SetStackPartPathLocked(const CFileItem& item)
{

  if (m_stackMap.empty())
    return false;

  // Get the current stack:// path and separate into individual paths
  std::vector<std::string> paths{};
  std::string stackedPath{m_stackMap.begin()->second->stackItem->GetDynPath()};
  CStackDirectory::GetPaths(stackedPath, paths);

  // Find the stack part to update
  auto it{std::ranges::find(paths, item.GetPath())};
  if (it == paths.end())
  {
    CLog::LogF(LOGERROR, "Item {} not found in stack {}", item.GetPath(), stackedPath);
    return false;
  }
  const int partNumber{static_cast<int>(std::ranges::distance(paths.begin(), it))};

  const std::string& newPath{item.GetDynPath()};
  const std::string oldPath{m_stackPaths[partNumber]};
  if (newPath == oldPath)
    return false;
  if (m_stackMap.contains(newPath))
    return false; // Do not collapse two distinct parts into one map entry.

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
  (*m_originalStackItems)[partNumber]->SetPath(newPath);

  // Generate new stack:// path
  paths[partNumber] = newPath;
  CStackDirectory::ConstructStackPath(paths, stackedPath);
  SetStackDynPaths(stackedPath);
  m_timelineDirty = true;
  return true;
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

void CApplicationStackHelper::UpdateDiscStack(const CPlaybackCloseContext* context,
                                             CFileItem& item,
                                             std::chrono::milliseconds length)
{
  std::unique_lock stackLock(m_critSection);
  const auto authority = m_discMutationContext.lock();
  if (!context || !authority || context != authority.get() ||
      context->profile != m_closeProfileAuthority || !context->discLease ||
      context->discLease != m_discCloseLease || context->discLease->retired ||
      context->part != m_currentStackPosition)
    return;

  const auto part = GetStackPartInformation(item);
  if (!part || part->stackItem != context->identity.stackItem ||
      part->partNumber != context->part || part->partNumber < m_knownStackParts)
    return;

  const bool bluray = URIUtils::IsProtocol(item.GetDynPath(), "bluray");
  if (bluray && (length < 0ms ||
                 m_stackTotalTime.count() > std::numeric_limits<int64_t>::max() - length.count()))
    return;

  ++m_knownStackParts;
  m_oldStackPath.clear();
  if (bluray)
  {
    const auto time = m_stackTotalTime;
    const auto end = time + length;
    m_stackTotalTime = end;
    part->startTime = time;
    part->endTime = end;
    part->stackItem->SetStartOffset(time.count());
    part->stackItem->SetEndOffset(end.count());
    m_timelineDirty = true;
    item.SetStartOffset(time.count());
    item.SetEndOffset(end.count());
    item.SetStartPartNumber(context->part);
    if (!item.GetProperty("update_stream_details").asBoolean(false) && item.HasVideoInfoTag())
    {
      if (auto* tag = part->stackItem->GetVideoInfoTag(); tag)
        tag->m_streamDetails = item.GetVideoInfoTag()->m_streamDetails;
    }
    SetStackPartPathLocked(item);
  }
  stackLock.unlock();
  NotifyGuiStateChanged();
}

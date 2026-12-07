/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItemList.h"
#include "application/IApplicationComponent.h"
#include "threads/CriticalSection.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CPlayerOptions;
class CFileItem;
class CFileItemList;
struct CPlaybackCloseContext;

class CApplicationStackHelper : public IApplicationComponent
{
public:
  void Clear();

  // A fresh playback attempt prepares its stack without changing the active helper.
  // The caller retains this helper on the application owner until publication or discard.
  std::unique_ptr<CApplicationStackHelper> BeginPreparation();
  bool PromotePreparation(CApplicationStackHelper& prepared);
  void SupersedePreparation();

  void OnPlayBackStarted();

  /*!
  \brief Initialize stack and times for each part.
  \param item the FileItem object that is the stack
  */
  bool InitializeStack(const CFileItem& item);

  /*!
  \brief Initialize stack times for each part, start & end, total time, and current part number if resume offset is specified.
  \param item the FileItem object that is the stack
  \param options player options to update
  \param restart true if playback is a restart, false otherwise
  */
  void GetStackPartAndOptions(CFileItem& item, CPlayerOptions& options, bool restart);

  // Immutable measured cumulative timeline; persistence owns a copy, never live stack state.
  struct DiscStackTimeline
  {
    std::string path;
    std::vector<std::chrono::milliseconds> times;
  };
  using Timeline = std::shared_ptr<const DiscStackTimeline>;

  // Capture the contiguous known prefix, using the played duration only when it fills the
  // next unresolved timing slot (DVD navigation may not supply a duration at open).
  Timeline CaptureDiscStackTimeline(const CFileItem& playedFile);
  bool PublishPendingTimeline(const std::string& databaseFolder, const Timeline& timeline);
  Timeline GetPendingTimeline(const std::string& databaseFolder, const std::string& path) const;
  void ClearPendingTimelines();
  void RetirePendingTimeline(const std::string& databaseFolder, const Timeline& timeline);

  /*!
  \brief If a disc stack is stopped between parts when the next part has not been determined (ie. playlist not selected),
  then we need to save the bookmark for the next part before exiting playback.
  \param bookmark receives the captured next-part intent
  */
  bool GetNextPartBookmark(CBookmark& bookmark) const;

  /*!
  \brief returns the current part number
  */
  int GetCurrentPartNumber() const { return m_currentStackPosition; }

  /*!
  \brief returns the total number of parts
  */
  int GetTotalPartNumbers() const { return static_cast<int>(m_stackMap.size()); }

  /*!
  \brief Returns true if Application is currently playing any stack
  */
  bool IsPlayingStack() const;

  /*!
  \brief Returns true if Application is currently playing a disc (ISO/BMDV/VIDEO_TS) stack
  */
  bool IsPlayingDiscStack() const;

  /*!
  \brief Returns true if Application is currently playing a regular (non-disc) stack
  */
  bool IsPlayingRegularStack() const;

  /*!
  \brief Returns true if Application is currently playing a disc stack where all parts up to the current one have been resolved
  */
  bool IsPlayingResolvedDiscStack() const;

  /*!
  \brief Returns true if there is another stack part available
  */
  bool HasNextStackPartFileItem() const;

  /*!
  \brief Returns true if playing the last part of the stack
  */
  bool IsPlayingLastStackPart() const;

  /*!
  \brief Sets the next stack part as the current and returns a reference to it
  */
  CFileItem& SetNextStackPartAsCurrent();

  /*!
  \brief Sets a given stack part as the current and returns a reference to it
  \param partNumber the number of the part that needs to become the current one
  */
  CFileItem& SetStackPartAsCurrent(int partNumber);

  /*!
  \brief Returns the FileItem currently playing back as part of a stack playback
  */
  CFileItem& GetCurrentStackPart() const;

  /*!
  \brief Returns the end time of a FileItem part of a stack playback
  \param partNumber the requested part number in the stack
  */
  std::chrono::milliseconds GetStackPartEndTime(int partNumber) const;

  /*!
  \brief Returns the start time of a FileItem part of a stack playback
  \param partNumber the requested part number in the stack
  */
  std::chrono::milliseconds GetStackPartStartTime(int partNumber) const;

  /*!
  \brief Returns the start time of the current FileItem part of a stack playback
  */
  std::chrono::milliseconds GetCurrentStackPartStartTime() const;

  /*!
  \brief Returns the total time of a stack playback
  */
  std::chrono::milliseconds GetStackTotalTime() const;

  /*!
  \brief Returns the stack part number corresponding to the given timestamp in a stack playback
  \param msecs the requested timestamp in the stack (in milliseconds)
  */
  int GetStackPartNumberAtTime(std::chrono::milliseconds msecs) const;

  // Stack information registration methods

  /*!
  \brief Returns a smart pointer to the stack CFileItem.
  */
  std::shared_ptr<const CFileItem> GetStack(const CFileItem& item) const;

  /*!
  \brief Returns true if there is a stack for the given CFileItem part.
  \param item the reference to the item that is part of a stack
  */
  bool IsInStack(const CFileItem& item) const;

  /*!
  \brief Returns the part number of the part in the parameter
  \param item the reference to the item that is part of a stack
  */
  int GetStackPartNumber(const CFileItem& item) const;

  /*!
  \brief Returns the start time of the part in the parameter
  \param item the reference to the item that is part of a stack
  */
  std::chrono::milliseconds GetStackPartStartTime(const CFileItem& item) const;

  /*!
  \brief Stores the part start time in the item-stack map.
  \param item the reference to the item that is part of a stack
  \param startTime the start time of the part in other parameter
  */
  void SetStackPartStartTime(const CFileItem& item, std::chrono::milliseconds startTime) const;

  /*!
  \brief Sets the file id of the VideoInfoTag of each part in the stack.
  \param fileId the file id
  */
  // Capture the item and the authority to publish its durable file identity under one lock.
  struct StackFileIdentity
  {
    std::shared_ptr<const CFileItem> stackItem;
    uint64_t pathGeneration{0};
    std::string oldPath;
  };
  StackFileIdentity CaptureStackFileIdentity(const CFileItem& part, CFileItem& snapshot) const;
  bool SetStackFileIds(const StackFileIdentity& identity, int fileId);

  struct CloseProfileAuthority {};
  enum class CloseDisposition { PREPARED, LEGACY_DISC, RETIRED };
  struct PreparedClose
  {
    CloseDisposition disposition{CloseDisposition::PREPARED};
    StackFileIdentity identity;
    Timeline timeline{};
  };
  // A null context preserves the legacy close contract for unqualified callers.
  std::shared_ptr<const CPlaybackCloseContext> CapturePlaybackCloseContext(
      const CFileItem& file) const;
  PreparedClose PreparePlaybackClose(const CPlaybackCloseContext* context,
                                     const CFileItem& file,
                                     CFileItem& snapshot,
                                     CBookmark& bookmark,
                                     bool finished);


  PreparedClose PrepareLegacyDiscClose(const CFileItem& file,
                                       CFileItem& snapshot,
                                       CBookmark& bookmark);

  /*!
  \brief Sets the stream details of the VideoInfoTag of the given part of the stack.
  \param item the reference to the item that is part of a stack
  */
  void SetStackPartStreamDetails(const CFileItem& item);

  /*!
  \brief Updates the DynPath (which contains the entire stack://) of each part in the stack.
  \param newPath the updated stack:// path
  */
  void SetStackDynPaths(const std::string& newPath);

  /*!
  \brief Updates the stack:// with the DynPath of the given item and then updates all parts in the stack.
  \param item the FileItem in the stack that has an updated DynPath (eg. bluray://)
  \sa SetStackDynPaths
  */
  void SetStackPartPath(const CFileItem& item);

  // Publish one disc-navigation observation belonging to the playback preparation.
  void UpdateDiscStack(const CPlaybackCloseContext* context,
                       CFileItem& item,
                       std::chrono::milliseconds length);

  /*!
  \brief Returns the stack:// path of the stack.
  */
  std::string GetStackDynPath() const;

  /*!
  \brief Returns the stack:// path of the stack prior to the last resolved part being updated.
  */
  std::string GetOldStackDynPath() const;

  /*!
  \brief Sets the total time of the stack in each stack part.
  \param totalTime the total time of the stack (in ms)
  */
  void SetStackTotalTime(std::chrono::milliseconds totalTime);

  /*!
  \brief Sets the starting and ending offsets of a stack part.
  \param item the FileItem in the stack that has an updated DynPath (eg. bluray://)
  \param startOffset the start offset in ms
  \param endOffset the end offset in ms
  */
  void SetStackPartOffsets(const CFileItem& item,
                           const std::chrono::milliseconds startOffset,
                           const std::chrono::milliseconds endOffset) const;

  /*!
  \brief Returns the number of parts in the stack that are currently resolved (ie. a playlist has been selected and path is bluray://)
  */
  int GetKnownStackParts() const { return m_knownStackParts; }

  /*!
  \brief Increases the number of known (resolved) stack parts by one
  */
  void IncreaseKnownStackParts();

  /*!
  \brief Returns true if any part of the stack are disc parts (ISO/BMDV/VIDEO_TS)
  */
  bool HasDiscParts() const;

  /*!
  \brief Returns true if any part of the stack was a disc part (ISO/BMDV/VIDEO_TS)
  \ (prior to being resolved to a playlist bluray:// path)
  */
  bool WasPlayingDiscStack() const { return m_wasDiscStack; }

  /*!
  \brief Returns true if the current part has finished playing
  */
  bool IsCurrentPartFinished() const { return m_partFinished; }

  /*!
  \brief Set the status of the current playing part
  \param finished true if the current part has finished playing, false otherwise
  */
  void SetCurrentPartFinished(bool finished) { m_partFinished = finished; }

  /*!
  \brief Returns true if currently seeking between parts
  */
  bool IsSeekingParts() const { return m_seekingParts; }

  /*!
  \brief Flag if currently seeking between parts
  \param seeking true if currently seeking between parts, false if not
  */
  void SetSeekingParts(bool seeking) { m_seekingParts = seeking; }

private:
  mutable CCriticalSection m_critSection;
  std::shared_ptr<const CloseProfileAuthority> m_closeProfileAuthority{
      std::make_shared<const CloseProfileAuthority>()};

  void NotifyGuiStateChanged() const;
  bool ClearStackLocked();

  struct PreparationAuthority {};
  // Non-owning only for the synchronous, owner-local preparation lifetime.
  CApplicationStackHelper* m_preparationOwner{nullptr};
  std::shared_ptr<const PreparationAuthority> m_preparationAuthority;
  std::weak_ptr<const PreparationAuthority> m_latestPreparation;

  bool ProcessNextPartInBookmark(CFileItem& item, CBookmark& bookmark);

  class StackPartInformation
  {
  public:
    std::shared_ptr<CFileItem> stackItem;
    std::chrono::milliseconds startTime{std::chrono::milliseconds(0)};
    std::chrono::milliseconds endTime{std::chrono::milliseconds(0)};
    int partNumber{0};
  };

  using StackMap = std::map<std::string, std::shared_ptr<StackPartInformation>, std::less<>>;
  // Only disc close requests retain this lease. The active helper remains the sole
  // mutable source until Clear() retires the stack; no additional GUI reader locks.
  struct DiscCloseState
  {
    StackMap m_stackMap;
    std::vector<std::string> m_stackPaths;
    std::chrono::milliseconds m_stackTotalTime{0};
    int m_currentStackPosition{0};
    int m_knownStackParts{0};
    std::string m_oldStackPath;
    uint64_t m_stackPathGeneration{0};
    bool m_timelineDirty{false};
    bool m_partFinished{false};
    bool m_seekingParts{false};
  };
  struct DiscCloseLease
  {
    std::unique_ptr<DiscCloseState> retired;
  };
  friend struct CPlaybackCloseContext;
  mutable std::shared_ptr<DiscCloseLease> m_discCloseLease;
  // Latest captured disc preparation; same-part replacements have distinct authority.
  mutable std::weak_ptr<const CPlaybackCloseContext> m_discMutationContext;
  bool SetStackPartPathLocked(const CFileItem& item);
  DiscCloseState CaptureDiscCloseState() const;
  void ApplyDiscCloseState(const DiscCloseState& state);
  PreparedClose PrepareDiscClose(DiscCloseState& state,
                                 int partNumber,
                                 const CFileItem& file,
                                 CFileItem& snapshot,
                                 CBookmark& bookmark,
                                 bool& changed);
  static Timeline CaptureDiscTimeline(DiscCloseState& state,
                                      const std::shared_ptr<StackPartInformation>& part,
                                      const CFileItem& file,
                                      bool& changed);

  StackMap m_stackMap;
  // Pending durable intent survives Clear() and is only visible to the same database/path.
  // Exact shared identity prevents an older completion from retiring a replacement.
  std::map<std::pair<std::string, std::string>, Timeline> m_pendingTimelines;
  std::shared_ptr<StackPartInformation> GetOrCreateStackPartInformation(const std::string& key);
  std::shared_ptr<StackPartInformation> GetStackPartInformation(const std::string& key) const;
  std::shared_ptr<StackPartInformation> GetStackPartInformation(const CFileItem& item) const;

  std::unique_ptr<CFileItemList> m_originalStackItems{std::make_unique<CFileItemList>()};
  std::vector<std::string> m_stackPaths;

  std::chrono::milliseconds m_stackTotalTime{std::chrono::milliseconds(0)};

  int m_currentStackPosition{0};
  int m_knownStackParts{0};
  std::string m_oldStackPath{};
  uint64_t m_stackPathGeneration{0};
  mutable bool m_timelineDirty{false};
  bool m_wasDiscStack{false};
  bool m_partFinished{false};
  bool m_seekingParts{false};
};

// Immutable admission-time evidence for ordinary files and measured regular stacks.
// Disc contexts additionally retain an originating stack retirement lease.
// The identity is a publication lease, not a source of mutable timing or item metadata.
struct CPlaybackCloseContext
{
  std::shared_ptr<const CApplicationStackHelper::CloseProfileAuthority> profile;
  CApplicationStackHelper::StackFileIdentity identity;
  std::shared_ptr<const CFileItem> stackSnapshot;
  std::chrono::milliseconds start{0};
  std::chrono::milliseconds total{0};
  int part{-1};
  std::shared_ptr<CApplicationStackHelper::DiscCloseLease> discLease;
};

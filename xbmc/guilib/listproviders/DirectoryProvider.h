/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IListProvider.h"
#include "guilib/GUIStaticItem.h"
#include "jobs/IJobCallback.h"
#include "threads/CriticalSection.h"
#include "threads/Timer.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CFileItem;
class TiXmlElement;
class CVariant;

enum class InfoTagType
{
  VIDEO,
  AUDIO,
  PICTURE,
  PROGRAM,
  PVR,
};

class ISubscriberCallback
{
public:
  enum class Topic
  {
    UNSPECIFIED,
    VIDEO_LIBRARY,
    AUDIO_LIBRARY,
    PLAYER,
  };
  virtual ~ISubscriberCallback() = default;
  virtual bool OnEventPublished(Topic topic = Topic::UNSPECIFIED) = 0;
};

class CDirectoryProvider : public IListProvider,
                           public ISubscriberCallback
{
public:
  enum class BrowseMode
  {
    NEVER,
    AUTO, // add browse item if list is longer than given limit
    ALWAYS
  };

  CDirectoryProvider(const TiXmlElement* element, int parentID);
  explicit CDirectoryProvider(const CDirectoryProvider& other);
  ~CDirectoryProvider() override;

  // Implementation of IListProvider
  std::unique_ptr<IListProvider> Clone() override;
  bool Update(bool forceRefresh) override;
  bool ItemPropertiesChanged() const override;
  void Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items) override;
  void Reset() override;
  bool OnClick(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnPlay(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnInfo(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnContextMenu(const std::shared_ptr<CGUIListItem>& item) override;
  bool IsUpdating() const override;
  std::optional<bool> TryIsUpdating() const override;
  std::optional<bool> TryObserveUpdating() const;
  bool OwnsPublishedRowMetadata(const CGUIListItem& item) const;
  void FreeResources(bool immediately) override;

  // ISubscriberCallback implementation
  bool OnEventPublished(Topic topic = Topic::UNSPECIFIED) override;

  // Implementation detail.
  class CSubscriber;

private:
  friend class CContainerUpdatingTestAccess;
  bool HasPendingUpdateLocked() const;
  void ResetInternal(bool publish);

  enum class UpdateState
  {
    OK,
    INVALIDATED
  };

  class CRequestCallback;
  std::shared_ptr<IJobCallback> CreateJobCallback();
  void RevokeJobCallback();
  void OnDirectoryJobComplete(const CRequestCallback* registration,
                              unsigned int jobID,
                              bool success,
                              CJob* job);
  // A worker may complete between Update() and Fetch(). Only the owner
  // adopts completed rows; Fetch always reads the adopted collection.
  struct CompletedResult
  {
    std::vector<CGUIStaticItemPtr> items;
    std::string target;
  };
  bool StageCompletedResultLocked(std::uint64_t configurationGeneration,
                                  const std::vector<CGUIStaticItemPtr>& items,
                                  const std::string& target,
                                  bool shared);
  std::optional<CompletedResult> m_completedResult;
  using RefreshClock = std::chrono::steady_clock;
  static std::chrono::milliseconds RefreshDelay(RefreshClock::time_point lastStart,
                                                RefreshClock::time_point now);
  static constexpr std::chrono::seconds REFRESH_INTERVAL{1};
  std::optional<RefreshClock::time_point> PendingRefreshDeadlineLocked() const;
  bool ServicePendingRefreshLocked(RefreshClock::time_point now);
  void ObservePendingRefreshLocked(RefreshClock::time_point now);
  void StartDirectoryJob();

  bool ArmRefreshTimerLocked(std::chrono::milliseconds delay);
  void RetireRefreshTimerLocked();
  void OnTimeout(std::uint64_t generation);

  UpdateState m_updateState{UpdateState::OK};
  unsigned int m_jobID = 0;
  // A registration owns the configuration installed at job admission.
  std::uint64_t m_configurationGeneration{0};
  std::uint64_t m_jobConfigurationGeneration{0};
  std::shared_ptr<CRequestCallback> m_jobCallback;
  bool m_jobPending{false};
  RefreshClock::time_point m_lastJobStartedAt;
  // Each armed deadline owns a distinct one-shot timer lifetime. A retiring
  // callback cannot consume a newer deadline, and must be drained before destruction.
  std::uint64_t m_refreshTimerGeneration{0};
  std::unique_ptr<CTimer> m_nextJobTimer;
  std::vector<std::unique_ptr<CTimer>> m_retiringRefreshTimers;

  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_url;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_target;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_sortMethod;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_sortOrder;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_limit;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_browse;
  std::string m_currentUrl;
  std::string m_currentTarget; ///< \brief node.target property on the list as a whole
  std::string m_requestedTarget; // Owner-evaluated target for the next job.
  SortDescription m_currentSort;
  unsigned int m_currentLimit{0};
  BrowseMode m_currentBrowse{BrowseMode::AUTO};
  std::vector<CGUIStaticItemPtr> m_items;
  // Authority belongs to the adopted collection, not a completed result.
  std::shared_ptr<std::atomic_bool> m_rowMetadataLease;
  // Revisions belong to the adopted rows, not to pending worker results.
  std::vector<std::uint64_t> m_observedMetadataRevisions;
  bool m_itemPropertiesChanged{false};
  std::vector<InfoTagType> m_itemTypes;
  // The registration can outlive the provider. Its gate must remain valid until
  // extracted callbacks retire; the same lock serializes provider state and revocation.
  const std::shared_ptr<CCriticalSection> m_section{std::make_shared<CCriticalSection>()};

  // All request input updates are serialized by m_section in Update().
  bool UpdateLimit();
  bool UpdateSort();
  bool UpdateBrowse();

  std::string GetTarget(const CFileItem& item) const;

  mutable CCriticalSection m_subscriptionSection;
  std::unique_ptr<CSubscriber> m_subscriber;
};

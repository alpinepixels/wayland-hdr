/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DirectoryProvider.h"

#include "ContextMenuManager.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/RepositoryUpdater.h"
#include "application/AppInboundProtocol.h"
#include "favourites/FavouritesService.h"
#include "filesystem/Directory.h"
#include "guilib/GUIProcessingObservation.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/IAnnouncer.h"
#include "jobs/JobManager.h"
#include "music/MusicFileItemClassify.h"
#include "music/MusicThumbLoader.h"
#include "pictures/PictureThumbLoader.h"
#include "pvr/PVRManager.h"
#include "pvr/PVRThumbLoader.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ExecString.h"
#include "utils/PlayerUtils.h"
#include "utils/SortUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/guilib/GUIBuiltinsUtils.h"
#include "utils/guilib/GUIContentUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoThumbLoader.h"
#include "video/guilib/VideoGUIUtils.h"
#include "video/guilib/VideoPlayActionProcessor.h"
#include "video/guilib/VideoSelectActionProcessor.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <typeinfo>
#include <utility>

using namespace XFILE;
using namespace KODI;
using namespace KODI::MESSAGING;
using namespace KODI::UTILS::GUILIB;
using namespace PVR;

class CDirectoryProvider::CSubscriber : public ANNOUNCEMENT::IAnnouncer
{
public:
  explicit CSubscriber(ISubscriberCallback& invalidate) : m_callback(invalidate)
  {
    CServiceBroker::GetAnnouncementManager()->AddAnnouncer(
        this, ANNOUNCEMENT::VideoLibrary | ANNOUNCEMENT::AudioLibrary | ANNOUNCEMENT::Player |
                  ANNOUNCEMENT::GUI);
  }
  ~CSubscriber() override { CServiceBroker::GetAnnouncementManager()->RemoveAnnouncer(this); }

  virtual bool IsReadyToUse() const { return true; }

protected:
  bool OnEventPublished(Topic topic = Topic::UNSPECIFIED)
  {
    return m_callback.OnEventPublished(topic);
  }

private:
  CSubscriber() = delete;

  // IAnnouncer implementation
  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override
  {
    if (flag & ANNOUNCEMENT::VideoLibrary && OnEventPublished(Topic::VIDEO_LIBRARY))
      return;

    if (flag & ANNOUNCEMENT::AudioLibrary && OnEventPublished(Topic::AUDIO_LIBRARY))
      return;

    if (flag & ANNOUNCEMENT::Player)
    {
      if (message == "OnPlay" || message == "OnResume" || message == "OnStop")
        OnEventPublished(Topic::PLAYER);
    }
    else
    {
      // if we're in a database transaction, don't bother doing anything just yet
      if (data.isMember("transaction") && data["transaction"].asBoolean())
        return;

      // if there was a database update, we set the update state
      // to PENDING to fire off a new job in the next update
      if (message == "OnScanFinished" || message == "OnCleanFinished" || message == "OnUpdate" ||
          message == "OnRemove" || message == "OnRefresh")
        OnEventPublished();
    }
  }

  CCriticalSection m_critSection;
  ISubscriberCallback& m_callback;
};

namespace
{
class CAddonsSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CAddonsSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetAddonMgr().Events().Subscribe(
        this,
        [this](const ADDON::AddonEvent& event)
        {
          if (typeid(event) == typeid(ADDON::AddonEvents::Enabled) ||
              typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
              typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
              typeid(event) == typeid(ADDON::AddonEvents::UnInstalled) ||
              typeid(event) == typeid(ADDON::AddonEvents::MetadataChanged) ||
              typeid(event) == typeid(ADDON::AddonEvents::AutoUpdateStateChanged))
          {
            OnEventPublished();
          }
        });

    CServiceBroker::GetRepositoryUpdater().Events().Subscribe(
        this, [this](const ADDON::CRepositoryUpdater::RepositoryUpdated& /*event*/)
        { OnEventPublished(); });
  }
  ~CAddonsSubscriber() override
  {
    CServiceBroker::GetRepositoryUpdater().Events().Unsubscribe(this);
    CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
  }
};

class CPVRSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CPVRSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetPVRManager().Events().Subscribe(
        this,
        [this](const PVR::PVREvent& event)
        {
          if (event == PVR::PVREvent::ManagerStarted)
            m_pvrStarted.test_and_set();
          else if (event == PVR::PVREvent::ManagerStarting ||
                   event == PVR::PVREvent::ManagerStopping ||
                   event == PVR::PVREvent::ManagerStopped)
            m_pvrStarted.clear();

          if (!m_pvrStarted.test())
            return;

          using enum PVR::PVREvent;
          if (event == ManagerStarted || event == ManagerStopped ||
              event == RecordingsInvalidated || event == TimersInvalidated ||
              event == ChannelGroupsInvalidated || event == SavedSearchesInvalidated ||
              event == ClientsInvalidated || event == ClientsPrioritiesInvalidated)
          {
            OnEventPublished();
          }
        });

    if (CServiceBroker::GetPVRManager().IsStarted())
      m_pvrStarted.test_and_set();
  }
  ~CPVRSubscriber() override { CServiceBroker::GetPVRManager().Events().Unsubscribe(this); }

  bool IsReadyToUse() const override { return m_pvrStarted.test(); }

private:
  std::atomic_flag m_pvrStarted{};
};

class CFavouritesSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CFavouritesSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetFavouritesService().Events().Subscribe(
        this,
        [this](const CFavouritesService::FavouritesUpdated& /*event*/) { OnEventPublished(); });
  }
  ~CFavouritesSubscriber() override
  {
    CServiceBroker::GetFavouritesService().Events().Unsubscribe(this);
  }
};

std::unique_ptr<CDirectoryProvider::CSubscriber> GetSubscriber(const std::string& url,
                                                               ISubscriberCallback& invalidate)
{
  if (URIUtils::IsProtocol(url, "addons"))
    return std::make_unique<CAddonsSubscriber>(invalidate);
  else if (URIUtils::IsProtocol(url, "pvr"))
    return std::make_unique<CPVRSubscriber>(invalidate);
  else if (URIUtils::IsProtocol(url, "favourites"))
    return std::make_unique<CFavouritesSubscriber>(invalidate);
  else
    return std::make_unique<CDirectoryProvider::CSubscriber>(invalidate);
}

class CDirectoryJob : public CJob
{
public:
  CDirectoryJob(const std::string& url,
                const std::string& target,
                SortDescription sort,
                int limit,
                CDirectoryProvider::BrowseMode browse,
                int parentID)
    : m_url(url),
      m_targetKey(target),
      m_target(target),
      m_sort(sort),
      m_limit(limit),
      m_browse(browse),
      m_parentID(parentID)
  {
  }
  ~CDirectoryJob() override = default;

  const char* GetType() const override { return "directory"; }
  bool Equals(const CJob* job) const override
  {
    if (strcmp(job->GetType(), GetType()) == 0)
    {
      const auto* dirJob = dynamic_cast<const CDirectoryJob*>(job);
      if (dirJob && dirJob->m_url == m_url && dirJob->m_targetKey == m_targetKey &&
          dirJob->m_sort.sortBy == m_sort.sortBy && dirJob->m_sort.sortOrder == m_sort.sortOrder &&
          dirJob->m_sort.sortAttributes == m_sort.sortAttributes &&
          dirJob->m_sort.limitStart == m_sort.limitStart &&
          dirJob->m_sort.limitEnd == m_sort.limitEnd && dirJob->m_limit == m_limit &&
          dirJob->m_browse == m_browse && dirJob->m_parentID == m_parentID)
        return true;
    }
    return false;
  }

  bool DoWork() override
  {
    CFileItemList items;
    if (CDirectory::GetDirectory(m_url, items, "", DIR_FLAG_DEFAULTS))
    {
      // sort the items if necessary
      if (m_sort.sortBy != SortBy::NONE)
        items.Sort(m_sort);

      // limit must not exceed the number of items
      int limit = (m_limit == 0) ? items.Size() : std::min(static_cast<int>(m_limit), items.Size());
      if (limit < items.Size())
        m_items.reserve(limit + 1);
      else
        m_items.reserve(limit);

      for (int i = 0; i < limit; i++)
      {
        auto item{std::make_shared<CGUIStaticItem>(*items[i])};
        if (item->HasProperty("node.visible"))
          item->SetVisibleCondition(item->GetProperty("node.visible").asString(), m_parentID);

        GetThumbLoader(item)->LoadItem(item.get());

        m_items.emplace_back(std::move(item));
      }

      if (items.HasProperty("node.target"))
        m_target = items.GetProperty("node.target").asString();

      if ((m_browse == CDirectoryProvider::BrowseMode::ALWAYS && !items.IsEmpty()) ||
          (m_browse == CDirectoryProvider::BrowseMode::AUTO && limit < items.Size()))
      {
        // Add a special item to the end of the list, which can be used to open the
        // full listing containing all items in the given target window.
        if (!m_target.empty())
        {
          CFileItem item(m_url, true);
          item.SetLabel(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(22082)); // More...
          item.SetArt("icon", "DefaultFolder.png");
          item.SetProperty("node.target", m_target);
          item.SetProperty("node.type", "target_folder"); // make item identifiable, e.g. by skins

          m_items.emplace_back(std::make_shared<CGUIStaticItem>(item));
        }
        else
          CLog::LogF(LOGWARNING, "Cannot add 'More...' item to list. No target window given.");
      }
    }
    return true;
  }

  std::shared_ptr<CThumbLoader> GetThumbLoader(const std::shared_ptr<CGUIStaticItem>& item)
  {
    using enum InfoTagType;

    if (VIDEO::IsVideo(*item))
    {
      InitThumbLoader<CVideoThumbLoader>(VIDEO);
      return m_thumbloaders[InfoTagType::VIDEO];
    }
    if (MUSIC::IsAudio(*item))
    {
      InitThumbLoader<CMusicThumbLoader>(AUDIO);
      return m_thumbloaders[InfoTagType::AUDIO];
    }
    if (item->IsPicture())
    {
      InitThumbLoader<CPictureThumbLoader>(PICTURE);
      return m_thumbloaders[InfoTagType::PICTURE];
    }
    if (item->IsPVRChannelGroup())
    {
      InitThumbLoader<CPVRThumbLoader>(PVR);
      return m_thumbloaders[PVR];
    }
    InitThumbLoader<CProgramThumbLoader>(PROGRAM);
    return m_thumbloaders[PROGRAM];
  }

  template<class CThumbLoaderClass>
  void InitThumbLoader(InfoTagType type)
  {
    if (!m_thumbloaders.contains(type))
    {
      auto thumbLoader{std::make_shared<CThumbLoaderClass>()};
      thumbLoader->OnLoaderStart();
      m_thumbloaders.insert({type, std::move(thumbLoader)});
    }
  }

  const std::vector<CGUIStaticItemPtr>& GetItems() const { return m_items; }
  const std::string& GetTarget() const { return m_target; }
  std::vector<InfoTagType> GetItemTypes(std::vector<InfoTagType>& itemTypes) const
  {
    itemTypes.clear();
    for (const auto& [type, _] : m_thumbloaders)
      itemTypes.emplace_back(type);
    return itemTypes;
  }

private:
  std::string m_url;
  std::string m_targetKey;
  std::string m_target;
  SortDescription m_sort;
  unsigned int m_limit{10};
  CDirectoryProvider::BrowseMode m_browse{CDirectoryProvider::BrowseMode::AUTO};
  int m_parentID;
  std::vector<CGUIStaticItemPtr> m_items;
  std::map<InfoTagType, std::shared_ptr<CThumbLoader>> m_thumbloaders;
};
} // unnamed namespace

class CDirectoryProvider::CRequestCallback final : public IJobCallback
{
public:
  CRequestCallback(CDirectoryProvider& provider, std::shared_ptr<CCriticalSection> section)
    : m_section(std::move(section)), m_provider(&provider)
  {
  }

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    std::unique_lock lock(*m_section);
    if (m_provider)
      m_provider->OnDirectoryJobComplete(this, jobID, success, job);
  }

  // Called with the shared section held. An extracted callback can still run,
  // but it can no longer dereference the provider after revocation.
  void Revoke() { m_provider = nullptr; }

private:
  const std::shared_ptr<CCriticalSection> m_section;
  CDirectoryProvider* m_provider;
};

CDirectoryProvider::CDirectoryProvider(const TiXmlElement* element, int parentID)
  : IListProvider(parentID)
{
  assert(element);
  if (!element->NoChildren())
  {
    const char* target = element->Attribute("target");
    if (target)
      m_target.SetLabel(target, "", parentID);

    const char* sortMethod = element->Attribute("sortby");
    if (sortMethod)
      m_sortMethod.SetLabel(sortMethod, "", parentID);

    const char* sortOrder = element->Attribute("sortorder");
    if (sortOrder)
      m_sortOrder.SetLabel(sortOrder, "", parentID);

    const char* limit = element->Attribute("limit");
    if (limit)
      m_limit.SetLabel(limit, "", parentID);

    const char* browse = element->Attribute("browse");
    if (browse)
      m_browse.SetLabel(browse, "", parentID);

    m_url.SetLabel(element->FirstChild()->ValueStr(), "", parentID);
  }
}

CDirectoryProvider::CDirectoryProvider(const CDirectoryProvider& other)
  : IListProvider(other),
    m_updateState(UpdateState::INVALIDATED),
    m_url(other.m_url),
    m_target(other.m_target),
    m_sortMethod(other.m_sortMethod),
    m_sortOrder(other.m_sortOrder),
    m_limit(other.m_limit),
    m_browse(other.m_browse),
    m_currentUrl(other.m_currentUrl),
    m_currentTarget(other.m_currentTarget),
    m_requestedTarget(other.m_requestedTarget),
    m_currentSort(other.m_currentSort),
    m_currentLimit(other.m_currentLimit),
    m_currentBrowse(other.m_currentBrowse)
{
}

CDirectoryProvider::~CDirectoryProvider()
{
  ResetInternal(false);
  // Reset revoked every timer. Drain callbacks outside the provider section
  // before the provider and its shared state can be destroyed.
  for (auto& timer : m_retiringRefreshTimers)
    timer->Stop(true);
}

std::unique_ptr<IListProvider> CDirectoryProvider::Clone()
{
  return std::make_unique<CDirectoryProvider>(*this);
}

std::shared_ptr<IJobCallback> CDirectoryProvider::CreateJobCallback()
{
  // The caller holds the shared provider section until the returned job ID is
  // installed. A fast completion therefore cannot observe a partially admitted request.
  m_jobConfigurationGeneration = m_configurationGeneration;
  m_jobCallback = std::make_shared<CRequestCallback>(*this, m_section);
  return m_jobCallback;
}

void CDirectoryProvider::RevokeJobCallback()
{
  if (m_jobCallback)
  {
    m_jobCallback->Revoke();
    m_jobCallback.reset();
  }
}

std::chrono::milliseconds CDirectoryProvider::RefreshDelay(RefreshClock::time_point lastStart,
                                                          RefreshClock::time_point now)
{
  using namespace std::chrono_literals;
  const auto deadline = lastStart + REFRESH_INTERVAL;
  if (now >= deadline)
    return 0ms;

  // CTimer rejects zero-length starts. Round up rather than launching early
  // or losing the pending refresh in the final fractional millisecond.
  return std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
}

std::optional<CDirectoryProvider::RefreshClock::time_point>
CDirectoryProvider::PendingRefreshDeadlineLocked() const
{
  if (!m_jobPending || m_jobID)
    return std::nullopt;
  return m_lastJobStartedAt + REFRESH_INTERVAL;
}

bool CDirectoryProvider::ServicePendingRefreshLocked(RefreshClock::time_point now)
{
  const auto deadline = PendingRefreshDeadlineLocked();
  if (!deadline || now < *deadline)
    return false;

  // The provider state, not a particular timer callback, owns admission.
  // Both owner processing and the existing timer serialize on this section.
  StartDirectoryJob();
  return true;
}

void CDirectoryProvider::ObservePendingRefreshLocked(RefreshClock::time_point now)
{
  if (!ServicePendingRefreshLocked(now))
  {
    if (const auto deadline = PendingRefreshDeadlineLocked())
      KODI::GUILIB::GUIProcessingObservationScope::ObserveDeadline(*deadline);
  }
}

void CDirectoryProvider::RetireRefreshTimerLocked()
{
  if (m_nextJobTimer)
  {
    m_nextJobTimer->Stop(false);
    m_retiringRefreshTimers.emplace_back(std::move(m_nextJobTimer));
  }
  // Only reclaim completed lifetimes here: a callback may still be waiting
  // for the provider section, or may itself be executing this function.
  std::erase_if(m_retiringRefreshTimers,
                [](const auto& timer) { return !timer->IsRunning(); });
}

bool CDirectoryProvider::ArmRefreshTimerLocked(std::chrono::milliseconds delay)
{
  RetireRefreshTimerLocked();
  const auto generation = ++m_refreshTimerGeneration;
  auto timer = std::make_unique<CTimer>([this, generation]() { OnTimeout(generation); });
  if (!timer->Start(delay))
    return false;
  m_nextJobTimer = std::move(timer);
  return true;
}

void CDirectoryProvider::StartDirectoryJob()
{
  std::unique_lock lock(*m_section);
  if (m_jobID)
    return;
  m_jobPending = false;
  m_lastJobStartedAt = RefreshClock::now();
  RetireRefreshTimerLocked();

  CLog::Log(LOGDEBUG, "CDirectoryProvider[{}]: refreshing...", m_currentUrl);
  auto registration = CreateJobCallback();
  m_jobID = CServiceBroker::GetJobManager()->AddOwnedJob(
      new CDirectoryJob(m_currentUrl, m_requestedTarget, m_currentSort,
                        m_currentLimit, m_currentBrowse, GetParentId()),
      std::move(registration));
  if (!m_jobID)
    RevokeJobCallback();
}

bool CDirectoryProvider::Update(bool forceRefresh)
{
  // we never need to force refresh here
  bool changed = false;
  bool fireJob = false;

  std::unique_lock lock(*m_section);
  const bool wasUpdating = HasPendingUpdateLocked();
  m_itemPropertiesChanged = false;
  const auto url = m_url.GetLabel(GetParentId(), false);
  const bool urlChanged = url != m_currentUrl;
  if (urlChanged)
  {
    // Subscription destruction can drain a callback taking m_section.
    // Keep the old configuration intact until the replacement is installed.
    lock.unlock();
    {
      std::unique_lock subscriptionLock(m_subscriptionSection);
      m_subscriber = GetSubscriber(url, *this);
    }
    lock.lock();
    m_currentUrl = url;
  }

  // Publish all effective request inputs under one section. Timer and job
  // callbacks cannot observe a partially updated URL/sort/limit/browse tuple.
  bool configurationChanged = urlChanged;
  configurationChanged |= UpdateSort();
  configurationChanged |= UpdateLimit();
  configurationChanged |= UpdateBrowse();
  auto target = m_target.GetLabel(GetParentId(), false);
  if (target != m_requestedTarget)
  {
    m_requestedTarget = std::move(target);
    configurationChanged = true;
  }
  if (configurationChanged)
  {
    ++m_configurationGeneration;
    m_completedResult.reset();
    if (m_currentUrl.empty())
    {
      m_jobPending = false;
      RetireRefreshTimerLocked();
    }
    else
      fireJob = true;
  }

  if (m_updateState == UpdateState::INVALIDATED)
    fireJob = !m_currentUrl.empty();
  else if (m_completedResult)
    changed = true;

  m_updateState = UpdateState::OK;

  if (fireJob)
  {
    if (m_jobID)
    {
      // Ignore update request for now.
      // We will start another update job once the currently running has finished.
      m_jobPending = true;
      changed = false;
    }
    else
    {
      if (m_jobPending)
      {
        // Ignore the update request.
        // We already have scheduled another update job.
        changed = false;
      }
      else
      {
        // Start a new update job.
        StartDirectoryJob();
      }
    }
  }

  // The absolute deadline is authoritative; the owner and timer share
  // the same admission contract.
  ObservePendingRefreshLocked(RefreshClock::now());

  if (changed && m_completedResult)
  {
    // Publish the completed collection and its target as one owner-side
    // adoption. A later worker completion cannot replace this Fetch view.
    if (m_rowMetadataLease)
      m_rowMetadataLease->store(false);
    m_rowMetadataLease.reset();
    m_items = std::move(m_completedResult->items);
    m_rowMetadataLease = std::make_shared<std::atomic_bool>(true);
    for (const auto& item : m_items)
      item->m_directoryMetadataLease.owner.store(m_rowMetadataLease);
    m_observedMetadataRevisions.clear();
    m_observedMetadataRevisions.reserve(m_items.size());
    for (const auto& item : m_items)
      m_observedMetadataRevisions.push_back(item->GetMetadataRevision());
    m_currentTarget = std::move(m_completedResult->target);
    m_completedResult.reset();
  }

  if (!changed)
  {
    size_t index = 0;
    for (const auto& i : m_items)
    {
      changed |= i->UpdateVisibility(GetParentId());
      // Observe existing rows during their normal traversal. Do not replace
      // the collection merely because a label, property or artwork changed.
      const auto revision = i->GetMetadataRevision();
      m_itemPropertiesChanged |= m_observedMetadataRevisions[index] != revision;
      m_observedMetadataRevisions[index++] = revision;
    }
  }
  // Owner-side admission/adoption can change the updating predicate even
  // when no rows were replaced. Publish that transition for earlier reads.
  if (wasUpdating != HasPendingUpdateLocked())
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  return changed;
}

bool CDirectoryProvider::OwnsPublishedRowMetadata(const CGUIListItem& item) const
{
  if (typeid(*this) != typeid(CDirectoryProvider) || typeid(item) != typeid(CGUIStaticItem))
    return false;
  std::unique_lock lock(*m_section, std::try_to_lock);
  if (!lock.owns_lock() || !m_rowMetadataLease || !m_rowMetadataLease->load())
    return false;
  const auto& row = static_cast<const CGUIStaticItem&>(item);
  return row.m_directoryMetadataLease.owner.load().lock() == m_rowMetadataLease;
}

bool CDirectoryProvider::ItemPropertiesChanged() const
{
  std::unique_lock lock(*m_section);
  return m_itemPropertiesChanged;
}

void CDirectoryProvider::Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items)
{
  std::unique_lock lock(*m_section);
  items.clear();
  for (const auto& i : m_items)
  {
    if (i->IsVisible())
      items.push_back(i);
  }
}

void CDirectoryProvider::Reset()
{
  ResetInternal(true);
}

void CDirectoryProvider::ResetInternal(bool publish)
{
  {
    std::unique_lock lock(*m_section);
    const bool wasUpdating = HasPendingUpdateLocked();
    const auto jobID = m_jobID;
    const auto registration = m_jobCallback;
    RevokeJobCallback();
    m_jobID = 0;
    // Revocation precedes detachment, including when dispatch has already been extracted.
    // Other providers sharing the same execution retain their registrations.
    if (jobID && registration)
    {
      if (const auto manager = CServiceBroker::GetJobManager())
        manager->DetachOwnedJobCallback(jobID, registration);
    }
    m_jobPending = false;
    m_lastJobStartedAt = {};
    RetireRefreshTimerLocked();
    m_completedResult.reset();
    const bool hadPublishedRows = m_rowMetadataLease && !m_items.empty();
    if (m_rowMetadataLease)
      m_rowMetadataLease->store(false);
    m_rowMetadataLease.reset();
    m_items.clear();
    m_observedMetadataRevisions.clear();
    m_itemPropertiesChanged = false;
    m_currentTarget.clear();
    m_requestedTarget.clear();
    ++m_configurationGeneration;
    m_currentUrl.clear();
    m_itemTypes.clear();
    m_currentSort.sortBy = SortBy::NONE;
    m_currentSort.sortOrder = SortOrder::ASCENDING;
    m_currentLimit = 0;
    m_currentBrowse = BrowseMode::AUTO;
    m_updateState = UpdateState::OK;
    if (publish && (wasUpdating || hadPublishedRows))
    {
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    }
  }

  {
    std::unique_lock subscriptionLock(m_subscriptionSection);
    m_subscriber.reset();
  }
}

void CDirectoryProvider::FreeResources(bool immediately)
{
  std::unique_lock lock(*m_section);
  for (const auto& item : m_items)
    item->FreeMemory(immediately);
}

bool CDirectoryProvider::StageCompletedResultLocked(
    std::uint64_t configurationGeneration,
    const std::vector<CGUIStaticItemPtr>& items,
    const std::string& target,
    bool shared)
{
  if (configurationGeneration != m_configurationGeneration)
    return false;

  CompletedResult completed;
  completed.target = target;
  completed.items.reserve(items.size());
  for (const auto& item : items)
  {
    // Each shared provider needs independent row visibility and layouts.
    // A job may also have obtained mutable media tag pointers during loading.
    // In that case adopt a fresh deep copy instead of recertifying an escaped
    // tag on the original instance. Shared PVR tags remain conservative.
    if (shared || (!item->HasPublishedDatabaseType() && !item->HasPVRRecordingInfoTag() &&
                   (item->HasMusicInfoTag() || item->HasVideoInfoTag())))
      completed.items.emplace_back(std::make_shared<CGUIStaticItem>(*item));
    else
      completed.items.emplace_back(item);
  }
  m_completedResult = std::move(completed);
  return true;
}

void CDirectoryProvider::OnDirectoryJobComplete(const CRequestCallback* registration,
                                                unsigned int jobID,
                                                bool success,
                                                CJob* job)
{
  // The callback holds the shared section. Job IDs alone are insufficient:
  // a replacement registration may attach to the same shared execution.
  if (!jobID || m_jobID != jobID || m_jobCallback.get() != registration)
    return;

  RevokeJobCallback();
  if (success)
  {
    auto* directoryJob = static_cast<CDirectoryJob*>(job);
    if (StageCompletedResultLocked(m_jobConfigurationGeneration, directoryJob->GetItems(),
                                   directoryJob->GetTarget(), job->GetPendingCallbackCount() > 1))
      directoryJob->GetItemTypes(m_itemTypes);
  }
  m_jobID = 0;

  if (m_jobPending)
  {
    // Handle delayed update request(s).

    const auto delay = RefreshDelay(m_lastJobStartedAt, RefreshClock::now());

    if (delay == std::chrono::milliseconds::zero())
    {
      // Finished job ended after job schedule timeslice was over. Start a new update job now.
      StartDirectoryJob();
    }
    else
    {
      // Hidden providers need their own armed deadline even when a previous
      // timer lifetime is still retiring. Never join it while holding the section.
      if (!ArmRefreshTimerLocked(delay))
        CLog::Log(LOGERROR, "CDirectoryProvider: failed to arm pending refresh timer");
    }
  }

  // Publish the accepted completion only after its state and any follow-up
  // request have been installed. The registration still holds the provider
  // section, so reset/revocation cannot interleave with publication.
  // The application port is worker-safe; do not traverse GUI controls here.
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

void CDirectoryProvider::OnTimeout(std::uint64_t generation)
{
  std::unique_lock lock(*m_section);

  // Retired timer lifetimes have no authority over a replacement request,
  // even if its deadline has already arrived.
  if (!m_nextJobTimer || generation != m_refreshTimerGeneration)
    return;
  if (ServicePendingRefreshLocked(RefreshClock::now()) && !m_jobID)
  {
    // Admission failed; the observable updating state may have cleared.
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

bool CDirectoryProvider::OnEventPublished(Topic topic /*= Topic::UNSPECIFIED*/)
{
  std::unique_lock lock(*m_section);
  switch (topic)
  {
    case Topic::UNSPECIFIED:
      // Always invalidate.
      break;
    case Topic::PLAYER:
      // We don't need to do anything if there is no matching sort method.
      if (m_currentSort.sortBy != SortBy::NONE && m_currentSort.sortBy != SortBy::LAST_PLAYED &&
          m_currentSort.sortBy != SortBy::DATE_ADDED && m_currentSort.sortBy != SortBy::PLAYCOUNT &&
          m_currentSort.sortBy != SortBy::LAST_USED)
        return false;
      break;
    case Topic::VIDEO_LIBRARY:
      // We don't need to do anything if there are no fitting items.
      return std::ranges::find(m_itemTypes, InfoTagType::VIDEO) == m_itemTypes.cend();
    case Topic::AUDIO_LIBRARY:
      // We don't need to do anything if there are no fitting items.
      return std::ranges::find(m_itemTypes, InfoTagType::AUDIO) == m_itemTypes.cend();
  }
  if (m_updateState != UpdateState::INVALIDATED)
  {
    m_updateState = UpdateState::INVALIDATED;
    // Install the invalidation before waking the owner. Further events are
    // coalesced until Update consumes this state under the same section.
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  return true;
}

std::string CDirectoryProvider::GetTarget(const CFileItem& item) const
{
  std::string target = item.GetProperty("node.target").asString();

  std::unique_lock lock(*m_section);
  if (target.empty())
    target = m_currentTarget;
  if (target.empty())
    target = m_target.GetLabel(GetParentId(), false);

  return target;
}

bool CDirectoryProvider::OnClick(const std::shared_ptr<CGUIListItem>& item)
{
  std::shared_ptr<CFileItem> targetItem{std::static_pointer_cast<CFileItem>(item)};

  if (targetItem->IsFavourite())
  {
    targetItem = CServiceBroker::GetFavouritesService().ResolveFavourite(*targetItem);
    if (!targetItem)
      return false;
  }

  const CExecString exec{*targetItem, GetTarget(*targetItem)};
  const bool isPlayMedia{exec.GetFunction() == "playmedia"};

  // video select action setting is for files only, except exec func is playmedia...
  if (targetItem->HasVideoInfoTag() && (!targetItem->IsFolder() || isPlayMedia))
  {
    const std::string targetWindow{GetTarget(*targetItem)};
    if (!targetWindow.empty())
      targetItem->SetProperty("targetwindow", targetWindow);

    KODI::VIDEO::GUILIB::CVideoSelectActionProcessor proc{targetItem};
    if (proc.ProcessDefaultAction())
      return true;
  }

  // exec the execute string for the original (!) item
  CFileItem fileItem{*std::static_pointer_cast<CFileItem>(item)};

  if (fileItem.HasProperty("node.target_url"))
    fileItem.SetPath(fileItem.GetProperty("node.target_url").asString());

  return CGUIBuiltinsUtils::ExecuteAction({fileItem, GetTarget(fileItem)}, targetItem);
}

bool CDirectoryProvider::OnPlay(const std::shared_ptr<CGUIListItem>& item)
{
  std::shared_ptr<CFileItem> targetItem{std::static_pointer_cast<CFileItem>(item)};

  if (targetItem->IsFavourite())
  {
    targetItem = CServiceBroker::GetFavouritesService().ResolveFavourite(*targetItem);
    if (!targetItem)
      return false;
  }

  // video play action setting is for files and folders...
  if (targetItem->HasVideoInfoTag() ||
      (targetItem->IsFolder() && VIDEO::UTILS::IsItemPlayable(*targetItem)))
  {
    KODI::VIDEO::GUILIB::CVideoPlayActionProcessor proc{targetItem};
    if (proc.ProcessDefaultAction())
      return true;
  }

  if (CPlayerUtils::IsItemPlayable(*targetItem))
  {
    const CExecString exec{*targetItem, GetTarget(*targetItem)};
    if (exec.GetFunction() == "playmedia")
    {
      // exec as is
      return CGUIBuiltinsUtils::ExecuteAction(exec, targetItem);
    }
    else
    {
      // build a playmedia execute string for given target and exec this
      return CGUIBuiltinsUtils::ExecutePlayMediaAskResume(targetItem);
    }
  }
  return true;
}

bool CDirectoryProvider::OnInfo(const std::shared_ptr<CGUIListItem>& item)
{
  const auto fileItem{std::static_pointer_cast<CFileItem>(item)};
  const auto targetItem{fileItem->IsFavourite()
                            ? CServiceBroker::GetFavouritesService().ResolveFavourite(*fileItem)
                            : fileItem};

  return CGUIContentUtils::ShowInfoForItem(*targetItem);
}

bool CDirectoryProvider::OnContextMenu(const std::shared_ptr<CGUIListItem>& item)
{
  const auto fileItem{std::static_pointer_cast<CFileItem>(item)};
  const std::string target{GetTarget(*fileItem)};
  if (!target.empty())
    fileItem->SetProperty("targetwindow", target);

  return CONTEXTMENU::ShowFor(fileItem, CContextMenuManager::MAIN);
}

bool CDirectoryProvider::HasPendingUpdateLocked() const
{
  return m_jobID || m_jobPending || m_completedResult.has_value() ||
         m_updateState == UpdateState::INVALIDATED;
}

bool CDirectoryProvider::IsUpdating() const
{
  {
    std::unique_lock lock(*m_section);
    if (HasPendingUpdateLocked())
      return true;
  }

  std::unique_lock subscriptionLock(m_subscriptionSection);
  return m_subscriber && !m_subscriber->IsReadyToUse();
}

std::optional<bool> CDirectoryProvider::TryIsUpdating() const
{
  if (typeid(*this) != typeid(CDirectoryProvider))
    return std::nullopt;
  {
    std::unique_lock lock(*m_section, std::try_to_lock);
    if (!lock.owns_lock())
      return std::nullopt;
    if (HasPendingUpdateLocked())
      return true;
  }

  // Match the original lock scopes, including the early pending-job answer.
  // Subscriber readiness is either constant or an atomic PVR-started read.
  std::unique_lock subscriptionLock(m_subscriptionSection, std::try_to_lock);
  if (!subscriptionLock.owns_lock())
    return std::nullopt;
  return m_subscriber && !m_subscriber->IsReadyToUse();
}

std::optional<bool> CDirectoryProvider::TryObserveUpdating() const
{
  if (typeid(*this) != typeid(CDirectoryProvider))
    return std::nullopt;

  // Return the value and its authority from the same protected observation.
  // Never wait for the subscription lock while holding the request lock:
  // subscription retirement can drain a callback that needs m_section.
  std::unique_lock lock(*m_section, std::try_to_lock);
  if (!lock.owns_lock())
    return std::nullopt;
  std::unique_lock subscriptionLock(m_subscriptionSection, std::try_to_lock);
  if (!subscriptionLock.owns_lock())
    return std::nullopt;

  // PVR readiness changes independently of directory invalidation. A pending
  // request does not confer authority over the later readiness transition.
  if (URIUtils::IsProtocol(m_currentUrl, "pvr") ||
      (m_subscriber && typeid(*m_subscriber) != typeid(CSubscriber) &&
       typeid(*m_subscriber) != typeid(CAddonsSubscriber) &&
       typeid(*m_subscriber) != typeid(CFavouritesSubscriber)))
    return std::nullopt;

  return HasPendingUpdateLocked();
}

bool CDirectoryProvider::UpdateLimit()
{
  unsigned int value = m_limit.GetIntValue(GetParentId());
  if (value == m_currentLimit)
    return false;

  m_currentLimit = value;
  return true;
}

bool CDirectoryProvider::UpdateBrowse()
{
  const std::string stringValue{m_browse.GetLabel(GetParentId(), false)};
  BrowseMode value{m_currentBrowse};
  if (StringUtils::EqualsNoCase(stringValue, "always"))
    value = BrowseMode::ALWAYS;
  else if (StringUtils::EqualsNoCase(stringValue, "auto"))
    value = BrowseMode::AUTO;
  else if (StringUtils::EqualsNoCase(stringValue, "never"))
    value = BrowseMode::NEVER;

  if (value == m_currentBrowse)
    return false;

  m_currentBrowse = value;
  return true;
}

bool CDirectoryProvider::UpdateSort()
{
  SortBy sortMethod(SortUtils::SortMethodFromString(m_sortMethod.GetLabel(GetParentId(), false)));
  SortOrder sortOrder(SortUtils::SortOrderFromString(m_sortOrder.GetLabel(GetParentId(), false)));
  if (sortOrder == SortOrder::NONE)
    sortOrder = SortOrder::ASCENDING;

  if (sortMethod == m_currentSort.sortBy && sortOrder == m_currentSort.sortOrder)
    return false;

  m_currentSort.sortBy = sortMethod;
  m_currentSort.sortOrder = sortOrder;
  m_currentSort.sortAttributes = SortAttributeIgnoreFolders;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING))
    m_currentSort.sortAttributes =
        static_cast<SortAttribute>(m_currentSort.sortAttributes | SortAttributeIgnoreArticle);

  return true;
}

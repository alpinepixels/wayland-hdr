/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/GUIInfoProviders.h"

#include "FileItem.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/WindowIDs.h"

#include "guilib/guiinfo/IGUIInfoProvider.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "pvr/guilib/guiinfo/PVRGUIInfo.h"
#include "utils/FlightOwnerCausality.h"

#include <algorithm>
#include <typeinfo>

using namespace KODI::GUILIB::GUIINFO;

CGUIInfoProviders::CGUIInfoProviders()
{
  RegisterProvider(&m_guiControlsGUIInfo);
  RegisterProvider(
      &m_videoGUIInfo); // Note: video info provider must be registered before music info provider,
  // because of music videos having both a video info tag and a music info tag
  // and video info tag always has to be evaluated first.
  RegisterProvider(&m_musicGUIInfo);
  RegisterProvider(&m_picturesGUIInfo);
  RegisterProvider(&m_playerGUIInfo);
  RegisterProvider(&m_libraryGUIInfo);
  RegisterProvider(&m_addonsGUIInfo);
  RegisterProvider(&m_weatherGUIInfo);
  RegisterProvider(&m_gamesGUIInfo);
  RegisterProvider(&m_systemGUIInfo);
  RegisterProvider(&m_visualisationGUIInfo);
  RegisterProvider(&m_skinGUIInfo);
}

CGUIInfoProviders::~CGUIInfoProviders()
{
  UnregisterProvider(&m_skinGUIInfo);
  UnregisterProvider(&m_visualisationGUIInfo);
  UnregisterProvider(&m_systemGUIInfo);
  UnregisterProvider(&m_gamesGUIInfo);
  UnregisterProvider(&m_weatherGUIInfo);
  UnregisterProvider(&m_addonsGUIInfo);
  UnregisterProvider(&m_libraryGUIInfo);
  UnregisterProvider(&m_playerGUIInfo);
  UnregisterProvider(&m_picturesGUIInfo);
  UnregisterProvider(&m_musicGUIInfo);
  UnregisterProvider(&m_videoGUIInfo);
  UnregisterProvider(&m_guiControlsGUIInfo);
}

void CGUIInfoProviders::RegisterProvider(IGUIInfoProvider* provider, bool bAppend /* = true */)
{
  auto it = std::ranges::find(m_providers, provider);
  if (it == m_providers.end())
  {
    RevokeWindowConditionRoute();
    if (bAppend)
      m_providers.emplace_back(provider);
    else
      m_providers.insert(m_providers.begin(), provider);
    PublishWindowConditionRoute();
  }
}

void CGUIInfoProviders::UnregisterProvider(IGUIInfoProvider* provider)
{
  auto it = std::ranges::find(m_providers, provider);
  if (it != m_providers.end())
  {
    RevokeWindowConditionRoute();
    m_providers.erase(it);
    PublishWindowConditionRoute();
  }
}

bool CGUIInfoProviders::InitCurrentItem(CFileItem* item) const
{
  bool bReturn = false;

  for (const auto& provider : m_providers)
  {
    bReturn = provider->InitCurrentItem(item);
  }
  return bReturn;
}

void CGUIInfoProviders::RevokeWindowConditionRoute()
{
  const auto token = m_windowConditionRoute.load(std::memory_order_relaxed);
  m_windowConditionRoute.store((token & ~uint64_t{1}) + 2, std::memory_order_release);
}

void CGUIInfoProviders::PublishWindowConditionRoute()
{
  if (HasBoundedWindowConditionRoute())
    m_windowConditionRoute.fetch_or(uint64_t{1}, std::memory_order_release);
}

bool CGUIInfoProviders::HasBoundedWindowConditionRoute() const
{
  for (const auto* provider : m_providers)
  {
    if (provider == &m_guiControlsGUIInfo)
      return true;
    // PVR explicitly declines these bounded controls information IDs before
    // accessing its own locks or metadata. Other providers are not admitted.
    if (typeid(*provider) != typeid(PVR::CPVRGUIInfo))
      return false;
  }
  return false;
}

bool CGUIInfoProviders::HasOnlyKnownProviders() const
{
  return std::ranges::all_of(m_providers, [&](const auto* p)
  {
    return p == &m_guiControlsGUIInfo || p == &m_videoGUIInfo || p == &m_musicGUIInfo ||
           p == &m_picturesGUIInfo || p == &m_playerGUIInfo || p == &m_libraryGUIInfo ||
           p == &m_addonsGUIInfo || p == &m_weatherGUIInfo || p == &m_gamesGUIInfo ||
           p == &m_systemGUIInfo || p == &m_visualisationGUIInfo || p == &m_skinGUIInfo ||
           typeid(*p) == typeid(PVR::CPVRGUIInfo);
  });
}

bool CGUIInfoProviders::HasPvrProvider() const
{
  return std::ranges::any_of(m_providers, [](const auto* provider)
  { return typeid(*provider) == typeid(PVR::CPVRGUIInfo); });
}

bool CGUIInfoProviders::IsObservableCurrentItem(const CFileItem* item) const
{
  // The ordinary current item is published by CGUIInfoManager. Shared PVR tags and
  // external providers may change independently of those publication boundaries.
  return item && !item->HasPVRChannelGroupMemberInfoTag() && !item->IsPVRChannel() &&
         !item->IsPVRRecording() && !item->IsEPG() && !item->IsPVRTimer() &&
         HasOnlyKnownProviders();
}

bool CGUIInfoProviders::GetLabel(std::string& value,
                                 const CFileItem* item,
                                 int contextWindow,
                                 const CGUIInfo& info,
                                 std::string* fallback,
                                 bool currentItemQuery,
                                 bool managerOwnsUnansweredQuery) const
{
  const auto unknown = [&]()
  {
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    if (GUIProcessingObservationScope::IsInformationCandidate() && KODI::UTILS::CAUSAL::Enabled())
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GUI_MAINTENANCE,
          KODI::UTILS::FlightEvent::STATE, 2,
          {KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(contextWindow),
           static_cast<uint64_t>(info.GetInfo())});
  };
  const bool currentVideoMetadata =
      (info.GetInfo() == VIDEOPLAYER_TITLE || info.GetInfo() == VIDEOPLAYER_YEAR) &&
      currentItemQuery && !info.GetData1() && IsObservableCurrentItem(item);
  for (const auto& provider : m_providers)
  {
    std::optional<std::chrono::steady_clock::time_point> weatherDeadline;
    const bool weatherData = provider == &m_weatherGUIInfo && info.GetInfo() == WEATHER_DATA;
    if (weatherData ? m_weatherGUIInfo.GetDataLabel(value, info, &weatherDeadline)
                    : provider->GetLabel(value, item, contextWindow, info, fallback))
    {
      const auto id = info.GetInfo();
      const bool qualifiedWeather = weatherData && weatherDeadline && HasOnlyKnownProviders();
      if (qualifiedWeather)
        GUIProcessingObservationScope::ObserveDeadline(*weatherDeadline);
      const bool pvrClockLabel = typeid(*provider) == typeid(PVR::CPVRGUIInfo) &&
          HasOnlyKnownProviders() &&
          (id == PVR_EPG_EVENT_ELAPSED_TIME || id == PVR_EPG_EVENT_REMAINING_TIME ||
           id == PVR_EPG_EVENT_FINISH_TIME);
      if (pvrClockLabel)
        GUIProcessingObservationScope::ObserveNextWallClockSecond();
      const bool qualified =
          qualifiedWeather ||
          (provider == &m_guiControlsGUIInfo && id == WINDOW_PROPERTY &&
           ((info.GetData1() && info.GetData1() != WINDOW_INVALID) ||
            (!info.GetData1() && contextWindow != 0 && contextWindow != WINDOW_INVALID))) ||
          (provider == &m_playerGUIInfo &&
           (id == PLAYER_SEEKNUMERIC || id == PLAYER_CACHELEVEL || id == PLAYER_SEEKOFFSET ||
            id == PLAYER_SEEKSTEPSIZE || id == PLAYER_SEEKSTEPVALUE || id == PLAYER_PLAYSPEED ||
            id == PLAYER_CHAPTERCOUNT || id == PLAYER_CHAPTER || id == PLAYER_CHAPTERNAME ||
            ((id == PLAYER_TIME || id == PLAYER_PROGRESS || id == PLAYER_PROGRESS_CACHE ||
              id == PLAYER_FINISH_TIME) && HasOnlyKnownProviders()) ||
            ((id == PLAYER_TIME_REMAINING || id == PLAYER_TIME_SPEED) &&
             HasOnlyKnownProviders()) ||
            (id == PLAYER_DURATION && HasOnlyKnownProviders()) ||
            id == PLAYER_EDITLIST || id == PLAYER_CUTS || id == PLAYER_SCENE_MARKERS ||
            id == PLAYER_CHAPTERS || id == PLAYER_BOOKMARKS ||
            (id == PLAYER_ITEM_ART && currentItemQuery && IsObservableCurrentItem(item)))) ||
          (provider == &m_guiControlsGUIInfo && id == CONTAINER_POSITION &&
           HasOnlyKnownProviders() &&
           m_guiControlsGUIInfo.CanObserveIndexedContainerCursor(contextWindow, info)) ||
          (provider == &m_guiControlsGUIInfo && HasOnlyKnownProviders() &&
           (m_guiControlsGUIInfo.CanObserveIndexedContainerGeometry(contextWindow, info, true) ||
            m_guiControlsGUIInfo.CanObserveImplicitMediaView(contextWindow, info, true))) ||
          (provider == &m_guiControlsGUIInfo && id == CONTROL_GET_LABEL &&
           HasOnlyKnownProviders() &&
           m_guiControlsGUIInfo.CanObserveIndexedControlState(contextWindow, info)) ||
          (provider == &m_skinGUIInfo && id == SKIN_STRING && HasOnlyKnownProviders()) ||
          (provider == &m_videoGUIInfo && currentVideoMetadata) ||
          (id == LISTITEM_DBTYPE && managerOwnsUnansweredQuery && item &&
           item->HasPublishedDatabaseType() && HasOnlyKnownProviders() &&
           (provider == &m_musicGUIInfo || provider == &m_videoGUIInfo)) ||
          // The ordinary audio language is the owner's AV information snapshot.
          // Selection/stream changes publish the AV mailbox before waking the owner.
          (provider == &m_videoGUIInfo && id == VIDEOPLAYER_AUDIO_LANG &&
           currentItemQuery && !info.GetData1() && HasOnlyKnownProviders()) ||
          (provider == &m_systemGUIInfo &&
           (id == SYSTEM_PROFILECOUNT || id == SYSTEM_STEREOSCOPIC_MODE) &&
           HasOnlyKnownProviders()) ||
          (provider == &m_systemGUIInfo && id == SYSTEM_ALARM_POS && HasOnlyKnownProviders() &&
           m_systemGUIInfo.ObserveAlarmPosition(info)) ||
          (provider == &m_systemGUIInfo && m_systemGUIInfo.ObserveResourceInformation(info)) ||
          (id == PVR_CHANNEL_NUMBER_INPUT && typeid(*provider) == typeid(PVR::CPVRGUIInfo)) ||
          (pvrClockLabel) ||
          (provider == &m_systemGUIInfo &&
           (m_systemGUIInfo.ObserveClockInformation(info) ||
            m_systemGUIInfo.ObserveDisplayInformation(info)));
      if (!qualified)
        unknown();
      return true;
    }
  }
  for (const auto& provider : m_providers)
  {
    if (provider->GetFallbackLabel(value, item, contextWindow, info, fallback))
    {
      // A nonempty item label is published metadata. Deriving a title from
      // a path can consult network directories, settings and localization.
      if (!(provider == &m_videoGUIInfo && currentVideoMetadata &&
            info.GetInfo() == VIDEOPLAYER_TITLE && !item->GetLabel().empty()))
        unknown();
      return true;
    }
  }
  // With only the known providers, empty numeric input (including absent PVR)
  // is authoritative. Keep the original fallback lookup, and fail closed for
  // any foreign provider that might have other label semantics.
  const bool knownEmptyInput =
      (info.GetInfo() == PVR_CHANNEL_NUMBER_INPUT || info.GetInfo() == PLAYER_SEEKNUMERIC) &&
      value.empty() &&
      HasOnlyKnownProviders();
  const bool absentPvrFinishTime = info.GetInfo() == PVR_EPG_EVENT_FINISH_TIME &&
                                   value.empty() && HasOnlyKnownProviders() && !HasPvrProvider();
  const auto id = info.GetInfo();
  const bool absentDirectoryLabel =
      (id == CONTAINER_SHOWTITLE || id == CONTAINER_PLUGINCATEGORY ||
       id == CONTAINER_FOLDERNAME) && value.empty() && HasOnlyKnownProviders() &&
      m_guiControlsGUIInfo.CanObserveAbsentMediaWindow(contextWindow);
  const bool absentContainerLabel = value.empty() && HasOnlyKnownProviders() &&
      m_guiControlsGUIInfo.CanObserveAbsentContainerLabel(contextWindow, info);
  const bool absentControlLabel = id == CONTROL_GET_LABEL && value.empty() &&
      HasOnlyKnownProviders() && m_guiControlsGUIInfo.CanObserveIndexedControlState(contextWindow, info);
  if (!knownEmptyInput && !absentPvrFinishTime && !absentDirectoryLabel && !absentControlLabel &&
      !absentContainerLabel && !(currentVideoMetadata && value.empty()) &&
      !(managerOwnsUnansweredQuery &&
        (id == LISTITEM_PROPERTY || id == LISTITEM_ART || id == LISTITEM_LABEL ||
         id == LISTITEM_SORT_LETTER ||
         (id == LISTITEM_DBTYPE && item && item->HasPublishedDatabaseType()) ||
         (item && !item->HasMutableMediaTags() &&
          (id == LISTITEM_PREMIERED || id == LISTITEM_YEAR || id == LISTITEM_DURATION ||
           id == LISTITEM_VIDEO_CODEC || id == LISTITEM_AUDIO_CODEC ||
           id == LISTITEM_AUDIO_LANGUAGE || id == LISTITEM_SUBTITLE_LANGUAGE ||
           id == LISTITEM_STUDIO || id == LISTITEM_VIDEO_RESOLUTION ||
           id == LISTITEM_VIDEO_ASPECT || id == LISTITEM_AUDIO_CHANNELS))) && HasOnlyKnownProviders()))
    unknown();
  return false;
}

bool CGUIInfoProviders::GetInt(int& value,
                               const CGUIListItem* item,
                               int contextWindow,
                               const CGUIInfo& info) const
{
  const auto unknown = [&]()
  {
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    if (GUIProcessingObservationScope::IsInformationCandidate() && KODI::UTILS::CAUSAL::Enabled())
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GUI_MAINTENANCE,
          KODI::UTILS::FlightEvent::STATE, 3,
          {KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(contextWindow),
           static_cast<uint64_t>(info.GetInfo())});
  };
  for (const auto& provider : m_providers)
  {
    if (provider->GetInt(value, item, contextWindow, info))
    {
      const bool pvrProgressLabel = typeid(*provider) == typeid(PVR::CPVRGUIInfo) &&
          info.GetInfo() == PVR_EPG_EVENT_PROGRESS && HasOnlyKnownProviders();
      if (pvrProgressLabel)
        GUIProcessingObservationScope::ObserveNextWallClockSecond();
      if (!(provider == &m_playerGUIInfo &&
            (info.GetInfo() == PLAYER_CACHELEVEL || info.GetInfo() == PLAYER_CHAPTERCOUNT ||
             info.GetInfo() == PLAYER_CHAPTER ||
             (info.GetInfo() == PLAYER_VOLUME && HasOnlyKnownProviders()) ||
             (info.GetInfo() == PLAYER_SEEKBAR && HasOnlyKnownProviders()) ||
             ((info.GetInfo() == PLAYER_PROGRESS || info.GetInfo() == PLAYER_PROGRESS_CACHE) &&
              HasOnlyKnownProviders()))) &&
          !pvrProgressLabel &&
          !(provider == &m_skinGUIInfo && info.GetInfo() == SKIN_INTEGER &&
            HasOnlyKnownProviders()) &&
          !(provider == &m_systemGUIInfo &&
            (m_systemGUIInfo.ObserveResourceInformation(info) ||
             m_systemGUIInfo.ObserveClockInformation(info))))
        unknown();
      return true;
    }
  }
  // Ordinary playback has no PVR producer for these PVR-only integers. Keep
  // their existing zero/unanswered result authoritative only when every
  // registered provider is known and no PVR provider is installed.
  const auto id = info.GetInfo();
  const bool absentPvrInteger = !HasPvrProvider() &&
      (id == PVR_EPG_EVENT_PROGRESS || id == PVR_TIMESHIFT_SEEKBAR);
  // NumItems is a label in the native controls provider. Preserve the
  // unanswered integer result; an authoritative label fallback is sufficient.
  const bool publishedCount = id == CONTAINER_NUM_ITEMS && info.GetData1() &&
      m_guiControlsGUIInfo.CanObserveIndexedContainerGeometry(contextWindow, info, true);
  const bool absentDirectoryFilter = id == CONTAINER_FILTERED &&
      m_guiControlsGUIInfo.CanObserveAbsentMediaWindow(contextWindow);
  if (!HasOnlyKnownProviders() ||
      !(publishedCount || absentDirectoryFilter || id == SYSTEM_PROFILECOUNT ||
        id == SYSTEM_STEREOSCOPIC_MODE ||
        IsPublishedPvrPlaybackCondition(info.GetInfo()) ||
        info.GetInfo() == PLAYER_IS_CHANNEL_PREVIEW_ACTIVE || absentPvrInteger))
    unknown();
  return false;
}

bool CGUIInfoProviders::GetBool(bool& value,
                                const CGUIListItem* item,
                                int contextWindow,
                                const CGUIInfo& info,
                                bool managerOwnsUnansweredQuery,
                                bool currentItemQuery) const
{
  const auto unknown = [&]()
  {
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    if (GUIProcessingObservationScope::IsInformationCandidate() && KODI::UTILS::CAUSAL::Enabled())
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GUI_MAINTENANCE,
          KODI::UTILS::FlightEvent::STATE, 4,
          {KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(contextWindow),
           static_cast<uint64_t>(info.GetInfo())});
  };
  const bool currentItemMetadata =
      currentItemQuery &&
      (info.GetInfo() == VIDEOPLAYER_CONTENT || info.GetInfo() == VIDEOPLAYER_HAS_EPG ||
       info.GetInfo() == MUSICPLAYER_CONTENT) &&
      item && item->IsFileItem() && IsObservableCurrentItem(static_cast<const CFileItem*>(item));
  for (const auto& provider : m_providers)
  {
    // Use the actual qualified sample at the normal provider position, not
    // a second read of mutable worker state after the ordinary result.
    if (provider == &m_guiControlsGUIInfo && info.GetInfo() == CONTAINER_ISUPDATING &&
        HasOnlyKnownProviders())
    {
      if (const auto observed =
              m_guiControlsGUIInfo.TryObserveIndexedContainerUpdating(contextWindow, info))
      {
        value = *observed;
        return true;
      }
    }
    if (provider->GetBool(value, item, contextWindow, info))
    {
      const auto id = info.GetInfo();
      const bool qualified =
          (provider == &m_playerGUIInfo &&
           (id == PLAYER_SHOWINFO || id == PLAYER_SHOWTIME || id == PLAYER_HASPERFORMEDSEEK ||
            id == PLAYER_SEEKING || id == PLAYER_PAUSED || id == PLAYER_CACHING ||
            id == PLAYER_FORWARDING || id == PLAYER_REWINDING || id == PLAYER_PLAYING ||
            id == PLAYER_IS_TEMPO || id == PLAYER_CAN_SEEK || id == PLAYER_CAN_PAUSE ||
            id == PLAYER_SUPPORTS_TEMPO || id == PLAYER_HAS_GAME || id == PLAYER_IS_LIVE ||
            (id == PLAYER_MUTED && HasOnlyKnownProviders()) ||
            ((id == PLAYER_HAS_MEDIA || id == PLAYER_HAS_AUDIO || id == PLAYER_HAS_VIDEO ||
              id == PLAYER_HASDURATION) &&
             HasOnlyKnownProviders()) ||
            id == PLAYER_HAS_SCENE_MARKERS || id == PLAYER_HAS_BOOKMARKS ||
            (id >= static_cast<int>(PLAYER_REWINDING_2x) &&
             id <= static_cast<int>(PLAYER_REWINDING_32x)) ||
            (id >= static_cast<int>(PLAYER_FORWARDING_2x) &&
             id <= static_cast<int>(PLAYER_FORWARDING_32x)))) ||
          (provider == &m_systemGUIInfo &&
           (id == SYSTEM_ALWAYS_TRUE || id == SYSTEM_ALWAYS_FALSE ||
            (id == SYSTEM_HAS_ALARM && HasOnlyKnownProviders()) ||
            (id == SYSTEM_GET_BOOL && info.GetData3() == "gamesgeneral.enable" &&
             HasOnlyKnownProviders()) ||
#if !defined(TARGET_WINDOWS)
            (id == SYSTEM_MEDIA_DVD && HasOnlyKnownProviders()) ||
#endif
            m_systemGUIInfo.ObserveResourceInformation(info) ||
            m_systemGUIInfo.ObserveDisplayInformation(info) ||
            m_systemGUIInfo.ObserveClockInformation(info))) ||
          (provider == &m_addonsGUIInfo && id == SYSTEM_ADDON_IS_ENABLED &&
           HasOnlyKnownProviders()) ||
          (provider == &m_videoGUIInfo && id == VIDEOPLAYER_IS_STEREOSCOPIC &&
           HasOnlyKnownProviders()) ||
          (provider == &m_videoGUIInfo && id == LISTITEM_IS_STEREOSCOPIC &&
           managerOwnsUnansweredQuery && item && item->IsFileItem() &&
           !static_cast<const CFileItem*>(item)->HasMutableMediaTags() && HasOnlyKnownProviders()) ||
          (currentItemMetadata && provider == &m_videoGUIInfo && id == VIDEOPLAYER_CONTENT) ||
          (currentItemMetadata && provider == &m_musicGUIInfo && id == MUSICPLAYER_CONTENT) ||
          (provider == &m_guiControlsGUIInfo &&
           (((id == WINDOW_IS_ACTIVE || id == WINDOW_IS_VISIBLE) && info.GetData1() &&
             info.GetData1() != WINDOW_INVALID) ||
            ((id == WINDOW_IS_ACTIVE || id == WINDOW_IS_VISIBLE) && !info.GetData1() &&
             !info.GetData3().empty() && HasOnlyKnownProviders()))) ||
          (provider == &m_guiControlsGUIInfo && HasOnlyKnownProviders() &&
           (m_guiControlsGUIInfo.CanObserveIndexedControlState(contextWindow, info) ||
            m_guiControlsGUIInfo.CanObserveIndexedContainerCursor(contextWindow, info) ||
            m_guiControlsGUIInfo.CanObserveIndexedContainerGeometry(contextWindow, info, false) ||
            m_guiControlsGUIInfo.CanObserveIndexedContainerScrolling(contextWindow, info) ||
            m_guiControlsGUIInfo.CanObserveImplicitFocusedContainerCondition(contextWindow, info) ||
            m_guiControlsGUIInfo.CanObserveImplicitMediaView(contextWindow, info, false))) ||
          (provider == &m_guiControlsGUIInfo && id == SYSTEM_HAS_ACTIVE_MODAL_DIALOG &&
           HasOnlyKnownProviders()) ||
          (provider == &m_guiControlsGUIInfo && id == CONTAINER_CONTENT &&
           HasOnlyKnownProviders() && m_guiControlsGUIInfo.CanObserveAbsentContainerContent(contextWindow)) ||
          (provider == &m_skinGUIInfo &&
           (id == SKIN_BOOL || id == SKIN_STRING || id == SKIN_STRING_IS_EQUAL) &&
           HasOnlyKnownProviders()) ||
          (typeid(*provider) == typeid(PVR::CPVRGUIInfo) &&
           (IsPublishedPvrPlaybackCondition(id) || id == PLAYER_IS_CHANNEL_PREVIEW_ACTIVE) &&
           HasOnlyKnownProviders());
      if (!qualified)
        unknown();
      return true;
    }
  }
  // Content providers intentionally decline nonmatching queries. Once all known providers
  // have declined an ordinary current-item content/EPG query, false is authoritative.
  // Do not turn an external or live PVR provider's unanswered query into a qualified negative.
  const auto id = info.GetInfo();
  const bool absentPvrCondition = HasOnlyKnownProviders() && !HasPvrProvider() &&
      (IsPublishedPvrPlaybackCondition(id) || id == PLAYER_IS_CHANNEL_PREVIEW_ACTIVE);
  // A non-PVR current item cannot have channel preview state. Actual PVR
  // channel preview still depends on AV validity and navigator publication.
  const bool absentChannelPreview = id == PLAYER_IS_CHANNEL_PREVIEW_ACTIVE &&
      currentItemQuery && item && item->IsFileItem() &&
      IsObservableCurrentItem(static_cast<const CFileItem*>(item));
  if (currentItemMetadata || absentPvrCondition || absentChannelPreview)
  {
    value = false;
    return true;
  }
  const bool absentDirectoryCondition =
      (id == CONTAINER_FILTERED || id == CONTAINER_SORT_METHOD) && HasOnlyKnownProviders() &&
      m_guiControlsGUIInfo.CanObserveAbsentMediaWindow(contextWindow);
  const bool absentControl = id == CONTROL_IS_VISIBLE && HasOnlyKnownProviders() &&
      m_guiControlsGUIInfo.CanObserveIndexedControlState(contextWindow, info);
  if (!managerOwnsUnansweredQuery && !absentDirectoryCondition && !absentControl)
    unknown();
  return false;
}

void CGUIInfoProviders::UpdateAVInfo(const AudioStreamInfo& audioInfo,
                                     const VideoStreamInfo& videoInfo,
                                     const SubtitleStreamInfo& subtitleInfo) const
{
  for (const auto& provider : m_providers)
  {
    provider->UpdateAVInfo(audioInfo, videoInfo, subtitleInfo);
  }
}

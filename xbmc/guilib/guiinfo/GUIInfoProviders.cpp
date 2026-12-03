/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/GUIInfoProviders.h"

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
    if (bAppend)
      m_providers.emplace_back(provider);
    else
      m_providers.insert(m_providers.begin(), provider);
  }
}

void CGUIInfoProviders::UnregisterProvider(IGUIInfoProvider* provider)
{
  auto it = std::ranges::find(m_providers, provider);
  if (it != m_providers.end())
    m_providers.erase(it);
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

bool CGUIInfoProviders::GetLabel(std::string& value,
                                 const CFileItem* item,
                                 int contextWindow,
                                 const CGUIInfo& info,
                                 std::string* fallback) const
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
  for (const auto& provider : m_providers)
  {
    if (provider->GetLabel(value, item, contextWindow, info, fallback))
    {
      const auto id = info.GetInfo();
      const bool qualified =
          (provider == &m_guiControlsGUIInfo && id == WINDOW_PROPERTY &&
           ((info.GetData1() && info.GetData1() != WINDOW_INVALID) ||
            (!info.GetData1() && contextWindow != 0 && contextWindow != WINDOW_INVALID))) ||
          (provider == &m_playerGUIInfo && (id == PLAYER_SEEKNUMERIC || id == PLAYER_CACHELEVEL)) ||
          (provider == &m_systemGUIInfo && m_systemGUIInfo.ObserveResourceInformation(info)) ||
          (id == PVR_CHANNEL_NUMBER_INPUT && typeid(*provider) == typeid(PVR::CPVRGUIInfo));
      if (!qualified)
        unknown();
      return true;
    }
  }
  for (const auto& provider : m_providers)
  {
    if (provider->GetFallbackLabel(value, item, contextWindow, info, fallback))
    {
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
      std::ranges::all_of(m_providers, [&](const auto* p)
      {
        return p == &m_guiControlsGUIInfo || p == &m_videoGUIInfo || p == &m_musicGUIInfo ||
               p == &m_picturesGUIInfo || p == &m_playerGUIInfo || p == &m_libraryGUIInfo ||
               p == &m_addonsGUIInfo || p == &m_weatherGUIInfo || p == &m_gamesGUIInfo ||
               p == &m_systemGUIInfo || p == &m_visualisationGUIInfo || p == &m_skinGUIInfo ||
               typeid(*p) == typeid(PVR::CPVRGUIInfo);
      });
  if (!knownEmptyInput)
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
      if (!(provider == &m_playerGUIInfo && info.GetInfo() == PLAYER_CACHELEVEL) &&
          !(provider == &m_systemGUIInfo && m_systemGUIInfo.ObserveResourceInformation(info)))
        unknown();
      return true;
    }
  }
  unknown();
  return false;
}

bool CGUIInfoProviders::GetBool(bool& value,
                                const CGUIListItem* item,
                                int contextWindow,
                                const CGUIInfo& info,
                                bool managerOwnsUnansweredQuery) const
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
  for (const auto& provider : m_providers)
  {
    if (provider->GetBool(value, item, contextWindow, info))
    {
      const auto id = info.GetInfo();
      const bool qualified =
          (provider == &m_playerGUIInfo &&
           (id == PLAYER_SHOWINFO || id == PLAYER_SHOWTIME || id == PLAYER_HASPERFORMEDSEEK ||
            id == PLAYER_SEEKING || id == PLAYER_PAUSED || id == PLAYER_CACHING ||
            id == PLAYER_FORWARDING || id == PLAYER_REWINDING)) ||
          (provider == &m_systemGUIInfo &&
           (id == SYSTEM_ALWAYS_TRUE || id == SYSTEM_ALWAYS_FALSE ||
            m_systemGUIInfo.ObserveResourceInformation(info))) ||
          (provider == &m_guiControlsGUIInfo &&
           (id == WINDOW_IS_ACTIVE || id == WINDOW_IS_VISIBLE) && info.GetData1() &&
           info.GetData1() != WINDOW_INVALID);
      if (!qualified)
        unknown();
      return true;
    }
  }
  if (!managerOwnsUnansweredQuery)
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

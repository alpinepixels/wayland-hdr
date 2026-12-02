/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/ApplicationWakeSignal.h"
#include "threads/CriticalSection.h"
#include "windowing/XBMC_events.h"

#include <deque>
#include <source_location>
#include <string_view>

class CApplication;

namespace KODI::APPLICATION
{
// Diagnostic only. Encode the exact source-relative file hash and line in the
// otherwise empty subject of GUI-state/script-work records. Do not use this
// value as a scheduling reason, dependency certificate or resource identity.
constexpr uint64_t WakePublisherIdentity(std::string_view file, uint32_t line) noexcept
{
  const auto root = file.rfind("/xbmc/");
  const auto windowsRoot = file.rfind("\\xbmc\\");
  if (root != std::string_view::npos)
    file.remove_prefix(root + 1);
  else if (windowsRoot != std::string_view::npos)
    file.remove_prefix(windowsRoot + 1);
  uint32_t hash = 2166136261u;
  for (const char c : file)
    hash = (hash ^ static_cast<unsigned char>(c == '\\' ? '/' : c)) * 16777619u;
  return (static_cast<uint64_t>(hash) << 32) | line;
}
} // namespace KODI::APPLICATION

class CAppInboundProtocol
{
  friend class CApplication;

public:
  CAppInboundProtocol(CApplication& app);
  bool OnEvent(const XBMC_Event& newEvent);
  void SetRenderGUI(bool renderGUI);
  void Close();
  void NotifyWorkAvailable(
      ApplicationWakeReason reason, uint64_t relatedIdentity = 0, uint64_t dependencyTrace = 0,
      std::source_location publisher = std::source_location::current())
  {
    if (relatedIdentity == 0 &&
        (reason == ApplicationWakeReason::GUI_STATE ||
         reason == ApplicationWakeReason::PLAYER_CACHE_LEVEL ||
         reason == ApplicationWakeReason::SCRIPT_WORK) &&
        KODI::UTILS::FlightRecorderIsEnabled())
      relatedIdentity =
          KODI::APPLICATION::WakePublisherIdentity(publisher.file_name(), publisher.line());
    m_workAvailable.Notify(reason, relatedIdentity, dependencyTrace);
  }
  CApplicationWakeSignal& WorkAvailable() { return m_workAvailable; }

protected:
  void HandleEvents();

  struct QueuedAppEvent
  {
    XBMC_Event event{};
    uint64_t diagnosticIdentity{};
    uint64_t arrivalMonotonicNs{};
    uint64_t keyRepeatOrdinal{};
  };

  bool m_closed = false;
  CApplication &m_pApp;
  std::deque<QueuedAppEvent> m_portEvents;
  CCriticalSection m_portSection;
  CApplicationWakeSignal m_workAvailable;
};

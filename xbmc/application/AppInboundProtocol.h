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

class CApplication;

class CAppInboundProtocol
{
  friend class CApplication;

public:
  CAppInboundProtocol(CApplication& app);
  bool OnEvent(const XBMC_Event& newEvent);
  void SetRenderGUI(bool renderGUI);
  void Close();
  void NotifyWorkAvailable(ApplicationWakeReason reason,
                           uint64_t relatedIdentity = 0, uint64_t dependencyTrace = 0)
  {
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

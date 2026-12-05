/*
 *  Copyright (C) 2017-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

class CEvent;

// A scoped registration, not a polling thread. The manager serializes event
// notification with unregistering, so the event may be destroyed on return.
class CRunningScriptObserver
{
public:
  CRunningScriptObserver(int scriptId, CEvent& evt);
  ~CRunningScriptObserver();
  CRunningScriptObserver(const CRunningScriptObserver&) = delete;
  CRunningScriptObserver& operator=(const CRunningScriptObserver&) = delete;

private:
  const int m_scriptId;
  CEvent& m_event;
};

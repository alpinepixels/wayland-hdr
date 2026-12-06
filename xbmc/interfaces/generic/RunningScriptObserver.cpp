/*
 *  Copyright (C) 2017-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RunningScriptObserver.h"

#include "interfaces/generic/ScriptInvocationManager.h"

CRunningScriptObserver::CRunningScriptObserver(int scriptId, CEvent& evt)
  : m_scriptId(scriptId), m_event(evt)
{
  CScriptInvocationManager::GetInstance().ObserveCompletion(m_scriptId, m_event);
}

CRunningScriptObserver::~CRunningScriptObserver()
{
  CScriptInvocationManager::GetInstance().RemoveCompletionObserver(m_scriptId, m_event);
}

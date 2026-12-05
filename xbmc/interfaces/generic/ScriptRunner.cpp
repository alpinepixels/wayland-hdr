/*
 *  Copyright (C) 2017-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScriptRunner.h"
#include "application/Application.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/WindowTranslator.h"
#include "interfaces/generic/LanguageInvokerThread.h"
#include "interfaces/generic/RunningScriptObserver.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <vector>

using namespace std::chrono_literals;

bool CScriptRunner::IsProtectedBusyDialogBuiltin(const std::string& function,
                                                 const std::vector<std::string>& params)
{
  return !params.empty() && !StringUtils::EqualsNoCase(params.front(), "all") &&
         (StringUtils::EqualsNoCase(function, "activatewindow") ||
          StringUtils::EqualsNoCase(function, "closedialog") ||
          StringUtils::EqualsNoCase(function, "dialog.close")) &&
         CWindowTranslator::TranslateWindow(params.front()) == WINDOW_DIALOG_BUSY;
}

bool CScriptRunner::SuppressBusyDialogBuiltin(const std::string& function,
                                             const std::vector<std::string>& params)
{
  if (!CLanguageInvokerThread::CurrentExecutionIsBackgroundRefresh() || params.empty() ||
      StringUtils::EqualsNoCase(params.front(), "all"))
    return false;

  // Suppress both ends of this presentation-only pair. A late background
  // close must not close a busy dialog owned by a foreground operation.
  if (!StringUtils::EqualsNoCase(function, "activatewindow") &&
      !StringUtils::EqualsNoCase(function, "dialog.close") &&
      !StringUtils::EqualsNoCase(function, "closedialog"))
    return false;

  return CWindowTranslator::TranslateWindow(params.front()) == WINDOW_DIALOG_BUSY_NOCANCEL;
}

ADDON::AddonPtr CScriptRunner::GetAddon() const
{
  return m_addon;
}

CScriptRunner::CScriptRunner() : m_scriptDone(true)
{ }

bool CScriptRunner::RunScript(const ADDON::AddonPtr& addon,
                              const CURL& url,
                              int handle,
                              bool resume,
                              bool backgroundRefresh)
{
  return RunScriptInternal(addon, url, handle, resume, true, backgroundRefresh);
}

void CScriptRunner::SetDone()
{
  m_scriptDone.Set();
}

void CScriptRunner::NotifyCancellation()
{
  m_scriptDone.Set();
}

int CScriptRunner::ExecuteScript(const ADDON::AddonPtr& addon, const CURL& path, bool resume)
{
  return ExecuteScript(addon, path, -1, resume);
}

int CScriptRunner::ExecuteScript(const ADDON::AddonPtr& addon,
                                 CURL url,
                                 int handle,
                                 bool resume,
                                 bool backgroundRefresh)
{
  if (addon == nullptr)
    return false;

  // get options and remove them from the URL because we can then use the url
  // to generate the base path which is passed to the add-on script
  auto options = url.GetOptions();
  url.SetOptions("");

  // setup our parameters to send the script
  std::vector<std::string> argv = {url.Get(), // base path
                                   StringUtils::Format("{:d}", handle), options,
                                   StringUtils::Format("resume:{}", resume)};

  bool reuseLanguageInvoker = false;
  const auto reuseLanguageInvokerIt = addon->ExtraInfo().find("reuselanguageinvoker");
  if (reuseLanguageInvokerIt != addon->ExtraInfo().end())
    reuseLanguageInvoker = reuseLanguageInvokerIt->second == "true";

  // run the script
  CLog::Log(LOGDEBUG, "CScriptRunner: running add-on script {:s}('{:s}', '{:s}', '{:s}')",
            addon->Name(), argv[0], argv[1], argv[2]);
  int scriptId = CScriptInvocationManager::GetInstance().ExecuteAsync(addon->LibPath(), addon, argv,
                                                                      reuseLanguageInvoker, handle,
                                                                      backgroundRefresh);
  if (scriptId < 0)
    CLog::Log(LOGERROR, "CScriptRunner: unable to run add-on script {:s}", addon->Name());

  return scriptId;
}

bool CScriptRunner::RunScriptInternal(
    const ADDON::AddonPtr& addon, const CURL& url, int handle, bool resume, bool wait,
    bool backgroundRefresh)
{
  if (addon == nullptr)
    return false;

  // reset our wait event
  m_scriptDone.Reset();
  // Cancellation before reset is observed here; cancellation afterwards wakes
  // the event. Never admit a known cancelled attempt.
  if (IsCancelled())
    return false;

  // store the add-on
  m_addon = addon;

  int scriptId = ExecuteScript(addon, url, handle, resume, backgroundRefresh);
  if (scriptId < 0)
    return false;

  // we don't need to wait for the script to end
  if (!wait)
    return true;

  // wait for our script to finish
  return WaitOnScriptResult(scriptId, addon->LibPath(), addon->Name());
}

bool CScriptRunner::WaitOnScriptResult(int scriptId,
                                       const std::string& path,
                                       const std::string& name)
{
  bool cancelled = false;
  // Register before either wait. Completion before registration is handled by
  // the manager, and the observer is retired before this result event can die.
  CRunningScriptObserver scriptObs(scriptId, m_scriptDone);

  // Add-on scripts can be called from the main and other threads. If called
  // form the main thread, we need to bring up the BusyDialog in order to
  // keep the render loop alive
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    if (!g_application.WaitForEventWithExternalCalls(m_scriptDone, 20ms))
    {
      auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
      // A closing progress dialog stops pumping the render loop once it becomes inactive.
      if (wm.GetTopmostModalDialog(true) == WINDOW_DIALOG_PROGRESS)
      {
        auto progress = wm.GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
        if (!progress->WaitOnEvent(m_scriptDone))
          cancelled = true;
      }
      else if (!CGUIDialogBusy::WaitOnEvent(
                   m_scriptDone, 200, true,
                   CGUIDialogBusy::InitialWaitPolicy::ADMIT_EXTERNAL_CALLS))
        cancelled = true;
    }
  }
  else
  {
    // Result callback, exact script completion, or cancellation wakes this
    // wait. A cancelled request proceeds directly to the existing stop path.
    m_scriptDone.Wait();
  }

  const bool requestCancelled = IsCancelled();
  if (cancelled || requestCancelled)
  {
    CLog::Log(LOGDEBUG, "OWNERSHIP script_cancel execution={} waiter_cancel={} request_cancel={}",
              scriptId, cancelled, requestCancelled);
    // cancel the script
    if (scriptId != -1 && CScriptInvocationManager::GetInstance().IsRunning(scriptId))
    {
      CLog::Log(LOGDEBUG, "CScriptRunner: cancelling add-on script {:s} (id = {:d})", name,
                scriptId);
      CScriptInvocationManager::GetInstance().RetireAsync(scriptId);
    }
  }

  return !cancelled && !IsCancelled() && IsSuccessful();
}

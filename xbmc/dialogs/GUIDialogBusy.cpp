/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogBusy.h"

#include "BusyDialogWait.h"
#include "application/Application.h"

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "threads/IRunnable.h"
#include "threads/Thread.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <mutex>
#include <utility>

using namespace std::chrono_literals;

class CBusyWaiter : public CThread
{
  std::shared_ptr<CEvent> m_done;
  IRunnable *m_runnable;
public:
  explicit CBusyWaiter(IRunnable *runnable) :
  CThread(runnable, "waiting"), m_done(new CEvent()),  m_runnable(runnable) { }

  ~CBusyWaiter() override { StopThread(); }

  bool Wait(unsigned int displaytime,
            bool allowCancel,
            CGUIDialogBusy::InitialWaitPolicy initialWait)
  {
    std::shared_ptr<CEvent> e_done(m_done);

    Create();
    auto start = std::chrono::steady_clock::now();
    if (!CGUIDialogBusy::WaitOnEvent(*e_done, displaytime, allowCancel, initialWait))
    {
      m_runnable->Cancel();

      auto end = std::chrono::steady_clock::now();
      auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

      unsigned int remaining =
          (duration.count() >= displaytime) ? 0 : displaytime - duration.count();
      CGUIDialogBusy::WaitOnEvent(*e_done, remaining, false, initialWait);
      return false;
    }
    return true;
  }

  // 'this' is actually deleted from the thread where it's on the stack
  void Process() override
  {
    std::shared_ptr<CEvent> e_done(m_done);

    CThread::Process();
    (*e_done).Set();
  }

};

bool CGUIDialogBusy::Wait(IRunnable* runnable,
                          unsigned int displaytime,
                          bool allowCancel,
                          InitialWaitPolicy initialWait)
{
  if (!runnable)
    return false;
  CBusyWaiter waiter(runnable);
  if (!waiter.Wait(displaytime, allowCancel, initialWait))
  {
    return false;
  }
  return true;
}

bool CGUIDialogBusy::WaitOnEvent(CEvent& event,
                                 unsigned int displaytime,
                                 bool allowCancel,
                                 InitialWaitPolicy initialWait)
{
  bool cancelled = false;
  const auto timeout = std::chrono::milliseconds(displaytime);
  const bool eventReady = initialWait == InitialWaitPolicy::ADMIT_EXTERNAL_CALLS
                              ? g_application.WaitForEventWithExternalCalls(event, timeout)
                              : event.Wait(timeout);
  if (eventReady)
    return true;

  // Only the application owner may admit other callers between render passes.
  // Keep the legacy path for callers whose retained state has not been audited.
  const auto messenger = CServiceBroker::GetAppMessenger();
  auto* const gui = CServiceBroker::GetGUI();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (initialWait == InitialWaitPolicy::ADMIT_EXTERNAL_CALLS && messenger &&
      messenger->IsProcessThread() && gui && winSystem)
  {
    auto& manager = gui->GetWindowManager();
    const auto identity = manager.GetWindowIdentity(WINDOW_DIALOG_BUSY);
    const auto servicesCurrent = [&]
    {
      return CServiceBroker::GetGUI() == gui && CServiceBroker::GetWinSystem() == winSystem;
    };
    const auto withDialog = [&](auto&& action)
    {
      if (!servicesCurrent())
        return false;
      std::unique_lock lock(winSystem->GetGfxContext());
      auto pin = KODI::GUI::PinBusyDialogRegistration(
          identity, manager.GetWindowIdentity(WINDOW_DIALOG_BUSY));
      if (!pin)
        return false;
      action(*static_cast<CGUIDialogBusy*>(pin.get()));
      return true;
    };

    uint32_t level = 0;
    if (!withDialog([&](CGUIDialogBusy& dialog)
        {
          level = ++dialog.m_waiters;
          if (level == 1)
          {
            dialog.m_cancelled = false;
            if (!dialog.m_navigationToken)
              dialog.Open();
          }
        }))
      return true; // Preserve the existing no-dialog behaviour.

    // No borrowed dialog pointer or strong registration owner crosses the
    // blocking wait or the nested application render pass. If the dialog is
    // removed, continue servicing the event without adopting its replacement.
    const bool completed = KODI::GUI::WaitForBusyDialogEvent(
        [&] { return g_application.WaitForEventWithExternalCalls(event, 1ms); },
        [&]
        {
          bool render = true;
          withDialog([&](CGUIDialogBusy& dialog) { render = level == dialog.m_waiters; });
          if (render && servicesCurrent())
            manager.ProcessRenderLoop(false);
          bool cancel = false;
          if (allowCancel)
            withDialog([&](CGUIDialogBusy& dialog) { cancel = dialog.m_cancelled; });
          return !cancel;
        });

    bool repaint = false;
    withDialog([&](CGUIDialogBusy& dialog)
    {
      if (--dialog.m_waiters == 0 && !dialog.m_navigationToken)
      {
        dialog.Close(true);
        repaint = true;
      }
    });
    if (repaint && servicesCurrent())
      manager.ProcessRenderLoop(false);
    return completed;
  }

  if (!eventReady)
  {
    auto* dialog = static_cast<CGUIDialogBusy*>(
        CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_DIALOG_BUSY));
    if (dialog)
    {
      const uint32_t level = ++dialog->m_waiters;
      if (level == 1)
      {
        dialog->m_cancelled = false;
        if (!dialog->m_navigationToken)
          dialog->Open();
      }

      while (!event.Wait(1ms))
      {
        if (level == dialog->m_waiters)
          dialog->ProcessRenderLoop(false);
        if (allowCancel && dialog->m_cancelled)
        {
          cancelled = true;
          break;
        }
      }

      if (--dialog->m_waiters == 0 && !dialog->m_navigationToken)
      {
        dialog->Close(true); // Force close.
        dialog->ProcessRenderLoop(false); // Force repaint.
      }
    }
  }
  return !cancelled;
}

CGUIDialogBusy::CGUIDialogBusy(void)
  : CGUIDialog(WINDOW_DIALOG_BUSY, "DialogBusy.xml", DialogModalityType::MODAL)
{
  m_loadType = LOAD_ON_GUI_INIT;
}

CGUIDialogBusy::~CGUIDialogBusy(void) = default;

void CGUIDialogBusy::Open_Internal(bool bProcessRenderLoop, const std::string& param /* = "" */)
{
  m_bLastVisible = true;
  m_cancelled = false;

  CGUIDialog::Open_Internal(false, param);
}

void CGUIDialogBusy::DoProcess(unsigned int currentTime, CDirtyRegionList &dirtyregions)
{
  bool visible = CServiceBroker::GetGUI()->GetWindowManager().IsModalDialogTopmost(WINDOW_DIALOG_BUSY);
  if(!visible && m_bLastVisible)
    dirtyregions.emplace_back(m_renderRegion);
  m_bLastVisible = visible;

  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogBusy::Render()
{
  if(!m_bLastVisible)
    return;
  CGUIDialog::Render();
}

bool CGUIDialogBusy::BeginNavigation(const std::shared_ptr<CGUIListItem>& token,
                                     std::function<void()> cancel)
{
  auto* gui = CServiceBroker::GetGUI();
  const auto messenger = CServiceBroker::GetAppMessenger();
  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!gui || !winSystem || !token || !cancel || g_application.IsStopping() || !messenger ||
      !messenger->IsProcessThread())
    return false;
  std::unique_lock lock(winSystem->GetGfxContext());
  auto& manager = gui->GetWindowManager();
  auto window = manager.GetWindowShared(WINDOW_DIALOG_BUSY);
  if (!window)
    return false;
  auto& dialog = *static_cast<CGUIDialogBusy*>(window.get());
  if (dialog.m_waiters || dialog.m_navigationToken || dialog.IsDialogRunning())
    return false;
  dialog.m_navigationToken = token;
  dialog.m_navigationCancel = std::move(cancel);
  dialog.Open(false);
  if (!manager.IsWindowRegistered(window) || !dialog.IsDialogRunning() ||
      dialog.m_navigationToken != token)
  {
    if (dialog.m_navigationToken == token)
    {
      dialog.m_navigationToken.reset();
      dialog.m_navigationCancel = {};
    }
    return false;
  }
  return true;
}

void CGUIDialogBusy::EndNavigation(const std::shared_ptr<CGUIListItem>& token)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!gui || !winSystem || !token)
    return;
  std::unique_lock lock(winSystem->GetGfxContext());
  auto window = gui->GetWindowManager().GetWindowShared(WINDOW_DIALOG_BUSY);
  if (!window)
    return;
  auto& dialog = *static_cast<CGUIDialogBusy*>(window.get());
  if (dialog.m_navigationToken != token)
    return;
  // Release ownership before Close dispatches deinitialization.
  dialog.m_navigationToken.reset();
  dialog.m_navigationCancel = {};
  if (!dialog.m_waiters)
    dialog.Close(true);
}

void CGUIDialogBusy::CancelNavigation()
{
  m_navigationToken.reset();
  auto cancel = std::exchange(m_navigationCancel, {});
  if (cancel)
    cancel();
}

void CGUIDialogBusy::OnWindowCloseRequested(int nextWindowID)
{
  if (m_navigationToken)
    CLog::Log(LOGDEBUG, "OWNERSHIP busy_cancel origin=close_requested next_window={} waiters={}",
              nextWindowID, m_waiters);
  CancelNavigation();
  CGUIDialog::OnWindowCloseRequested(nextWindowID);
}

void CGUIDialogBusy::OnDeinitWindow(int nextWindowID)
{
  if (m_navigationToken)
    CLog::Log(LOGDEBUG, "OWNERSHIP busy_cancel origin=deinit next_window={} waiters={}",
              nextWindowID, m_waiters);
  CancelNavigation();
  CGUIDialog::OnDeinitWindow(nextWindowID);
}

bool CGUIDialogBusy::OnBack(int actionID)
{
  if (m_waiters)
    m_cancelled = true;
  else if (m_navigationToken)
  {
    CLog::Log(LOGDEBUG, "OWNERSHIP busy_cancel origin=back action={} waiters={}", actionID, m_waiters);
    CancelNavigation();
    if (!m_waiters && !m_navigationToken)
      Close(true);
  }
  else
    m_cancelled = true;
  return true;
}

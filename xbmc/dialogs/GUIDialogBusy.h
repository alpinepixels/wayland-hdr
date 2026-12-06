/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"

#include <cstdint>
#include <functional>
#include <memory>

class IRunnable;
class CEvent;
class CGUIListItem;

class CGUIDialogBusy : private CGUIDialog
{
  friend class CGUIWindowManager;

public:
  /*! \brief Wait for a runnable to execute off-thread.
   Creates a thread to run the given runnable, and while waiting
   it displays the busy dialog.
   \param runnable the IRunnable to run.
   \param displaytime the time in ms to wait prior to showing the busy dialog (defaults to 100ms)
   \param allowCancel whether the user can cancel the wait, defaults to true.
   \return true if the runnable completes, false if the user cancels early.
   */
  // Admit only callers which have audited state retained across event waits.
  // On the application owner this also permits waits between busy-dialog render passes.
  enum class InitialWaitPolicy
  {
    RETAIN_OWNER,
    ADMIT_EXTERNAL_CALLS,
  };
  static bool Wait(IRunnable* runnable,
                   unsigned int displaytime,
                   bool allowCancel,
                   InitialWaitPolicy initialWait = InitialWaitPolicy::RETAIN_OWNER);

  /*! \brief Wait on an event while displaying the busy dialog.
   Throws up the busy dialog after the given time.
   \param event the CEvent to wait on.
   \param displaytime the time in ms to wait prior to showing the busy dialog (defaults to 100ms)
   \param allowCancel whether the user can cancel the wait, defaults to true.
   \return true if the event completed, false if cancelled.
   */
  static bool WaitOnEvent(CEvent& event,
                          unsigned int displaytime = 100,
                          bool allowCancel = true,
                          InitialWaitPolicy initialWait = InitialWaitPolicy::RETAIN_OWNER);

  // Owner-thread lease for an independently prepared foreground navigation.
  // A nested synchronous waiter can share the dialog but cannot release this lease.
  static bool BeginNavigation(const std::shared_ptr<CGUIListItem>& token,
                              std::function<void()> cancel);
  static void EndNavigation(const std::shared_ptr<CGUIListItem>& token);

private:
  CGUIDialogBusy();
  ~CGUIDialogBusy() override;

  void Open_Internal(bool bProcessRenderLoop, const std::string& param = "") override;
  bool OnBack(int actionID) override;
  void OnWindowCloseRequested(int nextWindowID) override;
  void OnDeinitWindow(int nextWindowID) override;
  void CancelNavigation();
  // Retain the custom last-visible cleanup even after the base dialog closes.
  bool NeedsDialogProcessing() const override
  {
    return m_bLastVisible || CGUIDialog::NeedsDialogProcessing();
  }
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void Render() override;

  bool m_bLastVisible{false};
  bool m_cancelled{false};
  uint32_t m_waiters{0};
  std::shared_ptr<CGUIListItem> m_navigationToken;
  std::function<void()> m_navigationCancel;
};

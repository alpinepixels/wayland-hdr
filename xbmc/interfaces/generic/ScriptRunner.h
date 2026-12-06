/*
 *  Copyright (C) 2017-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "addons/IAddon.h"
#include "threads/Event.h"

#include <string>
#include <vector>

class CScriptRunner
{
public:
  // The cancellable busy dialog belongs to Kodi, not to Python builtins.
  static bool IsProtectedBusyDialogBuiltin(const std::string& function,
                                           const std::vector<std::string>& params);

  // A background refresh must not open or close the shared, non-cancellable
  // busy dialog through a Python builtin. Interactive dialogs are unaffected.
  static bool SuppressBusyDialogBuiltin(const std::string& function,
                                        const std::vector<std::string>& params);

protected:
  CScriptRunner();
  virtual ~CScriptRunner() = default;

  virtual bool IsSuccessful() const = 0;
  virtual bool IsCancelled() const = 0;

  ADDON::AddonPtr GetAddon() const;

  bool RunScript(const ADDON::AddonPtr& addon,
                 const CURL& url,
                 int handle,
                 bool resume,
                 bool backgroundRefresh = false);

  void SetDone();
  // The caller publishes cancellation before waking the same result wait.
  void NotifyCancellation();

  static int ExecuteScript(const ADDON::AddonPtr& addon, const CURL& url, bool resume);
  static int ExecuteScript(const ADDON::AddonPtr& addon,
                           CURL url,
                           int handle,
                           bool resume,
                           bool backgroundRefresh = false);

private:
  friend class CTestScriptRunnerAccess;
  bool RunScriptInternal(
      const ADDON::AddonPtr& addon, const CURL& url, int handle, bool resume,
      bool wait = true, bool backgroundRefresh = false);
  bool WaitOnScriptResult(int scriptId, const std::string& path, const std::string& name);

  ADDON::AddonPtr m_addon;

  CEvent m_scriptDone;
};

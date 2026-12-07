/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/IAddon.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <map>
#include <memory>
#include <set>
#include <thread>
#include <vector>

class CEvent;

class CLanguageInvokerThread;

class CScriptInvocationManager
{
public:
  static CScriptInvocationManager& GetInstance();

  [[nodiscard]] bool HasPendingOwnerWork() const;
  void Process();
  void Uninitialize();

  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::string &extension);
  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::set<std::string> &extensions);
  void UnregisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler);
  bool HasLanguageInvoker(const std::string &script) const;
  std::shared_ptr<ILanguageInvoker> GetLanguageInvoker(const std::string& script);

  /*!
  * \brief Returns addon_handle if last reusable invoker is ready to use.
  */
  int GetReusablePluginHandle(const std::string& script);

  /*!
   * \brief Executes the given script asynchronously in a separate thread.
   *
   * \param script Path to the script to be executed
   * \param addon (Optional) Addon to which the script belongs
   * \param arguments (Optional) List of arguments passed to the script
   * \return -1 if an error occurred, otherwise the ID of the script
   */
  int ExecuteAsync(const std::string& script,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1,
                   bool backgroundRefresh = false);
  /*!
  * \brief Executes the given script asynchronously in a separate thread.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \return -1 if an error occurred, otherwise the ID of the script
  */
  int ExecuteAsync(const std::string& script,
                   const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1,
                   bool backgroundRefresh = false);

  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  */
  int ExecuteSync(const std::string& script,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  */
  int ExecuteSync(const std::string& script,
                  const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  bool Stop(int scriptId, bool wait = false);
  // Revoke execution reuse and transfer potentially blocking stop work to the
  // invocation manager. True means the stop was admitted, not that it finished.
  bool RetireAsync(int scriptId);
  /*!
   *\brief Ask a script to abort without waiting; Stop() then observes its completion.
  */
  void RequestStop(int scriptId);
  bool Stop(const std::string &scriptPath, bool wait = false);

  /*!
   *\brief Stop all running scripts
   *\param wait if kodi should wait for each script to finish (default false)
  */
  void StopRunningScripts(bool wait = false);

  // Register a completion wake against the exact invocation. The observer must
  // unregister before destroying its event; completion and removal serialize.
  void ObserveCompletion(int scriptId, CEvent& event);
  void RemoveCompletionObserver(int scriptId, CEvent& event);

  bool IsRunning(int scriptId) const;
  bool IsRunning(const std::string& scriptPath) const;

protected:
  friend class CLanguageInvokerThread;
  friend class CTestScriptInvocationManagerAccess;

  void OnExecutionDone(int scriptId, bool retired = true);

private:
  CScriptInvocationManager() = default;
  CScriptInvocationManager(const CScriptInvocationManager&) = delete;
  CScriptInvocationManager const& operator=(CScriptInvocationManager const&) = delete;
  virtual ~CScriptInvocationManager();

  struct StopOperation
  {
    ~StopOperation();
    void JoinWorker();
    CEvent completed{true};
    std::thread worker;
    std::thread::id owner;
    bool result{false};
  };

  struct LanguageInvokerThread
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    std::string script;
    bool done;
    std::set<CEvent*> completionObservers{};
    // A completed reusable execution can leave its interpreter alive.
    bool retired = true;
    // Retain stop ownership even if the interpreter publishes its terminal
    // callback first. No thread object is destroyed while stop is in flight.
    std::shared_ptr<StopOperation> stop{};
  };
  using LanguageInvokerThreadMap = std::map<int, LanguageInvokerThread>;
  using LanguageInvocationHandlerMap = std::map<std::string, ILanguageInvocationHandler*>;

  bool CanReuseLocked(const std::string& script) const;
  int AdmitExecutionLocked(const std::string& script,
                           const std::shared_ptr<ILanguageInvoker>& invoker,
                           const ADDON::AddonPtr& addon,
                           const std::vector<std::string>& arguments,
                           bool reusable,
                           int pluginHandle,
                           bool backgroundRefresh = false);
  std::shared_ptr<CLanguageInvokerThread> RevokeExecutionReuseLocked(int scriptId);
  void ReleaseLastInvokerLocked();
  static void PerformStop(CLanguageInvokerThread& thread,
                          StopOperation& operation,
                          int executionId,
                          bool wait);
  static bool WaitForStop(StopOperation& operation);
  bool WaitForExecutionCompletion(int scriptId, uint32_t timeoutMs);

  LanguageInvocationHandlerMap m_invocationHandlers;
  LanguageInvokerThreadMap m_scripts;
  std::shared_ptr<CLanguageInvokerThread> m_lastInvokerThread;
  int m_lastPluginHandle = -1;
  int m_lastExecutionId = -1;

  bool m_admissionClosed{false};
  int m_nextId = 0;
  mutable CCriticalSection m_critSection;
};

/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScriptInvocationManager.h"

#ifdef HAS_PYTHON
#include "interfaces/python/PythonFlightRecorder.h"
namespace PYFlight = KODI::PYTHON::FLIGHT;
#endif

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationProcessTrace.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/generic/LanguageInvokerThread.h"
#include "messaging/ApplicationMessenger.h"
#include "threads/Event.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

CScriptInvocationManager::StopOperation::~StopOperation()
{
  JoinWorker();
}

void CScriptInvocationManager::StopOperation::JoinWorker()
{
  if (worker.joinable())
    worker.join();
}

CScriptInvocationManager::~CScriptInvocationManager()
{
  Uninitialize();
}

CScriptInvocationManager& CScriptInvocationManager::GetInstance()
{
  static CScriptInvocationManager s_instance;
  return s_instance;
}

bool CScriptInvocationManager::HasPendingOwnerWork() const
{
  // The owner still holds GUI guards at this observation boundary. Never wait
  // on a producer lock here; contention conservatively requires a handoff.
  std::unique_lock lock(m_critSection, std::try_to_lock);
  if (!lock.owns_lock())
    return true;
  return std::ranges::any_of(m_scripts, [](const auto& entry) {
           const auto& script = entry.second;
           return script.done && script.retired &&
                  (!script.stop || script.stop->completed.Signaled());
         }) ||
         std::ranges::any_of(m_invocationHandlers,
                             [](const auto& entry) { return entry.second->HasPendingOwnerWork(); });
}

void CScriptInvocationManager::Process()
{
  std::unique_lock lock(m_critSection);
  // Retire thread lifetimes outside the registry lock: destruction may join
  // a thread whose final callback still needs the manager.
  std::vector<LanguageInvokerThread> retired;
  for (auto it = m_scripts.begin(); it != m_scripts.end();)
  {
    if (!it->second.done || !it->second.retired ||
        (it->second.stop && !it->second.stop->completed.Signaled()))
    {
      ++it;
      continue;
    }
    if (m_lastExecutionId == it->first)
    {
      m_lastInvokerThread.reset();
      m_lastExecutionId = -1;
      m_lastPluginHandle = -1;
    }
    retired.emplace_back(std::move(it->second));
    it = m_scripts.erase(it);
  }
  lock.unlock();
  for (auto& script : retired)
  {
    // The record owns the worker join even if a synchronous caller retains
    // a reference to the completed stop operation. Never repeat Stop().
    if (script.stop)
      script.stop->JoinWorker();
    if (script.thread)
      script.thread->JoinRetired();
  }
  retired.clear();

  // let the invocation handlers do their processing
  std::ranges::for_each(m_invocationHandlers, [](auto& handler) { handler.second->Process(); });
}

void CScriptInvocationManager::Uninitialize()
{
#ifdef HAS_PYTHON
  PYFlight::Detail(PYFlight::Event::Audit, 0, 0, 0, 0, "manager-stop-begin");
#endif
  // Close admission before taking the retirement snapshot. Registration and
  // admission cannot race handler teardown after this terminal boundary.
  {
    std::unique_lock lock(m_critSection);
    m_admissionClosed = true;
  }
  // Process may join retired lifetimes. Do not retain the registry lock.
  Process();
  std::unique_lock lock(m_critSection);

  // it is safe to release early, thread must be in m_scripts too
  m_lastInvokerThread = nullptr;
  m_lastExecutionId = -1;
  m_lastPluginHandle = -1;

  // make sure all scripts are done
  std::vector<LanguageInvokerThread> tempList;
  std::ranges::transform(m_scripts, std::back_inserter(tempList),
                         [](const auto& script) { return script.second; });

  // Registry retirement must also wake waiters whose script can no longer be
  // observed. Do not leave an event registered across registry destruction.
  for (const auto& [id, script] : m_scripts)
    for (auto* event : script.completionObservers)
      event->Set();
  m_scripts.clear();

  // we can leave the lock now
  lock.unlock();

  // finally stop and remove the finished threads but we do it outside of any
  // locks in case of any callbacks from the stop or destruction logic of
  // CLanguageInvokerThread or the ILanguageInvoker implementation
  std::ranges::for_each(tempList,
                        [](auto& val)
                        {
                          if (!val.thread)
                            return;
                          if (val.stop)
                          {
                            // No second language-specific stop while the exact
                            // admitted stop operation owns termination.
                            WaitForStop(*val.stop);
                            val.stop->JoinWorker();
                            val.thread->JoinRetired();
                          }
                          else if (!val.retired)
                            val.thread->Stop(true);
                          else
                            val.thread->JoinRetired();
                        });

  tempList.clear();

  lock.lock();

  // uninitialize all invocation handlers and then remove them
  std::ranges::for_each(m_invocationHandlers,
                        [](auto& handler) { handler.second->Uninitialize(); });

  m_invocationHandlers.clear();
#ifdef HAS_PYTHON
  PYFlight::Detail(PYFlight::Event::Audit, 0, 0, 0, 0, "manager-stop-end");
#endif
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::string& extension)
{
  if (invocationHandler == nullptr || extension.empty())
    return;

  std::string ext = extension;
  StringUtils::ToLower(ext);
  if (!StringUtils::StartsWithNoCase(ext, "."))
    ext = "." + ext;

  std::unique_lock lock(m_critSection);

  if (m_admissionClosed)
    return;

  const bool known =
      std::ranges::any_of(m_invocationHandlers, [invocationHandler](const auto& handler)
                          { return handler.second == invocationHandler; });

  bool inserted;
  std::tie(std::ignore, inserted) = m_invocationHandlers.emplace(ext, invocationHandler);

  // automatically initialize the invocation handler if it's a new one
  if (inserted && !known)
    invocationHandler->Initialize();
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::set<std::string>& extensions)
{
  if (invocationHandler == nullptr || extensions.empty())
    return;

  std::ranges::for_each(extensions, [&invocationHandler, this](const auto& extension)
                        { RegisterLanguageInvocationHandler(invocationHandler, extension); });
}

void CScriptInvocationManager::UnregisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler)
{
  if (invocationHandler == nullptr)
    return;

  std::unique_lock lock(m_critSection);
  //  get all extensions of the given language invoker
  std::erase_if(m_invocationHandlers, [&invocationHandler](const auto& handler)
                { return handler.second == invocationHandler; });

  // automatically uninitialize the invocation handler
  invocationHandler->Uninitialize();
}

bool CScriptInvocationManager::HasLanguageInvoker(const std::string& script) const
{
  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);

  std::unique_lock lock(m_critSection);
  const auto it = m_invocationHandlers.find(extension);
  return it != m_invocationHandlers.end() && it->second != nullptr;
}

bool CScriptInvocationManager::CanReuseLocked(const std::string& script) const
{
  const auto execution = m_scripts.find(m_lastExecutionId);
  return m_lastInvokerThread && execution != m_scripts.end() && execution->second.done &&
         !execution->second.retired && m_lastInvokerThread->Reuseable(script);
}

void CScriptInvocationManager::ReleaseLastInvokerLocked()
{
  if (m_lastInvokerThread)
    m_lastInvokerThread->Release();
  m_lastInvokerThread.reset();
  m_lastExecutionId = -1;
  m_lastPluginHandle = -1;
}

int CScriptInvocationManager::GetReusablePluginHandle(const std::string& script)
{
  std::unique_lock lock(m_critSection);
  // A handle is only a candidate until the caller claims its registry entry.
  const bool eligible = CanReuseLocked(script);
#ifdef HAS_PYTHON
  if (m_lastInvokerThread)
  {
    CLanguageInvokerThread::ReuseDecision reason;
    m_lastInvokerThread->Reuseable(script, &reason);
    if (!eligible && reason == CLanguageInvokerThread::ReuseDecision::Eligible)
      reason = CLanguageInvokerThread::ReuseDecision::ExecutionInProgress;
    PYFlight::Scope flight(m_lastInvokerThread->GetId(), PYFlight::Phase::Execute);
    PYFlight::Detail(PYFlight::Event::Audit, 0, 0, 0, static_cast<uint64_t>(reason),
                     "manager-handle-check");
  }
#endif
  return eligible ? m_lastPluginHandle : -1;
}

std::shared_ptr<ILanguageInvoker> CScriptInvocationManager::GetLanguageInvoker(
    const std::string& script)
{
  // Never expose an unreserved reusable interpreter to another caller.
  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);
  std::unique_lock lock(m_critSection);
  if (m_admissionClosed)
    return {};
  const auto it = m_invocationHandlers.find(extension);
  if (it != m_invocationHandlers.end() && it->second != nullptr)
    return it->second->CreateInvoker();
  return {};
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */,
    bool backgroundRefresh)
{
  if (script.empty())
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  std::unique_lock lock(m_critSection);
  const bool reuse = reuseable && CanReuseLocked(script) && pluginHandle == m_lastPluginHandle;
  auto invoker = reuse ? m_lastInvokerThread->GetInvoker() : GetLanguageInvoker(script);
  if (!invoker)
    return -1;
  return AdmitExecutionLocked(script, invoker, addon, arguments, reuseable, pluginHandle,
                              backgroundRefresh);
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */,
    bool backgroundRefresh)
{
  if (script.empty() || languageInvoker == nullptr)
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  std::unique_lock lock(m_critSection);

  return AdmitExecutionLocked(script, languageInvoker, addon, arguments, reuseable, pluginHandle,
                              backgroundRefresh);
}

int CScriptInvocationManager::AdmitExecutionLocked(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& invoker,
    const ADDON::AddonPtr& addon,
    const std::vector<std::string>& arguments,
    bool reusable,
    int pluginHandle,
    bool backgroundRefresh)
{
  if (m_admissionClosed)
    return -1;

  // A supplied invoker belonging to a live thread cannot be admitted twice.
  const bool reuse = reusable && CanReuseLocked(script) && pluginHandle == m_lastPluginHandle &&
                     m_lastInvokerThread->GetInvoker() == invoker;
  if (!reuse && std::ranges::any_of(m_scripts, [&invoker](const auto& entry) {
        return entry.second.thread && entry.second.thread->GetInvoker() == invoker;
      }))
    return -1;

  const int executionId = m_nextId++;
  // Standalone execution has no directory result handle. It must not evict
  // a completed directory interpreter which is still eligible for reuse.
  // Keep the single reuse slot; this independent execution retires normally.
  const auto previous = m_scripts.find(m_lastExecutionId);
  const bool preserveDirectory = !reuse && pluginHandle < 0 && m_lastPluginHandle >= 0 &&
                                 previous != m_scripts.end() &&
                                 CanReuseLocked(previous->second.script);
  std::shared_ptr<CLanguageInvokerThread> thread;
  if (reuse)
  {
    // Completion was published before reuse admission; its observers have
    // already been notified. Old execution IDs never address the new run.
    thread = m_lastInvokerThread;
    m_scripts.erase(m_lastExecutionId);
    thread->GetInvoker()->Reset();
  }
  else
  {
    if (!preserveDirectory)
      ReleaseLastInvokerLocked();
    thread = std::make_shared<CLanguageInvokerThread>(invoker, this,
                                                       reusable && !preserveDirectory);
    // Stable interpreter identity (including Python callbacks) is distinct
    // from the manager's per-execution public identity.
    thread->SetId(executionId);
    if (addon != nullptr)
      thread->SetAddon(addon);
  }
  if (!preserveDirectory)
  {
    m_lastInvokerThread = thread;
    m_lastPluginHandle = pluginHandle;
    m_lastExecutionId = executionId;
  }
  else
    CLog::Log(LOGDEBUG, "Script reuse: preserve directory execution {} during standalone {}",
              m_lastExecutionId, executionId);
  m_scripts.emplace(executionId, LanguageInvokerThread{thread, script, false, {}, false});
#ifdef HAS_PYTHON
  {
    PYFlight::Scope flight(thread->GetId(), PYFlight::Phase::Execute);
    PYFlight::Detail(PYFlight::Event::Audit, 0, 0, 0, reuse ? 0 : reusable && !preserveDirectory,
                     reuse ? "manager-reuse" : "manager-admit");
    PYFlight::Detail(PYFlight::Event::Audit, 0, 0, 0, static_cast<uint64_t>(executionId),
                     "manager-execution-id");
  }
#endif
  // Admission and queue publication serialize with cancellation. The worker
  // does not retain its queue mutex while invoking manager callbacks.
  thread->StartExecution(executionId, script, arguments, backgroundRefresh);
  return executionId;
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  if (script.empty())
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  auto invoker = GetLanguageInvoker(script);
  return ExecuteSync(script, invoker, addon, arguments, timeoutMs, waitShutdown);
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  int scriptId = ExecuteAsync(script, languageInvoker, addon, arguments);
  if (scriptId < 0)
    return -1;

  if (!WaitForExecutionCompletion(scriptId, timeoutMs) && IsRunning(scriptId))
  {
    Stop(scriptId, waitShutdown);
    return ETIMEDOUT;
  }

  return 0;
}

bool CScriptInvocationManager::WaitForExecutionCompletion(int scriptId, uint32_t timeoutMs)
{
  CEvent completed{true};
  // Removal serializes with completion publication and registry teardown.
  // The observer must be detached before its stack event is destroyed.
  struct ObserverLifetime
  {
    CScriptInvocationManager& manager;
    int id;
    CEvent& event;
    ~ObserverLifetime() { manager.RemoveCompletionObserver(id, event); }
  } observer{*this, scriptId, completed};

  ObserveCompletion(scriptId, completed);
  if (timeoutMs == 0)
  {
    completed.Wait();
    return true;
  }
  return completed.Wait(std::chrono::milliseconds(timeoutMs));
}

void CScriptInvocationManager::PerformStop(CLanguageInvokerThread& thread,
                                          StopOperation& operation,
                                          int executionId,
                                          bool wait)
{
  try
  {
    KODI::APPLICATION::ApplicationProcessTrace trace(
        KODI::APPLICATION::ProcessOperation::SCRIPT_INVOCATION_STOP,
        static_cast<uint64_t>(executionId), static_cast<uint64_t>(wait));
    operation.result = thread.Stop(wait);
    trace.SetResult(static_cast<uint16_t>(operation.result));
  }
  catch (const std::exception& e)
  {
    CLog::Log(LOGERROR, "Script stop {} failed: {}", executionId, e.what());
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Script stop {} failed", executionId);
  }
  // Release the exact stop operation independently of the interpreter's own
  // terminal callback. Either completion can arrive first.
  operation.completed.Set();
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::SCRIPT_WORK);
}

bool CScriptInvocationManager::WaitForStop(StopOperation& operation)
{
  // Compatibility for explicitly synchronous owner callers: Python's
  // existing stop path services messages while waiting for script termination.
  // Ordinary cancelled directory requests do not enter this wait.
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (messenger && messenger->IsProcessThread())
  {
    while (!operation.completed.Wait(std::chrono::milliseconds(15)))
      messenger->ProcessMessages();
  }
  else
    operation.completed.Wait();
  return operation.result;
}

bool CScriptInvocationManager::Stop(int scriptId, bool wait /* = false */)
{
  if (scriptId < 0)
    return false;

  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || !script->second.thread)
    return false;

  if (auto operation = script->second.stop)
  {
    auto thread = script->second.thread;
    // A nested message dispatched by a synchronous stop cannot wait on itself.
    if (!operation->completed.Signaled() && operation->owner == std::this_thread::get_id())
      return true;
    lock.unlock();
    const bool result = WaitForStop(*operation);
    if (wait)
      thread->JoinRetired();
    return result;
  }

  auto thread = RevokeExecutionReuseLocked(scriptId);
  if (!thread)
    return false;
  auto operation = std::make_shared<StopOperation>();
  operation->owner = std::this_thread::get_id();
  script->second.stop = operation;
  lock.unlock();
  PerformStop(*thread, *operation, scriptId, wait);
  return operation->result;
}

bool CScriptInvocationManager::RetireAsync(int scriptId)
{
  if (scriptId < 0)
    return false;

  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || m_admissionClosed)
    return false;
  if (script->second.stop)
    return true;

  auto thread = RevokeExecutionReuseLocked(scriptId);
  if (!thread)
    return false;

  auto operation = std::make_shared<StopOperation>();
  script->second.stop = operation;
  try
  {
    // One worker at most per admitted live execution, owned by its registry
    // record. It captures the interpreter lifetime, not the directory caller.
    // The record cannot retire until both completions have been observed.
    operation->worker = std::thread([thread, stop = operation.get(), scriptId] {
      PerformStop(*thread, *stop, scriptId, false);
    });
    operation->owner = operation->worker.get_id();
  }
  catch (const std::system_error& e)
  {
    // Failure to create a retirement worker must not abandon the interpreter.
    // Retain exact stop ownership and use the existing synchronous contract.
    operation->owner = std::this_thread::get_id();
    lock.unlock();
    CLog::Log(LOGERROR, "Cannot start retirement for script {}: {}", scriptId, e.what());
    PerformStop(*thread, *operation, scriptId, false);
  }
  return true;
}

void CScriptInvocationManager::RequestStop(int scriptId)
{
  if (scriptId < 0)
    return;

  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || script->second.stop)
    return;
  auto invokerThread = RevokeExecutionReuseLocked(scriptId);
  lock.unlock();

  if (invokerThread)
    invokerThread->RequestStop();
}

void CScriptInvocationManager::StopRunningScripts(bool wait /* = false */)
{
  std::vector<int> scripts;
  std::vector<std::shared_ptr<CLanguageInvokerThread>> idle;
  std::vector<LanguageInvokerThread> stopping;

  {
    std::unique_lock lock(m_critSection);

    for (const auto& [id, script] : m_scripts)
    {
      if (script.stop)
        stopping.push_back(script);
      else if (!script.done)
        scripts.push_back(id);
      else if (!script.retired && script.thread)
      {
        script.thread->Release();
        idle.push_back(script.thread);
      }
    }
    // Revoke further reuse before dropping the registry lock.
    ReleaseLastInvokerLocked();
  }

  // Request cancellation for every live execution before waiting on any one.
  // Independent scripts can wind down together. Keep Stop() as the sole
  // owner of the existing stop/completion barrier and escalation policy.
  // Neither pass holds the registry lock across language-specific calls.
  for (const int id : scripts)
    RequestStop(id);
  for (const int id : scripts)
    Stop(id, wait);
  // Preserve the stop barrier for admitted operations in this snapshot.
  // Final Uninitialize closes admission and drains any later executions.
  for (const auto& script : stopping)
  {
    WaitForStop(*script.stop);
    if (wait && script.thread)
      script.thread->JoinRetired();
  }
  if (wait)
    for (const auto& thread : idle)
      thread->Stop(true);
}

bool CScriptInvocationManager::Stop(const std::string& scriptPath, bool wait /* = false */)
{
  if (scriptPath.empty())
    return false;

  std::unique_lock lock(m_critSection);
  const auto script = std::find_if(m_scripts.rbegin(), m_scripts.rend(),
                                   [&scriptPath](const auto& entry) {
                                     return entry.second.script == scriptPath && !entry.second.done;
                                   });
  if (script == m_scripts.rend())
    return false;

  const int id = script->first;
  lock.unlock();

  return Stop(id, wait);
}

void CScriptInvocationManager::ObserveCompletion(int scriptId, CEvent& event)
{
  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || script->second.done)
    event.Set();
  else
    script->second.completionObservers.insert(&event);
}

void CScriptInvocationManager::RemoveCompletionObserver(int scriptId, CEvent& event)
{
  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script != m_scripts.end())
    script->second.completionObservers.erase(&event);
}

bool CScriptInvocationManager::IsRunning(int scriptId) const
{
  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  return script != m_scripts.end() && script->second.thread && !script->second.done;
}

bool CScriptInvocationManager::IsRunning(const std::string& scriptPath) const
{
  std::unique_lock lock(m_critSection);
  return std::ranges::any_of(m_scripts, [&scriptPath](const auto& entry) {
    return entry.second.script == scriptPath && entry.second.thread && !entry.second.done;
  });
}

void CScriptInvocationManager::OnExecutionDone(int scriptId, bool retired)
{
  if (scriptId < 0)
    return;

  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || (script->second.done && (!retired || script->second.retired)))
    return;

  script->second.done = true;
  script->second.retired = retired;
  for (auto* event : script->second.completionObservers)
    event->Set();
  script->second.completionObservers.clear();
  lock.unlock();
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::SCRIPT_WORK);
}

std::shared_ptr<CLanguageInvokerThread> CScriptInvocationManager::RevokeExecutionReuseLocked(
    int scriptId)
{
  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end() || script->second.done || !script->second.thread)
    return {};

  // Revocation must precede the unlocked stop call. Even if the old script
  // finishes in that interval, its interpreter cannot admit a newer run.
  auto thread = script->second.thread;
  thread->Release();
  if (m_lastExecutionId == scriptId)
    ReleaseLastInvokerLocked();
  return thread;
}

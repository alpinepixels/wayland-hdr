/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LanguageInvokerThread.h"

#include "ScriptInvocationManager.h"

#include <utility>

namespace
{
thread_local bool s_backgroundRefresh{false};
thread_local int s_executionId{-1};

class ScopedExecutionPresentation
{
public:
  ScopedExecutionPresentation(bool backgroundRefresh, int executionId)
    : m_previous(std::exchange(s_backgroundRefresh, backgroundRefresh)),
      m_previousId(std::exchange(s_executionId, executionId))
  {
  }
  ~ScopedExecutionPresentation()
  {
    s_backgroundRefresh = m_previous;
    s_executionId = m_previousId;
  }

private:
  const bool m_previous;
  const int m_previousId;
};
} // namespace

bool CLanguageInvokerThread::CurrentExecutionIsBackgroundRefresh()
{
  return s_backgroundRefresh;
}

int CLanguageInvokerThread::CurrentExecutionIdForDiagnostics()
{
  return s_executionId;
}

CLanguageInvokerThread::CLanguageInvokerThread(std::shared_ptr<ILanguageInvoker> invoker,
                                               CScriptInvocationManager* invocationManager,
                                               bool reuseable)
  : ILanguageInvoker(NULL),
    CThread("LanguageInvoker"),
    m_invoker(std::move(invoker)),
    m_invocationManager(invocationManager),
    m_reusable(reuseable)
{ }

CLanguageInvokerThread::~CLanguageInvokerThread()
{
  Stop(true);
}

InvokerState CLanguageInvokerThread::GetState() const
{
  if (m_invoker == NULL)
    return InvokerStateFailed;

  return m_invoker->GetState();
}

void CLanguageInvokerThread::Release()
{
  {
    std::unique_lock lock(m_mutex);
    m_bStop = true;
  }
  m_condition.notify_one();
}

void CLanguageInvokerThread::StartExecution(int executionId,
                                           const std::string& script,
                                           const std::vector<std::string>& arguments,
                                           bool backgroundRefresh)
{
  {
    std::unique_lock lock(m_mutex);
    m_executionId = executionId;
    m_backgroundRefresh = backgroundRefresh;
  }
  Execute(script, arguments);
}

bool CLanguageInvokerThread::execute(const std::string& script,
                                     const std::vector<std::string>& arguments)
{
  if (!m_invoker || script.empty())
    return false;

  bool running;
  {
    std::unique_lock lock(m_mutex);
    running = CThread::IsRunning();
    if (!running)
      m_script = script;
    m_args = arguments;
    m_restart = true;
  }
  if (running)
    m_condition.notify_one();
  else
    Create();
  return true;
}

bool CLanguageInvokerThread::stop(bool wait)
{
  if (m_invoker == NULL)
    return false;

  if (!CThread::IsRunning())
    return false;

  Release();

  bool result = true;
  if (m_invoker->GetState() < InvokerStateExecutionDone)
  {
    // stop the language-specific invoker
    result = m_invoker->Stop(wait);
  }
  // stop the thread
  CThread::StopThread(wait);

  return result;
}

void CLanguageInvokerThread::requestStop()
{
  if (m_invoker && CThread::IsRunning() && m_invoker->GetState() < InvokerStateExecutionDone)
    m_invoker->RequestStop();
}

void CLanguageInvokerThread::OnStartup()
{
  if (m_invoker == NULL)
    return;

  m_invoker->SetId(GetId());
  if (m_addon != NULL)
    m_invoker->SetAddon(m_addon);
}

void CLanguageInvokerThread::Process()
{
  if (m_invoker == NULL)
    return;

  std::unique_lock lock(m_mutex);
  while (m_restart)
  {
    m_restart = false;
    const int executionId = m_executionId;
    const bool backgroundRefresh = m_backgroundRefresh;
    auto args = std::move(m_args);
    lock.unlock();
    {
      ScopedExecutionPresentation presentation(backgroundRefresh, executionId);
      m_invoker->Execute(m_script, args);
    }
    lock.lock();

    if (!m_reusable || m_bStop || !m_invoker->IsReusable())
      break;

    // The interpreter is still live, but this execution has completed.
    // Do not retain the queue mutex across manager notification.
    lock.unlock();
    m_invocationManager->OnExecutionDone(executionId, false);
    lock.lock();
    m_condition.wait(lock, [this] { return m_bStop || m_restart; });
    // A release retires reuse, not an already admitted execution.
  }
}

void CLanguageInvokerThread::OnExit()
{
  if (m_invoker == NULL)
    return;

  m_invoker->onExecutionDone();
  m_invocationManager->OnExecutionDone(m_executionId);
}

void CLanguageInvokerThread::OnException()
{
  if (m_invoker == NULL)
    return;

  m_invoker->onExecutionFailed();
  m_invocationManager->OnExecutionDone(m_executionId);
}

/*
 *  Copyright (c) 2002 Frodo
 *      Portions Copyright (c) by the authors of ffmpeg and xvid
 *  Copyright (C) 2002-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Thread.h"

#include "IRunnable.h"
#include "commons/Exception.h"
#include "threads/IThreadImpl.h"
#include "threads/SingleLock.h"
#include "utils/log.h"

#include <atomic>
#include <inttypes.h>
#include <iostream>
#include <mutex>
#include <stdlib.h>

#include <fmt/format.h>
#if FMT_VERSION >= 90000
#include <fmt/ostream.h>
#endif

#if FMT_VERSION >= 90000
template<>
struct fmt::formatter<std::thread::id> : ostream_formatter
{
};
#else
template<>
struct fmt::formatter<std::thread::id> : fmt::formatter<std::string>
{
  template<class FormatContext>
  auto format(const std::thread::id& e, FormatContext& ctx)
  {
    std::ostringstream str;
    str << e;
    return fmt::formatter<std::string>::format(str.str(), ctx);
  }
};
#endif

static thread_local CThread* currentThread;

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

CThread::CThread(const char* ThreadName)
:
    m_bStop(false), m_StopEvent(true, true), m_StartEvent(true, true), m_pRunnable(nullptr)
{
  if (ThreadName)
    m_ThreadName = ThreadName;
}

CThread::CThread(IRunnable* pRunnable, const char* ThreadName)
:
    m_bStop(false), m_StopEvent(true, true), m_StartEvent(true, true), m_pRunnable(pRunnable)
{
  if (ThreadName)
    m_ThreadName = ThreadName;
}

CThread::~CThread()
{
  StopThread();

  std::shared_ptr<std::thread> thread;
  {
    std::unique_lock lock(m_CriticalSection);
    thread = std::move(m_thread);
  }

  if (thread && thread->joinable())
  {
    if (thread->get_id() == std::this_thread::get_id())
      thread->detach();
    else
      thread->join();
  }
}

void CThread::Create(bool bAutoDelete)
{
  std::shared_ptr<std::thread> previousThread;
  std::shared_future<bool> previousCompletion;

  {
    std::unique_lock lock(m_CriticalSection);
    previousThread = m_thread;
    previousCompletion = m_future;
  }

  if (previousThread)
  {
    // A completed previous lifetime may be retired before starting another.
    // Capture its wrapper and completion state together under the lock.
    if (previousCompletion.valid() &&
        previousCompletion.wait_for(std::chrono::milliseconds(0)) ==
            std::future_status::ready)
    {
      if (!JoinThread(previousThread, previousCompletion))
      {
        CLog::Log(LOGERROR, "{} - failed to retire completed thread {}",
                  __FUNCTION__, m_ThreadName);
        return;
      }
    }
    else
    {
      CLog::Log(LOGERROR, "{} - fatal error creating thread {} - old thread id not null",
                __FUNCTION__, m_ThreadName);
      exit(1);
    }
  }

  m_bAutoDelete = bAutoDelete;
  m_bStop = false;
  m_StopEvent.Reset();
  m_StartEvent.Reset();

  // lock?
  //std::unique_lock l(m_CriticalSection);

  std::promise<bool> prom;
  std::shared_future<bool> completion = prom.get_future().share();

  {
    // Publish the completion state and thread wrapper as one qualified
    // lifetime while preventing the new worker from observing partially
    // initialized thread state.
    std::unique_lock blockLambdaTillDone(m_CriticalSection);
    m_future = std::move(completion);
    m_joined = false;
    m_thread = std::make_shared<std::thread>([](CThread* pThread, std::promise<bool> promise)
    {
      try
      {

        {
          // Wait for the pThread->m_thread internals to be set. Otherwise we could
          // get to a place where we're reading, say, the thread id inside this
          // lambda's call stack prior to the thread that kicked off this lambda
          // having it set. Once this lock is released, the CThread::Create function
          // that kicked this off is done so everything should be set.
          std::unique_lock waitForThreadInternalsToBeSet(pThread->m_CriticalSection);
        }

        // This is used in various helper methods like GetCurrentThread so it needs
        // to be set before anything else is done.
        currentThread = pThread;

        if (pThread == nullptr)
        {
          CLog::Log(LOGERROR, "{}, sanity failed. thread is NULL.", __FUNCTION__);
          promise.set_value(false);
          return;
        }

        pThread->m_impl = IThreadImpl::CreateThreadImpl(pThread->m_thread->native_handle());
        pThread->m_impl->SetThreadInfo(pThread->m_ThreadName);

        CLog::Log(LOGDEBUG, "Thread {} start, auto delete: {}", pThread->m_ThreadName,
                  (pThread->m_bAutoDelete ? "true" : "false"));

        pThread->m_StartEvent.Set();

        pThread->Action();

        if (pThread->m_bAutoDelete)
        {
          CLog::Log(LOGDEBUG, "Thread {} {} terminating (autodelete)", pThread->m_ThreadName,
                    std::this_thread::get_id());
          delete pThread;
          pThread = NULL;
        }
        else
          CLog::Log(LOGDEBUG, "Thread {} {} terminating", pThread->m_ThreadName,
                    std::this_thread::get_id());
      }
      catch (const std::exception& e)
      {
        CLog::Log(LOGDEBUG, "Thread Terminating with Exception: {}", e.what());
      }
      catch (...)
      {
        CLog::Log(LOGDEBUG,"Thread Terminating with Exception");
      }

      promise.set_value(true);
    }, this, std::move(prom));
  } // let the lambda proceed

  m_StartEvent.Wait(); // wait for the thread just spawned to set its internals
}

bool CThread::IsRunning() const
{
  if (m_thread != nullptr) {
    // it's possible that the thread exited on it's own without a call to StopThread. If so then
    // the promise should be fulfilled.
    std::future_status stat = m_future.wait_for(std::chrono::milliseconds(0));
    // a status of 'ready' means the future contains the value so the thread has exited
    // since the thread can't exit without setting the future.
    if (stat == std::future_status::ready) // this is an indication the thread has exited.
      return false;
    return true; // otherwise the thread is still active.
  } else
    return false;
}

bool CThread::SetPriority(const ThreadPriority& priority)
{
  return m_impl->SetPriority(priority);
}

bool CThread::SetTask(const ThreadTask& task)
{
  return m_impl->SetTask(task);
}

bool CThread::RevertTask()
{
  return m_impl->RevertTask();
}

bool CThread::IsAutoDelete() const
{
  return m_bAutoDelete;
}

void CThread::StopThread(bool bWait /*= true*/)
{
  m_StartEvent.Wait();

  m_bStop = true;
  m_StopEvent.Set();

  if (bWait && !IsCurrentThread())
    Join();
}

void CThread::Process()
{
  if (m_pRunnable)
    m_pRunnable->Run();
}

bool CThread::IsCurrentThread() const
{
  CThread* pThread = currentThread;
  if (pThread != nullptr)
    return pThread == this;
  else
    return false;
}

CThread* CThread::GetCurrentThread()
{
  return currentThread;
}

bool CThread::Join()
{
  std::shared_ptr<std::thread> thread;
  std::shared_future<bool> completion;

  {
    std::unique_lock lock(m_CriticalSection);

    if (!m_thread)
      return m_joined;

    if (IsCurrentThread())
      return false;

    thread = m_thread;
    completion = m_future;
  }

  return JoinThread(thread, completion);
}

bool CThread::Join(std::chrono::milliseconds duration)
{
  std::shared_ptr<std::thread> thread;
  std::shared_future<bool> completion;

  {
    std::unique_lock lock(m_CriticalSection);

    if (!m_thread)
      return m_joined;

    if (IsCurrentThread())
      return false;

    thread = m_thread;
    completion = m_future;
  }

  return JoinThread(thread, completion, duration);
}

bool CThread::JoinThread(const std::shared_ptr<std::thread>& thread,
                         const std::shared_future<bool>& completion)
{
  if (!thread || !completion.valid())
    return false;

  if (thread->get_id() == std::this_thread::get_id())
    return false;

  completion.wait();

  std::unique_lock lock(m_CriticalSection);

  // Serialize native join for all callers holding this exact wrapper.
  if (thread->joinable())
    thread->join();

  // Retire only the exact lifetime supplied by the caller.
  if (m_thread == thread)
  {
    m_thread.reset();
    m_joined = true;
  }

  return true;
}

bool CThread::JoinThread(const std::shared_ptr<std::thread>& thread,
                         const std::shared_future<bool>& completion,
                         std::chrono::milliseconds duration)
{
  if (!thread || !completion.valid())
    return false;

  if (thread->get_id() == std::this_thread::get_id())
    return false;

  if (completion.wait_for(duration) != std::future_status::ready)
    return false;

  std::unique_lock lock(m_CriticalSection);

  // Serialize native join for all callers holding this exact wrapper.
  if (thread->joinable())
    thread->join();

  // A timeout cannot reach this point. Retire only this exact lifetime.
  if (m_thread == thread)
  {
    m_thread.reset();
    m_joined = true;
  }

  return true;
}

void CThread::Action()
{
  try
  {
    OnStartup();
  }
  catch (const XbmcCommons::UncheckedException &e)
  {
    e.LogThrowMessage("OnStartup");
    if (IsAutoDelete())
      return;
  }

  try
  {
    Process();
  }
  catch (const XbmcCommons::UncheckedException &e)
  {
    e.LogThrowMessage("Process");
  }

  try
  {
    OnExit();
  }
  catch (const XbmcCommons::UncheckedException &e)
  {
    e.LogThrowMessage("OnExit");
  }
}

/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinEventsWayland.h"

#include "WinSystemWayland.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "messaging/ApplicationMessenger.h"
#include "platform/posix/PlatformPosix.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"
#include "utils/log.h"
#include "utils/FlightRecorder.h"

#include "platform/posix/utils/FileHandle.h"

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <tuple>

#include <fcntl.h>
#include <sys/poll.h>
#include <unistd.h>
#include <wayland-client-core.h>
#include <wayland-client.hpp>

using namespace KODI::UTILS::POSIX;
using namespace KODI::WINDOWING::WAYLAND;

namespace
{
bool IsTerminalWaylandConnectionError(const std::system_error& error) noexcept
{
  const auto& category = error.code().category();
  if (&category != &std::generic_category() && &category != &std::system_category())
    return false;

  switch (error.code().value())
  {
    case EPIPE:
    case ECONNRESET:
    case ENOTCONN:
    case ECONNREFUSED:
    case ESHUTDOWN:
    case EIO:
    case EPROTO: return true;
    default: return false;
  }
}
} // namespace

CWaylandPreparedRead::CWaylandPreparedRead(const wayland::display_t& display)
  : m_display{display}
{
  while (wl_display_prepare_read(m_display) != 0)
  {
    const int error = errno;
    if (error != EAGAIN)
      throw std::system_error(error, std::generic_category(),
                              "Error preparing to read Wayland events");

    // Wayland requires pending events to be dispatched before another read can be prepared.
    // This matches wayland::display_t::obtain_read_intent() without its read-error finalization
    // bug in the installed Wayland++ implementation.
    display.dispatch_pending();
  }
  m_prepared = true;
}

CWaylandPreparedRead::~CWaylandPreparedRead()
{
  if (m_prepared)
    wl_display_cancel_read(m_display);
}

void CWaylandPreparedRead::Read()
{
  if (!m_prepared)
    throw std::logic_error("Wayland prepared read was already finalized");

  // libwayland consumes the prepared-read count even when read_events reports a socket error.
  // Clear the local ownership first so destruction cannot cancel the same read a second time.
  m_prepared = false;
  if (wl_display_read_events(m_display) != 0)
    throw std::system_error(errno, std::generic_category(), "Error reading Wayland events");
}

CWaylandOwnerTaskExecutor::CWaylandOwnerTaskExecutor(std::function<void()> wakeOwner,
                                                     std::function<void()> connectionLost)
  : m_wakeOwner(std::move(wakeOwner)), m_connectionLost(std::move(connectionLost))
{
}

CWaylandOwnerTaskExecutor::~CWaylandOwnerTaskExecutor()
{
  std::unique_lock lock(m_mutex);
  if (m_outstandingTasks != 0 || !m_tasks.empty())
  {
    CLog::Log(LOGFATAL, "Destroying Wayland owner-task executor with {} accepted tasks still owned",
              m_outstandingTasks);
    std::terminate();
  }
}

WaylandOwnerTaskEnqueueResult CWaylandOwnerTaskExecutor::Enqueue(WaylandOwnerTask task)
{
  if (!task.execute || !task.reconcile)
    return WaylandOwnerTaskEnqueueResult::INVALID_TASK;
  {
    std::unique_lock lock(m_mutex);
    if (m_state != WaylandOwnerTaskExecutorState::RUNNING)
      return WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED;
    if (m_nextTaskIdentity == 0)
      return WaylandOwnerTaskEnqueueResult::INVALID_TASK;
    task.requestIdentity = m_nextTaskIdentity++;
    m_tasks.emplace_back(std::move(task));
    ++m_outstandingTasks;
  }
  WakeOwner();
  return WaylandOwnerTaskEnqueueResult::ACCEPTED;
}

void CWaylandOwnerTaskExecutor::CloseAdmission()
{
  {
    std::unique_lock lock(m_mutex);
    if (m_state != WaylandOwnerTaskExecutorState::RUNNING)
      return;
    m_state = m_outstandingTasks == 0 ? WaylandOwnerTaskExecutorState::CLOSED
                                      : WaylandOwnerTaskExecutorState::CLOSING;
  }
  WakeOwner();
}

size_t CWaylandOwnerTaskExecutor::ExecuteBatch(size_t maximumTasks)
{
  return ProcessBatch(maximumTasks, true);
}

size_t CWaylandOwnerTaskExecutor::ReconcileBatch(size_t maximumTasks)
{
  return ProcessBatch(maximumTasks, false);
}

size_t CWaylandOwnerTaskExecutor::ProcessBatch(size_t maximumTasks, bool executeTasks)
{
  {
    std::unique_lock lock(m_mutex);
    if (m_ownerThread == std::thread::id{})
      m_ownerThread = std::this_thread::get_id();
    else if (m_ownerThread != std::this_thread::get_id())
    {
      CLog::Log(LOGFATAL, "Wayland owner-task executor was driven from multiple threads");
      std::terminate();
    }
  }

  const auto reconcile = [](WaylandOwnerTask& task)
  {
    if (!task.reconcile)
      return;
    try
    {
      task.reconcile();
    }
    catch (const std::exception& exception)
    {
      CLog::Log(LOGERROR, "Wayland owner task reconciliation failed: {}", exception.what());
    }
    catch (...)
    {
      CLog::Log(LOGERROR, "Wayland owner task reconciliation failed with an unknown exception");
    }
  };

  size_t executed{0};
  bool executeRemaining{executeTasks};
  while (executed < maximumTasks)
  {
    WaylandOwnerTask task;
    {
      std::unique_lock lock(m_mutex);
      if (m_tasks.empty())
        break;
      task = std::move(m_tasks.front());
      m_tasks.pop_front();
      m_activeTaskIdentity = task.requestIdentity;
      m_activeTaskPurpose = task.purpose;
    }

    if (!executeRemaining)
    {
      reconcile(task);
    }
    else
    {
      try
      {
        task.execute();
      }
      catch (const std::system_error& exception)
      {
        if (IsTerminalWaylandConnectionError(exception) && m_connectionLost)
        {
          executeRemaining = false;
          try
          {
            m_connectionLost();
          }
          catch (...)
          {
            CLog::Log(LOGFATAL, "Wayland connection-loss notification failed");
            std::terminate();
          }
        }
        else
          CLog::Log(LOGERROR, "Wayland owner task failed: {}", exception.what());
        reconcile(task);
      }
      catch (const std::exception& exception)
      {
        CLog::Log(LOGERROR, "Wayland owner task failed: {}", exception.what());
        reconcile(task);
      }
      catch (...)
      {
        CLog::Log(LOGERROR, "Wayland owner task failed with an unknown exception");
        reconcile(task);
      }
    }
    if (task.completed)
    {
      try
      {
        task.completed();
      }
      catch (const std::exception& exception)
      {
        CLog::Log(LOGERROR, "Wayland owner task completion notification failed: {}",
                  exception.what());
      }
      catch (...)
      {
        CLog::Log(LOGERROR, "Wayland owner task completion notification failed");
      }
    }
    CompleteOne();
    ++executed;
  }
  return executed;
}

bool CWaylandOwnerTaskExecutor::HasPendingTasks() const
{
  std::unique_lock lock(m_mutex);
  return !m_tasks.empty();
}

uint64_t CWaylandOwnerTaskExecutor::OutstandingTaskCount() const
{
  std::unique_lock lock(m_mutex);
  return m_outstandingTasks;
}

WaylandOwnerTaskWaitResult CWaylandOwnerTaskExecutor::WaitForOutstandingTasks()
{
  std::unique_lock lock(m_mutex);
  if (m_ownerThread != std::thread::id{} && m_ownerThread == std::this_thread::get_id())
    return WaylandOwnerTaskWaitResult::WOULD_DEADLOCK;
  if (m_outstandingTasks == 0)
    return WaylandOwnerTaskWaitResult::ALREADY_IDLE;
  m_tasksChanged.wait(lock, [this] { return m_outstandingTasks == 0; });
  return WaylandOwnerTaskWaitResult::COMPLETE;
}

WaylandOwnerTaskExecutorState CWaylandOwnerTaskExecutor::GetState() const
{
  std::unique_lock lock(m_mutex);
  return m_state;
}

WaylandOwnerAdmissionSnapshot CWaylandOwnerTaskExecutor::GetAdmissionSnapshot() const
{
  constexpr size_t MAX_IDENTITIES = 16;
  std::unique_lock lock(m_mutex);
  WaylandOwnerAdmissionSnapshot snapshot;
  snapshot.ownerIdentity = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
  snapshot.state = m_state;
  snapshot.outstandingRequests = m_outstandingTasks;
  snapshot.queuedRequests = m_tasks.size();
  snapshot.activeRequest = m_activeTaskIdentity;
  snapshot.activePurpose = m_activeTaskPurpose;
  snapshot.queuedRequestsDetails.reserve(std::min(MAX_IDENTITIES, m_tasks.size()));
  for (const auto& task : m_tasks)
  {
    if (snapshot.queuedRequestsDetails.size() == MAX_IDENTITIES)
      break;
    snapshot.queuedRequestsDetails.push_back({task.requestIdentity, task.purpose});
  }
  snapshot.omittedQueuedIdentities =
      snapshot.queuedRequests - snapshot.queuedRequestsDetails.size();
  return snapshot;
}

void CWaylandOwnerTaskExecutor::CompleteOne()
{
  {
    std::unique_lock lock(m_mutex);
    if (m_outstandingTasks == 0)
    {
      CLog::Log(LOGFATAL, "Wayland owner-task accounting underflow");
      std::terminate();
    }
    --m_outstandingTasks;
    m_activeTaskIdentity = 0;
    m_activeTaskPurpose = WaylandOwnerTaskPurpose::UNKNOWN;
    if (m_state == WaylandOwnerTaskExecutorState::CLOSING && m_outstandingTasks == 0)
      m_state = WaylandOwnerTaskExecutorState::CLOSED;
  }
  m_tasksChanged.notify_all();
}

void CWaylandOwnerTaskExecutor::WakeOwner() const
{
  try
  {
    m_wakeOwner();
  }
  catch (const std::exception& exception)
  {
    CLog::Log(LOGFATAL, "Unable to wake Wayland owner thread: {}", exception.what());
    std::terminate();
  }
  catch (...)
  {
    CLog::Log(LOGFATAL, "Unable to wake Wayland owner thread");
    std::terminate();
  }
}

namespace
{
constexpr size_t OWNER_TASK_BATCH_SIZE{32};

/**
 * Thread for processing Wayland events
 *
 * While not strictly needed, reading from the Wayland display file descriptor
 * and dispatching the resulting events is done in an extra thread here.
 * Sometime in the future, MessagePump() might be gone and then the
 * transition will be easier since this extra thread is already here.
 */
class CWinEventsWaylandThread : CThread
{
  struct RoundtripRequest : IWaylandRoundtripRequest
  {
    explicit RoundtripRequest(const wayland::event_queue_t& sourceQueue) : queue{sourceQueue} {}

    wayland::event_queue_t queue;
    std::atomic<bool> failed{false};
    CEvent completed;

    void Execute(wayland::display_t& display) override { display.roundtrip_queue(queue); }

    void Finish(bool succeeded) noexcept override
    {
      failed.store(!succeeded, std::memory_order_release);
      completed.Set();
    }
  };

  wayland::display_t& m_display;
  // Pipe used for cancelling poll() on shutdown
  CFileHandle m_pipeRead;
  CFileHandle m_pipeWrite;

  CWaylandOwnerTaskExecutor m_ownerTasks;

  CCriticalSection m_roundtripQueueMutex;
  CWaylandRoundtripAdmission m_roundtripAdmission;
  std::atomic<bool> m_displayDisconnected{false};

public:
  CWinEventsWaylandThread(wayland::display_t& display)
    : CThread("Wayland message pump"),
      m_display{display},
      m_ownerTasks{[this] { InterruptPoll(); },
                   [this] { MarkDisplayDisconnected("Wayland owner task"); }}
  {
    std::array<int, 2> fds;
    if (pipe(fds.data()) < 0)
    {
      throw std::system_error(errno, std::generic_category(),
                              "Error creating pipe for Wayland message pump cancellation");
    }
    m_pipeRead.attach(fds[0]);
    m_pipeWrite.attach(fds[1]);
    const int readFlags = fcntl(m_pipeRead, F_GETFL, 0);
    const int writeFlags = fcntl(m_pipeWrite, F_GETFL, 0);
    if (readFlags < 0 || writeFlags < 0 || fcntl(m_pipeRead, F_SETFL, readFlags | O_NONBLOCK) < 0 ||
        fcntl(m_pipeWrite, F_SETFL, writeFlags | O_NONBLOCK) < 0)
      throw std::system_error(errno, std::generic_category(),
                              "Making Wayland message-pump pipe nonblocking");
    Create();
  }

  ~CWinEventsWaylandThread() override
  {
    Stop();
    // Wait for roundtrip invocation to finish
    std::unique_lock lock(m_roundtripQueueMutex);
  }

  void Stop()
  {
    CLog::Log(LOGDEBUG, "Stopping Wayland message pump");
    FailPendingRoundtrip();
    m_ownerTasks.CloseAdmission();
    // Set m_bStop
    StopThread(false);
    InterruptPoll();
    // Now wait for actual exit
    StopThread(true);
  }

  void RoundtripQueue(wayland::event_queue_t const& queue)
  {
    auto request = std::make_shared<RoundtripRequest>(queue);
    request->completed.Reset();

    // Serialize invocations of this function - it's used very rarely and usually
    // not in parallel anyway, and doing it avoids lots of complications
    std::unique_lock lock(m_roundtripQueueMutex);
    const WaylandRoundtripPublishResult publishResult = m_roundtripAdmission.Publish(request);
    if (publishResult == WaylandRoundtripPublishResult::ADMISSION_CLOSED)
      throw std::runtime_error("Wayland queue roundtrip admission is closed");
    if (publishResult == WaylandRoundtripPublishResult::REQUEST_ALREADY_PENDING)
      throw std::runtime_error("Wayland queue roundtrip request already pending");
    if (publishResult != WaylandRoundtripPublishResult::PUBLISHED)
      throw std::invalid_argument("Wayland queue roundtrip request is invalid");

    // Make sure we don't wait for an event to happen on the socket
    try
    {
      InterruptPoll();
    }
    catch (...)
    {
      FailPendingRoundtrip();
      throw;
    }

    request->completed.Wait();
    if (request->failed.load(std::memory_order_acquire))
      throw std::runtime_error("Wayland display disconnected before queue roundtrip completed");
  }

  wayland::display_t& GetDisplay() { return m_display; }

  bool IsDisplayDisconnected() const
  {
    return m_displayDisconnected.load(std::memory_order_acquire);
  }

  WaylandOwnerTaskEnqueueResult EnqueueOwnerTask(WaylandOwnerTask task)
  {
    return m_ownerTasks.Enqueue(std::move(task));
  }

  WaylandOwnerTaskWaitResult WaitForOwnerTasks()
  {
    return m_ownerTasks.WaitForOutstandingTasks();
  }

  WaylandOwnerAdmissionSnapshot GetOwnerAdmissionSnapshot() const
  {
    return m_ownerTasks.GetAdmissionSnapshot();
  }

private:
  void FailPendingRoundtrip()
  {
    m_roundtripAdmission.Close();
  }

  void RequestApplicationQuit()
  {
    // Startup can still be inside synchronous window-system/Vulkan initialization, before the
    // application messenger is serviced. Preserve the process-wide quit request as well.
    CPlatformPosix::RequestQuit();
    if (auto messenger = CServiceBroker::GetAppMessenger())
      messenger->PostMsg(TMSG_QUIT);
  }

  void MarkDisplayDisconnected(const char* operation)
  {
    if (m_displayDisconnected.exchange(true, std::memory_order_acq_rel))
      return;

    CLog::Log(LOGWARNING,
              "Wayland compositor connection was lost during {}; closing protocol admission and "
              "requesting Kodi shutdown",
              operation);
    m_ownerTasks.CloseAdmission();
    FailPendingRoundtrip();
    RequestApplicationQuit();
  }

  void InterruptPoll()
  {
    char c = 0;
    while (true)
    {
      const ssize_t written = write(m_pipeWrite, &c, 1);
      if (written == 1 || (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
        return;
      if (written < 0 && errno == EINTR)
        continue;
      throw std::runtime_error("Failed to write to wayland message pipe");
    }
  }

  void DrainPollWakeups()
  {
    std::array<char, 64> wakeups;
    while (true)
    {
      const ssize_t received = read(m_pipeRead, wakeups.data(), wakeups.size());
      if (received > 0)
        continue;
      if (received < 0 && errno == EINTR)
        continue;
      if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        return;
      throw std::runtime_error("Failed to drain Wayland message pipe");
    }
  }

  void Process() override
  {
    try
    {
      CLog::Log(LOGDEBUG, "Starting Wayland message pump");
      while (true)
      {
        if (m_bStop && m_ownerTasks.GetState() == WaylandOwnerTaskExecutorState::CLOSED)
          break;

        const bool ownerTasksPending = m_ownerTasks.HasPendingTasks();
        bool displayDisconnected = m_displayDisconnected.load(std::memory_order_acquire);
        std::array<pollfd, 2> pollFds{};
        pollfd& waylandPoll = pollFds[0];
        pollfd& cancelPoll = pollFds[1];
        waylandPoll.fd = displayDisconnected ? -1 : m_display.get_fd();
        waylandPoll.events = POLLIN;
        cancelPoll.fd = m_pipeRead;
        cancelPoll.events = POLLIN;

        int pollResult{};
        int pollError{};
        WaylandDisplayPollDisposition disposition{WaylandDisplayPollDisposition::DISPATCH};
        bool readSucceeded{false};

        const auto waitForEvents = [&]
        {
          KODI::UTILS::FlightDiagnosticSpan pollSpan(
              KODI::UTILS::FlightGuiPathReason::WAYLAND_POLL,
              {ownerTasksPending, m_ownerTasks.OutstandingTaskCount(),
               static_cast<uint64_t>(waylandPoll.fd), static_cast<uint64_t>(cancelPoll.fd),
               ownerTasksPending ? 0ULL : UINT64_MAX, 0, 0, 0, 0});
          pollResult = poll(pollFds.data(), pollFds.size(), ownerTasksPending ? 0 : -1);
          pollError = errno;
          pollSpan.SetResult(pollResult >= 0 ? 1 : 0);
          pollSpan.SetFact(0, static_cast<uint64_t>(static_cast<int64_t>(pollResult)));
          pollSpan.SetFact(1, static_cast<uint64_t>(waylandPoll.revents));
          pollSpan.SetFact(2, static_cast<uint64_t>(cancelPoll.revents));
        };

        if (!displayDisconnected)
        {
          try
          {
            // Keep the read transaction in one owner and finalize it once on every path.
            {
              CWaylandPreparedRead readIntent{m_display};
              const auto [bytesFlushed, flushComplete] = m_display.flush();
              static_cast<void>(bytesFlushed);
              if (!flushComplete)
                waylandPoll.events |= POLLOUT;

              waitForEvents();
              if (pollResult > 0)
              {
                disposition = ClassifyWaylandDisplayPollEvents(
                    waylandPoll.revents, cancelPoll.revents, m_bStop,
                    m_ownerTasks.GetState() == WaylandOwnerTaskExecutorState::CLOSED);
                if (disposition == WaylandDisplayPollDisposition::DISPATCH &&
                    (waylandPoll.revents & POLLIN) != 0)
                {
                  readIntent.Read();
                  readSucceeded = true;
                }
              }
              // Timeout, EINTR, cancellation-only wake, POLLOUT and all terminal/fatal poll
              // states leave the scope with exactly one RAII cancellation.
            }
          }
          catch (const std::system_error& exception)
          {
            if (!IsTerminalWaylandConnectionError(exception))
              throw;
            MarkDisplayDisconnected("Wayland read/flush operation");
            displayDisconnected = true;
          }
        }
        else
        {
          waitForEvents();
        }

        if (pollResult < 0)
        {
          if (pollError == EINTR)
            continue;
          if (m_bStop && m_ownerTasks.GetState() == WaylandOwnerTaskExecutorState::CLOSED)
            break;
          throw std::system_error(pollError, std::generic_category(),
                                  "Error polling on Wayland message-pump descriptors");
        }

        if (!displayDisconnected && pollResult > 0)
        {
          if (disposition == WaylandDisplayPollDisposition::STOP)
            break;
          if (disposition == WaylandDisplayPollDisposition::FATAL)
          {
            throw std::runtime_error(
                (cancelPoll.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0
                    ? "poll() signalled error condition on poll interruption socket"
                    : "poll() marked the Wayland socket descriptor invalid");
          }
          if (disposition == WaylandDisplayPollDisposition::DISPLAY_LOST)
          {
            MarkDisplayDisconnected("Wayland display poll");
            displayDisconnected = true;
          }
        }

        if (readSucceeded)
        {
          try
          {
            KODI::UTILS::FlightDiagnosticSpan dispatchSpan(
                KODI::UTILS::FlightGuiPathReason::WAYLAND_DISPATCH,
                {static_cast<uint64_t>(waylandPoll.revents), ownerTasksPending,
                 m_ownerTasks.OutstandingTaskCount(), 0, 0, 0, 0, 0, 0});
            m_display.dispatch_pending();
            dispatchSpan.SetResult(1);
          }
          catch (const std::system_error& exception)
          {
            if (!IsTerminalWaylandConnectionError(exception))
              throw;
            MarkDisplayDisconnected("Wayland pending-event dispatch");
            displayDisconnected = true;
          }
        }

        const auto runOwnerTasks = [&]
        {
          KODI::UTILS::FlightDiagnosticSpan taskSpan(
              KODI::UTILS::FlightGuiPathReason::WAYLAND_OWNER_TASK_BATCH,
              {m_ownerTasks.OutstandingTaskCount(), OWNER_TASK_BATCH_SIZE, displayDisconnected,
               0, 0, 0, 0, 0, 0});
          const size_t processed = displayDisconnected
                                       ? m_ownerTasks.ReconcileBatch(OWNER_TASK_BATCH_SIZE)
                                       : m_ownerTasks.ExecuteBatch(OWNER_TASK_BATCH_SIZE);
          taskSpan.SetFact(0, processed);
          taskSpan.SetFact(1, m_ownerTasks.OutstandingTaskCount());
          taskSpan.SetResult(1);
        };
        if (pollResult == 0 || pollResult > 0 || displayDisconnected)
          runOwnerTasks();

        displayDisconnected = m_displayDisconnected.load(std::memory_order_acquire);

        if (displayDisconnected)
          FailPendingRoundtrip();
        else
        {
          const auto request = m_roundtripAdmission.TakePending();
          if (request)
          {
            try
            {
              request->Execute(m_display);
              m_roundtripAdmission.Complete(request, true);
            }
            catch (const std::system_error& exception)
            {
              m_roundtripAdmission.Complete(request, false);
              if (!IsTerminalWaylandConnectionError(exception))
                throw;
              MarkDisplayDisconnected("Wayland queue roundtrip");
              displayDisconnected = true;
            }
            catch (...)
            {
              m_roundtripAdmission.Complete(request, false);
              throw;
            }
          }
        }
        if (cancelPoll.revents & POLLIN)
          DrainPollWakeups();
      }

      CLog::Log(LOGDEBUG, "Wayland message pump stopped");
    }
    catch (std::exception const& e)
    {
      // FIXME CThread::OnException is very badly named and should probably go away
      // FIXME Thread exception handling is seriously broken:
      // Exceptions will be swallowed and do not terminate the program.
      // Even XbmcCommons::UncheckedException which claims to be there for just this
      // purpose does not cause termination, the log message will just be slightly different.

      // But here, going on would be meaningless, so do a hard exit
      CLog::Log(LOGFATAL, "Exception in Wayland message pump, exiting: {}", e.what());
      std::terminate();
    }

    // Do not leave a stack-backed roundtrip request published or signal success when the owner
    // thread stops before consuming it.
    FailPendingRoundtrip();
  }
};

std::unique_ptr<CWinEventsWaylandThread> g_WlMessagePump;
std::mutex g_WlMessagePumpMutex;
std::condition_variable g_WlMessagePumpCallsChanged;
std::mutex g_WlSetDisplayMutex;
size_t g_WlMessagePumpActiveCalls{0};
bool g_WlOwnerAdmissionClosed{false};

class CMessagePumpCall
{
public:
  explicit CMessagePumpCall(CWinEventsWaylandThread* owner) : m_owner(owner) {}
  CMessagePumpCall(const CMessagePumpCall&) = delete;
  CMessagePumpCall& operator=(const CMessagePumpCall&) = delete;
  ~CMessagePumpCall()
  {
    if (!m_owner)
      return;
    std::unique_lock lock(g_WlMessagePumpMutex);
    --g_WlMessagePumpActiveCalls;
    g_WlMessagePumpCallsChanged.notify_all();
  }

  CWinEventsWaylandThread* Get() const { return m_owner; }

private:
  CWinEventsWaylandThread* m_owner;
};

CMessagePumpCall AcquireMessagePumpCall()
{
  std::unique_lock lock(g_WlMessagePumpMutex);
  if (g_WlOwnerAdmissionClosed || !g_WlMessagePump)
    return CMessagePumpCall{nullptr};
  ++g_WlMessagePumpActiveCalls;
  return CMessagePumpCall{g_WlMessagePump.get()};
}

} // namespace

void CWinEventsWayland::SetDisplay(wayland::display_t* display)
{
  // Serialize complete display-owner lifetimes, including close/drain/join. The public-call mutex
  // remains available while joining so owner tasks can make nested calls and receive rejection.
  std::unique_lock displayTransitionLock(g_WlSetDisplayMutex);
  std::unique_ptr<CWinEventsWaylandThread> stoppingThread;
  {
    std::unique_lock lock(g_WlMessagePumpMutex);
    if (display && !g_WlMessagePump)
    {
      // Start message processing as soon as we have a display. A replacement display receives a
      // new executor lifetime only after the old thread has been fully drained and joined.
      g_WlMessagePump = std::make_unique<CWinEventsWaylandThread>(*display);
      g_WlOwnerAdmissionClosed = false;
    }
    else if (!display && g_WlMessagePump)
    {
      g_WlOwnerAdmissionClosed = true;
      g_WlMessagePumpCallsChanged.wait(lock, [] { return g_WlMessagePumpActiveCalls == 0; });
      stoppingThread = std::move(g_WlMessagePump);
    }
  }
  // Close, drain and join without holding the global admission mutex. Task bodies may safely
  // attempt a nested enqueue; it is rejected immediately rather than deadlocking shutdown.
  stoppingThread.reset();
}

void CWinEventsWayland::Flush()
{
  auto owner = AcquireMessagePumpCall();
  if (owner.Get() && !owner.Get()->IsDisplayDisconnected())
    owner.Get()->GetDisplay().flush();
}

void CWinEventsWayland::RoundtripQueue(const wayland::event_queue_t& queue)
{
  auto owner = AcquireMessagePumpCall();
  if (owner.Get())
    owner.Get()->RoundtripQueue(queue);
}

WaylandOwnerTaskEnqueueResult CWinEventsWayland::EnqueueOwnerTask(WaylandOwnerTask task)
{
  CWinEventsWaylandThread* ownerThread{nullptr};
  {
    std::unique_lock lock(g_WlMessagePumpMutex);
    if (g_WlOwnerAdmissionClosed)
      return WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED;
    if (!g_WlMessagePump)
      return WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE;
    ++g_WlMessagePumpActiveCalls;
    ownerThread = g_WlMessagePump.get();
  }
  CMessagePumpCall owner{ownerThread};
  return owner.Get()->EnqueueOwnerTask(std::move(task));
}

WaylandOwnerTaskWaitStatus CWinEventsWayland::WaitForOwnerTasks()
{
  CWinEventsWaylandThread* ownerThread{nullptr};
  {
    std::unique_lock lock(g_WlMessagePumpMutex);
    if (g_WlOwnerAdmissionClosed)
      return WaylandOwnerTaskWaitStatus::ADMISSION_CLOSED;
    if (!g_WlMessagePump)
      return WaylandOwnerTaskWaitStatus::OWNER_UNAVAILABLE;
    ++g_WlMessagePumpActiveCalls;
    ownerThread = g_WlMessagePump.get();
  }
  CMessagePumpCall owner{ownerThread};
  switch (owner.Get()->WaitForOwnerTasks())
  {
    case WaylandOwnerTaskWaitResult::ALREADY_IDLE:
      return WaylandOwnerTaskWaitStatus::NO_PENDING_TASKS;
    case WaylandOwnerTaskWaitResult::COMPLETE: return WaylandOwnerTaskWaitStatus::COMPLETE;
    case WaylandOwnerTaskWaitResult::WOULD_DEADLOCK:
      return WaylandOwnerTaskWaitStatus::WOULD_DEADLOCK;
  }
  return WaylandOwnerTaskWaitStatus::OWNER_UNAVAILABLE;
}

WaylandOwnerAdmissionSnapshot CWinEventsWayland::GetOwnerAdmissionSnapshot()
{
  auto owner = AcquireMessagePumpCall();
  return owner.Get() ? owner.Get()->GetOwnerAdmissionSnapshot()
                     : WaylandOwnerAdmissionSnapshot{};
}

bool CWinEventsWayland::MessagePump()
{
  std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
  // Forward any events that may have been pushed to our queue
  while (true)
  {
    QueuedInputEvent queued;
    {
      // Scoped lock for reentrancy
      std::unique_lock lock(m_queueMutex);

      if (m_queue.empty())
      {
        break;
      }

      // First get event and remove it from the queue, then pass it on - be aware that this
      // function must be reentrant
      queued = m_queue.front();
      m_queue.pop();
    }

    if (appPort)
    {
      const uint64_t nowNs = KODI::UTILS::FlightRecorderIsEnabled()
                                 ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                                 : 0;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::TRANSFER,
          1, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::WAYLAND_INPUT_DELIVERED),
          {queued.diagnosticIdentity, 0, queued.event.type, queued.arrivalMonotonicNs,
           nowNs >= queued.arrivalMonotonicNs ? nowNs - queued.arrivalMonotonicNs : 0,
           0, 0, 0, 0, 0, 0, 0});
      KODI::UTILS::FlightInputEventScope inputScope(queued.diagnosticIdentity,
                                                   queued.keyRepeatOrdinal);
      appPort->OnEvent(queued.event);
    }
  }

  return true;
}

void CWinEventsWayland::MessagePush(XBMC_Event* ev)
{
  const bool recording = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t diagnosticIdentity = recording ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
  const uint64_t arrivalNs = recording ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  std::unique_lock lock(m_queueMutex);
  const uint64_t repeatOrdinal = KODI::UTILS::CurrentFlightKeyRepeatOrdinal();
  // Pointer motion carries an absolute position, so a newer motion replaces one not yet consumed.
  const bool motion = ev->type == XBMC_MOUSEMOTION;
  if (motion && !m_queue.empty() && m_queue.back().event.type == XBMC_MOUSEMOTION)
    m_queue.back() = {*ev, diagnosticIdentity, arrivalNs, repeatOrdinal};
  else
    m_queue.push({*ev, diagnosticIdentity, arrivalNs, repeatOrdinal});
  if (recording)
  {
    const bool keyboardEvent = ev->type == XBMC_KEYDOWN || ev->type == XBMC_KEYUP;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::ADMIT,
        1, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::WAYLAND_INPUT_QUEUED),
        {diagnosticIdentity, 0, ev->type, arrivalNs, m_queue.size(),
         keyboardEvent ? ev->key.keysym.scancode : 0,
         keyboardEvent ? static_cast<uint64_t>(ev->key.keysym.sym) : 0,
         keyboardEvent ? static_cast<uint64_t>(ev->key.keysym.unicode) : 0,
         keyboardEvent ? static_cast<uint64_t>(ev->key.keysym.mod) : 0, repeatOrdinal, 0, 0});
  }
  lock.unlock();
  // Motion only changes the next frame. While a frame callback is outstanding the owner cannot
  // draw that frame, and the callback wakes it; the queued motion is consumed then. Keys, buttons
  // and everything else wake the owner at once.
  if (motion)
  {
    const auto* const winSystem = dynamic_cast<const CWinSystemWayland*>(CServiceBroker::GetWinSystem());
    if (winSystem && winSystem->IsFrameCallbackWakeImminent())
      return;
  }
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::WAYLAND_INPUT, diagnosticIdentity);
}

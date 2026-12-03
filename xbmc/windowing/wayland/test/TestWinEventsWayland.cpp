/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "threads/Event.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "ServiceBroker.h"
#include "windowing/wayland/WinEventsWayland.h"
#include "windowing/wayland/WinSystemWayland.h"
#include "windowing/wayland/WinSystemWaylandEGLContext.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <atomic>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.hpp>

using namespace KODI::WINDOWING::WAYLAND;

namespace
{
class CRefusingWaylandWindowSystem final : public CWinSystemWayland
{
public:
  bool DestroyWindow() override
  {
    ++destroyWindowCalls;
    return false;
  }

  unsigned int destroyWindowCalls{0};

protected:
  void SetContextSize(CSizeInt /*size*/) override {}
};

class CCompletingWaylandWindowSystem final : public CWinSystemWayland
{
protected:
  void SetContextSize(CSizeInt /*size*/) override {}
};

class CVetoableWaylandEGLWindowSystem final : public CWinSystemWaylandEGLContext
{
public:
  void HoldContextRetirement(bool hold) { m_holdContextRetirement = hold; }
  void SetFrameCallbackReady(bool ready) { m_callbackReady = ready; }

  unsigned int contextRetirementCalls{0};
  unsigned int eglDestroyCalls{0};
  unsigned int destroyWindowCalls{0};

  bool DestroyWindow() override
  {
    ++destroyWindowCalls;
    return true;
  }

protected:
  bool CreateContext() override { return true; }

  bool QueryFrameCallbackForRender(uint64_t& completedGeneration) override
  {
    completedGeneration = m_callbackReady ? 41 : 0;
    return m_callbackReady;
  }

  bool OnContextDestroying() override
  {
    ++contextRetirementCalls;
    return !m_holdContextRetirement;
  }

  CEGLContextUtils::DisplayLifetimeOperationStatus DestroyEglContextForWindowSystem() override
  {
    ++eglDestroyCalls;
    return CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS;
  }

private:
  bool m_holdContextRetirement{false};
  bool m_callbackReady{false};
};

class CTestRoundtripRequest final : public IWaylandRoundtripRequest
{
public:
  void Execute(wayland::display_t& /*display*/) override {}

  void Finish(bool succeeded) noexcept override
  {
    {
      std::unique_lock lock(mutex);
      terminal.store(succeeded ? 1 : 2, std::memory_order_release);
    }
    changed.notify_all();
  }

  bool WaitForFinish()
  {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(2),
                            [&] { return terminal.load(std::memory_order_acquire) != 0; });
  }

  std::atomic<int> terminal{0}; // 0=pending, 1=success, 2=failed
  std::mutex mutex;
  std::condition_variable changed;
};
} // namespace

TEST(TestWaylandOwnerTaskExecutor, CompositorHangupIsRecoverableWhileInvalidHandlesRemainFatal)
{
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, 0, false, false),
            WaylandDisplayPollDisposition::DISPLAY_LOST);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLERR, 0, false, false),
            WaylandDisplayPollDisposition::DISPLAY_LOST);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLNVAL, 0, false, false),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLNVAL, 0, true, true),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP | POLLNVAL, 0, true, true),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(0, POLLHUP, false, false),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, 0, true, true),
            WaylandDisplayPollDisposition::STOP);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLERR, 0, true, true),
            WaylandDisplayPollDisposition::STOP);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLNVAL, POLLHUP, true, true),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, POLLERR, true, true),
            WaylandDisplayPollDisposition::FATAL);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, POLLIN, true, true),
            WaylandDisplayPollDisposition::STOP);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, 0, true, false),
            WaylandDisplayPollDisposition::DISPLAY_LOST);
}

TEST(TestWaylandRoundtripAdmission,
     StopRaceCannotStrandPublicationAndRejectsPublicationAfterOwnerExit)
{
  for (unsigned int iteration = 0; iteration < 32; ++iteration)
  {
    CWaylandRoundtripAdmission admission;
    auto request = std::make_shared<CTestRoundtripRequest>();
    std::mutex startMutex;
    std::condition_variable startChanged;
    bool start{false};
    WaylandRoundtripPublishResult publishResult{WaylandRoundtripPublishResult::INVALID_REQUEST};

    std::thread publisher([&]
    {
      {
        std::unique_lock lock(startMutex);
        startChanged.wait(lock, [&] { return start; });
      }
      publishResult = admission.Publish(request);
    });
    std::thread stopper([&]
    {
      {
        std::unique_lock lock(startMutex);
        startChanged.wait(lock, [&] { return start; });
      }
      // This is the operation performed by Stop() and again by the owner's final drain.
      admission.Close();
    });

    {
      std::unique_lock lock(startMutex);
      start = true;
    }
    startChanged.notify_all();
    publisher.join();
    stopper.join();

    EXPECT_TRUE(admission.IsClosed());
    if (publishResult == WaylandRoundtripPublishResult::PUBLISHED)
      EXPECT_EQ(request->terminal.load(std::memory_order_acquire), 2);
    else
      EXPECT_EQ(publishResult, WaylandRoundtripPublishResult::ADMISSION_CLOSED);

    auto afterOwnerExit = std::make_shared<CTestRoundtripRequest>();
    EXPECT_EQ(admission.Publish(afterOwnerExit), WaylandRoundtripPublishResult::ADMISSION_CLOSED);
    EXPECT_EQ(afterOwnerExit->terminal.load(std::memory_order_acquire), 0);
  }
}

TEST(TestWaylandRoundtripAdmission, StopFailsInFlightRequestBeforeOwnerCompletion)
{
  CWaylandRoundtripAdmission admission;
  auto request = std::make_shared<CTestRoundtripRequest>();
  ASSERT_EQ(admission.Publish(request), WaylandRoundtripPublishResult::PUBLISHED);
  ASSERT_EQ(admission.TakePending(), request);

  bool waiterFinished{false};
  std::thread waiter([&] { waiterFinished = request->WaitForFinish(); });

  admission.Close();
  waiter.join();
  EXPECT_TRUE(waiterFinished);
  EXPECT_EQ(request->terminal.load(std::memory_order_acquire), 2);
  admission.Complete(request, true);
  EXPECT_EQ(request->terminal.load(std::memory_order_acquire), 2);
  EXPECT_EQ(admission.TakePending(), nullptr);
}

TEST(TestWaylandRoundtripAdmission, NormalOwnerCompletionRemainsSuccessfulAcrossLaterStop)
{
  CWaylandRoundtripAdmission admission;
  auto request = std::make_shared<CTestRoundtripRequest>();
  ASSERT_EQ(admission.Publish(request), WaylandRoundtripPublishResult::PUBLISHED);
  ASSERT_EQ(admission.TakePending(), request);

  admission.Complete(request, true);
  EXPECT_EQ(request->terminal.load(std::memory_order_acquire), 1);
  admission.Close();
  EXPECT_EQ(request->terminal.load(std::memory_order_acquire), 1);
}

TEST(TestWaylandOwnerTaskExecutor, AcceptedOwnerTasksReconcileWithoutExecutionAfterDisconnect)
{
  bool executed{false};
  bool reconciled{false};
  CWaylandOwnerTaskExecutor executor([] {});

  ASSERT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, 0, false, false),
            WaylandDisplayPollDisposition::DISPLAY_LOST);
  ASSERT_EQ(executor.Enqueue(
                {[&]
                 {
                   executed = true;
                   throw std::runtime_error("connection unavailable");
                 },
                 [&] { reconciled = true; }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  executor.CloseAdmission();
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSING);
  EXPECT_EQ(executor.ReconcileBatch(1), 1U);
  EXPECT_FALSE(executed);
  EXPECT_TRUE(reconciled);
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
  EXPECT_EQ(ClassifyWaylandDisplayPollEvents(POLLHUP, 0, true, true),
            WaylandDisplayPollDisposition::STOP);
}

TEST(TestWaylandOwnerTaskExecutor,
     TerminalProtocolFailureReconcilesQueuedWorkWithoutExecutingIt)
{
  CWaylandOwnerTaskExecutor* owner{};
  bool connectionLost{false};
  bool failedExecutionRan{false};
  bool queuedExecutionRan{false};
  unsigned int reconciliations{0};
  CWaylandOwnerTaskExecutor executor(
      [] {}, [&]
      {
        connectionLost = true;
        owner->CloseAdmission();
      });
  owner = &executor;

  ASSERT_EQ(executor.Enqueue(
                {[&]
                 {
                   failedExecutionRan = true;
                   throw std::system_error(EPIPE, std::generic_category(), "closed Wayland peer");
                 },
                 [&] { ++reconciliations; }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);
  ASSERT_EQ(executor.Enqueue({[&] { queuedExecutionRan = true; }, [&] { ++reconciliations; }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_EQ(executor.ExecuteBatch(2), 2U);
  EXPECT_TRUE(connectionLost);
  EXPECT_TRUE(failedExecutionRan);
  EXPECT_FALSE(queuedExecutionRan);
  EXPECT_EQ(reconciliations, 2U);
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandReadIntent, DirectScopeCancelsPollWakesAndConcurrentReadersMakeProgress)
{
  int sockets[2]{};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  wayland::display_t display{sockets[0]};
  int wakePipe[2]{};
  ASSERT_EQ(pipe(wakePipe), 0);

  const char wake = 'w';
  ASSERT_EQ(write(wakePipe[1], &wake, 1), 1);
  {
    CWaylandPreparedRead readIntent{display};
    pollfd cancelOnly{wakePipe[0], POLLIN, 0};
    ASSERT_EQ(poll(&cancelOnly, 1, 0), 1);
    EXPECT_EQ(cancelOnly.revents & POLLIN, POLLIN);
  }
  {
    CWaylandPreparedRead readIntent{display};
    pollfd timeout{display.get_fd(), POLLIN, 0};
    EXPECT_EQ(poll(&timeout, 1, 0), 0);
  }
  close(wakePipe[0]);
  close(wakePipe[1]);

  std::mutex mutex;
  std::condition_variable changed;
  unsigned int prepared{0};
  bool releaseReaders{false};
  unsigned int completed{0};
  std::vector<std::exception_ptr> failures;
  std::vector<std::thread> readers;
  for (unsigned int index = 0; index < 2; ++index)
  {
    readers.emplace_back([&]
    {
      try
      {
        CWaylandPreparedRead readIntent{display};
        {
          std::unique_lock lock(mutex);
          ++prepared;
          changed.notify_all();
          if (!changed.wait_for(lock, std::chrono::seconds(2), [&] { return releaseReaders; }))
            return;
        }

        pollfd readable{display.get_fd(), POLLIN, 0};
        if (poll(&readable, 1, 2000) != 1 || (readable.revents & POLLIN) == 0)
          return;
        readIntent.Read();
        std::unique_lock lock(mutex);
        ++completed;
        changed.notify_all();
      }
      catch (...)
      {
        std::unique_lock lock(mutex);
        failures.push_back(std::current_exception());
        changed.notify_all();
      }
    });
  }

  bool bothPrepared{false};
  {
    std::unique_lock lock(mutex);
    bothPrepared = changed.wait_for(lock, std::chrono::seconds(2), [&] { return prepared == 2; });
  }
  if (bothPrepared)
  {
    // wl_display.delete_id is a valid core Wayland event. The client read path queues it without
    // requiring a compositor process or affecting the active desktop.
    constexpr std::array<uint32_t, 3> deleteIdEvent{1, (12U << 16U) | 1U, 2};
    EXPECT_EQ(write(sockets[1], deleteIdEvent.data(), sizeof(deleteIdEvent)),
              static_cast<ssize_t>(sizeof(deleteIdEvent)));
  }
  {
    std::unique_lock lock(mutex);
    releaseReaders = true;
  }
  changed.notify_all();
  for (auto& reader : readers)
    reader.join();

  EXPECT_TRUE(bothPrepared);
  EXPECT_TRUE(failures.empty());
  EXPECT_EQ(completed, 2U);
  close(sockets[1]);
}

TEST(TestWaylandReadIntent, CompositorLossCancelsPreparedReadBeforeFailureHandling)
{
  int sockets[2]{};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  wayland::display_t display{sockets[0]};
  {
    CWaylandPreparedRead readIntent{display};
    close(sockets[1]);
    pollfd displayFd{display.get_fd(), POLLIN, 0};
    ASSERT_EQ(poll(&displayFd, 1, 2000), 1);
    EXPECT_NE(displayFd.revents & (POLLHUP | POLLERR), 0);
    // The lexical scope cancels the prepared read before code can enter disconnect handling.
  }
}

TEST(TestWaylandReadIntent, ReadFailureFinalizesBeforeDestructor)
{
  int sockets[2]{};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  wayland::display_t display{sockets[0]};
  {
    CWaylandPreparedRead readIntent{display};
    close(sockets[1]);
    pollfd displayFd{display.get_fd(), POLLIN, 0};
    ASSERT_EQ(poll(&displayFd, 1, 2000), 1);
    EXPECT_NE(displayFd.revents & (POLLHUP | POLLERR), 0);
    EXPECT_THROW(readIntent.Read(), std::system_error);
  }

  // A fresh prepared read remains usable after the failed read has been finalized. The failed
  // read's destructor must not decrement libwayland's reader count again.
  CWaylandPreparedRead nextRead{display};
}

TEST(TestWaylandOwnerTaskExecutor, WindowSystemDestructionFailsClosedWhenOutputQuiescenceFails)
{
  CRefusingWaylandWindowSystem system;

  EXPECT_FALSE(system.DestroyWindowSystem());
  EXPECT_EQ(system.destroyWindowCalls, 1U);
}

TEST(TestWaylandOwnerTaskExecutor, CompletedWindowSystemDestructionReportsSuccess)
{
  CCompletingWaylandWindowSystem system;

  EXPECT_TRUE(system.DestroyWindowSystem());
}

TEST(TestWaylandOwnerTaskExecutor,
     VulkanNativeWindowDestructionIsRejectedBeforeFinalRuntimeShutdown)
{
  CWinSystemWaylandVulkan system;
  ASSERT_TRUE(TEST::WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  EXPECT_FALSE(system.DestroyWindow());
  EXPECT_FALSE(system.LastRuntimeShutdownProgress().has_value());
}

TEST(TestWaylandOwnerTaskExecutor, HeldOpenGLRetirementVetoesEglDestroyUntilRetry)
{
  CVetoableWaylandEGLWindowSystem system;
  system.HoldContextRetirement(true);

  EXPECT_FALSE(system.DestroyWindowSystem());
  EXPECT_EQ(system.contextRetirementCalls, 1U);
  EXPECT_EQ(system.eglDestroyCalls, 0U);
  EXPECT_EQ(system.destroyWindowCalls, 0U);

  system.HoldContextRetirement(false);

  EXPECT_TRUE(system.DestroyWindowSystem());
  EXPECT_EQ(system.contextRetirementCalls, 2U);
  EXPECT_EQ(system.eglDestroyCalls, 1U);
  EXPECT_EQ(system.destroyWindowCalls, 1U);
}

TEST(TestWaylandOwnerTaskExecutor,
     PreparedOpenGLRetirementRunsBeforeWindowDestroyAndIsNotRepeated)
{
  CVetoableWaylandEGLWindowSystem system;

  EXPECT_TRUE(system.PrepareWindowSystemDestruction());
  EXPECT_EQ(system.contextRetirementCalls, 1U);
  EXPECT_EQ(system.eglDestroyCalls, 0U);
  EXPECT_EQ(system.destroyWindowCalls, 0U);

  EXPECT_TRUE(system.DestroyWindowSystem());
  EXPECT_EQ(system.contextRetirementCalls, 1U);
  EXPECT_EQ(system.eglDestroyCalls, 1U);
  EXPECT_EQ(system.destroyWindowCalls, 1U);
}

TEST(TestWaylandOwnerTaskExecutor, RunningAdmissionIsNonblockingAndWakesOwner)
{
  std::atomic_uint wakes{0};
  CWaylandOwnerTaskExecutor executor([&] { ++wakes; });

  EXPECT_EQ(executor.Enqueue({[] {}, [] {}}), WaylandOwnerTaskEnqueueResult::ACCEPTED);
  EXPECT_EQ(wakes, 1U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 1U);
  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
}

TEST(TestWaylandOwnerTaskExecutor, ShutdownSnapshotTracksExactAcceptedTaskUntilTerminalEvent)
{
  CEvent taskStarted;
  CEvent releaseTask;
  CWaylandOwnerTaskExecutor executor([] {});
  ASSERT_EQ(executor.Enqueue({[&]
                              {
                                taskStarted.Set();
                                releaseTask.Wait();
                              },
                              [] {}, 0, WaylandOwnerTaskPurpose::OUTPUT_RESTORATION}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);
  const auto queued = executor.GetAdmissionSnapshot();
  EXPECT_NE(queued.ownerIdentity, 0U);
  ASSERT_EQ(queued.outstandingRequests, 1U);
  ASSERT_EQ(queued.queuedRequests, 1U);
  ASSERT_EQ(queued.queuedRequestsDetails.size(), 1U);
  const uint64_t requestIdentity = queued.queuedRequestsDetails.front().identity;
  EXPECT_EQ(queued.queuedRequestsDetails.front().purpose,
            WaylandOwnerTaskPurpose::OUTPUT_RESTORATION);
  ASSERT_NE(requestIdentity, 0U);

  std::thread owner([&] { EXPECT_EQ(executor.ExecuteBatch(1), 1U); });
  const bool started = taskStarted.Wait(std::chrono::seconds(2));
  if (!started)
  {
    releaseTask.Set();
    owner.join();
    FAIL() << "accepted task did not start on the owner thread";
    return;
  }
  const auto active = executor.GetAdmissionSnapshot();
  EXPECT_EQ(active.state, WaylandOwnerTaskExecutorState::RUNNING);
  EXPECT_EQ(active.outstandingRequests, 1U);
  EXPECT_EQ(active.queuedRequests, 0U);
  EXPECT_EQ(active.activeRequest, requestIdentity);
  EXPECT_EQ(active.activePurpose, WaylandOwnerTaskPurpose::OUTPUT_RESTORATION);

  executor.CloseAdmission();
  const auto closing = executor.GetAdmissionSnapshot();
  EXPECT_EQ(closing.state, WaylandOwnerTaskExecutorState::CLOSING);
  EXPECT_EQ(closing.outstandingRequests, 1U);
  EXPECT_EQ(closing.activeRequest, requestIdentity);
  releaseTask.Set();
  owner.join();

  const auto terminal = executor.GetAdmissionSnapshot();
  EXPECT_EQ(terminal.state, WaylandOwnerTaskExecutorState::CLOSED);
  EXPECT_EQ(terminal.outstandingRequests, 0U);
  EXPECT_EQ(terminal.activeRequest, 0U);
  EXPECT_EQ(executor.Enqueue({[] {}, [] {}}),
            WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED);
}

TEST(TestWaylandOwnerTaskExecutor, EmptyTaskIsRejectedWithoutOwnershipTransfer)
{
  CWaylandOwnerTaskExecutor executor([] { FAIL() << "invalid task woke owner"; });
  EXPECT_EQ(executor.Enqueue({}), WaylandOwnerTaskEnqueueResult::INVALID_TASK);
  EXPECT_EQ(executor.Enqueue({[] {}, {}}), WaylandOwnerTaskEnqueueResult::INVALID_TASK);
  EXPECT_EQ(executor.Enqueue({{}, [] {}}), WaylandOwnerTaskEnqueueResult::INVALID_TASK);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, AcceptedTasksExecuteExactlyOnceInOrderOnOwnerThread)
{
  CEvent wake;
  CWaylandOwnerTaskExecutor executor([&] { wake.Set(); });
  std::vector<int> order;
  std::thread::id executionThread;
  const std::thread::id callerThread = std::this_thread::get_id();

  ASSERT_EQ(executor.Enqueue({[&] { order.push_back(1); }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);
  ASSERT_EQ(executor.Enqueue({[&]
                              {
                                order.push_back(2);
                                executionThread = std::this_thread::get_id();
                              },
                              [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  std::thread owner(
      [&]
      {
        ASSERT_TRUE(wake.Wait(std::chrono::seconds(2)));
        EXPECT_EQ(executor.ExecuteBatch(32), 2U);
      });
  owner.join();

  EXPECT_EQ(order, (std::vector<int>{1, 2}));
  EXPECT_NE(executionThread, callerThread);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, ShutdownWaitObservesAcceptedTaskTerminalAccounting)
{
  CEvent taskStarted;
  CEvent releaseTask;
  CEvent waiterStarted;
  CWaylandOwnerTaskExecutor executor([] {});
  std::atomic_uint executions{0};
  std::atomic_uint reconciliations{0};
  ASSERT_EQ(executor.Enqueue({[&]
                              {
                                ++executions;
                                taskStarted.Set();
                                releaseTask.Wait();
                              },
                              [&] { ++reconciliations; }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  std::thread owner([&] { EXPECT_EQ(executor.ExecuteBatch(1), 1U); });
  const bool taskDidStart = taskStarted.Wait(std::chrono::seconds(2));
  if (!taskDidStart)
  {
    releaseTask.Set();
    owner.join();
    FAIL() << "accepted task did not start on the owner thread";
    return;
  }
  std::atomic<WaylandOwnerTaskWaitResult> result{WaylandOwnerTaskWaitResult::WOULD_DEADLOCK};
  std::thread waiter([&]
                     {
                       waiterStarted.Set();
                       result = executor.WaitForOutstandingTasks();
                     });
  const bool waiterDidStart = waiterStarted.Wait(std::chrono::seconds(2));
  EXPECT_EQ(executor.OutstandingTaskCount(), 1U);
  releaseTask.Set();
  owner.join();
  waiter.join();

  EXPECT_TRUE(waiterDidStart);
  EXPECT_TRUE(result == WaylandOwnerTaskWaitResult::COMPLETE ||
              result == WaylandOwnerTaskWaitResult::ALREADY_IDLE);
  EXPECT_EQ(executions.load(), 1U);
  EXPECT_EQ(reconciliations.load(), 0U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, TaskBodyRunsWithoutQueueMutex)
{
  CWaylandOwnerTaskExecutor executor([] {});
  WaylandOwnerTaskEnqueueResult nested{WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE};
  ASSERT_EQ(executor.Enqueue({[&] { nested = executor.Enqueue({[] {}, [] {}}); }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
  EXPECT_EQ(nested, WaylandOwnerTaskEnqueueResult::ACCEPTED);
  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
}

TEST(TestWaylandOwnerTaskExecutor, ClosureRejectsNewWorkAndDrainsAcceptedWork)
{
  CWaylandOwnerTaskExecutor executor([] {});
  unsigned int executions{0};
  ASSERT_EQ(executor.Enqueue({[&] { ++executions; }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  executor.CloseAdmission();
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSING);
  EXPECT_EQ(executor.Enqueue({[] {}, [] {}}), WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(executor.ExecuteBatch(32), 1U);
  EXPECT_EQ(executions, 1U);
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
  EXPECT_FALSE(executor.HasPendingTasks());
}

TEST(TestWaylandOwnerTaskExecutor, EnqueueAndClosureRaceHasOneAuthoritativeOutcome)
{
  for (unsigned int iteration = 0; iteration < 100; ++iteration)
  {
    CEvent start(true);
    CWaylandOwnerTaskExecutor executor([] {});
    std::atomic<WaylandOwnerTaskEnqueueResult> result{
        WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE};
    std::atomic_uint executions{0};
    std::thread producer(
        [&]
        {
          start.Wait();
          result = executor.Enqueue({[&] { ++executions; }, [] {}});
        });
    std::thread closer(
        [&]
        {
          start.Wait();
          executor.CloseAdmission();
        });
    start.Set();
    producer.join();
    closer.join();
    static_cast<void>(executor.ExecuteBatch(32));

    if (result == WaylandOwnerTaskEnqueueResult::ACCEPTED)
      EXPECT_EQ(executions, 1U);
    else
    {
      EXPECT_EQ(result, WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED);
      EXPECT_EQ(executions, 0U);
    }
    EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
  }
}

TEST(TestWaylandOwnerTaskExecutor, FailedTaskIsTerminallyReconciledAndDoesNotStrandQueue)
{
  CWaylandOwnerTaskExecutor executor([] {});
  unsigned int reconciliations{0};
  unsigned int laterExecutions{0};
  ASSERT_EQ(
      executor.Enqueue({[] { throw std::runtime_error("expected"); }, [&] { ++reconciliations; }}),
      WaylandOwnerTaskEnqueueResult::ACCEPTED);
  ASSERT_EQ(executor.Enqueue({[&] { ++laterExecutions; }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_EQ(executor.ExecuteBatch(32), 2U);
  EXPECT_EQ(reconciliations, 1U);
  EXPECT_EQ(laterExecutions, 1U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, CompletionNotificationFollowsReconciliationBeforeAccounting)
{
  CWaylandOwnerTaskExecutor executor([] {});
  std::vector<int> order;
  uint64_t outstandingDuringCompletion{};
  ASSERT_EQ(executor.Enqueue(
                {[&]
                 {
                   order.push_back(1);
                   throw std::runtime_error("expected");
                 },
                 [&] { order.push_back(2); }, 0, WaylandOwnerTaskPurpose::UNKNOWN,
                 [&]
                 {
                   order.push_back(3);
                   outstandingDuringCompletion = executor.OutstandingTaskCount();
                 }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
  EXPECT_EQ(outstandingDuringCompletion, 1U)
      << "the accepted task remains accounted through its completion notification";
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, PartialExecutionThenThrowReconcilesExactlyOnce)
{
  CWaylandOwnerTaskExecutor executor([] {});
  unsigned int partialEffects{0};
  unsigned int reconciliations{0};
  ASSERT_EQ(executor.Enqueue({[&]
                              {
                                ++partialEffects;
                                throw std::runtime_error("expected after partial execution");
                              },
                              [&] { ++reconciliations; }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
  EXPECT_EQ(partialEffects, 1U);
  EXPECT_EQ(reconciliations, 1U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, ReconciliationExceptionStillCompletesAccounting)
{
  CWaylandOwnerTaskExecutor executor([] {});
  unsigned int reconciliations{0};
  ASSERT_EQ(executor.Enqueue({[] { throw std::runtime_error("execution failure"); },
                              [&]
                              {
                                ++reconciliations;
                                throw std::runtime_error("reconciliation failure");
                              }}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);
  executor.CloseAdmission();

  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
  EXPECT_EQ(reconciliations, 1U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
}

TEST(TestWaylandOwnerTaskExecutor, NestedEnqueueDuringClosingIsRejectedWithoutExtendingDrain)
{
  CWaylandOwnerTaskExecutor executor([] {});
  WaylandOwnerTaskEnqueueResult nested{WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE};
  ASSERT_EQ(executor.Enqueue({[&] { nested = executor.Enqueue({[] {}, [] {}}); }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ACCEPTED);
  executor.CloseAdmission();

  EXPECT_EQ(executor.ExecuteBatch(1), 1U);
  EXPECT_EQ(nested, WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
}

TEST(TestWaylandOwnerTaskExecutor, BoundedBatchLeavesDeterministicDispatchCheckpoint)
{
  CWaylandOwnerTaskExecutor executor([] {});
  unsigned int executions{0};
  for (unsigned int task = 0; task < 65; ++task)
  {
    ASSERT_EQ(executor.Enqueue({[&] { ++executions; }, [] {}}),
              WaylandOwnerTaskEnqueueResult::ACCEPTED);
  }

  EXPECT_EQ(executor.ExecuteBatch(32), 32U);
  EXPECT_EQ(executions, 32U);
  EXPECT_TRUE(executor.HasPendingTasks());
  EXPECT_EQ(executor.ExecuteBatch(32), 32U);
  EXPECT_EQ(executor.ExecuteBatch(32), 1U);
  EXPECT_EQ(executor.OutstandingTaskCount(), 0U);
}

TEST(TestWaylandOwnerTaskExecutor, EmptyQueueClosesImmediatelyAndNeverExecutesAgain)
{
  CWaylandOwnerTaskExecutor executor([] {});
  executor.CloseAdmission();
  EXPECT_EQ(executor.GetState(), WaylandOwnerTaskExecutorState::CLOSED);
  EXPECT_EQ(executor.ExecuteBatch(32), 0U);
  EXPECT_EQ(executor.Enqueue({[] { FAIL() << "closed executor ran a task"; }, [] {}}),
            WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED);
}

TEST(TestWinEventsWaylandOwnerTask, MissingDisplayHasNoUsableOwner)
{
  EXPECT_EQ(CWinEventsWayland::EnqueueOwnerTask({[] {}, [] {}}),
            WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE);
}

TEST(TestWaylandFrameCallback, CompletionCannotCrossRequestOrSurfaceLifetime)
{
  EXPECT_TRUE(IsWaylandFrameCallbackCompletionCurrent(12, 12, 7, 7));
  EXPECT_FALSE(IsWaylandFrameCallbackCompletionCurrent(12, 13, 7, 7))
      << "a callback canceled by stop/teardown cannot satisfy a successor request";
  EXPECT_FALSE(IsWaylandFrameCallbackCompletionCurrent(12, 12, 7, 8))
      << "a callback from a replaced surface cannot authorize its successor";
  EXPECT_FALSE(IsWaylandFrameCallbackCompletionCurrent(0, 0, 7, 7));
}

TEST(TestWaylandFrameCallback, NativeFeedbackInboxWakesWithoutGrantingCallbackPermit)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  struct AppPortScope
  {
    std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
    std::shared_ptr<CAppInboundProtocol> port{
        std::make_shared<CAppInboundProtocol>(g_application)};
    AppPortScope() { CServiceBroker::RegisterAppPort(port); }
    ~AppPortScope()
    {
      CServiceBroker::RegisterAppPort(previous);
      port->Close();
    }
  } app;
  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetFrameCallbackGateForTesting(
      system, [](uint64_t& generation)
      {
        generation = 0;
        return false;
      });
  ASSERT_FALSE(system.PrepareRenderFrame());
  const auto before = app.port->WorkAvailable().Snapshot();

  // Exercise the actual inbox boundary, independently of native issue and GPU/WSI
  // release. No runtime controller is installed, so this is not feedback-consumption
  // or promotion qualification and the identities below grant no presentation authority.
  for (const auto result : {CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED,
                            CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED})
  {
    CWinSystemWayland::NativePresentationFeedback feedback{};
    feedback.feedbackId = result == CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED
                              ? 27776 : 27777;
    feedback.result = result;
    const auto previous = app.port->WorkAvailable().Snapshot();
    WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(system, feedback);
    EXPECT_EQ(app.port->WorkAvailable().Snapshot(), previous + 1);
    EXPECT_EQ(app.port->WorkAvailable().SnapshotFor(CApplicationWakeSignal::ReasonBit(
                  ApplicationWakeReason::PRESENTATION_FEEDBACK)), previous + 1);
    EXPECT_TRUE(app.port->WorkAvailable().WaitForChangeFor(previous, std::chrono::milliseconds{0}));
    EXPECT_FALSE(system.ProgressOwnerPresentationFeedback()); // no controller installed
    EXPECT_FALSE(system.PrepareRenderFrame());
    bool ready = true;
    uint64_t generation = 1;
    ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
        system, ready, generation));
    EXPECT_FALSE(ready);
    EXPECT_EQ(generation, 0U);
  }
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingNativePresentationFeedbackCount(system),
            2U);

  // The real cancellation path wakes maintenance, without turning the queued
  // presentation feedback into a frame callback or authorizing native issue.
  const auto beforeCancellation = app.port->WorkAvailable().Snapshot();
  EXPECT_EQ(beforeCancellation, before + 2);
  WaylandVulkanOutputRealizationTestAccess::InvalidateFrameCallback(system);
  EXPECT_TRUE(app.port->WorkAvailable().WaitForChangeFor(beforeCancellation,
                                                          std::chrono::milliseconds{0}));
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingNativePresentationFeedbackCount(system),
            2U);
}

TEST(TestWaylandFrameCallback, NativeFeedbackInboxWakesBeforeAndAfterWaitSnapshot)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  struct AppPortScope
  {
    std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
    std::shared_ptr<CAppInboundProtocol> port{
        std::make_shared<CAppInboundProtocol>(g_application)};
    AppPortScope() { CServiceBroker::RegisterAppPort(port); }
    ~AppPortScope()
    {
      CServiceBroker::RegisterAppPort(previous);
      port->Close();
    }
  } app;

  // Exercise the real inbox before and after entering a reason-specific wait.
  // No runtime controller is installed: a wake must not consume or authorize feedback.
  for (const bool feedbackFirst : {true, false})
  {
    for (const auto result : {CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED,
                              CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED})
    {
      SCOPED_TRACE(feedbackFirst);
      SCOPED_TRACE(static_cast<int>(result));
      CWinSystemWaylandVulkan system;
      const auto before = app.port->WorkAvailable().Snapshot();
      CWinSystemWayland::NativePresentationFeedback feedback{};
      feedback.feedbackId = 27778;
      feedback.result = result;

      auto& work = app.port->WorkAvailable();
      const auto guiBefore = work.SnapshotGuiWork();
      const auto feedbackReason = CApplicationWakeSignal::ReasonBit(
          ApplicationWakeReason::PRESENTATION_FEEDBACK);
      if (!feedbackFirst)
      {
        EXPECT_FALSE(work.WaitForChangeFor(before, std::chrono::milliseconds{0}));
      }
      WaylandVulkanOutputRealizationTestAccess::DeliverNativePresentationFeedback(system, feedback);
      EXPECT_EQ(work.Snapshot(), before + 1);
      EXPECT_TRUE(work.WaitForChangeFor(before, std::chrono::milliseconds{0}));
      EXPECT_EQ(work.SnapshotFor(feedbackReason), before + 1);
      EXPECT_EQ(work.SnapshotGuiWork(), guiBefore);
      uint64_t cursor = before;
      int calls = 0;
      EXPECT_TRUE(work.DispatchExactReasonSince(ApplicationWakeReason::PRESENTATION_FEEDBACK,
          cursor, [&] { ++calls; EXPECT_FALSE(system.ProgressOwnerPresentationFeedback()); }));
      EXPECT_FALSE(work.DispatchExactReasonSince(ApplicationWakeReason::PRESENTATION_FEEDBACK,
          cursor, [&] { ++calls; }));
      EXPECT_EQ(calls, 1);
      EXPECT_EQ(
          WaylandVulkanOutputRealizationTestAccess::PendingNativePresentationFeedbackCount(system),
          1U);
    }
  }
}

TEST(TestWaylandFrameCallback, FeedbackDeferralRequiresExactLiveOrdinaryProtocolRequest)
{
  using Access = TEST::WaylandVulkanOutputRealizationTestAccess;
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{17};
  CCompletingWaylandWindowSystem system;
  const auto qualifies = [&](uint64_t identity, KODI::WINDOWING::PresentationSurfaceIdentity s) {
    return Access::HasOnlyOutstandingOrdinaryFeedbackForTesting(system, identity, s);
  };
  EXPECT_FALSE(qualifies(90, surface));
  Access::SeedOwnerFeedbackForTesting(system, 89, surface, true);
  Access::SeedOwnerFeedbackForTesting(system, 90, surface);
  EXPECT_FALSE(qualifies(90, surface)); // Reservation alone is not a bound issue.
  ASSERT_TRUE(Access::AssociateOwnerFeedbackForTesting(system, 90, 0));
  EXPECT_TRUE(qualifies(90, surface));
  EXPECT_FALSE(qualifies(89, surface));
  EXPECT_FALSE(qualifies(90, {18}));
  Access::SeedOwnerFeedbackForTesting(system, 91, surface);
  ASSERT_TRUE(Access::AssociateOwnerFeedbackForTesting(system, 91, 9));
  EXPECT_FALSE(qualifies(90, surface)); // Competing outstanding feedback.
  EXPECT_FALSE(qualifies(91, surface));
  CCompletingWaylandWindowSystem candidate;
  Access::SeedOwnerFeedbackForTesting(candidate, 90, surface);
  ASSERT_TRUE(Access::AssociateOwnerFeedbackForTesting(candidate, 90, 9));
  EXPECT_FALSE(Access::HasOnlyOutstandingOrdinaryFeedbackForTesting(candidate, 90, surface));
}

TEST(TestWaylandFrameCallback, FeedbackContinuationRequiresSingleOrdinaryPresentedReceipt)
{
  using Access = TEST::WaylandVulkanOutputRealizationTestAccess;
  using Feedback = CWinSystemWayland::NativePresentationFeedback;
  const KODI::WINDOWING::PresentationSurfaceIdentity surface{17};
  CWinSystemWaylandVulkan system;
  const auto qualifies = [&] {
    return Access::HasExactOrdinaryPresentedFeedbackInboxForTesting(system, 90, surface);
  };
  EXPECT_FALSE(qualifies());
  Feedback receipt{};
  receipt.feedbackId = 90;
  receipt.surfaceIdentityAtSubmission = surface;
  receipt.result = Feedback::Result::PRESENTED;
  Access::SetFeedbackContinuationInboxForTesting(system, {receipt});
  EXPECT_TRUE(qualifies());
  EXPECT_EQ(Access::PendingNativePresentationFeedbackCount(system), 1U);
  EXPECT_FALSE(Access::HasExactOrdinaryPresentedFeedbackInboxForTesting(system, 89, surface));
  EXPECT_FALSE(Access::HasExactOrdinaryPresentedFeedbackInboxForTesting(system, 90, {18}));
  Access::SetFeedbackContinuationInboxForTesting(system, {receipt, receipt});
  EXPECT_FALSE(qualifies());
  receipt.result = Feedback::Result::DISCARDED;
  Access::SetFeedbackContinuationInboxForTesting(system, {receipt});
  EXPECT_FALSE(qualifies());
  receipt.result = Feedback::Result::PRESENTED;
  receipt.authorityIdentity = 42;
  Access::SetFeedbackContinuationInboxForTesting(system, {receipt});
  EXPECT_FALSE(qualifies());
  receipt.authorityIdentity = 0;
  Access::SetFeedbackContinuationInboxForTesting(system, {receipt});
  Access::SeedOwnerFeedbackForTesting(system, 91, surface);
  EXPECT_FALSE(qualifies());
}

TEST(TestWaylandFrameCallback, CallbackDeferralRetainsActualPacingEventAndFeedbackInbox)
{
  using Access = TEST::WaylandVulkanOutputRealizationTestAccess;
  using Reason = ApplicationWakeReason;
  struct AppPortScope
  {
    std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
    std::shared_ptr<CAppInboundProtocol> port{
        std::make_shared<CAppInboundProtocol>(g_application)};
    AppPortScope() { CServiceBroker::RegisterAppPort(port); }
    ~AppPortScope()
    {
      CServiceBroker::RegisterAppPort(previous);
      port->Close();
    }
  } app;
  for (const auto outcome : {CWinSystemWayland::NativePresentationFeedback::Result::PRESENTED,
                             CWinSystemWayland::NativePresentationFeedback::Result::DISCARDED})
  {
    int sockets[2]{};
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
    wayland::display_t display{sockets[0]};
    CWinSystemWaylandVulkan system;
    auto& work = app.port->WorkAvailable();
    const auto pass = work.Snapshot();
    Access::SeedOwnerFrameCallbackForTesting(system, display.sync());
    Access::PublishOwnerFrameCallbackCompletionForTesting(system, true);
    work.Notify(Reason::FRAME_CALLBACK, 47);
    EXPECT_FALSE(work.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                              true, {}, 47).notified);
    EXPECT_EQ(system.PendingFrameCallbackDiagnosticIdentity(), 47U);
    CWinSystemWayland::NativePresentationFeedback feedback{};
    feedback.feedbackId = 90;
    feedback.result = outcome;
    Access::DeliverNativePresentationFeedback(system, feedback);
    EXPECT_TRUE(work.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                             true, {}, 47).notified);
    EXPECT_EQ(Access::PendingNativePresentationFeedbackCount(system), 1U);
    EXPECT_TRUE(Access::ReconcileCompletedOwnerFrameCallbackForTesting(system));
    EXPECT_EQ(system.PendingFrameCallbackDiagnosticIdentity(), 0U);
    EXPECT_EQ(Access::PendingNativePresentationFeedbackCount(system), 1U);
    bool ready{};
    uint64_t generation{};
    EXPECT_FALSE(Access::ConsumeFrameCallbackRenderPermission(system, ready, generation));
    close(sockets[1]);
  }
}

TEST(TestWaylandFrameCallback, CompletedOwnerPacingHintDoesNotGrantRenderPermission)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  int sockets[2]{};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  wayland::display_t display{sockets[0]};
  CCompletingWaylandWindowSystem system;
  WaylandVulkanOutputRealizationTestAccess::SeedOwnerFrameCallbackForTesting(system,
                                                                            display.sync());
  const auto reconcile = [&] {
    return WaylandVulkanOutputRealizationTestAccess::ReconcileCompletedOwnerFrameCallbackForTesting(
        system);
  };
  EXPECT_FALSE(reconcile());
  EXPECT_EQ(system.PendingFrameCallbackDiagnosticIdentity(), 47U);
  // The timestamp can become zero before the exact completion event is published.
  WaylandVulkanOutputRealizationTestAccess::PublishOwnerFrameCallbackCompletionForTesting(system,
                                                                                         false);
  EXPECT_FALSE(reconcile());
  EXPECT_EQ(system.PendingFrameCallbackDiagnosticIdentity(), 47U);
  WaylandVulkanOutputRealizationTestAccess::PublishOwnerFrameCallbackCompletionForTesting(system,
                                                                                         true);
  EXPECT_TRUE(reconcile());
  EXPECT_EQ(system.PendingFrameCallbackDiagnosticIdentity(), 0U);
  EXPECT_FALSE(reconcile());
  bool ready{};
  uint64_t generation{};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
      system, ready, generation));
  close(sockets[1]);
}

TEST(TestWaylandFrameCallback, IndependentLifecycleWithoutRuntimePreservesPendingPublication)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  using KODI::WINDOWING::RuntimeContentRequirement;
  using KODI::WINDOWING::RuntimeContentRequirementPublication;
  CWinSystemWaylandVulkan system;
  const RuntimeContentRequirementPublication publication{
      RuntimeContentRequirement::SDR, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  ASSERT_TRUE(publication.IsValid());
  system.OnRuntimeContentRequirementChanged(publication);
  EXPECT_FALSE(system.DispatchOwnerRuntimeLifecycle().has_value());
  EXPECT_EQ(WaylandVulkanOutputRealizationTestAccess::PendingRuntimeContentRequirement(system),
            std::optional{publication});
  bool ready{};
  uint64_t generation{};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
      system, ready, generation));
}

TEST(TestWaylandFrameCallback, UnqualifiedSelectionRetryPreservesPreparationAndContentMailboxes)
{
  using Access = TEST::WaylandVulkanOutputRealizationTestAccess;
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::RuntimeContentRequirement;
  using KODI::WINDOWING::RuntimeContentRequirementPublication;
  CWinSystemWaylandVulkan system;
  bool videoPreparationFirst = true;
  EXPECT_FALSE(Access::ObservePendingRuntimeRequest(system, videoPreparationFirst));
  EXPECT_FALSE(videoPreparationFirst);

  VideoOutputPreparationRequest request;
  request.sourceIdentity = {3, 10, 7};
  request.intentGeneration = 4;
  request.rendererLifecycleGeneration = 5;
  request.rendererExecutionGeneration = 6;
  request.rendererPolicyGeneration = 7;
  request.displayPolicyGeneration = 8;
  request.settingsPolicyGeneration = 9;
  request.desiredOutputState.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutputState.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutputState.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutputState.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  request.desiredEncoding = OutputEncoding::PQ_BT2020;
  request.desiredMode = VideoOutputMode::HDR_PQ;
  request.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, {}};
  ASSERT_TRUE(request.IsValid());
  ASSERT_TRUE(system.OnVideoOutputPreparationRequested(request));
  EXPECT_TRUE(Access::ObservePendingRuntimeRequest(system, videoPreparationFirst));
  EXPECT_TRUE(videoPreparationFirst);
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(std::nullopt));
  // A supplied absolute deadline is not authority. An absent or expired
  // committed selection must not consume preparation or content requests.
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(
      std::chrono::steady_clock::now() + std::chrono::seconds(1)));
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(
      std::chrono::steady_clock::now() - std::chrono::seconds(1)));
  EXPECT_EQ(Access::PendingVideoOutputPreparation(system), std::optional{request});

  const RuntimeContentRequirementPublication publication{
      RuntimeContentRequirement::SDR, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  ASSERT_TRUE(publication.IsValid());
  system.OnRuntimeContentRequirementChanged(publication);
  EXPECT_TRUE(Access::ObservePendingRuntimeRequest(system, videoPreparationFirst));
  EXPECT_FALSE(videoPreparationFirst);
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(std::nullopt));
  // A supplied absolute deadline is not authority. An absent or expired
  // committed selection must not consume preparation or content requests.
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(
      std::chrono::steady_clock::now() + std::chrono::seconds(1)));
  EXPECT_FALSE(system.CanDeferVideoQueueReplenishmentForSelection(
      std::chrono::steady_clock::now() - std::chrono::seconds(1)));
  EXPECT_EQ(Access::PendingVideoOutputPreparation(system), std::optional{request});
  EXPECT_EQ(Access::PendingRuntimeContentRequirement(system), std::optional{publication});
}

TEST(TestWaylandFrameCallback, IndependentPreparationCannotGrantCallbackPermission)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  CWinSystemWaylandVulkan system;
  WaylandVulkanOutputRealizationTestAccess::SetFrameCallbackGateForTesting(
      system, [](uint64_t& generation) {
        generation = 0;
        return false;
      });
  ASSERT_FALSE(system.PrepareRenderFrame());
  EXPECT_FALSE(system.ProgressOwnerVideoPreparation()); // no runtime or manager
  bool ready = true;
  uint64_t generation = 1;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
      system, ready, generation));
  EXPECT_FALSE(ready);
  EXPECT_EQ(generation, 0U);
}

TEST(TestWaylandFrameCallback, IndependentSelectedPublicationPreservesCallbackPermission)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  CWinSystemWaylandVulkan system;
  for (const bool expected : {false, true})
  {
    WaylandVulkanOutputRealizationTestAccess::SetFrameCallbackGateForTesting(
        system, [expected](uint64_t& generation) {
          generation = expected ? 41 : 0;
          return expected;
        });
    ASSERT_EQ(system.PrepareRenderFrame(), expected);
    EXPECT_FALSE(system.ProgressOwnerSelectedVideoPublication()); // no committed runtime/manager
    bool ready = !expected;
    uint64_t generation = 999;
    ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
        system, ready, generation));
    EXPECT_EQ(ready, expected);
    EXPECT_EQ(generation, expected ? 41U : 0U);
  }
}

TEST(TestWaylandFrameCallback, IndependentPresentationReleasePreservesCallbackWithoutRuntime)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  CWinSystemWaylandVulkan system;
  unsigned int gateCalls = 0;
  for (const bool expected : {false, true})
  {
    WaylandVulkanOutputRealizationTestAccess::SetFrameCallbackGateForTesting(
        system, [expected, &gateCalls](uint64_t& generation) {
          ++gateCalls;
          generation = expected ? 43 : 0;
          return expected;
        });
    ASSERT_EQ(system.PrepareRenderFrame(), expected);
    const auto before = gateCalls;
    bool submittedStepAdvanced = true;
    EXPECT_FALSE(system.ProgressOwnerPresentationRelease(&submittedStepAdvanced));
    EXPECT_FALSE(submittedStepAdvanced);
    submittedStepAdvanced = true;
    EXPECT_FALSE(system.ProgressOwnerAcceptedVideoAcquire(&submittedStepAdvanced));
    EXPECT_FALSE(submittedStepAdvanced);
    EXPECT_FALSE(system.ProgressOwnerPresentationRelease());
    EXPECT_EQ(system.ObserveOwnerVideoCallbackWait(), 0U);
    EXPECT_EQ(gateCalls, before);
    bool ready = !expected;
    uint64_t generation = 999;
    ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
        system, ready, generation));
    EXPECT_EQ(ready, expected);
    EXPECT_EQ(generation, expected ? 43U : 0U);
  }
}

TEST(TestWaylandFrameCallback, SharedEglRenderGateDefersAndConsumesOneExactReadyPermit)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  CVetoableWaylandEGLWindowSystem system;
  bool ready{};
  uint64_t generation{};

  for (unsigned int i = 0; i < 4; ++i)
  {
    EXPECT_FALSE(system.PrepareRenderFrame());
    ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::
                    ConsumeFrameCallbackRenderPermission(system, ready, generation));
    EXPECT_FALSE(ready);
    EXPECT_EQ(generation, 0U);
  }

  system.SetFrameCallbackReady(true);
  EXPECT_TRUE(system.PrepareRenderFrame());
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::
                  ConsumeFrameCallbackRenderPermission(system, ready, generation));
  EXPECT_TRUE(ready);
  EXPECT_EQ(generation, 41U);
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::
                   ConsumeFrameCallbackRenderPermission(system, ready, generation));
}

TEST(TestWaylandFrameCallback, ShutdownInvalidationRevokesUnconsumedRenderPermission)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  CVetoableWaylandEGLWindowSystem system;
  system.SetFrameCallbackReady(true);

  ASSERT_TRUE(system.PrepareRenderFrame());
  WaylandVulkanOutputRealizationTestAccess::InvalidateFrameCallback(system);

  bool ready{};
  uint64_t generation{};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::
                   ConsumeFrameCallbackRenderPermission(system, ready, generation));
  EXPECT_FALSE(ready);
  EXPECT_EQ(generation, 0U);
}

TEST(TestWaylandFrameCallback, InvalidationWakesApplicationOwnerWithoutGrantingPermission)
{
  using TEST::WaylandVulkanOutputRealizationTestAccess;
  const auto previousPort = CServiceBroker::GetAppPort();
  auto appPort = std::make_shared<CAppInboundProtocol>(g_application);
  CServiceBroker::RegisterAppPort(appPort);

  CCompletingWaylandWindowSystem system;
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::RecordFrameCallbackRenderPermission(
      system, true, 42));
  const auto observed = appPort->WorkAvailable().Snapshot();
  WaylandVulkanOutputRealizationTestAccess::InvalidateFrameCallback(system);

  EXPECT_TRUE(appPort->WorkAvailable().WaitForChangeFor(
      observed, std::chrono::milliseconds::zero()));
  bool ready{};
  uint64_t generation{};
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::ConsumeFrameCallbackRenderPermission(
      system, ready, generation));

  CServiceBroker::RegisterAppPort(previousPort);
  appPort->Close();
}

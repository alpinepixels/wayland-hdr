/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "threads/Event.h"
#include "windowing/wayland/WinEventsWayland.h"
#include "windowing/wayland/WinSystemWayland.h"
#include "windowing/wayland/WinSystemWaylandEGLContext.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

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
};
} // namespace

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

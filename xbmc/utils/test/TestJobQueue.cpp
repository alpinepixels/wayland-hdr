/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/PlaybackStatePersistence.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "jobs/JobQueue.h"
#include "test/MtTestUtils.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace ConditionPoll;
using namespace std::chrono_literals;

namespace
{
//! \brief Holds until released, so that a test can decide when the queue drains
class BlockingJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
    std::atomic<bool> release{false};
  };

  explicit BlockingJob(Shared& shared) : m_shared(shared) {}

  const char* GetType() const override { return "BlockingJob"; }

  bool DoWork() override
  {
    ++m_shared.started;
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    ++m_shared.finished;
    return true;
  }

private:
  Shared& m_shared;
};

/*! \brief Lets the jobs holding this finish, and waits until they have

 A failed assertion returns from the test at once, so without this the jobs would be left waiting
 to be released - which the queue's destructor then waits on forever - and what they are waiting
 on would go out of scope underneath them.
 */
class Releaser
{
public:
  explicit Releaser(BlockingJob::Shared& shared) : m_shared(shared) {}

  ~Releaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.finished == m_shared.started; });
  }

  Releaser(const Releaser&) = delete;
  Releaser& operator=(const Releaser&) = delete;

private:
  BlockingJob::Shared& m_shared;
};

//! \brief How long a drained queue should take to report itself idle
constexpr auto SETTLE{2000ms};

//! \brief Long enough to show a queue is not reporting itself idle, short enough not to drag
constexpr auto NOT_IDLE{300ms};
} // namespace

class TestJobQueue : public testing::Test
{
protected:
  TestJobQueue() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestJobQueue() override
  {
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestJobQueue, WaitForCompletionReturnsWhenNothingWasEverQueued)
{
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};

  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceJobsFinish)
{
  CJobQueue queue{false, 2, CJob::PRIORITY_LOW};

  BlockingJob::Shared shared;
  const Releaser releaser{shared};
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 2; }));

  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  shared.release = true;
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  EXPECT_EQ(2, shared.finished);
}

TEST_F(TestJobQueue, BlockedPlaybackPersistenceDoesNotBlockInteractiveContinuation)
{
  CPlaybackStatePersistence persistence;
  std::promise<void> persistenceStarted;
  std::promise<void> releasePersistence;
  auto release{releasePersistence.get_future().share()};
  std::atomic<bool> terminalContinuation{false};

  persistence.Submit("video://same-item", [&] {
    persistenceStarted.set_value();
    release.wait();
    return true;
  });

  persistenceStarted.get_future().wait();
  // The actual production submission mechanism has returned while durable work is deliberately
  // blocked, allowing the next callback on the player queue to restore interactive state.
  terminalContinuation.store(true, std::memory_order_release);
  EXPECT_TRUE(terminalContinuation.load(std::memory_order_acquire));

  releasePersistence.set_value();
  persistence.Drain();
}

TEST_F(TestJobQueue, PlaybackPersistencePreservesSamePathOrder)
{
  CPlaybackStatePersistence persistence;
  std::mutex mutex;
  std::vector<int> completed;

  persistence.Submit("video://ordered-item", [&] {
    std::unique_lock lock(mutex);
    completed.emplace_back(1);
    return true;
  });
  persistence.Submit("video://ordered-item", [&] {
    std::unique_lock lock(mutex);
    completed.emplace_back(2);
    return true;
  });
  persistence.Drain();

  ASSERT_EQ(2u, completed.size());
  EXPECT_EQ(1, completed[0]);
  EXPECT_EQ(2, completed[1]);
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceCancellingLeavesNothingQueued)
{
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};

  BlockingJob::Shared shared;
  const Releaser releaser{shared};
  auto* running = new BlockingJob(shared);
  auto* waiting = new BlockingJob(shared);

  ASSERT_TRUE(queue.AddJob(running));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  // One at a time, so this one is still held by the queue rather than handed to the manager
  ASSERT_TRUE(queue.AddJob(waiting));

  queue.CancelJob(waiting);
  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  // Nothing is left for the queue to report on, even though what it handed over is still going
  queue.CancelJob(running);
  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

TEST_F(TestJobQueue, PersistenceAdmissionReportsImmediateManagerRejection)
{
  auto manager{CServiceBroker::GetJobManager()};
  manager->CancelJobs();
  CJobQueue queue{false, 1, CJob::PRIORITY_NORMAL};
  std::atomic<int> executed{0};
  auto token{std::make_shared<int>(0)};
  const auto weak{std::weak_ptr<int>(token)};
  EXPECT_FALSE(queue.AddJob(new CLambdaJob([held = std::move(token), &executed] {
    ++executed;
  })));
  EXPECT_TRUE(weak.expired());
  EXPECT_EQ(0, executed);
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  manager->Restart();
  ASSERT_TRUE(queue.AddJob(new CLambdaJob([&executed] { ++executed; })));
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  EXPECT_EQ(1, executed);
}

TEST_F(TestJobQueue, PersistenceAdmissionStoppedManagerExecutesExactlyOnce)
{
  auto manager{CServiceBroker::GetJobManager()};
  manager->CancelJobs();
  std::vector<int> completed;
  CPlaybackStatePersistence persistence;
  // More than the per-lane capacity: rejected workers must not leave phantom outstanding work.
  for (int i = 0; i < 12; ++i)
    persistence.Submit("video://rejected", [&, i] {
      completed.push_back(i);
      return true;
    });
  persistence.Drain();
  ASSERT_EQ(12u, completed.size());
  for (int i = 0; i < 12; ++i)
    EXPECT_EQ(i, completed[i]);
}

namespace
{
bool OccupyNormalWorkerBudget(const std::shared_ptr<CJobManager>& manager,
                              BlockingJob::Shared& shared)
{
  // Five HIGH workers exhaust the shared non-pausable worker budget. Wait for each one to
  // start before admitting the next; a NORMAL persistence worker must remain queued.
  for (int i = 1; i <= 5; ++i)
  {
    if (!manager->AddJob(new BlockingJob(shared), nullptr, CJob::PRIORITY_HIGH) ||
        !poll([&shared, i] { return shared.started == i; }))
      return false;
  }
  return true;
}

bool StopWithBlockedWorkers(const std::shared_ptr<CJobManager>& manager,
                            BlockingJob::Shared& shared)
{
  auto stop{std::async(std::launch::async, [manager] { manager->CancelJobs(); })};
  const bool stopped{poll([&manager] { return !manager->IsRunning(); })};
  shared.release = true;
  stop.get();
  return stopped;
}
} // namespace

TEST_F(TestJobQueue, PersistenceAdmissionQueuedCancellationRetainsWritesForDrain)
{
  auto manager{CServiceBroker::GetJobManager()};
  BlockingJob::Shared shared;
  std::vector<int> completed;
  std::atomic<int> executed{0};
  CPlaybackStatePersistence persistence;
  const Releaser releaser{shared};
  ASSERT_TRUE(OccupyNormalWorkerBudget(manager, shared));
  for (int i = 0; i < 3; ++i)
    persistence.Submit("video://queued", [&, i] {
      completed.push_back(i);
      ++executed;
      return true;
    });
  EXPECT_EQ(0, executed);
  EXPECT_TRUE(StopWithBlockedWorkers(manager, shared));
  EXPECT_EQ(0, executed); // Cancellation must not perform SQL under the manager lock.
  persistence.Drain();
  EXPECT_EQ((std::vector<int>{0, 1, 2}), completed);
  persistence.Drain();
  EXPECT_EQ(3, executed);
}

TEST_F(TestJobQueue, PersistenceAdmissionRetainedWritesPrecedeNewWorkAfterRestart)
{
  auto manager{CServiceBroker::GetJobManager()};
  BlockingJob::Shared shared;
  std::vector<int> completed;
  CPlaybackStatePersistence persistence;
  const Releaser releaser{shared};
  ASSERT_TRUE(OccupyNormalWorkerBudget(manager, shared));
  persistence.Submit("video://restart", [&] {
    completed.push_back(1);
    return true;
  });
  EXPECT_TRUE(StopWithBlockedWorkers(manager, shared));
  EXPECT_TRUE(completed.empty());
  manager->Restart();
  persistence.Submit("video://restart", [&] {
    completed.push_back(2);
    return true;
  });
  persistence.Drain();
  EXPECT_EQ((std::vector<int>{1, 2}), completed);
}

TEST_F(TestJobQueue, PersistenceAdmissionRunningWorkerRetiresWithoutDuplicateExecution)
{
  auto manager{CServiceBroker::GetJobManager()};
  BlockingJob::Shared shared;
  std::vector<int> completed;
  CPlaybackStatePersistence persistence;
  const Releaser releaser{shared};
  persistence.Submit("video://running", [&] {
    ++shared.started;
    while (!shared.release)
      std::this_thread::sleep_for(1ms);
    completed.push_back(1);
    ++shared.finished;
    return true;
  });
  ASSERT_TRUE(poll([&shared] { return shared.started == 1; }));
  persistence.Submit("video://running", [&] {
    completed.push_back(2);
    return true;
  });
  EXPECT_TRUE(StopWithBlockedWorkers(manager, shared));
  persistence.Drain();
  EXPECT_EQ((std::vector<int>{1, 2}), completed);
}

TEST_F(TestJobQueue, PersistenceAdmissionFailedWorkDoesNotStrandLane)
{
  std::vector<int> completed;
  CPlaybackStatePersistence persistence;
  persistence.Submit("video://failure", [&] {
    completed.push_back(1);
    return false;
  });
  persistence.Submit("video://failure", [&]() -> bool {
    completed.push_back(2);
    throw std::runtime_error("test persistence failure");
  });
  persistence.Submit("video://failure", [&] {
    completed.push_back(3);
    return true;
  });
  persistence.Drain();
  EXPECT_EQ((std::vector<int>{1, 2, 3}), completed);
}


TEST_F(TestJobQueue, StackPersistenceAliasesShareLane)
{
  const auto first = CPlaybackStatePersistence::LaneKey("stack://first", true);
  const auto second = CPlaybackStatePersistence::LaneKey("stack://resolved", true);
  EXPECT_EQ(first, second);
  EXPECT_NE(first, CPlaybackStatePersistence::LaneKey("video://ordinary", false));
  EXPECT_EQ("video://ordinary", CPlaybackStatePersistence::LaneKey("video://ordinary", false));

  CPlaybackStatePersistence persistence;
  std::vector<int> completed;
  persistence.Submit(first, [&] { completed.push_back(1); return true; });
  persistence.Submit(second, [&] { completed.push_back(2); return true; }, true);
  EXPECT_EQ((std::vector<int>{1, 2}), completed);
}

TEST_F(TestJobQueue, SynchronousPersistenceFallbackWaitsForPriorAcceptedWork)
{
  CPlaybackStatePersistence persistence;
  BlockingJob::Shared shared;
  std::vector<int> completed;
  persistence.Submit("video://fallback", [&] {
    ++shared.started;
    while (!shared.release)
      std::this_thread::sleep_for(1ms);
    completed.push_back(1);
    return false;
  });
  const bool started = poll([&shared] { return shared.started == 1; });
  auto fallback = std::async(std::launch::async, [&] {
    persistence.Submit("video://fallback", [&] { completed.push_back(2); return true; }, true);
  });
  EXPECT_TRUE(started);
  EXPECT_EQ(std::future_status::timeout, fallback.wait_for(20ms));
  shared.release = true;
  fallback.get();
  EXPECT_EQ((std::vector<int>{1, 2}), completed);
}

TEST_F(TestJobQueue, SynchronousPersistenceFallbackDrainsCancelledWorker)
{
  auto manager{CServiceBroker::GetJobManager()};
  BlockingJob::Shared shared;
  std::vector<int> completed;
  CPlaybackStatePersistence persistence;
  const Releaser releaser{shared};
  ASSERT_TRUE(OccupyNormalWorkerBudget(manager, shared));
  persistence.Submit("video://sync-cancel", [&] { completed.push_back(1); return true; });
  EXPECT_TRUE(StopWithBlockedWorkers(manager, shared));
  EXPECT_TRUE(completed.empty());
  persistence.Submit("video://sync-cancel", [&] { completed.push_back(2); return true; }, true);
  EXPECT_EQ((std::vector<int>{1, 2}), completed);
}

TEST_F(TestJobQueue, ProfileTransitionDrainsAdmittedProducerAndRejectsLateAdmission)
{
  CPlaybackStatePersistence persistence;
  auto admission{persistence.TryAdmit()};
  ASSERT_TRUE(admission);
  std::atomic<bool> persisted{false};
  auto transitionFuture = std::async(std::launch::async, [&] {
    return persistence.CloseAdmissionAndDrain();
  });
  const bool closed{poll([&] { return !persistence.TryAdmit(); })};
  persistence.Submit("profile://old", [&] { persisted = true; return true; });
  admission.reset();
  auto transition{transitionFuture.get()};
  ASSERT_TRUE(transition);
  EXPECT_TRUE(closed);
  EXPECT_TRUE(persisted.load());
  EXPECT_FALSE(persistence.TryAdmit());
  EXPECT_FALSE(persistence.CloseAdmissionAndDrain());
  transition.reset();
  EXPECT_TRUE(persistence.TryAdmit());
}

TEST_F(TestJobQueue, FailedProfileInitializationKeepsAdmissionClosedUntilRecovery)
{
  CPlaybackStatePersistence persistence;
  auto transition{persistence.CloseAdmissionAndDrain()};
  ASSERT_TRUE(transition);
  transition.get_deleter().reopen = false;
  transition.reset();
  EXPECT_FALSE(persistence.TryAdmit());
  auto recovery{persistence.CloseAdmissionAndDrain()};
  ASSERT_TRUE(recovery);
  EXPECT_FALSE(persistence.TryAdmit());
  recovery.reset();
  EXPECT_TRUE(persistence.TryAdmit());
}

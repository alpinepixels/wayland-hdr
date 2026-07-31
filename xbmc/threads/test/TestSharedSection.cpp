/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/Event.h"
#include "threads/IRunnable.h"
#include "threads/SharedSection.h"
#include "threads/test/TestHelpers.h"

#include <mutex>
#include <shared_mutex>
#include <stdio.h>

using namespace std::chrono_literals;

//=============================================================================
// Helper classes
//=============================================================================

template<class L>
class locker : public IRunnable
{
  CSharedSection& sec;
  CEvent* mayRelease;

public:
  std::atomic_bool haslock{false};
  std::atomic_bool obtainedlock{false};
  CEvent workerStarted;
  CEvent lockAttemptStarted;
  CEvent lockAcquired;
  CEvent workerFinished;

  inline locker(CSharedSection& o, CEvent* mayRelease_ = nullptr)
    : sec(o), mayRelease(mayRelease_)
  {
  }

  void Run() override
  {
    workerStarted.Set();
    lockAttemptStarted.Set();
    {
      L lock(sec);
      haslock.store(true);
      obtainedlock.store(true);
      lockAcquired.Set();
      if (mayRelease)
        mayRelease->Wait();
    }
    haslock.store(false);
    workerFinished.Set();
  }
};

TEST(TestCritSection, General)
{
  CCriticalSection sec;

  std::unique_lock l1(sec);
  std::unique_lock l2(sec);
}

TEST(TestSharedSection, General)
{
  CSharedSection sec;

  std::shared_lock<CSharedSection> l1(sec);
  std::shared_lock<CSharedSection> l2(sec);
}

TEST(TestSharedSection, GetSharedLockWhileTryingExclusiveLock)
{
  CEvent event;

  CSharedSection sec;

  std::shared_lock<CSharedSection> l1(sec); // get a shared lock

  locker<std::unique_lock<CSharedSection>> l2(sec);
  thread waitThread1(l2); // try to get an exclusive lock

  ASSERT_TRUE(l2.workerStarted.Wait(10000ms));
  ASSERT_TRUE(l2.lockAttemptStarted.Wait(10000ms));
  EXPECT_FALSE(l2.lockAcquired.Wait(20ms));

  EXPECT_FALSE(l2.haslock.load());  // this thread is waiting ...
  EXPECT_FALSE(l2.obtainedlock.load());  // this thread is waiting ...

  // now try and get a SharedLock
  locker<std::shared_lock<CSharedSection>> l3(sec, &event);
  thread waitThread3(l3); // try to get a shared lock
  ASSERT_TRUE(l3.workerStarted.Wait(10000ms));
  ASSERT_TRUE(l3.lockAttemptStarted.Wait(10000ms));
  ASSERT_TRUE(l3.lockAcquired.Wait(10000ms));
  EXPECT_TRUE(l3.haslock.load());

  event.Set();
  ASSERT_TRUE(l3.workerFinished.Wait(10000ms));
  EXPECT_TRUE(waitThread3.timed_join(10000ms));

  // l3 should have released.
  EXPECT_FALSE(l3.haslock.load());

  // but the exclusive lock should still not have happened
  EXPECT_FALSE(l2.lockAcquired.Wait(20ms));
  EXPECT_FALSE(l2.haslock.load());  // this thread is waiting ...
  EXPECT_FALSE(l2.obtainedlock.load());  // this thread is waiting ...

  // let it go
  l1.unlock(); // the last shared lock leaves.

  ASSERT_TRUE(l2.lockAcquired.Wait(10000ms));
  ASSERT_TRUE(l2.workerFinished.Wait(10000ms));
  EXPECT_TRUE(waitThread1.timed_join(10000ms));

  EXPECT_TRUE(l2.obtainedlock.load());  // the exclusive lock was captured
  EXPECT_FALSE(l2.haslock.load());  // ... but it doesn't have it anymore
}

TEST(TestSharedSection, TwoCase)
{
  CSharedSection sec;

  CEvent firstWorkerMayRelease;
  CEvent secondWorkerMayRelease;

  locker<std::shared_lock<CSharedSection>> l1(sec, &firstWorkerMayRelease);

  {
    std::shared_lock<CSharedSection> lock(sec);
    thread waitThread1(l1);

    ASSERT_TRUE(l1.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l1.lockAttemptStarted.Wait(10000ms));
    ASSERT_TRUE(l1.lockAcquired.Wait(10000ms));
    EXPECT_TRUE(l1.haslock.load());

    firstWorkerMayRelease.Set();

    ASSERT_TRUE(l1.workerFinished.Wait(10000ms));
    EXPECT_TRUE(waitThread1.timed_join(10000ms));
  }

  locker<std::shared_lock<CSharedSection>> l2(sec, &secondWorkerMayRelease);
  {
    std::unique_lock<CSharedSection> lock(sec); // get exclusive lock
    thread waitThread2(l2); // thread should block

    ASSERT_TRUE(l2.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l2.lockAttemptStarted.Wait(10000ms));
    EXPECT_FALSE(l2.lockAcquired.Wait(20ms));

    EXPECT_FALSE(l2.haslock.load());

    lock.unlock();

    ASSERT_TRUE(l2.lockAcquired.Wait(10000ms));
    EXPECT_TRUE(l2.haslock.load());

    secondWorkerMayRelease.Set();

    ASSERT_TRUE(l2.workerFinished.Wait(10000ms));
    EXPECT_TRUE(waitThread2.timed_join(10000ms));
  }
}

TEST(TestMultipleSharedSection, General)
{
  CSharedSection sec;

  CEvent firstWorkerMayRelease;

  locker<std::shared_lock<CSharedSection>> l1(sec, &firstWorkerMayRelease);

  {
    std::shared_lock<CSharedSection> lock(sec);
    thread waitThread1(l1);

    ASSERT_TRUE(l1.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l1.lockAttemptStarted.Wait(10000ms));
    ASSERT_TRUE(l1.lockAcquired.Wait(10000ms));

    EXPECT_TRUE(l1.haslock.load());

    firstWorkerMayRelease.Set();

    ASSERT_TRUE(l1.workerFinished.Wait(10000ms));
    EXPECT_TRUE(waitThread1.timed_join(10000ms));
  }

  CEvent secondWorkerMayRelease;
  CEvent thirdWorkerMayRelease;
  CEvent fourthWorkerMayRelease;
  CEvent fifthWorkerMayRelease;
  locker<std::shared_lock<CSharedSection>> l2(sec, &secondWorkerMayRelease);
  locker<std::shared_lock<CSharedSection>> l3(sec, &thirdWorkerMayRelease);
  locker<std::shared_lock<CSharedSection>> l4(sec, &fourthWorkerMayRelease);
  locker<std::shared_lock<CSharedSection>> l5(sec, &fifthWorkerMayRelease);
  {
    std::unique_lock<CSharedSection> lock(sec);
    thread waitThread1(l2);
    thread waitThread2(l3);
    thread waitThread3(l4);
    thread waitThread4(l5);

    ASSERT_TRUE(l2.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l3.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l4.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l5.workerStarted.Wait(10000ms));
    ASSERT_TRUE(l2.lockAttemptStarted.Wait(10000ms));
    ASSERT_TRUE(l3.lockAttemptStarted.Wait(10000ms));
    ASSERT_TRUE(l4.lockAttemptStarted.Wait(10000ms));
    ASSERT_TRUE(l5.lockAttemptStarted.Wait(10000ms));
    EXPECT_FALSE(l2.lockAcquired.Wait(20ms));
    EXPECT_FALSE(l3.lockAcquired.Wait(20ms));
    EXPECT_FALSE(l4.lockAcquired.Wait(20ms));
    EXPECT_FALSE(l5.lockAcquired.Wait(20ms));

    EXPECT_FALSE(l2.haslock.load());
    EXPECT_FALSE(l3.haslock.load());
    EXPECT_FALSE(l4.haslock.load());
    EXPECT_FALSE(l5.haslock.load());

    lock.unlock();

    ASSERT_TRUE(l2.lockAcquired.Wait(10000ms));
    ASSERT_TRUE(l3.lockAcquired.Wait(10000ms));
    ASSERT_TRUE(l4.lockAcquired.Wait(10000ms));
    ASSERT_TRUE(l5.lockAcquired.Wait(10000ms));

    EXPECT_TRUE(l2.haslock.load());
    EXPECT_TRUE(l3.haslock.load());
    EXPECT_TRUE(l4.haslock.load());
    EXPECT_TRUE(l5.haslock.load());

    secondWorkerMayRelease.Set();
    thirdWorkerMayRelease.Set();
    fourthWorkerMayRelease.Set();
    fifthWorkerMayRelease.Set();

    ASSERT_TRUE(l2.workerFinished.Wait(10000ms));
    ASSERT_TRUE(l3.workerFinished.Wait(10000ms));
    ASSERT_TRUE(l4.workerFinished.Wait(10000ms));
    ASSERT_TRUE(l5.workerFinished.Wait(10000ms));
    EXPECT_TRUE(waitThread1.timed_join(10000ms));
    EXPECT_TRUE(waitThread2.timed_join(10000ms));
    EXPECT_TRUE(waitThread3.timed_join(10000ms));
    EXPECT_TRUE(waitThread4.timed_join(10000ms));
  }
}

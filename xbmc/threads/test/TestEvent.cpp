/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "application/ApplicationWakeSignal.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/cec/ICecInputProvider.h"
#include "input/keyboard/Key.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "messaging/ApplicationMessenger.h"
#include "threads/Event.h"
#include "threads/IRunnable.h"
#include "threads/test/TestHelpers.h"

#include <atomic>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <stdio.h>
#include <thread>
#include <vector>

using namespace XbmcThreads;
using namespace std::chrono_literals;

//=============================================================================
// Helper classes
//=============================================================================

class waiter : public IRunnable
{
  CEvent& event;
public:
  bool& result;

  volatile bool waiting = false;

  waiter(CEvent& o, bool& flag) : event(o), result(flag) {}

  void Run() override
  {
    waiting = true;
    result = event.Wait();
    waiting = false;
  }
};

class timed_waiter : public IRunnable
{
  CEvent& event;
  std::chrono::milliseconds waitTime;

public:
  std::atomic_int& result;

  std::atomic_bool waiting{false};
  CEvent workerStarted;
  CEvent waitStarted;
  CEvent completed;

  timed_waiter(CEvent& o, std::atomic_int& flag, std::chrono::milliseconds waitTimeMillis)
    : event(o), waitTime(waitTimeMillis), result(flag)
  {
  }

  void Run() override
  {
    workerStarted.Set();
    waiting.store(true);
    result.store(0);
    waitStarted.Set();
    result.store(event.Wait(waitTime) ? 1 : -1);
    waiting.store(false);
    completed.Set();
  }
};

class group_wait : public IRunnable
{
  CEventGroup& event;
  std::chrono::milliseconds timeout;

public:
  std::atomic<CEvent*> result{nullptr};
  std::atomic_bool waiting{false};
  CEvent workerStarted;
  CEvent waitStarted;
  CEvent completed;

  group_wait(CEventGroup& o) : event(o), timeout(-1ms) {}

  group_wait(CEventGroup& o, std::chrono::milliseconds timeout_)
    : event(o), timeout(timeout_)
  {
  }

  void Run() override
  {
    workerStarted.Set();
    waiting.store(true);
    waitStarted.Set();
    CEvent* waitResult;
    if (timeout == -1ms)
      waitResult = event.wait();
    else
      waitResult = event.wait(timeout);
    result.store(waitResult);
    waiting.store(false);
    completed.Set();
  }
};

class EventSetOnExit
{
public:
  EventSetOnExit(std::initializer_list<CEvent*> events) : m_events(events) {}

  ~EventSetOnExit()
  {
    for (CEvent* event : m_events)
      event->Set();
  }

private:
  std::vector<CEvent*> m_events;
};

//=============================================================================

TEST(TestEvent, General)
{
  CEvent event;
  bool result = false;
  waiter w1(event,result);
  thread waitThread(w1);

  EXPECT_TRUE(waitForWaiters(event, 1, 10000ms));

  EXPECT_TRUE(!result);

  event.Set();

  EXPECT_TRUE(waitThread.timed_join(10000ms));

  EXPECT_TRUE(result);
}

TEST(TestEvent, TwoWaits)
{
  CEvent event;
  bool result1 = false;
  bool result2 = false;
  waiter w1(event,result1);
  waiter w2(event,result2);
  thread waitThread1(w1);
  thread waitThread2(w2);

  EXPECT_TRUE(waitForWaiters(event, 2, 10000ms));

  EXPECT_TRUE(!result1);
  EXPECT_TRUE(!result2);

  event.Set();

  EXPECT_TRUE(waitThread1.timed_join(10000ms));
  EXPECT_TRUE(waitThread2.timed_join(10000ms));

  EXPECT_TRUE(result1);
  EXPECT_TRUE(result2);

}

TEST(TestEvent, TimedWaits)
{
  CEvent event;
  std::atomic_int result1{10};
  timed_waiter w1(event, result1, 100ms);
  thread waitThread1(w1);

  EXPECT_TRUE(waitForWaiters(event, 1, 10000ms));

  EXPECT_TRUE(result1.load() == 0);

  event.Set();

  EXPECT_TRUE(waitThread1.timed_join(10000ms));

  EXPECT_TRUE(result1.load() == 1);
}

TEST(TestEvent, TimedWaitsTimeout)
{
  CEvent event;
  std::atomic_int result1{10};
  timed_waiter w1(event, result1, 50ms);
  thread waitThread1(w1);

  ASSERT_TRUE(w1.workerStarted.Wait(10000ms));
  ASSERT_TRUE(w1.waitStarted.Wait(10000ms));
  ASSERT_TRUE(waitForWaiters(event, 1, 100ms));
  ASSERT_TRUE(w1.completed.Wait(10000ms));
  ASSERT_TRUE(waitThread1.timed_join(10000ms));

  EXPECT_TRUE(result1.load() == -1);
}

TEST(TestEvent, Group)
{
  CEvent event1;
  CEvent event2;

  CEventGroup group{&event1,&event2};

  bool result1 = false;
  bool result2 = false;

  waiter w1(event1,result1);
  waiter w2(event2,result2);
  group_wait w3(group);

  thread waitThread1(w1);
  thread waitThread2(w2);
  thread waitThread3(w3);

  EXPECT_TRUE(waitForWaiters(event1, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(event2, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(group, 1, 10000ms));

  EXPECT_TRUE(!result1);
  EXPECT_TRUE(!result2);

  EXPECT_TRUE(w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == NULL);

  event1.Set();

  EXPECT_TRUE(waitThread1.timed_join(10000ms));
  EXPECT_TRUE(waitThread3.timed_join(10000ms));
  std::this_thread::sleep_for(10ms);

  EXPECT_TRUE(result1);
  EXPECT_TRUE(!w1.waiting);
  EXPECT_TRUE(!result2);
  EXPECT_TRUE(w2.waiting);
  EXPECT_TRUE(!w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == &event1);

  event2.Set();

  EXPECT_TRUE(waitThread2.timed_join(10000ms));
}

/* Test disabled for now, because it deadlocks
TEST(TestEvent, GroupLimitedGroupScope)
{
  CEvent event1;
  CEvent event2;

  {
    CEventGroup group(&event1,&event2,NULL);

    bool result1 = false;
    bool result2 = false;

    waiter w1(event1,result1);
    waiter w2(event2,result2);
    group_wait w3(group);

    thread waitThread1(w1);
    thread waitThread2(w2);
    thread waitThread3(w3);

    EXPECT_TRUE(waitForWaiters(event1,1,10000ms));
    EXPECT_TRUE(waitForWaiters(event2,1,10000ms));
    EXPECT_TRUE(waitForWaiters(group,1,10000ms));

    EXPECT_TRUE(!result1);
    EXPECT_TRUE(!result2);

    EXPECT_TRUE(w3.waiting.load());
    EXPECT_TRUE(w3.result.load() == NULL);

    event1.Set();

    EXPECT_TRUE(waitThread1.timed_join(10000ms));
    EXPECT_TRUE(waitThread3.timed_join(10000ms));
    std::this_thread::sleep_for(10ms);

    EXPECT_TRUE(result1);
    EXPECT_TRUE(!w1.waiting);
    EXPECT_TRUE(!result2);
    EXPECT_TRUE(w2.waiting);
    EXPECT_TRUE(!w3.waiting.load());
    EXPECT_TRUE(w3.result.load() == &event1);
  }

  event2.Set();

  std::this_thread::sleep_for(50ms); // give thread 2 a chance to exit
}*/

TEST(TestEvent, TwoGroups)
{
  CEvent event1;
  CEvent event2;

  CEventGroup group1{&event1,&event2};
  CEventGroup group2{&event1,&event2};

  bool result1 = false;
  bool result2 = false;

  waiter w1(event1,result1);
  waiter w2(event2,result2);
  group_wait w3(group1);
  group_wait w4(group2);

  thread waitThread1(w1);
  thread waitThread2(w2);
  thread waitThread3(w3);
  thread waitThread4(w4);

  EXPECT_TRUE(waitForWaiters(event1, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(event2, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(group1, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(group2, 1, 10000ms));

  EXPECT_TRUE(!result1);
  EXPECT_TRUE(!result2);

  EXPECT_TRUE(w3.waiting.load());
  EXPECT_EQ(w3.result.load(), (void*)NULL);
  EXPECT_TRUE(w4.waiting.load());
  EXPECT_EQ(w4.result.load(), (void*)NULL);

  event1.Set();

  EXPECT_TRUE(waitThread1.timed_join(10000ms));
  EXPECT_TRUE(waitThread3.timed_join(10000ms));
  EXPECT_TRUE(waitThread4.timed_join(10000ms));
  std::this_thread::sleep_for(10ms);

  EXPECT_TRUE(result1);
  EXPECT_TRUE(!w1.waiting);
  EXPECT_TRUE(!result2);
  EXPECT_TRUE(w2.waiting);
  EXPECT_TRUE(!w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == &event1);
  EXPECT_TRUE(!w4.waiting.load());
  EXPECT_TRUE(w4.result.load() == &event1);

  event2.Set();

  EXPECT_TRUE(waitThread2.timed_join(10000ms));
}

TEST(TestEvent, AutoResetBehavior)
{
  CEvent event;

  EXPECT_TRUE(!event.Wait(1ms));

  event.Set(); // event will remain signaled if there are no waits

  EXPECT_TRUE(event.Wait(1ms));
}

TEST(TestEvent, ManualReset)
{
  CEvent event(true);
  bool result = false;
  waiter w1(event,result);
  thread waitThread(w1);

  EXPECT_TRUE(waitForWaiters(event, 1, 10000ms));

  EXPECT_TRUE(!result);

  event.Set();

  EXPECT_TRUE(waitThread.timed_join(10000ms));

  EXPECT_TRUE(result);

  // with manual reset, the state should remain signaled
  EXPECT_TRUE(event.Wait(1ms));

  event.Reset();

  EXPECT_TRUE(!event.Wait(1ms));
}

TEST(TestEvent, InitVal)
{
  CEvent event(false,true);
  EXPECT_TRUE(event.Wait(50ms));
}

TEST(TestEvent, SimpleTimeout)
{
  CEvent event;
  EXPECT_TRUE(!event.Wait(50ms));
}

TEST(TestEvent, GroupChildSet)
{
  CEvent event1(true);
  CEvent event2;

  event1.Set();
  CEventGroup group{&event1,&event2};

  bool result1 = false;
  bool result2 = false;

  waiter w1(event1,result1);
  waiter w2(event2,result2);
  group_wait w3(group);

  thread waitThread1(w1);
  thread waitThread2(w2);
  thread waitThread3(w3);

  EXPECT_TRUE(waitForWaiters(event2, 1, 10000ms));
  EXPECT_TRUE(waitThread1.timed_join(10000ms));
  EXPECT_TRUE(waitThread3.timed_join(10000ms));
  std::this_thread::sleep_for(10ms);

  EXPECT_TRUE(result1);
  EXPECT_TRUE(!result2);

  EXPECT_TRUE(!w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == &event1);

  event2.Set();

  EXPECT_TRUE(waitThread2.timed_join(10000ms));
}

TEST(TestEvent, GroupChildSet2)
{
  CEvent event1(true,true);
  CEvent event2;

  CEventGroup group{&event1,&event2};

  bool result1 = false;
  bool result2 = false;

  waiter w1(event1,result1);
  waiter w2(event2,result2);
  group_wait w3(group);

  thread waitThread1(w1);
  thread waitThread2(w2);
  thread waitThread3(w3);

  EXPECT_TRUE(waitForWaiters(event2, 1, 10000ms));
  EXPECT_TRUE(waitThread1.timed_join(10000ms));
  EXPECT_TRUE(waitThread3.timed_join(10000ms));
  std::this_thread::sleep_for(10ms);

  EXPECT_TRUE(result1);
  EXPECT_TRUE(!result2);

  EXPECT_TRUE(!w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == &event1);

  event2.Set();

  EXPECT_TRUE(waitThread2.timed_join(10000ms));
}

TEST(TestEvent, GroupWaitResetsChild)
{
  CEvent event1;
  CEvent event2;

  CEventGroup group{&event1,&event2};

  group_wait w3(group);

  thread waitThread3(w3);

  EXPECT_TRUE(waitForWaiters(group, 1, 10000ms));

  EXPECT_TRUE(w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == NULL);

  event2.Set();

  EXPECT_TRUE(waitThread3.timed_join(10000ms));

  EXPECT_TRUE(!w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == &event2);
  // event2 should have been reset.
  EXPECT_TRUE(event2.Wait(1ms) == false);
}

TEST(TestEvent, GroupTimedWait)
{
  CEvent event1;
  CEvent event2;
  CEventGroup group{&event1,&event2};

  bool result1 = false;
  bool result2 = false;

  waiter w1(event1,result1);
  waiter w2(event2,result2);

  thread waitThread1(w1);
  thread waitThread2(w2);
  EventSetOnExit releaseChildWaiters{&event1, &event2};

  EXPECT_TRUE(waitForWaiters(event1, 1, 10000ms));
  EXPECT_TRUE(waitForWaiters(event2, 1, 10000ms));

  EXPECT_TRUE(group.wait(20ms) == NULL); // waited ... got nothing

  group_wait w3(group, 50ms);
  thread waitThread3(w3);

  ASSERT_TRUE(w3.workerStarted.Wait(10000ms));
  ASSERT_TRUE(w3.waitStarted.Wait(10000ms));
  ASSERT_TRUE(waitForWaiters(group, 1, 10000ms));

  EXPECT_TRUE(!result1);
  EXPECT_TRUE(!result2);

  EXPECT_TRUE(w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == NULL);

  // this should end given the wait is for only 50 millis
  ASSERT_TRUE(w3.completed.Wait(10000ms));
  ASSERT_TRUE(waitThread3.timed_join(10000ms));

  EXPECT_FALSE(w3.waiting.load());
  EXPECT_TRUE(w3.result.load() == NULL);

  // this one is ended by event1 below rather than by its timeout, so the
  // timeout only has to be long enough never to fire
  group_wait w4(group, 60000ms);
  thread waitThread4(w4);
  EventSetOnExit releaseGroupWaiter{&event1};

  ASSERT_TRUE(w4.workerStarted.Wait(10000ms));
  ASSERT_TRUE(w4.waitStarted.Wait(10000ms));
  ASSERT_TRUE(waitForWaiters(group, 1, 10000ms));

  EXPECT_TRUE(w4.waiting.load());
  EXPECT_TRUE(w4.result.load() == NULL);

  event1.Set();

  ASSERT_TRUE(waitThread1.timed_join(10000ms));
  ASSERT_TRUE(w4.completed.Wait(10000ms));
  ASSERT_TRUE(waitThread4.timed_join(10000ms));

  EXPECT_TRUE(result1);
  EXPECT_TRUE(!result2);

  EXPECT_FALSE(w4.waiting.load());
  EXPECT_TRUE(w4.result.load() == &event1);

  event2.Set();

  EXPECT_TRUE(waitThread2.timed_join(10000ms));
}

#define TESTNUM 100000l
#define NUMTHREADS 100l

CEvent* g_event = NULL;
std::atomic<long> g_mutex;

class mass_waiter : public IRunnable
{
public:
  CEvent& event;
  bool result;

  volatile bool waiting = false;

  mass_waiter() : event(*g_event) {}

  void Run() override
  {
    waiting = true;
    AtomicGuard g(&g_mutex);
    result = event.Wait();
    waiting = false;
  }
};

class poll_mass_waiter : public IRunnable
{
public:
  CEvent& event;
  bool result;

  volatile bool waiting = false;

  poll_mass_waiter() : event(*g_event) {}

  void Run() override
  {
    waiting = true;
    AtomicGuard g(&g_mutex);
    while ((result = event.Wait(0ms)) == false)
      ;
    waiting = false;
  }
};

class join_waiter : public IRunnable
{
public:
  void Run() override
  {
    started.Set();
    release.Wait();
    completed.Set();
  }

  CEvent started;
  CEvent release;
  CEvent completed;
};

TEST(TestThreadJoin, UnboundedJoinWaitsUntilCompletion)
{
  join_waiter waiter;
  thread waitThread(waiter);
  ASSERT_TRUE(waiter.started.Wait(10000ms));

  CEvent joinerStarted;
  CEvent joinCompleted;
  bool joinResult = false;
  std::thread joiner([&]
  {
    joinerStarted.Set();
    joinResult = waitThread.join();
    joinCompleted.Set();
  });

  EXPECT_TRUE(joinerStarted.Wait(10000ms));
  EXPECT_FALSE(joinCompleted.Wait(20ms));

  waiter.release.Set();

  EXPECT_TRUE(waiter.completed.Wait(10000ms));
  EXPECT_TRUE(joinCompleted.Wait(10000ms));
  joiner.join();
  EXPECT_TRUE(joinResult);
}

TEST(TestThreadJoin, FiniteJoinTimesOutAndThenSucceeds)
{
  join_waiter waiter;
  thread waitThread(waiter);
  ASSERT_TRUE(waiter.started.Wait(10000ms));

  EXPECT_FALSE(waitThread.timed_join(10ms));
  waiter.release.Set();
  EXPECT_TRUE(waitThread.timed_join(10000ms));
}

TEST(TestThreadJoin, AlreadyCompletedAndRepeatedJoinRemainSafe)
{
  join_waiter waiter;
  waiter.release.Set();
  thread waitThread(waiter);
  ASSERT_TRUE(waiter.started.Wait(10000ms));

  EXPECT_TRUE(waitThread.join());
  EXPECT_TRUE(waitThread.join());
  waitThread.stop();
  waitThread.stop();
}

TEST(TestThreadJoin, RepeatedCreateAndJoinRetiresEachThread)
{
  join_waiter waiter;
  waiter.release.Set();
  thread waitThread(waiter);

  ASSERT_TRUE(waiter.started.Wait(10000ms));
  EXPECT_TRUE(waitThread.join());
  EXPECT_TRUE(waiter.completed.Wait(0ms));

  waiter.started.Reset();
  waiter.completed.Reset();
  waitThread.create();

  ASSERT_TRUE(waiter.started.Wait(10000ms));
  waiter.release.Set();
  EXPECT_TRUE(waitThread.join());
  EXPECT_TRUE(waiter.completed.Wait(0ms));
  waitThread.stop();
}

template <class W> void RunMassEventTest(std::vector<std::shared_ptr<W>>& m, bool canWaitOnEvent)
{
  std::vector<std::shared_ptr<thread>> t(NUMTHREADS);
  for(size_t i=0; i<NUMTHREADS; i++)
    t[i] = std::make_shared<thread>(*m[i]);

  EXPECT_TRUE(waitForThread(g_mutex, NUMTHREADS, 10000ms));
  if (canWaitOnEvent)
  {
    EXPECT_TRUE(waitForWaiters(*g_event, NUMTHREADS, 10000ms));
  }

  std::this_thread::sleep_for(100ms); // give them a little more time

  for(size_t i=0; i<NUMTHREADS; i++)
  {
    EXPECT_TRUE(m[i]->waiting);
  }

  g_event->Set();

  for(size_t i=0; i<NUMTHREADS; i++)
  {
    EXPECT_TRUE(t[i]->timed_join(10000ms));
  }

  for(size_t i=0; i<NUMTHREADS; i++)
  {
    EXPECT_TRUE(!m[i]->waiting);
    EXPECT_TRUE(m[i]->result);
  }
}


TEST(TestMassEvent, General)
{
  g_event = new CEvent();

  std::vector<std::shared_ptr<mass_waiter>> m(NUMTHREADS);
  for(size_t i=0; i<NUMTHREADS; i++)
    m[i] = std::make_shared<mass_waiter>();

  RunMassEventTest(m,true);
  delete g_event;
}

TEST(TestMassEvent, Polling)
{
  g_event = new CEvent(true); // polling needs to avoid the auto-reset

  std::vector<std::shared_ptr<poll_mass_waiter>> m(NUMTHREADS);
  for(size_t i=0; i<NUMTHREADS; i++)
    m[i] = std::make_shared<poll_mass_waiter>();

  RunMassEventTest(m,false);
  delete g_event;
}

// S3a: waking the application is separate from a Wayland render permit.
TEST(TestApplicationWakeSignal, EarlierNotificationCannotBeLost)
{
  CApplicationWakeSignal signal;
  const auto observed = signal.Snapshot();
  signal.Notify();
  EXPECT_TRUE(signal.WaitForChangeFor(observed, 0ms));
  EXPECT_NE(observed, signal.Snapshot());
}

TEST(TestApplicationWakeSignal, DiagnosticPublisherIdentityPreservesWakeAuthority)
{
  using KODI::APPLICATION::WakePublisherIdentity;
  constexpr auto identity = WakePublisherIdentity("xbmc/application/Application.cpp", 42);
  static_assert(identity == WakePublisherIdentity("/home/build/xbmc/application/Application.cpp", 42));
  static_assert(identity == WakePublisherIdentity("C:\\source\\xbmc\\application\\Application.cpp", 42));
  static_assert(identity != WakePublisherIdentity("xbmc/application/Application.cpp", 43));
  static_assert(identity != WakePublisherIdentity("xbmc/cores/DataCacheCore.cpp", 42));
  CApplicationWakeSignal signal;
  for (const auto reason : {ApplicationWakeReason::GUI_STATE, ApplicationWakeReason::SCRIPT_WORK})
  {
    const auto before = signal.Snapshot();
    signal.Notify(reason, identity);
    EXPECT_TRUE(signal.WaitForChangeFor(before, 0ms));
    EXPECT_EQ(signal.Snapshot(), signal.SnapshotFor(CApplicationWakeSignal::ReasonBit(reason)));
    EXPECT_EQ(signal.Snapshot(), signal.SnapshotGuiWork());
  }
}

TEST(TestApplicationWakeSignal, NotifyReleasesWaitingOwner)
{
  CApplicationWakeSignal signal;
  const auto observed = signal.Snapshot();
  std::atomic_bool released{false};
  std::thread waiter([&] { released = signal.WaitForChangeFor(observed, 5s); });
  signal.Notify();
  waiter.join();
  EXPECT_TRUE(released);
}

TEST(TestApplicationWakeSignal, UnchangedGenerationCannotGrantWake)
{
  CApplicationWakeSignal signal;
  const auto observed = signal.Snapshot();
  EXPECT_FALSE(signal.WaitForChangeFor(observed, 0ms));
  signal.Notify();
  const auto current = signal.Snapshot();
  EXPECT_FALSE(signal.WaitForChangeFor(current, 0ms));
}

TEST(TestApplicationWakeSignal, CoalescedNotificationsPreserveAnEarlierOwnerSnapshot)
{
  CApplicationWakeSignal signal;
  const auto beforeIteration = signal.Snapshot();
  signal.Notify();
  signal.Notify();
  signal.Notify();
  EXPECT_TRUE(signal.WaitForChangeFor(beforeIteration, 0ms));
  EXPECT_TRUE(signal.WaitForChangeFor(beforeIteration, 0ms))
      << "observing a notification does not consume another owner's generation";
  const auto afterService = signal.Snapshot();
  EXPECT_FALSE(signal.WaitForChangeFor(afterService, 0ms));
  signal.Notify();
  EXPECT_TRUE(signal.WaitForChangeFor(afterService, 0ms));
}

TEST(TestApplicationWakeSignal, CloseIsTerminalAndReleasesWaiter)
{
  CApplicationWakeSignal signal;
  const auto observed = signal.Snapshot();
  std::atomic_bool released{false};
  std::thread waiter([&] { released = signal.WaitForChangeFor(observed, 5s); });
  signal.Close();
  waiter.join();
  EXPECT_TRUE(released);
  EXPECT_TRUE(signal.IsClosed());
  EXPECT_TRUE(signal.WaitForChangeFor(observed, 0ms));
}

TEST(TestApplicationWakeSignal, DetailedWaitReturnsExactGenerationAndClosureSnapshot)
{
  CApplicationWakeSignal signal;
  const auto instanceIdentity = signal.DiagnosticInstanceIdentity();
  const auto observed = signal.Snapshot();
  const auto timeout = signal.WaitForChangeForDetailed(observed, 0ms);
  EXPECT_FALSE(timeout.notified);
  EXPECT_FALSE(timeout.closedAtReturn);
  EXPECT_EQ(timeout.generationAtReturn, observed);

  signal.Notify(ApplicationWakeReason::FRAME_CALLBACK, 77);
  const auto notified = signal.WaitForChangeForDetailed(observed, 0ms);
  EXPECT_TRUE(notified.notified);
  EXPECT_FALSE(notified.closedAtReturn);
  EXPECT_EQ(notified.generationAtReturn, observed + 1);

  signal.Close();
  const auto closed = signal.WaitForChangeForDetailed(notified.generationAtReturn, 0ms);
  EXPECT_TRUE(closed.closedAtReturn);
  EXPECT_EQ(closed.generationAtReturn, notified.generationAtReturn + 1);
  EXPECT_EQ(signal.DiagnosticInstanceIdentity(), instanceIdentity);
}

TEST(TestApplicationWakeSignal, PresentationWakesDoNotConsumeGuiWorkGeneration)
{
  CApplicationWakeSignal signal;
  CApplicationWakeSignal::Generation initial{};
  const auto owner = signal.Snapshot(&initial);
  EXPECT_EQ(initial, signal.SnapshotGuiWork());
  for (const auto reason : {ApplicationWakeReason::FRAME_CALLBACK,
                            ApplicationWakeReason::PRESENTATION_FEEDBACK,
                            ApplicationWakeReason::VIDEO_ADMISSION})
    signal.Notify(reason);
  EXPECT_EQ(signal.SnapshotGuiWork(), initial);
  EXPECT_NE(signal.Snapshot(), owner);

  for (const auto reason : {ApplicationWakeReason::APP_INPUT, ApplicationWakeReason::GUI_STATE,
                            ApplicationWakeReason::MESSAGE, ApplicationWakeReason::WAYLAND_INPUT,
                            ApplicationWakeReason::CALLBACK_INVALIDATED,
                            ApplicationWakeReason::OUTPUT_ENVIRONMENT,
                            ApplicationWakeReason::UNSPECIFIED})
  {
    const auto previous = signal.SnapshotGuiWork();
    signal.Notify(reason);
    EXPECT_NE(signal.SnapshotGuiWork(), previous);
    EXPECT_EQ(signal.SnapshotGuiWork(), signal.Snapshot());
    signal.Notify(ApplicationWakeReason::FRAME_CALLBACK);
    EXPECT_NE(signal.SnapshotGuiWork(), signal.Snapshot());
  }
  signal.Close();
  EXPECT_EQ(signal.SnapshotGuiWork(), signal.Snapshot());
}

TEST(TestApplicationWakeSignal, ReleaseWaitDefersOnlyQueueReplenishment)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto observed = signal.Snapshot();
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT, 2);
  const auto deferred = signal.WaitForPresentationReleaseUntil(
      observed, std::chrono::steady_clock::now());
  EXPECT_FALSE(deferred.notified);
  EXPECT_EQ(deferred.generationAtReturn, observed + 1);
  EXPECT_EQ(signal.SnapshotGuiWork(), observed);
  EXPECT_TRUE(signal.WaitForChangeFor(observed, 0ms));

  for (const auto reason : {Reason::VIDEO_ADMISSION, Reason::APP_INPUT, Reason::GUI_STATE,
                            Reason::MESSAGE, Reason::WAYLAND_INPUT, Reason::FRAME_CALLBACK,
                            Reason::CALLBACK_INVALIDATED, Reason::OUTPUT_ENVIRONMENT,
                            Reason::PRESENTATION_FEEDBACK, Reason::UNSPECIFIED})
  {
    const auto before = signal.Snapshot();
    signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
    signal.Notify(reason);
    signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
    const auto result = signal.WaitForPresentationReleaseUntil(
        before, std::chrono::steady_clock::now());
    EXPECT_TRUE(result.notified);
    EXPECT_EQ(result.generationAtReturn, before + 3);
  }
  const auto beforeInput = signal.Snapshot();
  CApplicationWakeSignal::WaitResult inputResult;
  std::thread waiter([&] {
    inputResult = signal.WaitForPresentationReleaseUntil(
        beforeInput, std::chrono::steady_clock::now() + 5s);
  });
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  signal.Notify(Reason::APP_INPUT);
  waiter.join();
  EXPECT_TRUE(inputResult.notified);
  EXPECT_EQ(inputResult.generationAtReturn, beforeInput + 2);

  const auto beforeClose = signal.Snapshot();
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  signal.Close();
  const auto closed = signal.WaitForPresentationReleaseUntil(
      beforeClose, std::chrono::steady_clock::now());
  EXPECT_TRUE(closed.notified);
  EXPECT_TRUE(closed.closedAtReturn);
}

TEST(TestApplicationWakeSignal, ClosedPortCannotAccumulateNewNotifications)
{
  CApplicationWakeSignal signal;
  signal.Close();
  const auto finalGeneration = signal.Snapshot();
  signal.Notify();
  EXPECT_EQ(finalGeneration, signal.Snapshot());
  EXPECT_FALSE(signal.WaitForChangeFor(finalGeneration, 0ms));
}


TEST(TestApplicationWakeSignal, ReconciledRetirementDoesNotWakeAgain)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  CApplicationWakeSignal::Generation retirement{};
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::RENDER_MANAGER_RETIREMENT, retirement,
                                             [] {}));
  const auto deadline = std::chrono::steady_clock::now();
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false,
                                             Hints::FromServicedGenerations(retirement, 0, 0))
                   .notified);
  // The ordinary wait still sees the original notification.
  EXPECT_TRUE(signal.WaitForReasonsUntil(pass, ~CApplicationWakeSignal::ReasonMask{0}, deadline)
                  .notified);
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, {retirement, 0}).notified);
}

TEST(TestApplicationWakeSignal, LateRenderRetirementPreservesNewWork)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  CApplicationWakeSignal::Generation retired{};
  const auto deadline = std::chrono::steady_clock::now();
  // The early media reaper observes no outstanding hint. Compatibility rendering
  // creates one later in the same owner pass.
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::RENDER_MANAGER_RETIREMENT, retired, [] {}));
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  EXPECT_GT(signal.ObserveExactReason(Reason::RENDER_MANAGER_RETIREMENT).generation, retired);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::RENDER_MANAGER_RETIREMENT, retired, [] {}));
  EXPECT_EQ(signal.ObserveExactReason(Reason::RENDER_MANAGER_RETIREMENT).generation, retired);
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, {retired, 0}).notified);
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, {retired, 0}).notified);
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::RENDER_MANAGER_RETIREMENT, retired, [&] {
    signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
    signal.Notify(Reason::GPU_COMPLETION);
  }));
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {retired, 0}).notified);
}

TEST(TestApplicationWakeSignal, NativeMediaWaitPreservesUnrelatedAndLaterWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::APP_INPUT, Reason::MESSAGE, Reason::GPU_COMPLETION,
                            Reason::FRAME_CALLBACK, Reason::PRESENTATION_FEEDBACK,
                            Reason::VIDEO_ADMISSION, Reason::RENDER_MANAGER_MAINTENANCE,
                            Reason::UNSPECIFIED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(reason);
    signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
    const auto serviced = signal.Snapshot();
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false,
                                              {serviced, serviced}).notified);
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  CApplicationWakeSignal::Generation serviced{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::RENDER_MANAGER_RETIREMENT, serviced, [&] {
    signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  }));
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false,
                                            {serviced, 0}).notified);
}

TEST(TestApplicationWakeSignal, ReplenishmentRequiresAllNativeMediaConsumers)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  const auto generation = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  for (const auto hints : {Hints::FromServicedGenerations(0, generation, generation),
                           Hints::FromServicedGenerations(generation, 0, generation),
                           Hints::FromServicedGenerations(generation, generation, 0)})
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
  const auto all = Hints::FromServicedGenerations(generation, generation, generation);
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, all).notified);
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, all).notified);
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, true, all).notified);
  signal.Notify(Reason::VIDEO_ADMISSION);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, all).notified);
}

TEST(TestApplicationWakeSignal, DeferredQueueTailRemainsPendingAndOtherReasonsWake)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::PRESENTATION_FEEDBACK, Reason::FRAME_CALLBACK,
                            Reason::GPU_COMPLETION, Reason::VIDEO_ADMISSION,
                            Reason::APP_INPUT, Reason::CALLBACK_INVALIDATED,
                            Reason::OUTPUT_ENVIRONMENT, Reason::RENDER_MANAGER_RETIREMENT})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    const auto deadline = std::chrono::steady_clock::now();
    signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
    EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}).notified);
    signal.Notify(reason);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}).notified);
    // The bounded wait never acknowledged any of the three tail consumers.
    for (int consumer = 0; consumer < 3; ++consumer)
    {
      CApplicationWakeSignal::Generation serviced{};
      EXPECT_TRUE(signal.DispatchExactReasonSince(Reason::VIDEO_QUEUE_REPLENISHMENT,
                                                  serviced, [] {}));
      EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::VIDEO_QUEUE_REPLENISHMENT,
                                                   serviced, [] {}));
    }
  }
}

TEST(TestApplicationWakeSignal, ExactCallbackSharesFeedbackWithoutAcknowledgement)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  const auto callback = signal.Snapshot();
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
  EXPECT_EQ(signal.ObserveExactReason(Reason::FRAME_CALLBACK).generation, callback);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
  CApplicationWakeSignal::Generation callbackCursor{}, feedbackCursor{};
  EXPECT_TRUE(signal.DispatchExactReasonSince(Reason::FRAME_CALLBACK, callbackCursor, [] {}));
  EXPECT_EQ(callbackCursor, callback);
  EXPECT_TRUE(signal.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, feedbackCursor,
                                             [] {}));
  EXPECT_GT(feedbackCursor, callbackCursor);
}

TEST(TestApplicationWakeSignal, ExactReasonObservationRetainsProducerCorrelation)
{
  const bool recorderEnabled = KODI::UTILS::FlightRecorderIsEnabled();
  CApplicationWakeSignal signal;
  signal.Notify(ApplicationWakeReason::GPU_COMPLETION, 0x1234, 0x5678);

  const auto observation = signal.ObserveExactReason(ApplicationWakeReason::GPU_COMPLETION);
  EXPECT_NE(observation.generation, 0u);
  EXPECT_EQ(observation.relatedIdentity, recorderEnabled ? 0x1234u : 0u);
  EXPECT_EQ(observation.dependencyTrace, recorderEnabled ? 0x5678u : 0u);
  EXPECT_FALSE(observation.closed);
}

TEST(TestApplicationWakeSignal, CallbackContinuationRequiresExactSoleActionableNotification)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}).notified);
  EXPECT_TRUE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
  EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, false, {}, 47));
  EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 48));
  // A rejected completion probe keeps the ordinary callback wake actionable.
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}).notified);
  // A positive probe can reuse the original wait; neither generation is consumed.
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
}

TEST(TestApplicationWakeSignal, CallbackContinuationRejectsRacingIndependentWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::GPU_COMPLETION, Reason::VIDEO_ADMISSION, Reason::APP_INPUT,
                            Reason::CALLBACK_INVALIDATED, Reason::OUTPUT_ENVIRONMENT,
                            Reason::RENDER_MANAGER_RETIREMENT, Reason::PRESENTATION_FEEDBACK,
                            Reason::FRAME_CALLBACK})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::FRAME_CALLBACK, 47);
    EXPECT_TRUE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
    signal.Notify(reason, 47);
    EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                               true, {}, 47).notified);
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  signal.Close();
  EXPECT_FALSE(signal.CanContinueNativeMediaWaitAfterCallback(pass, true, {}, 47));
}

TEST(TestApplicationWakeSignal, FeedbackContinuationRetainsExactReasonBoundary)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  const auto feedback = signal.ObserveExactReason(Reason::PRESENTATION_FEEDBACK).generation;
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  const auto returned = signal.Snapshot();
  const auto observed = signal.ObserveNativeMediaFeedbackContinuation(pass, returned, true, {}, 47, 90);
  ASSERT_TRUE(observed);
  EXPECT_EQ(*observed, feedback);
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, {}, 47, 90));
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
  uint64_t cursor{};
  EXPECT_TRUE(signal.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, cursor, [] {}));
  EXPECT_EQ(cursor, feedback);
  CApplicationWakeSignal::NativeMediaWaitHints resumed{};
  resumed.feedback = cursor;
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, true, resumed, 47).notified);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, resumed, 47).notified);
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, true, resumed, 47, 90));
}

TEST(TestApplicationWakeSignal, FeedbackContinuationRejectsIndependentAndRepeatedWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::APP_INPUT, Reason::GUI_STATE, Reason::WAYLAND_INPUT,
                            Reason::SCRIPT_WORK, Reason::GPU_COMPLETION, Reason::VIDEO_ADMISSION,
                            Reason::CALLBACK_INVALIDATED, Reason::OUTPUT_ENVIRONMENT,
                            Reason::PRESENTATION_CANDIDATE, Reason::RENDER_MANAGER_MAINTENANCE,
                            Reason::RENDER_MANAGER_RETIREMENT, Reason::FRAME_CALLBACK,
                            Reason::PRESENTATION_FEEDBACK, Reason::UNSPECIFIED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::FRAME_CALLBACK, 47);
    signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
    const auto returned = signal.Snapshot();
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, true, {}, 48, 90));
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, true, {}, 47, 91));
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned - 1, true, {}, 47, 90));
    signal.Notify(reason, 90);
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, signal.Snapshot(), true, {}, 47, 90));
    CApplicationWakeSignal::NativeMediaWaitHints resumed{};
    resumed.feedback = returned;
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                               true, resumed, 47).notified);
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  signal.Close();
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, signal.Snapshot(), true, {}, 47, 90));
}

TEST(TestApplicationWakeSignal, IndependentFeedbackContinuationPreservesExactWakeAuthority)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  const auto returned = signal.Snapshot();
  const auto exact = signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, {}, 0, 90);
  ASSERT_TRUE(exact) << "EXACT_INDEPENDENT_FEEDBACK_MUST_QUALIFY_WITHOUT_CALLBACK";
  EXPECT_EQ(*exact, returned);
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, true, {}, 0, 90));
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, {}, 0, 91));
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false, {}).notified);
  uint64_t cursor{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, cursor, [] {}));
  EXPECT_EQ(cursor, *exact);
  CApplicationWakeSignal::NativeMediaWaitHints resumed{};
  resumed.feedback = cursor;
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false, resumed).notified);
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false, resumed).notified);
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, resumed, 0, 90));
}

TEST(TestApplicationWakeSignal, IndependentFeedbackContinuationRejectsCompetingAuthority)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::FRAME_CALLBACK, Reason::PRESENTATION_FEEDBACK,
                            Reason::GPU_COMPLETION, Reason::VIDEO_ADMISSION,
                            Reason::VIDEO_QUEUE_REPLENISHMENT, Reason::PLAYER_CACHE_LEVEL,
                            Reason::APP_INPUT, Reason::OUTPUT_ENVIRONMENT, Reason::CALLBACK_INVALIDATED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
    const auto returned = signal.Snapshot();
    signal.Notify(reason, 90);
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, {}, 0, 90));
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  const auto returned = signal.Snapshot();
  CApplicationWakeSignal::NativeMediaWaitHints hints{};
  hints.deferPlayerCacheLevel = true;
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, hints, 0, 90));
  signal.Close();
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(pass, returned, false, {}, 0, 90));
}

TEST(TestApplicationWakeSignal, ChainedFeedbackRetainsServicedExecutionAcrossSelectionWait)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  signal.Notify(Reason::GPU_COMPLETION, 71);
  const auto execution = signal.ObserveNativeMediaExecutionContinuation(
      pass, signal.Snapshot(), false, {});
  ASSERT_TRUE(execution);
  uint64_t executionCursor{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, executionCursor, [] {}));
  ASSERT_EQ(executionCursor, execution->generation);
  auto preparation = Hints::FromServicedGenerations(0, 0, 0);
  preparation.execution = executionCursor;
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, preparation).notified);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  const auto returned = signal.WaitForNativeMediaUntil(pass, deadline, false, preparation);
  ASSERT_TRUE(returned.notified);
  const auto feedback = signal.ObserveNativeMediaFeedbackContinuation(
      pass, returned.generationAtReturn, false, preparation, 0, 90);
  ASSERT_TRUE(feedback);
  uint64_t feedbackCursor{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, feedbackCursor, [] {}));
  ASSERT_EQ(feedbackCursor, *feedback);
  auto selection = Hints::FromServicedGenerations(0, 0, 0, false, 0, preparation.execution);
  ASSERT_EQ(signal.ObserveNativeMediaFeedbackContinuation(
                pass, returned.generationAtReturn, false, selection, 0, 90), feedback)
      << "CHAINED_FEEDBACK_MUST_CARRY_EXACT_SERVICED_EXECUTION";
  selection.feedback = feedbackCursor;
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, selection).notified);
  signal.Notify(Reason::GPU_COMPLETION, 72);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, selection).notified);
  EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(
      pass, returned.generationAtReturn, false, selection, 0, 90));
}

TEST(TestApplicationWakeSignal, ChainedFeedbackRejectsIndependentWork)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  for (const auto reason : {Reason::GPU_COMPLETION, Reason::PRESENTATION_FEEDBACK,
                            Reason::VIDEO_ADMISSION, Reason::VIDEO_QUEUE_REPLENISHMENT,
                            Reason::PLAYER_CACHE_LEVEL, Reason::APP_INPUT,
                            Reason::FRAME_CALLBACK, Reason::OUTPUT_ENVIRONMENT,
                            Reason::CALLBACK_INVALIDATED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::GPU_COMPLETION, 71);
    uint64_t cursor{};
    ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, [] {}));
    const auto preparation = Hints::FromServicedGenerations(0, 0, 0, false, 0, cursor);
    signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
    const auto returned = signal.Snapshot();
    ASSERT_TRUE(signal.ObserveNativeMediaFeedbackContinuation(
        pass, returned, false, preparation, 0, 90));
    signal.Notify(reason, 90);
    EXPECT_FALSE(signal.ObserveNativeMediaFeedbackContinuation(
        pass, returned, false, preparation, 0, 90));
  }
}

TEST(TestApplicationWakeSignal, ServicedCallbackCarriesPreparationAndFeedbackAuthority)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::FRAME_CALLBACK, 61);
  ASSERT_TRUE(signal.CanContinueNativeMediaWaitAfterCallback(pass, false, {}, 61));
  CApplicationWakeSignal::NativeMediaWaitHints hints{};
  hints.servicedCallbackIdentity = 61;
  signal.Notify(Reason::GPU_COMPLETION, 71);
  const auto execution = signal.ObserveNativeMediaExecutionContinuation(
      pass, signal.Snapshot(), false, hints);
  ASSERT_TRUE(execution) << "SERVICED_CALLBACK_MUST_CARRY_EXACT_PREPARATION_WAKE";
  uint64_t cursor{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, [] {}));
  hints.execution = cursor;
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 91);
  const auto feedback = signal.ObserveNativeMediaFeedbackContinuation(
      pass, signal.Snapshot(), false, hints, 0, 91);
  ASSERT_TRUE(feedback);
  hints.feedback = *feedback;
  const auto deadline = std::chrono::steady_clock::now();
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
  signal.Notify(Reason::FRAME_CALLBACK, 62);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
}

TEST(TestApplicationWakeSignal, ServicedCallbackCannotHideIndependentWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::FRAME_CALLBACK, Reason::CALLBACK_INVALIDATED,
                            Reason::VIDEO_ADMISSION, Reason::VIDEO_QUEUE_REPLENISHMENT,
                            Reason::PLAYER_CACHE_LEVEL, Reason::APP_INPUT,
                            Reason::OUTPUT_ENVIRONMENT, Reason::PRESENTATION_FEEDBACK})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::FRAME_CALLBACK, 61);
    ASSERT_TRUE(signal.CanContinueNativeMediaWaitAfterCallback(pass, false, {}, 61));
    CApplicationWakeSignal::NativeMediaWaitHints hints{};
    hints.servicedCallbackIdentity = 61;
    signal.Notify(Reason::GPU_COMPLETION, 71);
    ASSERT_TRUE(signal.ObserveNativeMediaExecutionContinuation(pass, signal.Snapshot(), false, hints));
    signal.Notify(reason, 62);
    EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, signal.Snapshot(), false, hints));
  }
}

TEST(TestApplicationWakeSignal, ExactExecutionContinuationPreservesOtherWakeAuthorities)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  signal.Notify(Reason::GPU_COMPLETION, 71);
  const auto returned = signal.Snapshot();
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, {}).notified);
  const auto exact = signal.ObserveNativeMediaExecutionContinuation(pass, returned, false, {});
  ASSERT_TRUE(exact) << "EXACT_SERVICED_EXECUTION_MUST_SHARE_FEEDBACK_WAIT";
  EXPECT_EQ(exact->generation, returned);
  EXPECT_EQ(exact->marker, 71U);
  uint64_t cursor{};
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, [] {}));
  ASSERT_EQ(cursor, returned);
  CApplicationWakeSignal::NativeMediaWaitHints resumed{};
  resumed.execution = cursor;
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, resumed).notified);
  EXPECT_EQ(signal.ObserveExactReason(Reason::GPU_COMPLETION).generation, returned);
  signal.Notify(Reason::PRESENTATION_FEEDBACK, 90);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, resumed).notified);
  EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, returned, false, resumed));
}

TEST(TestApplicationWakeSignal, ExecutionContinuationRejectsRepeatedAndCompetingNotifications)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::GPU_COMPLETION, Reason::APP_INPUT, Reason::GUI_STATE,
                            Reason::PRESENTATION_FEEDBACK, Reason::FRAME_CALLBACK,
                            Reason::VIDEO_ADMISSION, Reason::VIDEO_QUEUE_REPLENISHMENT,
                            Reason::RENDER_MANAGER_RETIREMENT, Reason::OUTPUT_ENVIRONMENT,
                            Reason::UNSPECIFIED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::GPU_COMPLETION, 71);
    const auto returned = signal.Snapshot();
    ASSERT_TRUE(signal.ObserveNativeMediaExecutionContinuation(pass, returned, false, {}));
    EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, returned - 1, false, {}));
    signal.Notify(reason, 72);
    EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, signal.Snapshot(), false, {}));
    CApplicationWakeSignal::NativeMediaWaitHints resumed{};
    resumed.execution = returned;
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                               false, resumed).notified);
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::GPU_COMPLETION, 0);
  EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, signal.Snapshot(), false, {}));
  signal.Close();
  EXPECT_FALSE(signal.ObserveNativeMediaExecutionContinuation(pass, signal.Snapshot(), false, {}));
}

TEST(TestApplicationWakeSignal, CallbackDeferralRejectsForeignRepeatedOrUnqualifiedCallbacks)
{
  using Reason = ApplicationWakeReason;
  for (const auto first : {47U, 48U})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    const auto deadline = std::chrono::steady_clock::now();
    signal.Notify(Reason::FRAME_CALLBACK, first);
    EXPECT_EQ(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified, first != 47);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}).notified);
    signal.Notify(Reason::FRAME_CALLBACK, 47);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
  }
}

TEST(TestApplicationWakeSignal, CallbackDeferralPreservesIndependentInterruptionAndExpiry)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::PRESENTATION_FEEDBACK, Reason::GPU_COMPLETION,
                            Reason::VIDEO_ADMISSION, Reason::APP_INPUT, Reason::WAYLAND_INPUT,
                            Reason::CALLBACK_INVALIDATED, Reason::OUTPUT_ENVIRONMENT,
                            Reason::RENDER_MANAGER_RETIREMENT, Reason::UNSPECIFIED})
  {
    for (const bool callbackFirst : {true, false})
    {
      CApplicationWakeSignal signal;
      const auto pass = signal.Snapshot();
      const auto deadline = std::chrono::steady_clock::now();
      if (callbackFirst)
        signal.Notify(Reason::FRAME_CALLBACK, 47);
      signal.Notify(reason, 90);
      EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
      if (!callbackFirst)
        signal.Notify(Reason::FRAME_CALLBACK, 47);
      EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, true, {}, 47).notified);
    }
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::FRAME_CALLBACK, 47);
  const auto expired = signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                                    true, {}, 47);
  EXPECT_FALSE(expired.notified);
  EXPECT_GT(expired.generationAtReturn, pass);
  signal.Close();
  const auto closed = signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(),
                                                   true, {}, 47);
  EXPECT_TRUE(closed.notified);
  EXPECT_TRUE(closed.closedAtReturn);
}

TEST(TestApplicationWakeSignal, NativeMediaWaitRemainsInterruptibleAndTerminal)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  const auto serviced = signal.Snapshot();
  CApplicationWakeSignal::WaitResult result;
  std::thread waiter([&] {
    result = signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now() + 5s,
                                            false, {serviced, 0});
  });
  signal.Notify(Reason::GPU_COMPLETION);
  waiter.join();
  EXPECT_TRUE(result.notified);
  EXPECT_EQ(result.generationAtReturn, serviced + 1);
  signal.Close();
  const auto closed = signal.WaitForNativeMediaUntil(signal.Snapshot(),
      std::chrono::steady_clock::now(), true, {serviced, serviced});
  EXPECT_TRUE(closed.notified);
  EXPECT_TRUE(closed.closedAtReturn);
}

TEST(TestApplicationWakeSignal, IndependentReasonSetsPreserveEarlierWork)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto input = CApplicationWakeSignal::ReasonBit(Reason::APP_INPUT) |
                     CApplicationWakeSignal::ReasonBit(Reason::WAYLAND_INPUT);
  const auto feedback = CApplicationWakeSignal::ReasonBit(Reason::PRESENTATION_FEEDBACK);
  const auto observed = signal.Snapshot();
  signal.Notify(Reason::APP_INPUT);
  signal.Notify(Reason::PRESENTATION_FEEDBACK);
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_EQ(signal.SnapshotFor(input), observed + 1);
  EXPECT_EQ(signal.SnapshotFor(feedback), observed + 2);
  const auto deadline = std::chrono::steady_clock::now();
  EXPECT_TRUE(signal.WaitForReasonsUntil(observed, input, deadline).notified);
  EXPECT_TRUE(signal.WaitForReasonsUntil(observed, feedback, deadline).notified);
  EXPECT_FALSE(signal.WaitForReasonsUntil(observed + 1, input, deadline).notified);
  EXPECT_FALSE(signal.WaitForReasonsUntil(observed + 2, feedback, deadline).notified);
  signal.Notify(Reason::WAYLAND_INPUT);
  EXPECT_EQ(signal.SnapshotFor(input), observed + 4);
  EXPECT_EQ(signal.SnapshotFor(feedback), observed + 2);
}

TEST(TestApplicationWakeSignal, UnknownWorkInvalidatesAllReasonSets)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto feedback = CApplicationWakeSignal::ReasonBit(Reason::PRESENTATION_FEEDBACK);
  auto observed = signal.SnapshotFor(feedback);
  for (const auto reason : {Reason::UNSPECIFIED, static_cast<Reason>(65535)})
  {
    signal.Notify(reason);
    EXPECT_TRUE(signal.WaitForReasonsUntil(observed, feedback,
                                           std::chrono::steady_clock::now()).notified);
    observed = signal.SnapshotFor(feedback);
    EXPECT_EQ(observed, signal.Snapshot());
  }
}

TEST(TestApplicationWakeSignal, SelectedWaitObservesConcurrentWorkAndTerminalClosure)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto feedback = CApplicationWakeSignal::ReasonBit(Reason::PRESENTATION_FEEDBACK);
  const auto observed = signal.SnapshotFor(feedback);
  CApplicationWakeSignal::WaitResult result;
  std::thread waiter([&] {
    result = signal.WaitForReasonsUntil(observed, feedback,
                                        std::chrono::steady_clock::now() + 5s);
  });
  signal.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
  signal.Notify(Reason::PRESENTATION_FEEDBACK);
  waiter.join();
  EXPECT_TRUE(result.notified);
  EXPECT_FALSE(result.closedAtReturn);
  EXPECT_EQ(result.generationAtReturn, observed + 2);
  signal.Close();
  const auto closed = signal.WaitForReasonsUntil(signal.SnapshotFor(feedback), feedback,
                                                 std::chrono::steady_clock::now());
  EXPECT_TRUE(closed.notified);
  EXPECT_TRUE(closed.closedAtReturn);
  // An indefinite waiter registered after closure must not strand shutdown.
  signal.WaitForChange(signal.Snapshot());
}

// S3b.2: exercise the real S3a producer path, not just the notification primitive.
// These tests do not introduce any application-loop suspension.
TEST(TestApplicationWakePort, InputEnqueueNotifiesOwner)
{
  CAppInboundProtocol port(g_application);
  const auto observed = port.WorkAvailable().Snapshot();
  XBMC_Event input{};
  input.type = XBMC_MOUSEMOTION;
  ASSERT_TRUE(port.OnEvent(input));
  EXPECT_TRUE(port.WorkAvailable().WaitForChangeFor(observed, 0ms));
  port.Close();
}

TEST(TestApplicationWakePort, ConcurrentInputNotificationCannotBeLost)
{
  CAppInboundProtocol port(g_application);
  const auto observed = port.WorkAvailable().Snapshot();
  XBMC_Event input{};
  input.type = XBMC_MOUSEMOTION;
  std::atomic_bool accepted{false};
  std::thread producer([&] { accepted.store(port.OnEvent(input)); });
  const bool woken = port.WorkAvailable().WaitForChangeFor(observed, 5s);
  producer.join();
  EXPECT_TRUE(accepted.load());
  EXPECT_TRUE(woken);
  port.Close();
}

TEST(TestApplicationWakePort, InputWakeDoesNotGrantPresentationAndCallbackWakeAdmitsOnce)
{
  CAppInboundProtocol port(g_application);
  bool callbackReady{false};
  unsigned int nativeAttempts{0};
  const auto attemptIfPermitted = [&] {
    if (callbackReady)
    {
      ++nativeAttempts;
      callbackReady = false; // one exact callback permit is consumed once
    }
  };

  auto observed = port.WorkAvailable().Snapshot();
  XBMC_Event input{};
  input.type = XBMC_MOUSEMOTION;
  ASSERT_TRUE(port.OnEvent(input));
  EXPECT_TRUE(port.WorkAvailable().WaitForChangeFor(observed, 0ms));
  attemptIfPermitted();
  EXPECT_EQ(nativeAttempts, 0U)
      << "input wakes owner processing but cannot grant Wayland presentation permission";

  observed = port.WorkAvailable().Snapshot();
  std::atomic_bool ownerWoke{false};
  std::thread owner([&] {
    ownerWoke = port.WorkAvailable().WaitForChangeFor(observed, 5s);
    if (ownerWoke.load())
      attemptIfPermitted();
  });
  callbackReady = true;
  port.NotifyWorkAvailable(ApplicationWakeReason::FRAME_CALLBACK);
  owner.join();

  EXPECT_TRUE(ownerWoke.load());
  EXPECT_EQ(nativeAttempts, 1U);
  attemptIfPermitted();
  EXPECT_EQ(nativeAttempts, 1U) << "repeated owner work cannot reuse a consumed callback permit";
  port.Close();
}

TEST(TestApplicationWakePort, CloseWakesAndRejectsFurtherInput)
{
  CAppInboundProtocol port(g_application);
  const auto observed = port.WorkAvailable().Snapshot();
  port.Close();
  EXPECT_TRUE(port.WorkAvailable().WaitForChangeFor(observed, 0ms));
  EXPECT_TRUE(port.WorkAvailable().IsClosed());
  const auto closedGeneration = port.WorkAvailable().Snapshot();
  XBMC_Event input{};
  input.type = XBMC_MOUSEMOTION;
  EXPECT_FALSE(port.OnEvent(input));
  EXPECT_EQ(closedGeneration, port.WorkAvailable().Snapshot());
}


// S3b.3 prerequisite: prove that *real messenger queue admission* notifies
// the application owner, independently of Wayland frame callback permission.
// This does not assert that the full application loop is safe to wait.
namespace
{
struct ScopedMessengerWakePort
{
  std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
  std::shared_ptr<CAppInboundProtocol> current{std::make_shared<CAppInboundProtocol>(g_application)};

  ScopedMessengerWakePort() { CServiceBroker::RegisterAppPort(current); }
  ~ScopedMessengerWakePort()
  {
    CServiceBroker::RegisterAppPort(std::move(previous));
    current->Close();
  }
};
} // namespace

TEST(TestApplicationMessengerWake, NormalQueueAdmissionWakesOwner)
{
  ScopedMessengerWakePort port;
  KODI::MESSAGING::CApplicationMessenger messenger;
  const auto before = port.current->WorkAvailable().Snapshot();
  messenger.PostMsg(TMSG_CALLBACK);
  EXPECT_TRUE(port.current->WorkAvailable().WaitForChangeFor(before, 0ms));
  messenger.Cleanup();
}

TEST(TestApplicationMessengerWake, WindowQueueAdmissionWakesOwner)
{
  ScopedMessengerWakePort port;
  KODI::MESSAGING::CApplicationMessenger messenger;
  const auto before = port.current->WorkAvailable().Snapshot();
  messenger.PostMsg(TMSG_GUI_MESSAGE);
  EXPECT_TRUE(port.current->WorkAvailable().WaitForChangeFor(before, 0ms));
  messenger.Cleanup();
}

TEST(TestApplicationMessengerWake, CrossThreadQuitEnqueueDoesNotRequireFrameCallback)
{
  ScopedMessengerWakePort port;
  KODI::MESSAGING::CApplicationMessenger messenger;
  const auto before = port.current->WorkAvailable().Snapshot();
  std::thread producer([&] { messenger.PostMsg(TMSG_QUIT); });
  const bool notified = port.current->WorkAvailable().WaitForChangeFor(before, 5s);
  producer.join();
  EXPECT_TRUE(notified);
  messenger.Cleanup();
  // Queue admission is tested, not the application shutdown handler.
}

TEST(TestApplicationMessengerWake, ClosedPortIgnoresLaterMessages)
{
  ScopedMessengerWakePort port;
  KODI::MESSAGING::CApplicationMessenger messenger;
  port.current->Close();
  const auto closedGeneration = port.current->WorkAvailable().Snapshot();
  messenger.PostMsg(TMSG_CALLBACK);
  EXPECT_EQ(closedGeneration, port.current->WorkAvailable().Snapshot());
  messenger.Cleanup();
}

TEST(TestApplicationMessengerWake, RegistrationChangeNotifiesOnlyCurrentPort)
{
  ScopedMessengerWakePort first;
  auto second = std::make_shared<CAppInboundProtocol>(g_application);
  KODI::MESSAGING::CApplicationMessenger messenger;
  const auto beforeFirst = first.current->WorkAvailable().Snapshot();
  const auto beforeSecond = second->WorkAvailable().Snapshot();
  CServiceBroker::RegisterAppPort(second);
  messenger.PostMsg(TMSG_CALLBACK);
  EXPECT_EQ(beforeFirst, first.current->WorkAvailable().Snapshot());
  EXPECT_TRUE(second->WorkAvailable().WaitForChangeFor(beforeSecond, 0ms));
  CServiceBroker::RegisterAppPort(first.current);
  messenger.Cleanup();
  second->Close();
}

namespace
{
class WakeTestCecProvider : public KODI::CEC::ICecInputProvider
{
public:
  std::optional<CKey> GetCecKey() override
  {
    if (!m_pending)
      return std::nullopt;
    m_pending = false;
    return CKey{};
  }

private:
  bool m_pending{true};
};

// Preserve the shared toast queue, including notifications from other tests.
struct WakeTestToastQueueAccess : CGUIDialogKaiToast
{
  using Clock = CGUIDialogKaiToast::Clock;
  using CGUIDialogKaiToast::IsDelayElapsed;

  void SetTimer(Clock::time_point now) { m_timer = now; }

  static void SwapQueue(TOASTQUEUE& queue)
  {
    std::unique_lock lock(m_critical);
    m_notifications.swap(queue);
  }
};

struct ScopedWakeTestToastQueue
{
  CGUIDialogKaiToast::TOASTQUEUE previous;
  ScopedWakeTestToastQueue() { WakeTestToastQueueAccess::SwapQueue(previous); }
  ~ScopedWakeTestToastQueue() { WakeTestToastQueueAccess::SwapQueue(previous); }
};
} // namespace

TEST(TestApplicationQueuedWorkWake, WindowThreadMessageNotifiesAfterEnqueue)
{
  ScopedMessengerWakePort port;
  CGUIWindowManager manager;
  const auto before = port.current->WorkAvailable().Snapshot();
  const CGUIMessage message(GUI_MSG_REFRESH_TIMER, 0, 0);
  std::thread producer([&] { manager.SendThreadMessage(message); });
  const bool notified = port.current->WorkAvailable().WaitForChangeFor(before, 1s);
  producer.join();
  const int ids[] = {GUI_MSG_REFRESH_TIMER, 0};
  EXPECT_EQ(manager.RemoveThreadMessageByMessageIds(ids), 1);
  EXPECT_TRUE(notified);
}

TEST(TestApplicationQueuedWorkWake, QueuedActionNotifiesOwner)
{
  ScopedMessengerWakePort port;
  CInputManager input;
  const auto before = port.current->WorkAvailable().Snapshot();
  input.QueueAction(CAction(ACTION_MOVE_LEFT));
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  EXPECT_TRUE(port.current->WorkAvailable().WaitForChangeFor(before, 0ms));
}

TEST(TestApplicationQueuedWorkWake, CecProviderNotifiesOnlyForAvailableKey)
{
  ScopedMessengerWakePort port;
  WakeTestCecProvider provider;
  CInputManager input;
  input.RegisterCecInputProvider(&provider);
  const auto before = port.current->WorkAvailable().Snapshot();
  input.ProcessCec();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  input.ProcessCec();
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  input.UnregisterCecInputProvider(&provider);
}

TEST(TestApplicationQueuedWorkWake, ToastEnqueueNotifiesButDuplicateDoesNot)
{
  ScopedMessengerWakePort port;
  ScopedWakeTestToastQueue queue;
  const auto before = port.current->WorkAvailable().Snapshot();
  CGUIDialogKaiToast::QueueNotification("Wake test", "Queued notification");
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
  CGUIDialogKaiToast::QueueNotification("Wake test", "Queued notification");
  EXPECT_EQ(port.current->WorkAvailable().Snapshot(), before + 1);
}

TEST(TestApplicationQueuedWorkWake, ToastQueueRetainsPendingObligationAfterWake)
{
  ScopedMessengerWakePort port;
  ScopedWakeTestToastQueue queue;
  EXPECT_FALSE(CGUIDialogKaiToast::HasPendingNotifications());

  const auto before = port.current->WorkAvailable().Snapshot();
  CGUIDialogKaiToast::QueueNotification("Wake test", "First notification");
  CGUIDialogKaiToast::QueueNotification("Wake test", "Second notification");
  EXPECT_TRUE(port.current->WorkAvailable().WaitForChangeFor(before, 0ms));
  EXPECT_TRUE(CGUIDialogKaiToast::HasPendingNotifications());

  CGUIDialogKaiToast::TOASTQUEUE pending;
  WakeTestToastQueueAccess::SwapQueue(pending);
  ASSERT_EQ(pending.size(), 2u);
  pending.pop();
  WakeTestToastQueueAccess::SwapQueue(pending);
  EXPECT_TRUE(CGUIDialogKaiToast::HasPendingNotifications());
  WakeTestToastQueueAccess::SwapQueue(pending);
  EXPECT_FALSE(CGUIDialogKaiToast::HasPendingNotifications());
}

TEST(TestApplicationQueuedWorkWake, ToastDelayUsesElapsedMonotonicTime)
{
  WakeTestToastQueueAccess toast;
  using Clock = WakeTestToastQueueAccess::Clock;
  const auto start = Clock::time_point{} + 10s;
  EXPECT_TRUE(toast.IsDelayElapsed(start, 1000));

  toast.SetTimer(start);
  for (auto interval : {7ms, 16ms, 100ms, 500ms})
  {
    for (auto elapsed = 0ms; elapsed <= 1000ms; elapsed += interval)
      EXPECT_FALSE(toast.IsDelayElapsed(start + elapsed, 1000));
    EXPECT_FALSE(toast.IsDelayElapsed(start + 1000ms, 1000));
    EXPECT_TRUE(toast.IsDelayElapsed(start + 1001ms, 1000));
  }
  EXPECT_FALSE(toast.IsDelayElapsed(start + 5000ms, 5000));
  EXPECT_TRUE(toast.IsDelayElapsed(start + 5001ms, 5000));

  toast.SetTimer(start + 8s);
  EXPECT_FALSE(toast.IsDelayElapsed(start + 9s, 1000));
  EXPECT_TRUE(toast.IsDelayElapsed(start + 9s + 1ms, 1000));
}

TEST(TestApplicationWakeSignal, GpuCompletionDoesNotInvalidateGuiOrHideInput)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  constexpr auto gpu = CApplicationWakeSignal::ReasonBit(Reason::GPU_COMPLETION);
  const auto initial = signal.Snapshot();
  signal.Notify(Reason::GPU_COMPLETION, 42);
  EXPECT_EQ(signal.SnapshotGuiWork(), initial);
  EXPECT_EQ(signal.SnapshotFor(~gpu), initial);
  EXPECT_TRUE(signal.WaitForReasonsUntil(initial, gpu, std::chrono::steady_clock::now()).notified);
  EXPECT_FALSE(signal.WaitForReasonsUntil(initial, ~gpu, std::chrono::steady_clock::now()).notified);
  signal.Notify(Reason::APP_INPUT);
  signal.Notify(Reason::GPU_COMPLETION, 43);
  EXPECT_EQ(signal.SnapshotFor(~gpu), initial + 2);
  EXPECT_EQ(signal.SnapshotGuiWork(), initial + 2);
  EXPECT_TRUE(signal.WaitForReasonsUntil(initial, ~gpu, std::chrono::steady_clock::now()).notified);
}


namespace
{
class CompatibilityScriptHandler : public ILanguageInvocationHandler
{
public:
  std::shared_ptr<ILanguageInvoker> CreateInvoker() override { return {}; }
};

class ObservedScriptHandler : public CompatibilityScriptHandler
{
public:
  bool HasPendingOwnerWork() override { return pending; }
  void Process() override { pending = false; }
  bool pending{false};
};
} // namespace

// Use a separate manager, not the process-global Python handler registry. The
// completion record models manager bookkeeping only, not a running thread.
class CTestScriptInvocationManagerAccess
{
public:
  static void QualifyHandlerDemand()
  {
    ObservedScriptHandler observed;
    CompatibilityScriptHandler compatibility;
    CScriptInvocationManager manager;
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    CEvent locked, release;
    std::thread producer([&] {
      std::unique_lock lock(manager.m_critSection);
      locked.Set();
      release.Wait();
    });
    locked.Wait();
    EXPECT_TRUE(manager.HasPendingOwnerWork());
    release.Set();
    producer.join();
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    manager.RegisterLanguageInvocationHandler(&observed, ".owner-observed");
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    observed.pending = true;
    EXPECT_TRUE(manager.HasPendingOwnerWork());
    manager.Process();
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    manager.RegisterLanguageInvocationHandler(&compatibility, ".owner-compatibility");
    EXPECT_TRUE(manager.HasPendingOwnerWork());
    manager.UnregisterLanguageInvocationHandler(&compatibility);
    EXPECT_FALSE(manager.HasPendingOwnerWork());
  }

  static void QualifyExactCompletion()
  {
    ScopedMessengerWakePort port;
    CScriptInvocationManager manager;
    manager.m_scripts.emplace(42, CScriptInvocationManager::LanguageInvokerThread{
                                     nullptr, "owner-test-script", false});
    manager.m_scriptPaths.emplace("owner-test-script", 42);
    auto& signal = port.current->WorkAvailable();
    const auto before = signal.Snapshot();
    constexpr auto script = CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::SCRIPT_WORK);
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    manager.OnExecutionDone(41);
    EXPECT_EQ(signal.Snapshot(), before);
    manager.OnExecutionDone(42);
    EXPECT_TRUE(manager.HasPendingOwnerWork());
    const auto completed = signal.SnapshotFor(script);
    EXPECT_GT(completed, before);
    manager.OnExecutionDone(42);
    EXPECT_EQ(signal.Snapshot(), completed);
    manager.Process();
    EXPECT_FALSE(manager.HasPendingOwnerWork());
    EXPECT_TRUE(manager.m_scriptPaths.empty());
    manager.OnExecutionDone(42);
    EXPECT_EQ(signal.Snapshot(), completed);
  }
};

TEST(TestApplicationScriptWork, UnknownHandlersKeepCompatibilityAndObservedHandlersQuiesce)
{
  CTestScriptInvocationManagerAccess::QualifyHandlerDemand();
}

TEST(TestApplicationScriptWork, ExactCompletionPublishesOnceUntilReconciled)
{
  CTestScriptInvocationManagerAccess::QualifyExactCompletion();
}


TEST(TestApplicationWakeSignal, ExactExecutionDispatchRetainsCompetingWork)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  uint64_t observed{};
  unsigned calls{};
  const auto dispatch = [&] { ++calls; };
  signal.Notify(Reason::UNSPECIFIED);
  signal.Notify(Reason::APP_INPUT);
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed, dispatch));
  EXPECT_EQ(observed, 0u);
  signal.Notify(Reason::GPU_COMPLETION, 42);
  const auto exact = signal.Snapshot();
  signal.Notify(Reason::PRESENTATION_FEEDBACK);
  signal.Notify(Reason::UNSPECIFIED);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed, dispatch));
  EXPECT_EQ(observed, exact);
  EXPECT_EQ(calls, 1u);
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed, dispatch));
  EXPECT_GT(signal.SnapshotFor(~CApplicationWakeSignal::ReasonBit(Reason::GPU_COMPLETION)),
            observed);
  EXPECT_EQ(calls, 1u);
  signal.Close();
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed, dispatch));
  EXPECT_TRUE(signal.ObserveExactReason(Reason::GPU_COMPLETION).closed);
}

TEST(TestApplicationWakeSignal, ExactExecutionDispatchDoesNotConsumeLaterNotification)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  uint64_t observed{};
  unsigned calls{};
  signal.Notify(Reason::GPU_COMPLETION, 42);
  const auto first = signal.Snapshot();
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed, [&] {
    ++calls;
    EXPECT_EQ(observed, first);
    EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed,
                                                 [&] { ++calls; }));
    signal.Notify(Reason::GPU_COMPLETION, 43);
    signal.Notify(Reason::MESSAGE);
  }));
  EXPECT_EQ(observed, first);
  EXPECT_EQ(calls, 1u);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed,
                                             [&] { ++calls; }));
  EXPECT_EQ(observed, first + 1);
  EXPECT_EQ(calls, 2u);
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed,
                                              [&] { ++calls; }));
  signal.Notify(Reason::GPU_COMPLETION, 44);
  signal.Close();
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, observed,
                                              [&] { ++calls; }));
  EXPECT_EQ(observed, first + 1);
  EXPECT_EQ(calls, 2u);
}

TEST(TestApplicationWakeSignal, ExactWaitDispatchSharesCursorAndRejectsStaleBoundary)
{
  using Reason = ApplicationWakeReason;
  using Boundary = CApplicationWakeSignal::ExactDispatchBoundary;
  CApplicationWakeSignal signal;
  uint64_t cursor{};
  unsigned calls{};
  const auto dispatch = [&] { ++calls; };
  signal.Notify(Reason::GPU_COMPLETION);
  const auto first = signal.Snapshot();
  signal.Notify(Reason::GPU_COMPLETION);
  const auto second = signal.Snapshot();
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch,
                                               Boundary{first, 0}));
  EXPECT_EQ(cursor, 0u);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch,
                                              Boundary{second, 0}));
  EXPECT_EQ(cursor, second);
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch));
  signal.Notify(Reason::GPU_COMPLETION);
  const auto third = signal.Snapshot();
  signal.Notify(Reason::MESSAGE);
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch,
                                               Boundary{third, second}));
  EXPECT_EQ(cursor, second);
  ASSERT_TRUE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch));
  EXPECT_EQ(cursor, third);
  EXPECT_EQ(calls, 2u);
  signal.Close();
  EXPECT_FALSE(signal.DispatchExactReasonSince(Reason::GPU_COMPLETION, cursor, dispatch,
                                               Boundary{third, third}));
}

TEST(TestApplicationWakeSignal, PreparationHintsCoalesceWithoutConsumingOtherDomains)
{
  CApplicationWakeSignal work;
  constexpr auto reasons =
      CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
      CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
  uint64_t cursor = 0;
  uint64_t feedbackCursor = 0;
  int calls = 0;
  work.Notify(ApplicationWakeReason::VIDEO_ADMISSION);
  work.Notify(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
  work.Notify(ApplicationWakeReason::PRESENTATION_FEEDBACK);
  EXPECT_TRUE(work.DispatchReasonsSince(reasons, cursor, [&] {
    ++calls;
    work.Notify(ApplicationWakeReason::VIDEO_ADMISSION);
  }));
  EXPECT_EQ(cursor, 2U);
  EXPECT_TRUE(work.DispatchReasonsSince(reasons, cursor, [&] { ++calls; }));
  EXPECT_EQ(cursor, 4U);
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, cursor, [&] { ++calls; }));
  EXPECT_TRUE(work.DispatchExactReasonSince(ApplicationWakeReason::PRESENTATION_FEEDBACK,
                                            feedbackCursor, [] {}));
  EXPECT_EQ(feedbackCursor, 3U);
  work.Notify(ApplicationWakeReason::UNSPECIFIED);
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, cursor, [&] { ++calls; }));
  work.Close();
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, cursor, [&] { ++calls; }));
  EXPECT_EQ(calls, 2);
}

TEST(TestApplicationWakeSignal, WsiHintsPreserveCallbackFeedbackAndOtherObligations)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal work;
  uint64_t wsiCursor{}, feedbackCursor{}, callbackCursor{}, executionCursor{};
  int calls{};
  const auto dispatch = [&] { ++calls; };
  constexpr auto reasons = CApplicationWakeSignal::WsiFenceObservationReasons();
  work.Notify(Reason::GPU_COMPLETION);
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, wsiCursor, dispatch));
  work.Notify(Reason::FRAME_CALLBACK);
  work.Notify(Reason::PRESENTATION_FEEDBACK);
  EXPECT_TRUE(work.DispatchReasonsSince(reasons, wsiCursor, [&] {
    ++calls;
    work.Notify(Reason::FRAME_CALLBACK);
  }));
  EXPECT_EQ(wsiCursor, 3U);
  EXPECT_TRUE(work.DispatchReasonsSince(reasons, wsiCursor, dispatch));
  EXPECT_EQ(wsiCursor, 4U);
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, wsiCursor, dispatch));
  EXPECT_TRUE(work.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, feedbackCursor, [] {}));
  EXPECT_EQ(feedbackCursor, 3U);
  EXPECT_TRUE(work.DispatchExactReasonSince(Reason::FRAME_CALLBACK, callbackCursor, [] {}));
  EXPECT_EQ(callbackCursor, 4U);
  EXPECT_TRUE(work.DispatchExactReasonSince(Reason::GPU_COMPLETION, executionCursor, [] {}));
  EXPECT_EQ(executionCursor, 1U);
  work.Notify(Reason::APP_INPUT);
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, wsiCursor, dispatch));
  work.Notify(Reason::PRESENTATION_FEEDBACK);
  work.Close();
  EXPECT_FALSE(work.DispatchReasonsSince(reasons, wsiCursor, dispatch));
  EXPECT_EQ(calls, 2);
}

TEST(TestApplicationWakeSignal, QualifiedCacheLevelWaitPreservesGuiGenerationAndOtherWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::GUI_STATE, Reason::APP_INPUT, Reason::SCRIPT_WORK,
                            Reason::PRESENTATION_FEEDBACK, Reason::VIDEO_ADMISSION,
                            Reason::GPU_COMPLETION, Reason::CLOSE})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    const auto gui = signal.SnapshotGuiWork();
    const auto due = std::chrono::steady_clock::now();
    signal.Notify(Reason::PLAYER_CACHE_LEVEL);
    const auto cacheGeneration = signal.Snapshot();
    EXPECT_GT(signal.SnapshotGuiWork(), gui);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, due, false, {}).notified);
    EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, due, false, {0, 0, true}).notified);
    EXPECT_EQ(signal.ObserveExactReason(Reason::PLAYER_CACHE_LEVEL).generation, cacheGeneration);
    signal.Notify(reason);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, due, false, {0, 0, true}).notified);
    EXPECT_EQ(signal.ObserveExactReason(Reason::PLAYER_CACHE_LEVEL).generation, cacheGeneration);
  }
}

TEST(TestApplicationWakeSignal, ReadOnlyGuardAcquisitionRetainsMutationAndContentionWakes)
{
  using Admission = KODI::APPLICATION::ExternalFrameMoveAdmission;
  std::mutex guard;
  unsigned wakes = 0;
  Admission::AcquireGuard(guard, true, [&] { ++wakes; });
  guard.unlock();
  EXPECT_EQ(wakes, 0u);
  Admission::AcquireGuard(guard, false, [&] { ++wakes; });
  guard.unlock();
  EXPECT_EQ(wakes, 1u);

  std::promise<void> notified;
  auto notification = notified.get_future();
  guard.lock();
  std::thread reader([&] {
    Admission::AcquireGuard(guard, true, [&] { notified.set_value(); });
    guard.unlock();
  });
  const auto status = notification.wait_for(2s);
  guard.unlock();
  reader.join();
  EXPECT_EQ(status, std::future_status::ready);
}

TEST(TestApplicationWakeSignal, ExactVideoAdmissionContinuationPreservesAllWakeAuthorities)
{
  using Reason = ApplicationWakeReason;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  // This earlier retirement is already serviced by its ordinary owner consumer.
  signal.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  const auto retired = signal.Snapshot();
  auto hints = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(retired, 0, 0);
  signal.Notify(Reason::VIDEO_ADMISSION, 42);
  const auto returned = signal.Snapshot();
  const auto deadline = std::chrono::steady_clock::now();
  ASSERT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
  const auto admission = signal.ObserveNativeMediaVideoAdmissionContinuation(pass, returned, hints);
  ASSERT_TRUE(admission) << "EXACT_SERVICED_VIDEO_ADMISSION_MUST_SHARE_RELEASE_WAIT";
  EXPECT_EQ(*admission, returned);
  // Classification never consumes the wake. All three cursors must reach it.
  for (auto missing : {0, 1, 2})
  {
    auto partial = hints;
    partial.ReconcileVideoAdmission(missing == 0 ? retired : returned,
                                    missing == 1 ? retired : returned,
                                    missing == 2 ? retired : returned);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, partial).notified);
  }
  hints.ReconcileVideoAdmission(returned, returned, returned);
  EXPECT_FALSE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
  signal.Notify(Reason::VIDEO_ADMISSION, 43);
  EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, deadline, false, hints).notified);
  EXPECT_FALSE(signal.ObserveNativeMediaVideoAdmissionContinuation(pass, signal.Snapshot(), hints));
}

TEST(TestApplicationWakeSignal, VideoAdmissionContinuationRejectsCompetingAndRepeatedWork)
{
  using Reason = ApplicationWakeReason;
  for (const auto reason : {Reason::VIDEO_ADMISSION, Reason::GPU_COMPLETION, Reason::APP_INPUT,
                            Reason::GUI_STATE, Reason::PRESENTATION_FEEDBACK, Reason::FRAME_CALLBACK,
                            Reason::VIDEO_QUEUE_REPLENISHMENT, Reason::RENDER_MANAGER_RETIREMENT,
                            Reason::RENDER_MANAGER_MAINTENANCE, Reason::OUTPUT_ENVIRONMENT,
                            Reason::PLAYER_CACHE_LEVEL, Reason::UNSPECIFIED})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::VIDEO_ADMISSION, 42);
    const auto returned = signal.Snapshot();
    ASSERT_TRUE(signal.ObserveNativeMediaVideoAdmissionContinuation(pass, returned, {}));
    signal.Notify(reason, 43);
    EXPECT_FALSE(signal.ObserveNativeMediaVideoAdmissionContinuation(pass, returned, {}));
    EXPECT_FALSE(signal.ObserveNativeMediaVideoAdmissionContinuation(pass, signal.Snapshot(), {}));
  }
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::VIDEO_ADMISSION, 42);
  signal.Close();
  EXPECT_FALSE(signal.ObserveNativeMediaVideoAdmissionContinuation(pass, signal.Snapshot(), {}));
}

TEST(TestApplicationWakeSignal, InitialReleaseWaitReconcilesPreviouslyServicedAdmission)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  CApplicationWakeSignal signal;
  const auto pass = signal.Snapshot();
  signal.Notify(Reason::VIDEO_ADMISSION, 42);
  const auto generation = signal.Snapshot();
  const auto due = std::chrono::steady_clock::now();
  CApplicationWakeSignal::Generation configuration{}, retirement{}, preparation{};
  const auto makeHints = [&] {
    return Hints::FromServicedGenerations(retirement, 0, preparation, false, configuration);
  };
  const auto notified = [&] {
    return signal.WaitForNativeMediaUntil(pass, due, false, makeHints()).notified;
  };
  EXPECT_TRUE(notified());
  ASSERT_TRUE(signal.DispatchReasonsSince(CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION),
                                          configuration, [] {}));
  EXPECT_TRUE(notified());
  ASSERT_TRUE(signal.DispatchReasonsSince(CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION) |
                                              CApplicationWakeSignal::ReasonBit(Reason::RENDER_MANAGER_RETIREMENT),
                                          retirement, [] {}));
  EXPECT_TRUE(notified());
  ASSERT_TRUE(signal.DispatchReasonsSince(CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION) |
                                              CApplicationWakeSignal::ReasonBit(Reason::VIDEO_QUEUE_REPLENISHMENT),
                                          preparation, [] {}));
  ASSERT_EQ(configuration, generation);
  ASSERT_EQ(retirement, generation);
  ASSERT_EQ(preparation, generation);
  EXPECT_FALSE(notified()) << "INITIAL_RELEASE_WAIT_MUST_RECONCILE_SERVICED_ADMISSION";
  signal.Notify(Reason::VIDEO_ADMISSION, 43);
  EXPECT_TRUE(notified());
}

TEST(TestApplicationWakeSignal, InitialReleaseAdmissionKeepsIndependentReasonsActionable)
{
  using Reason = ApplicationWakeReason;
  using Hints = CApplicationWakeSignal::NativeMediaWaitHints;
  for (const auto reason : {Reason::APP_INPUT, Reason::GUI_STATE, Reason::GPU_COMPLETION,
                            Reason::PRESENTATION_FEEDBACK, Reason::FRAME_CALLBACK,
                            Reason::VIDEO_QUEUE_REPLENISHMENT, Reason::RENDER_MANAGER_RETIREMENT,
                            Reason::RENDER_MANAGER_MAINTENANCE, Reason::PLAYER_CACHE_LEVEL,
                            Reason::VIDEO_ADMISSION})
  {
    CApplicationWakeSignal signal;
    const auto pass = signal.Snapshot();
    signal.Notify(Reason::VIDEO_ADMISSION, 42);
    const auto generation = signal.Snapshot();
    const auto hints = Hints::FromServicedGenerations(generation, 0, generation, false, generation);
    signal.Notify(reason, 43);
    EXPECT_TRUE(signal.WaitForNativeMediaUntil(pass, std::chrono::steady_clock::now(), false, hints).notified);
  }
}


TEST(TestApplicationWakeSignal, PqSelectionAdmissionServicesExactCarriedChain)
{
  using Reason = ApplicationWakeReason;
  using Clock = std::chrono::steady_clock;
  using namespace KODI::APPLICATION;
  CApplicationWakeSignal work;
  const auto observed = work.Snapshot();
  work.Notify(Reason::FRAME_CALLBACK, 61);
  ASSERT_TRUE(work.CanContinueNativeMediaWaitAfterCallback(observed, false, {}, 61));
  CApplicationWakeSignal::NativeMediaWaitHints hints{};
  hints.servicedCallbackIdentity = 61;
  work.Notify(Reason::GPU_COMPLETION, 71);
  uint64_t execution{};
  ASSERT_TRUE(work.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
  hints.execution = execution;
  work.Notify(Reason::PRESENTATION_FEEDBACK, 91);
  uint64_t feedback{};
  ASSERT_TRUE(work.DispatchExactReasonSince(Reason::PRESENTATION_FEEDBACK, feedback, [] {}));
  hints.feedback = feedback;
  work.Notify(Reason::RENDER_MANAGER_RETIREMENT);
  uint64_t retirement = work.Snapshot();
  hints.retirement = retirement;
  const auto now = Clock::time_point{};
  const auto due = now + std::chrono::milliseconds(30);
  const std::optional<OwnerVideoSelectionWaitIdentity> identity{
      OwnerVideoSelectionWaitIdentity{nullptr, 1, 2, 3, due}};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = due;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  work.Notify(Reason::VIDEO_ADMISSION, 42);
  const auto returned = work.Snapshot();
  ASSERT_TRUE(work.WaitForNativeMediaUntil(observed, now, false, hints).notified);
  uint64_t configuration{}, preparation{};
  std::vector<int> calls;
  bool publicationPending = false;
  const char* result = nullptr;
  const auto sameSelection = [&] {
    return CanContinueOwnerSelectionAdmissionWait(
        *pass, identity, identity, now, due, true, work.Snapshot() != returned);
  };
  const auto serviced = ServiceOwnerReleaseVideoAdmission(
      work, observed, returned, hints, configuration, retirement, preparation,
      sameSelection,
      [&] { work.DispatchReasonsSince(CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION),
                                     retirement, [&] { calls.push_back(1); }); },
      [&] { calls.push_back(2); },
      [&] { work.DispatchReasonsSince(CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION),
                                     preparation, [&] {
                                       calls.push_back(3);
                                       publicationPending = true;
                                     }); return false; },
      result);
  ASSERT_TRUE(serviced) << "PQ_SELECTION_ADMISSION_MUST_SERVICE_EXACT_CARRIED_CHAIN";
  ASSERT_TRUE(publicationPending);
  const auto observe = [&] {
    return publicationPending
               ? OwnerVideoWaitObservation{{}, false, OwnerVideoRetry::NONE,
                                           OwnerCompatibilityWork::RUNTIME_LIFECYCLE}
               : OwnerVideoWaitObservation{deadlines};
  };
  ASSERT_FALSE(DescribeFeedbackFallbackSelectionWait(observe(), deadlines, now));
  ASSERT_TRUE(RequalifyOwnerSelectionAfterAdmission(
      deadlines.videoSelection, sameSelection,
      [&] {
        calls.push_back(4);
        if (CanReconcileOwnerPresentationPublicationScope(false, identity, identity))
          publicationPending = false;
      }, observe, [&] { return deadlines; }, [&] { return now; }))
      << "PQ_SELECTION_ADMISSION_MUST_RECONCILE_PUBLICATION_BEFORE_OBSERVATION";
  EXPECT_FALSE(publicationPending);
  EXPECT_EQ(calls, (std::vector<int>{1, 2, 3, 4}));
  EXPECT_EQ(serviced->admission, returned);
  EXPECT_EQ(serviced->execution, execution);
  EXPECT_EQ(serviced->feedback, feedback);
  EXPECT_EQ(serviced->servicedCallbackIdentity, 61U);
  EXPECT_FALSE(work.WaitForNativeMediaUntil(observed, now, false, *serviced).notified);
  work.Notify(Reason::VIDEO_ADMISSION, 43);
  EXPECT_TRUE(work.WaitForNativeMediaUntil(observed, now, false, *serviced).notified);
  EXPECT_FALSE(work.ObserveNativeMediaVideoAdmissionContinuation(observed, work.Snapshot(), *serviced));
}

TEST(TestApplicationWakeSignal, PqSelectionAdmissionRejectsChangedWitnessAndCompetingWork)
{
  using namespace KODI::APPLICATION;
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::time_point{};
  const auto due = now + std::chrono::milliseconds(30);
  const std::optional<OwnerVideoSelectionWaitIdentity> identity{
      OwnerVideoSelectionWaitIdentity{nullptr, 1, 2, 3, due}};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = due;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, identity, now, due, true, false));
  auto replacement = identity;
  ++replacement->observationGeneration;
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, replacement, now, due, true, false));
  replacement = identity;
  ++replacement->runtimeGeneration;
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, replacement, now, due, true, false));
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, std::nullopt, now, due, true, false));
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, identity, due, due, true, false));
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, identity, now, due + std::chrono::milliseconds(1), true, false));
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, identity, now, due, false, false));
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(*pass, identity, identity, now, due, true, true));
  auto changed = *pass;
  changed.ownerExecutionBlocked = true;
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(changed, identity, identity, now, due, true, false));
  changed = *pass;
  changed.frameCallbackPending = true;
  EXPECT_FALSE(CanContinueOwnerSelectionAdmissionWait(changed, identity, identity, now, due, true, false));
}

TEST(TestApplicationWakeSignal, PqSelectionAdmissionPublicationReconciliationRejectsUnresolvedAuthority)
{
  using namespace KODI::APPLICATION;
  using Reason = ApplicationWakeReason;
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::time_point{};
  const auto due = now + 30ms;
  const std::optional<OwnerVideoSelectionWaitIdentity> identity{
      OwnerVideoSelectionWaitIdentity{nullptr, 1, 2, 3, due}};
  EXPECT_TRUE(CanReconcileOwnerPresentationPublicationScope(true, std::nullopt, std::nullopt));
  EXPECT_FALSE(CanReconcileOwnerPresentationPublicationScope(false, std::nullopt, std::nullopt));
  EXPECT_FALSE(CanReconcileOwnerPresentationPublicationScope(true, identity, identity));
  EXPECT_FALSE(CanReconcileOwnerPresentationPublicationScope(false, identity, std::nullopt));
  auto replacement = identity;
  ++replacement->observationGeneration;
  EXPECT_FALSE(CanReconcileOwnerPresentationPublicationScope(false, identity, replacement));
  EXPECT_TRUE(CanReconcileOwnerPresentationPublicationScope(false, identity, identity));

  for (int interrupt = 0; interrupt < 8; ++interrupt)
  {
    SCOPED_TRACE(interrupt);
    CApplicationWakeSignal work;
    work.Notify(Reason::VIDEO_ADMISSION, 42);
    const auto returned = work.Snapshot();
    auto currentIdentity = identity;
    auto currentTime = now;
    OwnerPresentationDeadlines deadlines;
    deadlines.videoSelection = due;
    const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
    ASSERT_TRUE(pass);
    bool pending = true;
    bool quiet = true;
    int reconciliations = 0;
    int observations = 0;
    if (interrupt == 0)
      currentIdentity = replacement;
    const auto sameSelection = [&] {
      return CanContinueOwnerSelectionAdmissionWait(
          *pass, identity, currentIdentity, currentTime, due, quiet, work.Snapshot() != returned);
    };
    EXPECT_FALSE(RequalifyOwnerSelectionAfterAdmission(
        std::optional{due}, sameSelection,
        [&] {
          ++reconciliations;
          pending = interrupt == 1; // Refused or racing mailbox claim.
          if (interrupt == 2)
            currentIdentity = replacement;
          if (interrupt == 3)
            work.Notify(Reason::VIDEO_ADMISSION, 43);
          if (interrupt == 4)
            currentTime = due;
          if (interrupt == 5)
            quiet = false;
        },
        [&] {
          ++observations;
          if (interrupt == 6)
            deadlines.presentationRelease = due;
          if (interrupt == 7)
            currentIdentity = replacement;
          return pending ? OwnerVideoWaitObservation{{}, false, OwnerVideoRetry::NONE,
                                                     OwnerCompatibilityWork::RUNTIME_LIFECYCLE}
                         : OwnerVideoWaitObservation{deadlines};
        }, [&] { return deadlines; }, [&] { return currentTime; }));
    EXPECT_EQ(reconciliations, interrupt == 0 ? 0 : 1);
    EXPECT_EQ(observations, interrupt == 1 || interrupt >= 6 ? 1 : 0);
    if (interrupt == 3)
      EXPECT_GT(work.Snapshot(), returned);
  }
}

TEST(TestApplicationWakeSignal, PqSelectionQueueTailRequiresExactRequalifiedDeadline)
{
  using Reason = ApplicationWakeReason;
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::time_point{};
  const auto due = now + 30ms;
  const std::optional<OwnerVideoSelectionWaitIdentity> exact{
      OwnerVideoSelectionWaitIdentity{nullptr, 1, 2, 3, due}};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = due;
  const OwnerVideoWaitObservation observed{deadlines};
  const auto qualified = CanShareOwnerPqSelectionQueueTail(exact, exact, observed, due, now);
  ASSERT_TRUE(qualified) << "PQ_QUEUE_TAIL_REQUIRES_EXACT_REQUALIFICATION";
  auto replacement = exact;
  ++replacement->observationGeneration;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, replacement, observed, due, now));
  replacement = exact;
  ++replacement->runtimeGeneration;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, replacement, observed, due, now));
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, std::nullopt, observed, due, now));
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, observed, std::nullopt, now));
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, observed, due + 1ms, now));
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, observed, due, due));
  auto blocked = observed;
  blocked.deadlines.presentationRelease = due;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, blocked, due, now));
  blocked = observed;
  blocked.retry = OwnerVideoRetry::SELECTION;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, blocked, due, now));
  blocked = observed;
  blocked.producerIdle = true;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, blocked, due, now));
  blocked = observed;
  blocked.compatibilityWork = OwnerCompatibilityWork::RUNTIME_LIFECYCLE;
  EXPECT_FALSE(CanShareOwnerPqSelectionQueueTail(exact, exact, blocked, due, now));
  for (const auto reason : {Reason::VIDEO_ADMISSION, Reason::GPU_COMPLETION,
                            Reason::OUTPUT_SHADOW_MAILBOX, Reason::RENDER_MANAGER_RETIREMENT,
                            Reason::PRESENTATION_FEEDBACK, Reason::APP_INPUT,
                            Reason::OUTPUT_ENVIRONMENT})
  {
    CApplicationWakeSignal work;
    const auto pass = work.Snapshot();
    const auto deadline = Clock::now();
    work.Notify(Reason::VIDEO_QUEUE_REPLENISHMENT);
    EXPECT_FALSE(work.WaitForNativeMediaUntil(pass, deadline, qualified, {}).notified);
    work.Notify(reason);
    EXPECT_TRUE(work.WaitForNativeMediaUntil(pass, deadline, qualified, {}).notified);
    CApplicationWakeSignal::Generation tail{};
    EXPECT_TRUE(work.DispatchExactReasonSince(Reason::VIDEO_QUEUE_REPLENISHMENT, tail, [] {}));
  }
}

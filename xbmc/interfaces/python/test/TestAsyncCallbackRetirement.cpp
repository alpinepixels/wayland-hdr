/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "interfaces/legacy/CallbackHandler.h"
#include "interfaces/legacy/AddonCallback.h"
#include "interfaces/legacy/ModuleXbmc.h"
#include "interfaces/legacy/Monitor.h"
#include "interfaces/python/LanguageHook.h"

#include <atomic>
#include <barrier>
#include <chrono>
#include <limits>
#include <thread>

#include <cstdio>
#include <cstdlib>

#include <gtest/gtest.h>

#if GTEST_HAS_DEATH_TEST && defined(TARGET_LINUX)
#include <unistd.h>
#endif

namespace
{
using XBMCAddon::AddonClass;
using XBMCAddon::Callback;
using XBMCAddon::RetardedAsyncCallbackHandler;

// Exercise the native waiting methods without a Python runtime or global
// callback registrations. Each delayed boundary corresponds to the language
// hook's release/reacquire pair in Python.
class WaitProbeHook final : public XBMCAddon::LanguageHook
{
public:
  void DelayedCallOpen() override
  {
    EXPECT_EQ(depth, 0);
    ++depth;
    ++opens;
  }

  void DelayedCallClose() override
  {
    EXPECT_EQ(depth, 1);
    --depth;
    ++closes;
  }

  void MakePendingCalls() override
  {
    EXPECT_EQ(depth, 0);
    ++callbacks;
    if (abortOnCallback)
      abortOnCallback->AbortNotify();
  }

  void RegisterPlayerCallback(IPlayerCallback*) override {}
  void UnregisterPlayerCallback(IPlayerCallback*) override {}
  void RegisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}
  void UnregisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}
  bool WaitForEvent(CEvent&, unsigned int) override { return false; }

  void ResetCounts() { opens = closes = callbacks = 0; }

  unsigned int opens{0};
  unsigned int closes{0};
  unsigned int callbacks{0};
  int depth{0};
  XBMCAddon::xbmc::Monitor* abortOnCallback{nullptr};
};

TEST(TestPythonWait, SleepDoesNotSpinAtDeadline)
{
  using namespace std::chrono_literals;
  AddonClass::Ref<WaitProbeHook> hook(new WaitProbeHook);
  XBMCAddon::SetLanguageHookGuard guard(hook.get());
  XBMCAddon::xbmc::sleep(0);
  EXPECT_EQ(hook->opens, 0u);
  for (int i = 0; i < 12; ++i)
  {
    hook->ResetCounts();
    const auto start = std::chrono::steady_clock::now();
    XBMCAddon::xbmc::sleep(5);
    EXPECT_GE(std::chrono::steady_clock::now() - start, 5ms);
    EXPECT_LE(hook->opens, 2u);
    EXPECT_EQ(hook->opens, hook->closes);
    EXPECT_EQ(hook->closes, hook->callbacks);
  }
}

TEST(TestPythonWait, MonitorDoesNotSpinAtDeadline)
{
  using namespace std::chrono_literals;
  AddonClass::Ref<WaitProbeHook> hook(new WaitProbeHook);
  XBMCAddon::SetLanguageHookGuard guard(hook.get());
  AddonClass::Ref<XBMCAddon::xbmc::Monitor> monitor(new XBMCAddon::xbmc::Monitor);
  for (int i = 0; i < 12; ++i)
  {
    hook->ResetCounts();
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(monitor->waitForAbort(0.005));
    EXPECT_GE(std::chrono::steady_clock::now() - start, 5ms);
    EXPECT_LE(hook->opens, 2u);
    EXPECT_EQ(hook->opens, hook->closes);
    EXPECT_EQ(hook->closes, hook->callbacks);
  }
}

TEST(TestPythonWait, MonitorServicesCallbacksBeforeDeadline)
{
  AddonClass::Ref<WaitProbeHook> hook(new WaitProbeHook);
  XBMCAddon::SetLanguageHookGuard guard(hook.get());
  AddonClass::Ref<XBMCAddon::xbmc::Monitor> monitor(new XBMCAddon::xbmc::Monitor);
  hook->abortOnCallback = monitor.get();
  EXPECT_TRUE(monitor->waitForAbort(2.0));
  hook->abortOnCallback = nullptr;
  EXPECT_EQ(hook->callbacks, 1u);
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->opens, hook->closes);
  EXPECT_TRUE(monitor->abortRequested());
  // An already signaled abort must also satisfy an infinite wait.
  EXPECT_TRUE(monitor->waitForAbort(-1));
  EXPECT_EQ(hook->callbacks, 1u);
}

TEST(TestPythonWait, MonitorExtremeTimeoutsRemainAbortable)
{
  using namespace std::chrono_literals;
  AddonClass::Ref<WaitProbeHook> hook(new WaitProbeHook);
  for (const double timeout : {-1.0, 0.0, std::numeric_limits<double>::max(),
                               std::numeric_limits<double>::infinity()})
  {
    // AddonClass consumes the prepared thread-local hook at construction.
    XBMCAddon::SetLanguageHookGuard guard(hook.get());
    AddonClass::Ref<XBMCAddon::xbmc::Monitor> monitor(new XBMCAddon::xbmc::Monitor);
    hook->abortOnCallback = monitor.get();
    hook->ResetCounts();
    CEvent completed{true};
    std::atomic_bool watchdogAborted{false};
    std::thread watchdog([&] {
      if (!completed.Wait(2s))
      {
        watchdogAborted = true;
        monitor->AbortNotify();
      }
    });
    EXPECT_TRUE(monitor->waitForAbort(timeout));
    completed.Set();
    watchdog.join();
    EXPECT_FALSE(watchdogAborted) << timeout;
    EXPECT_TRUE(monitor->abortRequested());
    EXPECT_EQ(hook->callbacks, 1u);
    EXPECT_EQ(hook->opens, hook->closes);
    hook->abortOnCallback = nullptr;
  }
  XBMCAddon::SetLanguageHookGuard guard(hook.get());
  AddonClass::Ref<XBMCAddon::xbmc::Monitor> monitor(new XBMCAddon::xbmc::Monitor);
  EXPECT_FALSE(monitor->waitForAbort(std::numeric_limits<double>::quiet_NaN()));
}

TEST(TestPythonWait, MonitorAbortWakesBlockedWait)
{
  using namespace std::chrono_literals;
  AddonClass::Ref<WaitProbeHook> hook(new WaitProbeHook);
  XBMCAddon::SetLanguageHookGuard guard(hook.get());
  AddonClass::Ref<XBMCAddon::xbmc::Monitor> monitor(new XBMCAddon::xbmc::Monitor);
  std::thread notifier([&monitor] {
    std::this_thread::sleep_for(5ms);
    monitor->AbortNotify();
  });
  const bool aborted = monitor->waitForAbort(2.0);
  notifier.join();
  EXPECT_TRUE(aborted);
  EXPECT_TRUE(monitor->abortRequested());
  EXPECT_EQ(hook->opens, hook->closes);
}

struct RetirementCounts
{
  int handlers{0};
  int callbacks{0};
  int executed{0};
};

class ProbeHandler final : public RetardedAsyncCallbackHandler
{
public:
  ProbeHandler(void* group,
               RetirementCounts& counts,
               bool ready = false)
    : m_group(group),
      m_counts(counts),
      m_ready(ready)
  {
  }

  ~ProbeHandler() override
  {
    ++m_counts.handlers;
  }

  AddonClass::Ref<AddonClass> AcquireCallbackTarget(AddonClass* obj) override
  {
    return m_ready ? AddonClass::Ref<AddonClass>(obj)
                   : AddonClass::Ref<AddonClass>();
  }

  bool shouldRemoveCallback(AddonClass*, void* data) override
  {
    return data == m_group;
  }

private:
  void* m_group;
  RetirementCounts& m_counts;
  bool m_ready;
};

class ProbeCallback final : public Callback
{
public:
  ProbeCallback(AddonClass* target,
                RetirementCounts& counts,
                void* retireGroup = nullptr,
                bool reportExit = false)
    : Callback(target),
      m_target(target),
      m_counts(counts),
      m_retireGroup(retireGroup),
      m_reportExit(reportExit)
  {
  }

  ~ProbeCallback() override
  {
    ++m_counts.callbacks;

    // Exercise legitimate re-entrant queue cleanup after a
    // removed message reaches its final reference release.
    if (m_retireGroup)
      RetardedAsyncCallbackHandler::clearPendingCalls(
          m_retireGroup);

    if (m_reportExit &&
        m_counts.callbacks == 8 &&
        m_counts.handlers == 8)
    {
      std::fputs("all callback messages retired\n", stderr);
      std::fflush(stderr);
    }
  }

  void executeCallback() override
  {
    ++m_counts.executed;
  }

private:
  // Test-only ownership: keep the target alive independently
  // of the production weak callback target contract.
  AddonClass::Ref<AddonClass> m_target;
  RetirementCounts& m_counts;
  void* m_retireGroup;
  bool m_reportExit;
};

TEST(TestAsyncCallbackRetirement, ExplicitCancellationReleasesOwnedReferences)
{
  int group = 0;
  RetirementCounts counts;

  AddonClass::Ref<AddonClass> target(new AddonClass);

  AddonClass::Ref<ProbeHandler> handler(
      new ProbeHandler(&group, counts));

  for (int i = 0; i < 8; ++i)
    handler->invokeCallback(
        new ProbeCallback(target.get(), counts));

  handler.reset();

  EXPECT_EQ(counts.handlers, 0);
  EXPECT_EQ(counts.callbacks, 0);

  RetardedAsyncCallbackHandler::clearPendingCalls(&group);

  EXPECT_EQ(counts.handlers, 1);
  EXPECT_EQ(counts.callbacks, 8);
  EXPECT_EQ(counts.executed, 0);

  // Repeated cleanup must be harmless.
  RetardedAsyncCallbackHandler::clearPendingCalls(&group);

  EXPECT_EQ(counts.handlers, 1);
  EXPECT_EQ(counts.callbacks, 8);
}

TEST(TestAsyncCallbackRetirement, CancellationDetachesBeforeDestructorReentry)
{
  int groupA = 0;
  int groupB = 0;
  int groupC = 0;

  RetirementCounts countsA;
  RetirementCounts countsB;
  RetirementCounts countsC;

  AddonClass::Ref<AddonClass> target(new AddonClass);

  AddonClass::Ref<ProbeHandler> handlerA(
      new ProbeHandler(&groupA, countsA));

  AddonClass::Ref<ProbeHandler> handlerB(
      new ProbeHandler(&groupB, countsB));

  AddonClass::Ref<ProbeHandler> handlerC(
      new ProbeHandler(&groupC, countsC));

  // Interleave the three groups in the same global queue.
  for (int i = 0; i < 8; ++i)
  {
    handlerA->invokeCallback(
        new ProbeCallback(target.get(), countsA, &groupB));

    handlerB->invokeCallback(
        new ProbeCallback(target.get(), countsB));

    handlerC->invokeCallback(
        new ProbeCallback(target.get(), countsC));
  }

  handlerA.reset();
  handlerB.reset();
  handlerC.reset();

  // Destruction of A's callbacks requests retirement of B.
  // This must not invalidate A's original queue traversal.
  RetardedAsyncCallbackHandler::clearPendingCalls(&groupA);

  EXPECT_EQ(countsA.handlers, 1);
  EXPECT_EQ(countsA.callbacks, 8);

  EXPECT_EQ(countsB.handlers, 1);
  EXPECT_EQ(countsB.callbacks, 8);

  // Unrelated messages must remain queued.
  EXPECT_EQ(countsC.handlers, 0);
  EXPECT_EQ(countsC.callbacks, 0);

  RetardedAsyncCallbackHandler::clearPendingCalls(&groupC);

  EXPECT_EQ(countsC.handlers, 1);
  EXPECT_EQ(countsC.callbacks, 8);

  EXPECT_EQ(countsA.executed, 0);
  EXPECT_EQ(countsB.executed, 0);
  EXPECT_EQ(countsC.executed, 0);
}

TEST(TestAsyncCallbackRetirement, ExecutedMessagesReleaseOwnedReferences)
{
  int group = 0;
  RetirementCounts counts;

  AddonClass::Ref<AddonClass> target(new AddonClass);

  AddonClass::Ref<ProbeHandler> handler(
      new ProbeHandler(&group, counts, true));

  for (int i = 0; i < 8; ++i)
    handler->invokeCallback(
        new ProbeCallback(target.get(), counts));

  handler.reset();

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(counts.handlers, 1);
  EXPECT_EQ(counts.callbacks, 8);
  EXPECT_EQ(counts.executed, 8);

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(counts.executed, 8);

  RetardedAsyncCallbackHandler::clearPendingCalls(&group);
}


using XBMCAddon::AddonCallback;
using XBMCAddon::CallbackHandler;
using XBMCAddon::SetLanguageHookGuard;
using XBMCAddon::Python::PythonLanguageHook;

class RegistryProbeHandler final : public RetardedAsyncCallbackHandler
{
public:
  explicit RegistryProbeHandler(PythonLanguageHook& hook) : m_hook(&hook)
  {
  }

  AddonClass::Ref<AddonClass> AcquireCallbackTarget(AddonClass* obj) override
  {
    return m_hook->AcquireRegisteredCallbackTarget(obj, this);
  }

  bool IsCallbackAdmissionOpen() const override
  {
    return m_hook->IsCallbackAdmissionOpen();
  }

  bool BelongsToCallbackOwner(const void* owner) const override
  {
    return owner == m_hook.get();
  }

  bool shouldRemoveCallback(AddonClass*, void* data) override
  {
    return data == m_hook.get();
  }

private:
  AddonClass::Ref<PythonLanguageHook> m_hook;
};

class RegistryProbeHook final : public PythonLanguageHook
{
public:
  explicit RegistryProbeHook(PyInterpreterState* identity)
    : PythonLanguageHook(identity)
  {
  }

  CallbackHandler* GetCallbackHandler() override
  {
    return new RegistryProbeHandler(*this);
  }
};

class RegistryProbeTarget final : public AddonCallback
{
public:
  explicit RegistryProbeTarget(int& retired) : m_retired(retired)
  {
  }

  ~RegistryProbeTarget() override
  {
    ++m_retired;
  }

  CallbackHandler* Handler() const
  {
    return handler.get();
  }

private:
  int& m_retired;
};

// Unlike the original retirement fixture, this callback
// deliberately does not own its target.
class WeakRegistryCallback final : public Callback
{
public:
  WeakRegistryCallback(AddonClass* obj, int& executed)
    : Callback(obj), m_executed(executed)
  {
  }

  void executeCallback() override
  {
    ++m_executed;
  }

private:
  int& m_executed;
};

class ScopedHookProbe final : public PythonLanguageHook
{
public:
  ScopedHookProbe(PyInterpreterState* identity, int& retired)
    : PythonLanguageHook(identity), m_retired(retired)
  {
  }

  ~ScopedHookProbe() override
  {
    ++m_retired;
  }

private:
  int& m_retired;
};

TEST(TestAsyncCallbackRetirement, NestedLanguageHookScopesRestoreAndRetire)
{
  using XBMCAddon::LanguageHook;

  ASSERT_EQ(LanguageHook::GetLanguageHook(), nullptr);

  int firstIdentity = 0;
  int secondIdentity = 0;
  int firstRetired = 0;
  int secondRetired = 0;

  AddonClass::Ref<ScopedHookProbe> first(
      new ScopedHookProbe(
          reinterpret_cast<PyInterpreterState*>(&firstIdentity),
          firstRetired));

  AddonClass::Ref<ScopedHookProbe> second(
      new ScopedHookProbe(
          reinterpret_cast<PyInterpreterState*>(&secondIdentity),
          secondRetired));

  // Replacement must release the previous slot reference,
  // even if the incoming pointer equals the old pointer.
  LanguageHook::SetLanguageHook(first.get());
  LanguageHook::SetLanguageHook(first.get());
  LanguageHook::SetLanguageHook(second.get());
  LanguageHook::ClearLanguageHook();

  EXPECT_EQ(LanguageHook::GetLanguageHook(), nullptr);

  {
    SetLanguageHookGuard outer(first.get());
    EXPECT_EQ(LanguageHook::GetLanguageHook(), first.get());

    {
      SetLanguageHookGuard same(first.get());
      EXPECT_EQ(LanguageHook::GetLanguageHook(), first.get());
    }

    EXPECT_EQ(LanguageHook::GetLanguageHook(), first.get());

    {
      SetLanguageHookGuard inner(second.get());
      EXPECT_EQ(LanguageHook::GetLanguageHook(), second.get());

      // Native AddonClass construction deliberately
      // consumes the active hook from the TLS slot.
      AddonClass::Ref<AddonClass> object(new AddonClass);

      EXPECT_EQ(object->GetLanguageHook(), second.get());
      EXPECT_EQ(LanguageHook::GetLanguageHook(), nullptr);
    }

    EXPECT_EQ(LanguageHook::GetLanguageHook(), first.get());

    {
      SetLanguageHookGuard empty(nullptr);
      EXPECT_EQ(LanguageHook::GetLanguageHook(), nullptr);
    }

    EXPECT_EQ(LanguageHook::GetLanguageHook(), first.get());
  }

  EXPECT_EQ(LanguageHook::GetLanguageHook(), nullptr);

  first.reset();
  second.reset();

  EXPECT_EQ(firstRetired, 1);
  EXPECT_EQ(secondRetired, 1);
}

TEST(TestAsyncCallbackRetirement, RegisteredTargetPinSurvivesRemoval)
{
  int identity = 0;
  int retired = 0;

  AddonClass::Ref<RegistryProbeHook> hook(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  AddonClass::Ref<RegistryProbeTarget> target;
  {
    SetLanguageHookGuard guard(hook.get());
    target = new RegistryProbeTarget(retired);
  }

  hook->RegisterAddonClassInstance(target.get());

  auto* raw = target.get();
  auto* handler = target->Handler();

  // A second owning wrapper registers the same native object.
  hook->RegisterAddonClassInstance(raw);

  // Removing one registration must not retire the target.
  hook->UnregisterAddonClassInstance(raw);

  EXPECT_TRUE(hook->HasRegisteredAddonClassInstance(raw));

  EXPECT_EQ(
      hook->AcquireRegisteredCallbackTarget(raw, handler).get(),
      raw);

  auto pin = hook->AcquireRegisteredCallbackTarget(raw, handler);
  EXPECT_EQ(pin.get(), raw);

  target.reset();

  // The final registration retires registry ownership.
  hook->UnregisterAddonClassInstance(raw);

  EXPECT_FALSE(hook->HasRegisteredAddonClassInstance(raw));

  // Repeated removal must not release another reference.
  // The independently acquired callback pin remains alive.
  hook->UnregisterAddonClassInstance(raw);

  EXPECT_EQ(retired, 0);

  // The existing pin survives removal, but registration
  // removal must prevent any new ownership acquisition.
  if (pin.isNotNull())
  {
    EXPECT_TRUE(
        hook->AcquireRegisteredCallbackTarget(raw, handler).isNull());
  }

  pin.reset();
  EXPECT_EQ(retired, 1);
}

TEST(TestAsyncCallbackRetirement, RejectsMismatchedCallbackHandler)
{
  int identity = 0;
  int retired = 0;

  AddonClass::Ref<RegistryProbeHook> hook(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  AddonClass::Ref<RegistryProbeTarget> target;
  {
    SetLanguageHookGuard guard(hook.get());
    target = new RegistryProbeTarget(retired);
  }

  hook->RegisterAddonClassInstance(target.get());

  AddonClass::Ref<RegistryProbeHandler> unrelated(
      new RegistryProbeHandler(*hook.get()));

  EXPECT_TRUE(
      hook->AcquireRegisteredCallbackTarget(
          target.get(), unrelated.get()).isNull());

  EXPECT_EQ(
      hook->AcquireRegisteredCallbackTarget(
          target.get(), target->Handler()).get(),
      target.get());

  hook->UnregisterAddonClassInstance(target.get());
  target.reset();

  EXPECT_EQ(retired, 1);
}

TEST(TestAsyncCallbackRetirement, ExpiredWeakTargetDoesNotExecute)
{
  int identity = 0;
  int retired = 0;
  int executed = 0;

  AddonClass::Ref<RegistryProbeHook> hook(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  AddonClass::Ref<RegistryProbeTarget> target;
  {
    SetLanguageHookGuard guard(hook.get());
    target = new RegistryProbeTarget(retired);
  }

  hook->RegisterAddonClassInstance(target.get());

  // Verify positive execution before exercising cancellation.
  target->invokeCallback(
      new WeakRegistryCallback(target.get(), executed));

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(executed, 1);

  target->invokeCallback(
      new WeakRegistryCallback(target.get(), executed));

  hook->UnregisterAddonClassInstance(target.get());
  target.reset();

  // Queued callback ownership must not keep the target alive.
  EXPECT_EQ(retired, 1);

  RetardedAsyncCallbackHandler::makePendingCalls();

  // The expired target cannot be acquired or executed.
  EXPECT_EQ(executed, 1);

  RetardedAsyncCallbackHandler::clearPendingCalls(hook.get());
}

TEST(TestAsyncCallbackRetirement, RegistryTraversalDuringConcurrentRetirement)
{
  int anchorIdentity = 0;
  int transientIdentity = 0;

  AddonClass::Ref<RegistryProbeHook> anchor(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&anchorIdentity)));

  AddonClass::Ref<RegistryProbeHook> transient(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&transientIdentity)));

  AddonClass::Ref<AddonClass> target(new AddonClass);

  anchor->RegisterMe();
  anchor->RegisterAddonClassInstance(target.get());

  std::atomic<bool> missing{false};
  std::barrier<> start(2);

  std::thread reader([&]
  {
    start.arrive_and_wait();

    for (int i = 0; i < 4000; ++i)
    {
      if (!PythonLanguageHook::IsAddonClassInstanceRegistered(target.get()))
        missing.store(true);
    }
  });

  start.arrive_and_wait();

  for (int i = 0; i < 4000; ++i)
  {
    transient->RegisterMe();
    transient->UnregisterMe();
  }

  reader.join();

  EXPECT_FALSE(missing.load());

  anchor->UnregisterAddonClassInstance(target.get());
  anchor->UnregisterMe();

  EXPECT_FALSE(
      PythonLanguageHook::IsAddonClassInstanceRegistered(target.get()));
}


struct AdmissionCounts
{
  std::atomic<int> retired{0};
  std::atomic<int> executed{0};
};

class AdmissionProbeCallback final : public Callback
{
public:
  AdmissionProbeCallback(AddonClass* target, AdmissionCounts& counts)
    : Callback(target), m_counts(counts)
  {
  }

  ~AdmissionProbeCallback() override
  {
    ++m_counts.retired;
  }

  void executeCallback() override
  {
    ++m_counts.executed;
  }

private:
  AdmissionCounts& m_counts;
};

AddonClass::Ref<RegistryProbeTarget> MakeRegistryTarget(
    RegistryProbeHook& hook, int& retired)
{
  SetLanguageHookGuard guard(&hook);
  return AddonClass::Ref<RegistryProbeTarget>(
      new RegistryProbeTarget(retired));
}

TEST(TestAsyncCallbackRetirement, RetirementRejectsLateCallbacksAndPreservesCleanup)
{
  int identity = 0;
  int retired = 0;
  int lateRetired = 0;
  AdmissionCounts counts;

  AddonClass::Ref<RegistryProbeHook> hook(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  hook->RegisterMe();

  auto target = MakeRegistryTarget(*hook.get(), retired);
  hook->RegisterAddonClassInstance(target.get());

  EXPECT_TRUE(hook->IsCallbackAdmissionOpen());

  // Positive dispatch control.
  target->invokeCallback(
      new AdmissionProbeCallback(target.get(), counts));

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(counts.executed.load(), 1);
  EXPECT_EQ(counts.retired.load(), 1);

  // Pending work must retire without executing.
  target->invokeCallback(
      new AdmissionProbeCallback(target.get(), counts));

  hook->CloseCallbackAdmission();

  EXPECT_FALSE(hook->IsCallbackAdmissionOpen());
  EXPECT_EQ(counts.executed.load(), 1);
  EXPECT_EQ(counts.retired.load(), 2);

  // Admission closure must not unregister the language hook
  // or interfere with its existing object ownership.
  EXPECT_EQ(
      PythonLanguageHook::GetIfExists(
          reinterpret_cast<PyInterpreterState*>(&identity)).get(),
      hook.get());

  EXPECT_TRUE(
      hook->HasRegisteredAddonClassInstance(target.get()));

  EXPECT_TRUE(
      hook->AcquireRegisteredCallbackTarget(
          target.get(), target->Handler()).isNull());

  // Late publication must immediately release its message.
  target->invokeCallback(
      new AdmissionProbeCallback(target.get(), counts));

  EXPECT_EQ(counts.retired.load(), 3);

  // Finalizer-created objects must still be able to register
  // and unregister, but cannot establish callback eligibility.
  auto late = MakeRegistryTarget(*hook.get(), lateRetired);
  hook->RegisterAddonClassInstance(late.get());

  EXPECT_TRUE(
      hook->HasRegisteredAddonClassInstance(late.get()));

  late->invokeCallback(
      new AdmissionProbeCallback(late.get(), counts));

  EXPECT_EQ(counts.retired.load(), 4);

  hook->UnregisterAddonClassInstance(late.get());
  late.reset();

  EXPECT_EQ(lateRetired, 1);

  // Repeated retirement cannot reopen admission.
  hook->CloseCallbackAdmission();
  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_FALSE(hook->IsCallbackAdmissionOpen());
  EXPECT_EQ(counts.executed.load(), 1);
  EXPECT_EQ(counts.retired.load(), 4);

  hook->UnregisterAddonClassInstance(target.get());
  target.reset();

  EXPECT_EQ(retired, 1);

  hook->UnregisterMe();
}

TEST(TestAsyncCallbackRetirement, RetirementIsScopedToHookIdentity)
{
  int identity = 0;
  int retiredA = 0;
  int retiredB = 0;

  AdmissionCounts countsA;
  AdmissionCounts countsB;

  // Both hooks deliberately carry the same opaque interpreter
  // address. Retirement must use hook identity, not that address.
  AddonClass::Ref<RegistryProbeHook> hookA(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  AddonClass::Ref<RegistryProbeHook> hookB(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  auto targetA = MakeRegistryTarget(*hookA.get(), retiredA);
  auto targetB = MakeRegistryTarget(*hookB.get(), retiredB);

  hookA->RegisterAddonClassInstance(targetA.get());
  hookB->RegisterAddonClassInstance(targetB.get());

  targetA->invokeCallback(
      new AdmissionProbeCallback(targetA.get(), countsA));

  targetB->invokeCallback(
      new AdmissionProbeCallback(targetB.get(), countsB));

  hookA->CloseCallbackAdmission();

  EXPECT_EQ(countsA.retired.load(), 1);
  EXPECT_EQ(countsB.retired.load(), 0);

  EXPECT_FALSE(hookA->IsCallbackAdmissionOpen());
  EXPECT_TRUE(hookB->IsCallbackAdmissionOpen());

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(countsA.executed.load(), 0);
  EXPECT_EQ(countsB.executed.load(), 1);
  EXPECT_EQ(countsB.retired.load(), 1);

  targetA->invokeCallback(
      new AdmissionProbeCallback(targetA.get(), countsA));

  targetB->invokeCallback(
      new AdmissionProbeCallback(targetB.get(), countsB));

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(countsA.retired.load(), 2);
  EXPECT_EQ(countsA.executed.load(), 0);
  EXPECT_EQ(countsB.retired.load(), 2);
  EXPECT_EQ(countsB.executed.load(), 2);

  hookA->CloseCallbackAdmission();
  hookB->CloseCallbackAdmission();

  hookA->UnregisterAddonClassInstance(targetA.get());
  hookB->UnregisterAddonClassInstance(targetB.get());

  targetA.reset();
  targetB.reset();

  EXPECT_EQ(retiredA, 1);
  EXPECT_EQ(retiredB, 1);
}

TEST(TestAsyncCallbackRetirement, ConcurrentPublicationSettlesAtRetirement)
{
  int identity = 0;
  int retired = 0;
  AdmissionCounts counts;

  AddonClass::Ref<RegistryProbeHook> hook(
      new RegistryProbeHook(
          reinterpret_cast<PyInterpreterState*>(&identity)));

  auto target = MakeRegistryTarget(*hook.get(), retired);
  hook->RegisterAddonClassInstance(target.get());

  std::barrier<> ready(2);
  std::barrier<> closed(2);

  constexpr int before = 64;
  constexpr int racing = 2048;
  constexpr int after = 64;
  constexpr int total = before + racing + after;

  std::thread publisher([&]
  {
    for (int i = 0; i < before; ++i)
      target->invokeCallback(
          new AdmissionProbeCallback(target.get(), counts));

    ready.arrive_and_wait();

    for (int i = 0; i < racing; ++i)
      target->invokeCallback(
          new AdmissionProbeCallback(target.get(), counts));

    closed.arrive_and_wait();

    for (int i = 0; i < after; ++i)
      target->invokeCallback(
          new AdmissionProbeCallback(target.get(), counts));
  });

  // At least 'before' publications are pending when retirement
  // begins. The middle batch races with admission closure.
  ready.arrive_and_wait();

  hook->CloseCallbackAdmission();

  // The final batch is guaranteed to occur after closure.
  closed.arrive_and_wait();

  publisher.join();

  EXPECT_FALSE(hook->IsCallbackAdmissionOpen());

  // Verify settlement BEFORE any additional cleanup.
  EXPECT_EQ(counts.retired.load(), total);
  EXPECT_EQ(counts.executed.load(), 0);

  RetardedAsyncCallbackHandler::makePendingCalls();

  EXPECT_EQ(counts.retired.load(), total);
  EXPECT_EQ(counts.executed.load(), 0);

  hook->CloseCallbackAdmission();
  hook->UnregisterAddonClassInstance(target.get());

  target.reset();

  EXPECT_EQ(retired, 1);
}

#if GTEST_HAS_DEATH_TEST && defined(TARGET_LINUX)

TEST(TestAsyncCallbackRetirement, PendingMessagesAtProcessExit)
{
  EXPECT_EXIT(
      {
        // Enter a fresh process without initializing Kodi's
        // global Google Test environment.
        execl("/proc/self/exe", "kodi-test",
              "--callback-retirement-test-child",
              static_cast<char*>(nullptr));

        std::perror("callback retirement child exec");
        _exit(127);
      },
      ::testing::ExitedWithCode(EXIT_SUCCESS),
      "all callback messages retired");
}

#endif
} // namespace

#if GTEST_HAS_DEATH_TEST && defined(TARGET_LINUX)

// Called before initialization of Kodi's global test environment.
// Returning from main exercises normal C++ static destruction.
int RunCallbackRetirementExitChild()
{
  static RetirementCounts counts;
  static int group = 0;

  AddonClass::Ref<AddonClass> target(new AddonClass);

  for (int i = 0; i < 8; ++i)
  {
    AddonClass::Ref<ProbeHandler> handler(
        new ProbeHandler(&group, counts));

    handler->invokeCallback(
        new ProbeCallback(
            target.get(), counts, nullptr, true));
  }

  // All pending messages must still be owned by the queue.
  if (counts.handlers != 0 ||
      counts.callbacks != 0 ||
      counts.executed != 0)
    return EXIT_FAILURE;

  return EXIT_SUCCESS;
}

#endif

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "interfaces/legacy/CallbackHandler.h"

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

  bool isStateOk(AddonClass*) override
  {
    return m_ready;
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

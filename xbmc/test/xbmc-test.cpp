/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TestBasicEnvironment.h"
#include "TestUtils.h"
#include "commons/ilog.h"
#include "threads/Thread.h"
#include "utils/FlightRecorder.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

#include <gtest/gtest.h>

#if defined(KODI_TEST_CALLBACK_RETIREMENT_CHILD) && GTEST_HAS_DEATH_TEST && defined(TARGET_LINUX)
int RunCallbackRetirementExitChild();
#endif

int main(int argc, char **argv)
{
#if defined(KODI_TEST_CALLBACK_RETIREMENT_CHILD) && GTEST_HAS_DEATH_TEST && defined(TARGET_LINUX)
  if (argc == 2 &&
      std::strcmp(argv[1], "--callback-retirement-test-child") == 0)
    return RunCallbackRetirementExitChild();
#endif

  // Run this before Google Test and Kodi's global test environment. Recorder tests exec this
  // process in a fresh address space so the child's normal atexit writer is tested without
  // inheriting the parent test runner's shutdown handlers.
  if (argc == 2 &&
      (std::strcmp(argv[1], "--flight-recorder-sidecar-test-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-required-sidecar-failure-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-video-qualification-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-transition-volume-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-default-profile-test-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-focused-profile-test-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-gui-navigation-test-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-crash-test-child") == 0))
  {
    if (std::strcmp(argv[1], "--flight-recorder-default-profile-test-child") == 0)
    {
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                     KODI::UTILS::FlightEvent::STATE, 1, 0);
      return EXIT_SUCCESS;
    }
    if (std::strcmp(argv[1], "--flight-recorder-focused-profile-test-child") == 0)
    {
      using namespace KODI::UTILS;
      RecordFlightEvent(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 1, 10);
      RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 0, 4);
      RecordFlightEvent(FlightComponent::RUNTIME, FlightEvent::REJECT, 2, 37);
      RecordFlightEvent(FlightComponent::AUDIO_CLOCK, FlightEvent::STATE, 1, 0);
      return EXIT_SUCCESS;
    }
    if (std::strcmp(argv[1], "--flight-recorder-gui-navigation-test-child") == 0)
    {
      using namespace KODI::UTILS;
      RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 1, 23,
                       {202, 1, 3001, 10000, 55, 100, 1, 1, 10000, 55, 10000, 56});
      RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 1, 42,
                       {202, 1, 3001, 10000, 55, 3, 38, 0, 0, 0, 10000, 55});
      RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 1, 43,
                       {101, 202, 3001, 9, 4, 2, 7, 8, 44, 45, 46, 47});
      RecordFlightEvent(FlightComponent::COMPOSITION, FlightEvent::STATE, 1, 44,
                       {101, 202, 3001, 303, 1, 3, 33, 1, 9, 4, 2, 7});
      RecordFlightEvent(FlightComponent::COMPOSITION, FlightEvent::SUBMIT, 1, 45,
                       {101, 202, 3001, 303, 404, 9, 4, 2, 7, 44, 45, 46});
      RecordFlightEvent(FlightComponent::COMPOSITION, FlightEvent::COMPLETE, 1, 46,
                       {101, 202, 3001, 303, 404, 9, 4, 2, 7, 44, 45, 46});
      RecordFlightEvent(FlightComponent::VULKAN_OUTPUT, FlightEvent::SUBMIT, 1, 47,
                       {101, 202, 3001, 505, 506, 9, 4, 2, 7, 44, 45, 46});
      RecordFlightEvent(FlightComponent::VULKAN_OUTPUT, FlightEvent::COMPLETE, 1, 48,
                       {101, 202, 3001, 506, 9, 4, 2, 7, 44, 45, 46, 3});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 1, 49,
                       {101, 202, 3001, 606, 1, 3, 2, 7, 8, 9, 10, 11});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 1, 49,
                       {101, 202, 3001, 607, 2, 3, 2, 7, 8, 9, 10, 12});
      const FlightGuiNavigationSnapshotIdentity snapshot{101, 202, 3001, 55, 9, 4, 2,
                                                          7, 44, 46};
      if (SelectFlightGuiNavigationSnapshot(snapshot) !=
          FlightGuiNavigationSnapshotSelection::SELECTED)
        return 2;
      for (unsigned int sample = 0; sample < 8; ++sample)
      {
        if (!ShouldRecordFlightGuiNavigationSnapshotSample(
                FlightGuiNavigationTraceStage::WSI_PRESENT, snapshot))
          return 3;
      }
      if (ShouldRecordFlightGuiNavigationSnapshotSample(
              FlightGuiNavigationTraceStage::WSI_PRESENT, snapshot))
        return 4;
      auto reusedSnapshot = snapshot;
      ++reusedSnapshot.targetSlotGeneration;
      if (ShouldRecordFlightGuiNavigationSnapshotSample(
              FlightGuiNavigationTraceStage::WSI_PRESENT, reusedSnapshot))
        return 5;
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 1, 62,
                        MakeFlightGuiWsiCorrelationFacts(606, snapshot, 1));
      const FlightGuiTargetResourceIdentity outputTarget{70, 2, 71, 72, 73, 74};
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 1, 63,
                        MakeFlightGuiWsiOutputCorrelationFacts(606, 1, outputTarget, 80, 81, 3,
                                                               82));
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 1, 0,
                        {606, 1, 3002, 999, 6944444, 1, 0, 1, 1, 1, 1, 1});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 1, 0,
                        {607, 1, 3002, 0, 0, 1, 0, 1, 0, 1, 1, 0});
      return EXIT_SUCCESS;
    }
    if (std::strcmp(argv[1], "--flight-recorder-crash-test-child") == 0)
    {
#if defined(__unix__) || defined(__APPLE__)
      rlimit coreLimit{0, 0};
      static_cast<void>(setrlimit(RLIMIT_CORE, &coreLimit));
#endif
      using namespace KODI::UTILS;
      for (uint64_t sequence = 0; sequence < 8; ++sequence)
      {
        if (sequence == 0)
          RecordFlightEvent(
              FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 0,
              static_cast<uint16_t>(FlightQueuedPreparationReason::NO_PRODUCER_CANDIDATE),
              {0, 0, 0, 0, 0, 0, 0, 0, 9, 10, 11, 12});
        else
          RecordFlightEvent(FlightComponent::RUNTIME, FlightEvent::STATE, 1, 0,
                            {sequence, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
      }
      std::raise(SIGABRT);
      return 99;
    }
    KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                   KODI::UTILS::FlightEvent::STATE, 1, 2);
    const bool enabled = KODI::UTILS::FlightRecorderIsEnabled();
    if (std::strcmp(argv[1], "--flight-recorder-sidecar-test-child") == 0)
      return enabled ? EXIT_SUCCESS : EXIT_FAILURE;
    if (std::strcmp(argv[1], "--flight-recorder-video-qualification-child") == 0)
    {
      if (!enabled)
        return EXIT_FAILURE;
      for (uint32_t i = 0; i < 1000; ++i)
        KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                       KODI::UTILS::FlightEvent::STATE, 1, 283);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
          9, static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::AUTHORIZED_OPERATION),
          {1, 23, 3, 4, 5, 6, 7, 8, 0x01020304, 0x00010203, 9, 10});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
          0, static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::SIGNAL_ENVELOPE),
          {1, 23, 3, 4, 5, 7, 8, 9, 1, 10, 11, 12});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
          1, static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::CONTRIBUTOR),
          {1, 23, 3, 3, 1, 1, 128, 4, 5, 6, 7, 0});
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_PRODUCER,
                                     KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, 28,
                                     {1, 23, 3});
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_PRODUCER,
                                     KODI::UTILS::FlightEvent::SPAN_END, 1, 28,
                                     {1, 23, 3});
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_RENDERER,
                                     KODI::UTILS::FlightEvent::REJECT, 1, 3,
                                     {1, 23, 3});
      const auto recordHandoff = [](uint16_t reason, uint16_t result,
                                    std::array<uint64_t, 12> facts)
      {
        KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
                                       KODI::UTILS::FlightEvent::STATE, result, reason, facts);
      };
      std::array<uint64_t, 12> compositionStart{1, 2, 9, 10, 3, 4, 5, 1, 1, 1, 0, 1};
      recordHandoff(245, 0, compositionStart);
      compositionStart[1]++;
      recordHandoff(245, 0, compositionStart); // Opportunity/transaction IDs are not identity.
      compositionStart[3]++;
      recordHandoff(245, 0, compositionStart); // A new source sequence is retained.

      std::array<uint64_t, 12> resolution{1, 3, 4, 9, 10, 3, 7, 8, 4, 5, 6, 7};
      recordHandoff(246, 0, resolution);
      resolution[0]++;
      recordHandoff(246, 0, resolution); // Repeated exact resolution under a new opportunity.
      resolution[4]++;
      recordHandoff(246, 0, resolution); // A subsequent exact source is retained.
      resolution[4]--;
      recordHandoff(246, 1, resolution); // A changed resolution result is retained.

      std::array<uint64_t, 12> transfer{1, 3, 4, 1, 1, 8, 9, 3, 1, 9, 10, 3};
      recordHandoff(247, 1, transfer);
      transfer[0]++;
      recordHandoff(247, 1, transfer);
      auto otherOwnerTransfer = transfer;
      otherOwnerTransfer[1] = 4;
      recordHandoff(247, 1, otherOwnerTransfer);
      ++transfer[0];
      recordHandoff(247, 1, transfer); // A/B/A: unchanged owner 3 remains suppressed.
      transfer[10]++;
      recordHandoff(247, 1, transfer); // Transfer of a different source is retained.
      ++otherOwnerTransfer[0];
      recordHandoff(247, 1, otherOwnerTransfer); // Owner 4's unchanged state is also suppressed.

      std::array<uint64_t, 12> resolutionState{1, 1, 1, 1, 1, 1, 2, 1, 1, 1, 6, 4};
      recordHandoff(248, 1, resolutionState);
      resolutionState[0]++;
      recordHandoff(248, 1, resolutionState);
      recordHandoff(248, 2, resolutionState); // Changed state/result is retained.
      return EXIT_SUCCESS;
    }
    if (std::strcmp(argv[1], "--flight-recorder-transition-volume-child") == 0)
    {
      using namespace KODI::UTILS;
      if (!enabled)
        return EXIT_FAILURE;
      for (uint64_t i = 0; i < 10000; ++i)
      {
        // Per-opportunity IDs change on every call; the exact failed gate does not.
        RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 5, 283,
                          {i + 1, 7, 3, 5, 0, 1, 0, 9, 4, 0, 0, 0});
        RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 5, 271,
                          {i + 1, 0x1f, 5, 7, 3, 91, 2, 4, 0, 6, 0, 9});
        RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 1, 349,
                          {i, 4, 8, 2, 1, 1, 0, 0, 0, 0, 0, 0});
        RecordFlightEvent(FlightComponent::RUNTIME, FlightEvent::STATE, 3, 261,
                          {7, 3, 5, 1, 8, 9, 42, 11, 3, 3, 0, 2});
        RecordFlightEvent(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 2, 13,
                          {i + 1, i + 100, 4, 3, 3, 1, 8, 9, 10, 11, 12, 13});
      }
      // A changed gate, runtime generation, target/source, lease, and callback result are
      // distinct transitions and must remain visible.
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 6, 283,
                        {20001, 7, 3, 6, 0, 1, 0, 9, 4, 0, 0, 0});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 5, 283,
                        {20002, 7, 4, 5, 0, 1, 0, 9, 4, 0, 0, 0});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0, 349,
                        {20002, 5, 8, 2, 1, 0, 0, 0, 0, 0, 0, 0});
      RecordFlightEvent(FlightComponent::RUNTIME, FlightEvent::STATE, 3, 261,
                        {7, 3, 5, 1, 8, 9, 43, 11, 3, 3, 0, 2});
      RecordFlightEvent(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 2, 13,
                        {20002, 20100, 4, 3, 3, 1, 8, 9, 10, 11, 12, 14});
      for (uint64_t sequence = 1; sequence <= 200; ++sequence)
        RecordFlightEvent(FlightComponent::LIBPLACEBO_SUBMISSION, FlightEvent::SUBMIT, 1, 7,
                          {9, sequence, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
      RecordFlightEvent(FlightComponent::AUDIO_CLOCK, FlightEvent::STATE, 1, 604,
                        {3, 1, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19});
      RecordFlightEvent(FlightComponent::AUDIO_CLOCK, FlightEvent::ADMIT, 1, 610,
                        {90, 91, 3, 92, 2, 0x0000000300000002ULL, 0, 2, 0x0000000200000002ULL,
                         1, 100, 12345});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 1, 112,
                        {9, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14});
      RecordFlightEvent(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 1, 0,
                        {88, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14});
      return EXIT_SUCCESS;
    }
    return enabled ? EXIT_FAILURE : EXIT_SUCCESS;
  }

  testing::InitGoogleTest(&argc, argv);
  CXBMCTestUtils::Instance().ParseArgs(argc, argv);

  if (!testing::AddGlobalTestEnvironment(new TestBasicEnvironment()))
  {
    fprintf(stderr, "Unable to add basic test environment.\n");
    exit(EXIT_FAILURE);
  }
  int ret = RUN_ALL_TESTS();

  return ret;
}

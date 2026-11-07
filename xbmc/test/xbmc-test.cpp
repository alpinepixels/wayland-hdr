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

#include <gtest/gtest.h>

int main(int argc, char **argv)
{
  // Run this before Google Test and Kodi's global test environment. Recorder tests exec this
  // process in a fresh address space so the child's normal atexit writer is tested without
  // inheriting the parent test runner's shutdown handlers.
  if (argc == 2 &&
      (std::strcmp(argv[1], "--flight-recorder-sidecar-test-child") == 0 ||
       std::strcmp(argv[1], "--flight-recorder-required-sidecar-failure-child") == 0))
  {
    KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                   KODI::UTILS::FlightEvent::STATE, 1, 2);
    const bool enabled = KODI::UTILS::FlightRecorderIsEnabled();
    if (std::strcmp(argv[1], "--flight-recorder-sidecar-test-child") == 0)
      return enabled ? EXIT_SUCCESS : EXIT_FAILURE;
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

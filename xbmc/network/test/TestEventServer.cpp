/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "network/EventServer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using EVENTSERVER::CEventServer;

namespace
{
int64_t MonotonicUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

TEST(TestEventServer, StopIdleServerDoesNotWaitForListenTimeout)
{
  CEventServer server;
  server.StartServer();

  const auto runningDeadline = std::chrono::steady_clock::now() + 2s;
  while (!server.Running() && std::chrono::steady_clock::now() < runningDeadline)
    std::this_thread::sleep_for(1ms);

  ASSERT_TRUE(server.Running());
  std::this_thread::sleep_for(100ms);

  std::atomic<int64_t> stopRequestUs{0};
  std::atomic<int64_t> joinCompleteUs{0};
  std::thread stopper([&] {
    stopRequestUs.store(MonotonicUs());
    server.StopServer(true);
    joinCompleteUs.store(MonotonicUs());
  });

  stopper.join();

  const auto stopElapsedUs = joinCompleteUs.load() - stopRequestUs.load();
  std::cout << "EventServer shutdown timing: request-to-join-us=" << stopElapsedUs << '\n';

  EXPECT_LT(stopElapsedUs, 500000);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/AsyncLogFileSink.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>

using namespace KODI::UTILS;
using namespace std::chrono_literals;

namespace
{
//! Records what reaches it; can be held closed to simulate a stalled filesystem.
class CGatedRecordingSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
  void Close()
  {
    std::lock_guard lock(m_gateMutex);
    m_open = false;
  }
  void Open()
  {
    {
      std::lock_guard lock(m_gateMutex);
      m_open = true;
    }
    m_gateChanged.notify_all();
  }
  bool WaitForBlockedWrite(std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
      {
        std::lock_guard lock(m_gateMutex);
        if (m_blocked)
          return true;
      }
      std::this_thread::sleep_for(1ms);
    }
    return false;
  }
  std::vector<std::string> Messages()
  {
    std::lock_guard lock(m_recordMutex);
    return m_messages;
  }
  int Flushes() const { return m_flushes.load(); }

protected:
  void sink_it_(const spdlog::details::log_msg& message) override
  {
    {
      std::unique_lock lock(m_gateMutex);
      m_blocked = !m_open;
      m_gateChanged.notify_all();
      m_gateChanged.wait(lock, [this] { return m_open; });
      m_blocked = false;
    }
    std::lock_guard lock(m_recordMutex);
    m_messages.emplace_back(message.payload.data(), message.payload.size());
  }
  void flush_() override { ++m_flushes; }

private:
  std::mutex m_gateMutex;
  std::condition_variable m_gateChanged;
  bool m_open{true};
  bool m_blocked{false};
  std::mutex m_recordMutex;
  std::vector<std::string> m_messages;
  std::atomic<int> m_flushes{0};
};

std::shared_ptr<spdlog::logger> MakeLogger(const std::shared_ptr<CAsyncLogFileSink>& sink)
{
  auto logger = std::make_shared<spdlog::logger>("async-sink-test", sink);
  logger->set_level(spdlog::level::trace);
  return logger;
}
} // namespace

TEST(TestAsyncLogFileSink, DeliversInOrderAndFlushesOnDrain)
{
  auto target = std::make_shared<CGatedRecordingSink>();
  auto sink = std::make_shared<CAsyncLogFileSink>(target);
  auto logger = MakeLogger(sink);
  for (int i = 0; i < 100; ++i)
    logger->info("line {}", i);
  sink->Drain();

  const auto messages = target->Messages();
  ASSERT_EQ(messages.size(), 100u);
  for (int i = 0; i < 100; ++i)
    EXPECT_EQ(messages[i], "line " + std::to_string(i));
  EXPECT_GE(target->Flushes(), 1);
}

TEST(TestAsyncLogFileSink, StalledTargetDoesNotBlockTheLoggingThread)
{
  auto target = std::make_shared<CGatedRecordingSink>();
  target->Close();
  auto sink = std::make_shared<CAsyncLogFileSink>(target);
  auto logger = MakeLogger(sink);

  logger->info("first");
  ASSERT_TRUE(target->WaitForBlockedWrite(2s));
  // The writer thread is stuck in the target; logging must still return at once.
  auto logged = std::async(std::launch::async, [&] {
    for (int i = 0; i < 50; ++i)
    {
      logger->info("queued {}", i);
      logger->flush();
    }
  });
  EXPECT_EQ(logged.wait_for(2s), std::future_status::ready);
  EXPECT_GE(sink->QueuedMessages(), 50u);

  target->Open();
  sink->Drain();
  const auto messages = target->Messages();
  ASSERT_EQ(messages.size(), 51u);
  EXPECT_EQ(messages.front(), "first");
  EXPECT_EQ(messages.back(), "queued 49");
}

TEST(TestAsyncLogFileSink, FullQueueWaitsForSpaceInsteadOfDropping)
{
  auto target = std::make_shared<CGatedRecordingSink>();
  target->Close();
  auto sink = std::make_shared<CAsyncLogFileSink>(target, 2);
  auto logger = MakeLogger(sink);

  logger->info("a");
  ASSERT_TRUE(target->WaitForBlockedWrite(2s));
  logger->info("b");
  logger->info("c");
  auto blocked = std::async(std::launch::async, [&] { logger->info("d"); });
  EXPECT_EQ(blocked.wait_for(100ms), std::future_status::timeout);

  target->Open();
  EXPECT_EQ(blocked.wait_for(2s), std::future_status::ready);
  sink->Drain();
  EXPECT_EQ(target->Messages(), (std::vector<std::string>{"a", "b", "c", "d"}));
}

TEST(TestAsyncLogFileSink, CriticalMessageIsDeliveredBeforeReturning)
{
  auto target = std::make_shared<CGatedRecordingSink>();
  auto sink = std::make_shared<CAsyncLogFileSink>(target);
  auto logger = MakeLogger(sink);
  logger->info("context");
  logger->critical("fatal");

  const auto messages = target->Messages();
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_EQ(messages.back(), "fatal");
  EXPECT_GE(target->Flushes(), 1);
}

TEST(TestAsyncLogFileSink, StopDrainsThenWritesSynchronously)
{
  auto target = std::make_shared<CGatedRecordingSink>();
  auto sink = std::make_shared<CAsyncLogFileSink>(target);
  auto logger = MakeLogger(sink);
  logger->info("before");
  sink->Stop();
  EXPECT_EQ(target->Messages().size(), 1u);
  logger->info("after");
  sink->Stop();
  EXPECT_EQ(target->Messages(), (std::vector<std::string>{"before", "after"}));
}

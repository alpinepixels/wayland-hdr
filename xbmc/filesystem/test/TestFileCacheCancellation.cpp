/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/FileCache.h"
#include "filesystem/SourceGeneration.h"
#include "filesystem/TransportCancellation.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace std::chrono_literals;
using XFILE::CTransportCancellation;

struct SourceState
{
  std::mutex mutex;
  std::condition_variable condition;
  std::vector<std::string> events;
  std::size_t readStarts{0};
  std::size_t readExits{0};
  std::vector<uint64_t> openGenerations;
  std::vector<uint64_t> readGenerations;
  std::vector<uint64_t> seekGenerations;
  std::optional<XFILE::CSourceGeneration::Token> activeReadGeneration;
  int64_t sourceLength{0};
  int64_t sourcePosition{0};
  bool sourceSeekable{false};
  std::string sourceData;
  bool readActive{false};
  bool blockRead{true};
  bool releaseRead{false};
  bool closeWhileReadActive{false};
  std::shared_ptr<CTransportCancellation> cancellation;
};

class CControllableSource final : public XFILE::IFile
{
public:
  explicit CControllableSource(std::shared_ptr<SourceState> state) : m_state(std::move(state)) {}

  ~CControllableSource() override { Record("destroy"); }

  bool Open(const CURL&) override
  {
    {
      std::lock_guard lock(m_state->mutex);
      m_state->sourcePosition = 0;
    }
    Record("open");
    return true;
  }

  bool Open(const CURL& url, const XFILE::CSourceGeneration::Token& generation) override
  {
    {
      std::lock_guard lock(m_state->mutex);
      m_state->openGenerations.emplace_back(generation.Value());
    }
    return Open(url);
  }

  bool Exists(const CURL&) override { return true; }
  int Stat(const CURL&, struct __stat64*) override { return 0; }

  ssize_t Read(void* buffer, size_t size) override
  {
    std::unique_lock lock(m_state->mutex);
    ++m_state->readStarts;
    m_state->readActive = true;
    m_state->events.emplace_back("read-enter");
    m_state->condition.notify_all();

    if (m_state->blockRead)
    {
      m_state->condition.wait(
          lock,
          [this]
          {
            return m_state->releaseRead ||
                   (m_state->cancellation && m_state->cancellation->IsCancelled()) ||
                   (m_state->activeReadGeneration && !m_state->activeReadGeneration->IsCurrent());
          });
    }

    m_state->readActive = false;
    ++m_state->readExits;
    m_state->events.emplace_back("read-exit");
    m_state->condition.notify_all();
    if (m_state->sourceLength == 0)
      return 0;

    if (m_state->sourcePosition >= m_state->sourceLength)
      return 0;

    const auto remaining = m_state->sourceLength - m_state->sourcePosition;
    const auto amount = std::min<int64_t>(remaining, size);
    auto* output = static_cast<char*>(buffer);
    for (int64_t i = 0; i < amount; ++i)
      output[i] = m_state->sourceData[m_state->sourcePosition + i];
    m_state->sourcePosition += amount;
    return amount;
  }

  ssize_t Read(void* buffer,
               size_t size,
               const XFILE::CSourceGeneration::Token& generation) override
  {
    {
      std::lock_guard lock(m_state->mutex);
      m_state->readGenerations.emplace_back(generation.Value());
      m_state->activeReadGeneration = generation;
    }
    return Read(buffer, size);
  }

  ssize_t Write(const void*, size_t) override { return -1; }

  int64_t Seek(int64_t position, int) override
  {
    m_state->sourcePosition = position;
    return position;
  }
  int64_t Seek(int64_t position,
               int whence,
               const XFILE::CSourceGeneration::Token& generation) override
  {
    {
      std::lock_guard lock(m_state->mutex);
      m_state->seekGenerations.emplace_back(generation.Value());
    }
    return Seek(position, whence);
  }
  void Close() override
  {
    std::lock_guard lock(m_state->mutex);
    m_state->closeWhileReadActive |= m_state->readActive;
    m_state->events.emplace_back("close");
  }

  int64_t GetPosition() override { return 0; }
  int64_t GetLength() override { return m_state->sourceLength; }
  int GetChunkSize() override { return 1; }

  int IoControl(XFILE::IOControl request, void*) override
  {
    return request == XFILE::IOControl::SEEK_POSSIBLE && m_state->sourceSeekable ? 1 : 0;
  }

  void SetTransportCancellation(
      const std::shared_ptr<CTransportCancellation>& cancellation) override
  {
    std::lock_guard lock(m_state->mutex);
    m_state->cancellation = cancellation;
  }

  void RequestCancel() override
  {
    std::lock_guard lock(m_state->mutex);
    m_state->events.emplace_back("request-cancel");
    m_state->condition.notify_all();
  }

private:
  void Record(const char* event)
  {
    std::lock_guard lock(m_state->mutex);
    m_state->events.emplace_back(event);
    m_state->condition.notify_all();
  }

  std::shared_ptr<SourceState> m_state;
};

bool WaitForReadCount(const std::shared_ptr<SourceState>& state, std::size_t count)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s, [state, count] { return state->readStarts >= count; });
}

bool WaitForReadGenerationToBecomeStale(const std::shared_ptr<SourceState>& state)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(
      lock, 1s,
      [state] { return state->activeReadGeneration && !state->activeReadGeneration->IsCurrent(); });
}

std::size_t EventIndex(const SourceState& state, const char* event)
{
  for (std::size_t i = 0; i < state.events.size(); ++i)
  {
    if (state.events[i] == event)
      return i;
  }
  return state.events.size();
}

std::size_t EventIndexAfter(const SourceState& state, const char* event, std::size_t start)
{
  for (std::size_t i = start; i < state.events.size(); ++i)
  {
    if (state.events[i] == event)
      return i;
  }
  return state.events.size();
}

std::unique_ptr<XFILE::CFileCache> MakeCache(const std::shared_ptr<SourceState>& state,
                                             bool blockRead = true)
{
  state->blockRead = blockRead;
  auto source = std::make_unique<CControllableSource>(state);
  auto cache = std::make_unique<XFILE::CFileCache>(0, std::move(source));
  cache->SetTransportCancellation(std::make_shared<CTransportCancellation>());
  return cache;
}
} // namespace

TEST(TestFileCacheCancellation, CancellationPrecedesWorkerJoin)
{
  auto state = std::make_shared<SourceState>();
  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n2://blocked")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  auto close = std::async(std::launch::async, [&cache] { cache->Close(); });
  if (close.wait_for(1s) != std::future_status::ready)
  {
    // This releases the old ordering so the test can report the causal failure
    // instead of hanging indefinitely when run against it.
    std::lock_guard lock(state->mutex);
    state->releaseRead = true;
    state->condition.notify_all();
  }
  close.get();

  std::lock_guard lock(state->mutex);
  EXPECT_EQ(1, state->readExits);
  const auto readStart = EventIndex(*state, "read-enter");
  const auto requestCancel = EventIndexAfter(*state, "request-cancel", readStart);
  const auto readExit = EventIndexAfter(*state, "read-exit", readStart);
  const auto sourceClose = EventIndexAfter(*state, "close", readStart);
  EXPECT_LT(requestCancel, readExit);
  EXPECT_LT(readExit, sourceClose);
}

TEST(TestFileCacheCancellation, SourceIsClosedAfterReadUnwinds)
{
  auto state = std::make_shared<SourceState>();
  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n2://lifetime")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  cache->Close();
  cache.reset();

  std::lock_guard lock(state->mutex);
  EXPECT_FALSE(state->closeWhileReadActive);
  EXPECT_EQ(1, state->readExits);
  EXPECT_LT(EventIndex(*state, "read-exit"), EventIndex(*state, "destroy"));
}

TEST(TestFileCacheCancellation, CancellationDoesNotPoisonReopen)
{
  auto state = std::make_shared<SourceState>();
  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n2://reopen")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  cache->Close();

  ASSERT_TRUE(cache->Open(CURL("n2://reopen")));
  ASSERT_TRUE(WaitForReadCount(state, 2));

  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(2, state->openGenerations.size());
    EXPECT_NE(state->openGenerations[0], state->openGenerations[1]);
    EXPECT_FALSE(state->cancellation->IsCancelled());
  }

  cache->Close();
}

TEST(TestFileCacheCancellation, OrdinaryCloseRemainsSafe)
{
  auto state = std::make_shared<SourceState>();
  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n2://ordinary")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  cache->Close();

  std::lock_guard lock(state->mutex);
  EXPECT_FALSE(state->closeWhileReadActive);
  EXPECT_EQ(1, state->readExits);
}

TEST(TestFileCacheCancellation, StaleReadCannotCommitAfterSeekGenerationAdvance)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t seekPosition = 600000;
  state->sourceLength = seekPosition + 1;
  state->sourceSeekable = true;
  state->sourceData.resize(state->sourceLength, 'A');
  state->sourceData[seekPosition] = 'B';

  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n3://stale-read")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  auto seek =
      std::async(std::launch::async, [&cache] { return cache->Seek(seekPosition, SEEK_SET); });
  ASSERT_TRUE(WaitForReadGenerationToBecomeStale(state));

  {
    std::lock_guard lock(state->mutex);
    state->releaseRead = true;
    state->condition.notify_all();
  }

  const auto seekResult = seek.get();
  EXPECT_EQ(seekPosition, seekResult);
  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(1, state->seekGenerations.size());
    ASSERT_GE(state->readGenerations.size(), 2);
    EXPECT_GT(state->seekGenerations.front(), state->readGenerations.front());
    EXPECT_EQ(state->seekGenerations.front(), state->readGenerations.back());
  }

  char value = 0;
  EXPECT_EQ(1, cache->Read(&value, 1));
  EXPECT_EQ('B', value);
  cache->Close();
}

TEST(TestFileCacheCancellation, RepeatedCloseIsSafe)
{
  auto state = std::make_shared<SourceState>();
  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n2://repeat")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  cache->Close();
  cache->Close();
}

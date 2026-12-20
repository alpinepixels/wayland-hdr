/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/FileCache.h"
#include "filesystem/FileOperationStatus.h"
#include "filesystem/SourceGeneration.h"
#include "filesystem/TransportCancellation.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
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
  std::vector<XFILE::CSourceGeneration::Token> readGenerationTokens;
  std::vector<int64_t> readPositions;
  std::vector<XFILE::SourceOperationIdentity> readOperations;
  std::vector<uint64_t> seekGenerations;
  std::vector<int64_t> seekPositions;
  std::vector<XFILE::SourceOperationIdentity> seekOperations;
  std::optional<XFILE::CSourceGeneration::Token> activeReadGeneration;
  int64_t sourceLength{0};
  int64_t sourcePosition{0};
  int64_t openPosition{0};
  bool sourceSeekable{false};
  std::string sourceData;
  bool readActive{false};
  bool seekActive{false};
  bool blockRead{true};
  bool blockSeek{false};
  bool releaseRead{false};
  bool releaseSeek{false};
  bool ignoreSeekCancellation{false};
  bool closeWhileReadActive{false};
  bool logicalSeekReturned{false};
  std::shared_ptr<CTransportCancellation> cancellation;
  XFILE::FileOperationStatusCode lastReadStatus{XFILE::FileOperationStatusCode::UNKNOWN};
  XFILE::FileOperationStatusCode lastSeekStatus{XFILE::FileOperationStatusCode::UNKNOWN};
  unsigned int transientReadFailures{0};
  unsigned int transientSeekFailures{0};
  unsigned int terminalSeekFailures{0};
  bool terminalReadFailure{false};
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
      m_state->sourcePosition = m_state->openPosition;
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

  bool Open(const CURL& url,
            const XFILE::SourceOperationIdentity& operation,
            XFILE::FileOperationResult& result) override
  {
    const bool opened = Open(url, operation.generation);
    XFILE::SetOperationResult(result, operation,
                              {opened ? XFILE::FileOperationStatusCode::SUCCESS
                                      : XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
                               0, 0});
    return opened;
  }

  bool Exists(const CURL&) override { return true; }
  int Stat(const CURL&, struct __stat64*) override { return 0; }

  ssize_t Read(void* buffer, size_t size) override
  {
    std::unique_lock lock(m_state->mutex);
    ++m_state->readStarts;
    m_state->readActive = true;
    m_state->readPositions.emplace_back(m_state->sourcePosition);
    m_state->events.emplace_back("read-enter");
    m_state->condition.notify_all();

    if (m_state->blockRead)
    {
      m_state->condition.wait(lock,
                              [this]
                              {
                                return m_state->releaseRead ||
                                       (m_state->cancellation &&
                                        m_state->cancellation->IsCancelled());
                              });
    }

    m_state->readActive = false;
    ++m_state->readExits;
    m_state->events.emplace_back("read-exit");
    m_state->condition.notify_all();
    if (m_state->transientReadFailures > 0)
    {
      --m_state->transientReadFailures;
      m_state->lastReadStatus = XFILE::FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE;
      return -1;
    }
    if (m_state->terminalReadFailure)
    {
      m_state->lastReadStatus = XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
      return -1;
    }
    m_state->lastReadStatus = XFILE::FileOperationStatusCode::SUCCESS;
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

  ssize_t Read(void* buffer,
               size_t size,
               const XFILE::SourceOperationIdentity& operation,
               XFILE::FileOperationResult& result) override
  {
    {
      std::lock_guard lock(m_state->mutex);
      m_state->readGenerations.emplace_back(operation.generation.Value());
      m_state->readGenerationTokens.emplace_back(operation.generation);
      m_state->readOperations.emplace_back(operation);
      m_state->activeReadGeneration = operation.generation;
    }
    const ssize_t bytes = Read(buffer, size);
    XFILE::FileOperationStatus status;
    {
      std::lock_guard lock(m_state->mutex);
      status.code = m_state->lastReadStatus;
      status.transportCode = bytes < 0 &&
                                     status.code == XFILE::FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE
                                 ? -42
                                 : (bytes < 0 ? -43 : 0);
    }
    XFILE::SetOperationResult(result, operation, status);
    return bytes;
  }

  ssize_t Write(const void*, size_t) override { return -1; }

  int64_t Seek(int64_t position, int) override { return SeekImpl(position, std::nullopt); }
  int64_t Seek(int64_t position,
               int whence,
               const XFILE::CSourceGeneration::Token& generation) override
  {
    return SeekImpl(position, generation.Value());
  }
  int64_t Seek(int64_t position,
               int whence,
               const XFILE::SourceOperationIdentity& operation,
               XFILE::FileOperationResult& result) override
  {
    const int64_t seekResult = SeekImpl(position, operation.generation.Value());
    XFILE::FileOperationStatusCode statusCode;
    {
      std::lock_guard lock(m_state->mutex);
      m_state->seekOperations.emplace_back(operation);
      statusCode = m_state->lastSeekStatus;
    }
    XFILE::SetOperationResult(result, operation,
                              {seekResult == position ? XFILE::FileOperationStatusCode::SUCCESS
                                                       : statusCode,
                               0, 0});
    return seekResult;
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
  int64_t SeekImpl(int64_t position, std::optional<uint64_t> generation)
  {
    std::unique_lock lock(m_state->mutex);
    if (generation)
      m_state->seekGenerations.emplace_back(*generation);
    m_state->seekPositions.emplace_back(position);
    m_state->seekActive = true;
    m_state->events.emplace_back("seek-enter");
    m_state->condition.notify_all();

    if (m_state->blockSeek)
    {
      m_state->condition.wait(lock,
                              [this]
                              {
                                return m_state->releaseSeek ||
                                       (!m_state->ignoreSeekCancellation && m_state->cancellation &&
                                        m_state->cancellation->IsCancelled());
                              });
    }

    if (m_state->terminalSeekFailures > 0)
    {
      --m_state->terminalSeekFailures;
      m_state->lastSeekStatus = XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE;
      m_state->seekActive = false;
      m_state->events.emplace_back("seek-failure");
      m_state->condition.notify_all();
      return -1;
    }

    if (m_state->transientSeekFailures > 0)
    {
      --m_state->transientSeekFailures;
      m_state->lastSeekStatus = XFILE::FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE;
      m_state->seekActive = false;
      m_state->events.emplace_back("seek-failure");
      m_state->condition.notify_all();
      return -1;
    }
    m_state->seekActive = false;
    m_state->sourcePosition = position;
    m_state->lastSeekStatus = XFILE::FileOperationStatusCode::SUCCESS;
    m_state->events.emplace_back("seek");
    m_state->condition.notify_all();
    return position;
  }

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

bool WaitForSourcePosition(const std::shared_ptr<SourceState>& state, int64_t position)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s,
                                   [state, position]
                                   { return state->sourcePosition == position; });
}

bool WaitForSourcePositionAtLeast(const std::shared_ptr<SourceState>& state, int64_t position)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s,
                                   [state, position]
                                   { return state->sourcePosition >= position; });
}

// Source read entry/exit and source position are not cache-publication witnesses.
// Observe the consumer-visible forward coverage without consuming the retained bytes.
// This bounded wait belongs only to the test fixture, not the production seek path.
bool WaitForPublishedCacheBytes(XFILE::CFileCache& cache, uint64_t minimum)
{
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  do
  {
    XFILE::SCacheStatus status{};
    if (cache.IoControl(XFILE::IOControl::CACHE_STATUS, &status) == 0 &&
        status.forward >= minimum)
      return true;
    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

void ReleaseBlockedSeek(const std::shared_ptr<SourceState>& state)
{
  std::lock_guard lock(state->mutex);
  state->releaseSeek = true;
  state->condition.notify_all();
}

struct ScopedSeekRelease
{
  std::shared_ptr<SourceState> state;
  ~ScopedSeekRelease() { ReleaseBlockedSeek(state); }
};

::testing::AssertionResult SeekBeforeSourceRelease(XFILE::CFileCache& cache,
                                                   const std::shared_ptr<SourceState>& state,
                                                   int64_t position)
{
  auto seek = std::async(std::launch::async, [&cache, position]
  { return cache.Seek(position, SEEK_SET); });
  if (seek.wait_for(2s) != std::future_status::ready)
  {
    // Unblock the intentionally cancellation-resistant source before waiting for
    // the async result. Otherwise a failing assertion can hang the test itself.
    ReleaseBlockedSeek(state);
    seek.get();
    return ::testing::AssertionFailure()
           << "retained seek to " << position << " waited for physical source alignment";
  }
  const auto result = seek.get();
  if (result != position)
    return ::testing::AssertionFailure() << "retained seek returned " << result
                                         << " instead of " << position;
  return ::testing::AssertionSuccess();
}

bool WaitForReadExitCount(const std::shared_ptr<SourceState>& state, std::size_t count)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s, [state, count] { return state->readExits >= count; });
}

bool WaitForReadGenerationToBecomeStale(const std::shared_ptr<SourceState>& state)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(
      lock, 1s,
      [state]
      {
        return std::any_of(state->readGenerationTokens.begin(), state->readGenerationTokens.end(),
                           [](const auto& generation) { return !generation.IsCurrent(); });
      });
}

bool WaitForSeek(const std::shared_ptr<SourceState>& state)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s, [state] { return state->seekActive; });
}

bool WaitForEventCount(const std::shared_ptr<SourceState>& state,
                       const char* event,
                       std::size_t count)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s, [state, event, count]
  {
    return static_cast<std::size_t>(std::count(state->events.begin(), state->events.end(), event)) >=
           count;
  });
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
                                             bool blockRead = true,
                                             unsigned int flags = 0)
{
  state->blockRead = blockRead;
  auto source = std::make_unique<CControllableSource>(state);
  return std::make_unique<XFILE::CFileCache>(flags, std::move(source));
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
  state->sourceLength = 4 * 1024 * 1024;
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

TEST(TestFileCacheCancellation, SourceSeekCancelsBlockedReadBeforeReposition)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t seekPosition = 600000;
  state->sourceLength = 4 * 1024 * 1024;
  state->sourceSeekable = true;
  state->sourceData.resize(state->sourceLength, 'A');
  state->sourceData[seekPosition] = 'B';

  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n3://seek-cancellation")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  auto seek =
      std::async(std::launch::async, [&cache] { return cache->Seek(seekPosition, SEEK_SET); });
  const auto seekStatus = seek.wait_for(1s);
  if (seekStatus != std::future_status::ready)
  {
    std::lock_guard lock(state->mutex);
    state->releaseRead = true;
    state->condition.notify_all();
  }

  EXPECT_EQ(std::future_status::ready, seekStatus);
  EXPECT_EQ(seekPosition, seek.get());
  ASSERT_TRUE(WaitForReadCount(state, 2));

  {
    std::lock_guard lock(state->mutex);
    const auto firstReadStart = EventIndex(*state, "read-enter");
    const auto requestCancel = EventIndexAfter(*state, "request-cancel", firstReadStart);
    const auto firstReadExit = EventIndexAfter(*state, "read-exit", firstReadStart);
    const auto sourceSeek = EventIndexAfter(*state, "seek", firstReadExit);
    const auto secondReadStart = EventIndexAfter(*state, "read-enter", firstReadExit);
    EXPECT_LT(requestCancel, firstReadExit);
    EXPECT_LT(firstReadExit, sourceSeek);
    EXPECT_LT(sourceSeek, secondReadStart);
    ASSERT_TRUE(state->cancellation);
    EXPECT_FALSE(state->cancellation->IsCancelled());
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, SourceSeekSupersedesEndOfInput)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t seekPosition = 600000;
  state->sourceLength = 4 * 1024 * 1024;
  state->sourcePosition = state->sourceLength;
  state->openPosition = state->sourceLength;
  state->sourceSeekable = true;
  state->sourceData.resize(state->sourceLength, 'A');
  state->sourceData[seekPosition] = 'B';

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n3://eof-seek")));
  ASSERT_TRUE(WaitForReadExitCount(state, 1));

  auto seek = std::async(std::launch::async,
                         [&cache, seekPosition] { return cache->Seek(seekPosition, SEEK_SET); });
  ASSERT_EQ(std::future_status::ready, seek.wait_for(1s));
  ASSERT_EQ(seekPosition, seek.get());
  ASSERT_TRUE(WaitForReadExitCount(state, 2));

  char value = 0;
  ASSERT_EQ(1, cache->Read(&value, 1));
  EXPECT_EQ('B', value);

  {
    std::lock_guard lock(state->mutex);
    ASSERT_GE(state->readPositions.size(), 2);
    ASSERT_EQ(1, state->seekGenerations.size());
    ASSERT_EQ(1, state->seekPositions.size());
    // Read-ahead may issue additional reads before the test acquires the mutex.
    // All reads after the initial EOF must belong to the successful seek generation.
    ASSERT_GE(state->readGenerations.size(), 2);
    EXPECT_GT(state->seekGenerations.front(), state->readGenerations.front());
    for (std::size_t i = 1; i < state->readGenerations.size(); ++i)
      EXPECT_EQ(state->seekGenerations.front(), state->readGenerations[i]) << "read " << i;
    EXPECT_EQ(state->sourceLength, state->readPositions[0]);
    EXPECT_EQ(seekPosition, state->readPositions[1]);
    EXPECT_EQ(seekPosition, state->seekPositions.front());
    EXPECT_EQ(state->seekGenerations[0], state->readGenerations[1]);

    const auto eofReadExit = EventIndex(*state, "read-exit");
    const auto requestCancel = EventIndexAfter(*state, "request-cancel", eofReadExit);
    const auto sourceSeek = EventIndexAfter(*state, "seek", eofReadExit);
    const auto resumedRead = EventIndexAfter(*state, "read-enter", sourceSeek);
    EXPECT_LT(eofReadExit, requestCancel);
    EXPECT_LT(requestCancel, sourceSeek);
    EXPECT_LT(sourceSeek, resumedRead);
    ASSERT_TRUE(state->cancellation);
    EXPECT_FALSE(state->cancellation->IsCancelled());
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, StaleSourceSeekCannotCommitAfterGenerationRevoke)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t seekPosition = 600000;
  state->sourceLength = 4 * 1024 * 1024;
  // Start at EOF so read-ahead cannot satisfy the target from the cache.
  // This test requires a physical source seek before revoking its generation.
  state->openPosition = state->sourceLength;
  state->sourceSeekable = true;
  state->sourceData.resize(state->sourceLength, 'A');
  state->blockSeek = true;

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n3://stale-seek")));
  ASSERT_TRUE(WaitForReadExitCount(state, 1));

  auto seek = std::async(std::launch::async,
                         [&cache, seekPosition] { return cache->Seek(seekPosition, SEEK_SET); });
  ASSERT_TRUE(WaitForSeek(state));

  auto close = std::async(std::launch::async, [&cache] { cache->Close(); });
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(
        lock, 1s,
        [state]
        {
          return std::count(state->events.begin(), state->events.end(), "request-cancel") >= 3;
        }));
    state->releaseSeek = true;
    state->condition.notify_all();
  }

  EXPECT_EQ(-1, seek.get());
  close.get();

  std::lock_guard lock(state->mutex);
  ASSERT_EQ(1, state->seekGenerations.size());
  ASSERT_FALSE(state->readGenerations.empty());
  EXPECT_FALSE(state->closeWhileReadActive);
  EXPECT_LT(EventIndex(*state, "seek-enter"), EventIndex(*state, "seek"));
}

TEST(TestFileCacheCancellation, SourceRetryIsCentralAndBounded)
{
  auto state = std::make_shared<SourceState>();
  state->sourceLength = 128 * 1024;
  state->sourceData.assign(state->sourceLength, 'R');
  state->sourceSeekable = true;
  state->blockRead = false;
  state->transientReadFailures = 1;

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n4://central-retry")));
  ASSERT_TRUE(WaitForReadExitCount(state, 2));

  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(1U, state->seekPositions.size());
    ASSERT_GE(state->readOperations.size(), 2U);
    ASSERT_EQ(XFILE::SourceOperationKind::READ, state->readOperations[0].kind);
    ASSERT_EQ(XFILE::SourceOperationKind::READ, state->readOperations[1].kind);
    ASSERT_EQ(0U, state->readOperations[0].parent);
    ASSERT_EQ(1U, state->seekOperations.size());
    EXPECT_EQ(XFILE::SourceOperationKind::SEEK, state->seekOperations.front().kind);
    EXPECT_GT(state->seekOperations.front().parent, state->readOperations[0].sequence);
    EXPECT_EQ(state->seekOperations.front().parent, state->readOperations[1].parent);
    EXPECT_EQ(0, state->seekPositions.front());
    EXPECT_EQ(XFILE::FileOperationStatusCode::SUCCESS, state->lastReadStatus);
  }

  char value = 0;
  EXPECT_EQ(1, cache->Read(&value, 1));
  EXPECT_EQ('R', value);
  cache->Close();
}

TEST(TestFileCacheCancellation, SeekRetryUsesPhysicalSeekIdentity)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t seekPosition = 600000;
  state->sourceLength = 4 * 1024 * 1024;
  state->sourceData.resize(state->sourceLength, 'S');
  state->sourceSeekable = true;
  state->transientSeekFailures = 1;
  // Start with an empty cache at EOF so read-ahead cannot turn this into
  // a logical cache seek. Both attempts must originate at the source.
  state->openPosition = state->sourceLength;

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n4://seek-retry-identity")));
  ASSERT_TRUE(WaitForReadExitCount(state, 1));
  ASSERT_EQ(seekPosition, cache->Seek(seekPosition, SEEK_SET));

  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(2U, state->seekOperations.size());
    EXPECT_EQ(XFILE::SourceOperationKind::SEEK, state->seekOperations[0].kind);
    EXPECT_EQ(XFILE::SourceOperationKind::SEEK, state->seekOperations[1].kind);
    EXPECT_EQ(0U, state->seekOperations[0].parent);
    EXPECT_GT(state->seekOperations[1].parent, state->seekOperations[0].sequence);
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, BoundedPrerollSeekCompletesAfterRequestedPositionIsReady)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 256 * 1024;
  constexpr int64_t target = sourceLength - 100;
  state->sourceLength = sourceLength;
  state->sourceData.assign(sourceLength, 'A');
  state->sourceData[target] = 'B';
  state->sourceSeekable = true;

  auto cache = MakeCache(state);
  ASSERT_TRUE(cache->Open(CURL("n5://worker-owned-seek")));
  ASSERT_TRUE(WaitForReadCount(state, 1));

  auto seek = std::async(std::launch::async,
                         [&cache] { return cache->Seek(target, SEEK_SET); });
  ASSERT_TRUE(WaitForReadGenerationToBecomeStale(state));
  {
    std::lock_guard lock(state->mutex);
    state->blockRead = false;
    state->releaseRead = true;
    state->condition.notify_all();
  }

  ASSERT_EQ(std::future_status::ready, seek.wait_for(1s));
  EXPECT_EQ(target, seek.get());

  char value = 0;
  EXPECT_EQ(1, cache->Read(&value, 1));
  EXPECT_EQ('B', value);
  {
    std::lock_guard lock(state->mutex);
    ASSERT_FALSE(state->seekPositions.empty());
    EXPECT_LE(target - state->seekPositions.back(), 128 * 1024);
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, CacheReuseRepositionsSourceBeforeContinuation)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t distantPosition = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t position = 0; position < sourceLength; ++position)
    state->sourceData[position] = static_cast<char>((position * 37 + (position >> 12) * 101) & 0xff);
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://cache-reuse")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 2));

  std::size_t readsBeforeReuse;
  std::size_t seeksBeforeReuse;
  {
    std::lock_guard lock(state->mutex);
    readsBeforeReuse = state->readPositions.size();
    seeksBeforeReuse = state->seekPositions.size();
  }
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));

  XFILE::SCacheStatus cacheStatus{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &cacheStatus));
  const int64_t retainedBytes = static_cast<int64_t>(cacheStatus.forward);
  const int64_t continuationPosition = cache->GetPosition() + retainedBytes;
  ASSERT_GT(retainedBytes, 0);
  std::vector<char> retained(8192);
  int64_t consumed = 0;
  const ssize_t prefixBytes = cache->Read(retained.data(), retained.size());
  ASSERT_GT(prefixBytes, 0);
  for (ssize_t i = 0; i < prefixBytes; ++i)
    EXPECT_EQ(state->sourceData[i], retained[i]);
  consumed += prefixBytes;
  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(seeksBeforeReuse, state->seekPositions.size())
        << "the consumer must not reposition while requested bytes remain cached";
  }
  while (consumed < retainedBytes)
  {
    const size_t request = static_cast<size_t>(
        std::min<int64_t>(retained.size(), retainedBytes - consumed));
    const ssize_t bytes = cache->Read(retained.data(), request);
    ASSERT_GT(bytes, 0);
    for (ssize_t i = 0; i < bytes; ++i)
      EXPECT_EQ(state->sourceData[consumed + i], retained[i]);
    consumed += bytes;
  }
  char firstContinuation{};
  ASSERT_EQ(1, cache->Read(&firstContinuation, 1));
  EXPECT_EQ(state->sourceData[continuationPosition], firstContinuation);
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(lock, 1s,
                                         [state, readsBeforeReuse, continuationPosition]
    {
      return std::find(state->readPositions.begin() + readsBeforeReuse,
                       state->readPositions.end(), continuationPosition) !=
             state->readPositions.end();
    }));
    ASSERT_FALSE(state->seekPositions.empty());
    EXPECT_EQ(continuationPosition, state->seekPositions.back());
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, RetainedCacheReadCompletesBeforeDeferredProducerAlignment)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t distantPosition = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t position = 0; position < sourceLength; ++position)
    state->sourceData[position] = static_cast<char>((position * 37 + (position >> 12) * 101) & 0xff);
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://retained-cache-independent-reader")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 2));
  ASSERT_TRUE(WaitForSourcePositionAtLeast(state, distantPosition + 1));

  std::size_t seeksBeforeRetainedVisit;
  {
    std::lock_guard lock(state->mutex);
    state->blockSeek = true;
    state->releaseSeek = false;
    state->ignoreSeekCancellation = true;
    state->logicalSeekReturned = false;
    seeksBeforeRetainedVisit = state->seekPositions.size();
  }

  auto retainedSeek = std::async(std::launch::async, [&cache, &state]
  {
    const int64_t result = cache->Seek(0, SEEK_SET);
    std::lock_guard lock(state->mutex);
    state->logicalSeekReturned = true;
    state->condition.notify_all();
    return result;
  });

  bool seekReturnedBeforeAlignment = false;
  {
    std::unique_lock lock(state->mutex);
    const bool advanced = state->condition.wait_for(
        lock, 1s, [state] { return state->logicalSeekReturned || state->seekActive; });
    ASSERT_TRUE(advanced) << "neither the logical seek nor the controlled source seek advanced";
    seekReturnedBeforeAlignment = state->logicalSeekReturned;
    if (!seekReturnedBeforeAlignment)
    {
      state->releaseSeek = true;
      state->condition.notify_all();
    }
  }
  if (!seekReturnedBeforeAlignment)
  {
    retainedSeek.wait();
    retainedSeek.get();
    FAIL() << "retained-region Seek waited for physical producer alignment";
  }
  ASSERT_EQ(0, retainedSeek.get());

  XFILE::SCacheStatus cacheStatus{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &cacheStatus));
  ASSERT_GT(cacheStatus.forward, 8192);
  const int64_t retainedBytes = static_cast<int64_t>(cacheStatus.forward);
  const int64_t retainedEnd = cache->GetPosition() + retainedBytes;
  std::vector<char> buffer(8191);
  int64_t consumed = 0;
  const ssize_t initialBytes = cache->Read(buffer.data(), buffer.size());
  ASSERT_GT(initialBytes, 0);
  for (ssize_t i = 0; i < initialBytes; ++i)
    EXPECT_EQ(state->sourceData[i], buffer[i]);
  consumed += initialBytes;
  std::size_t seeksAfterRetainedPrefix;
  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(seeksBeforeRetainedVisit, state->seekPositions.size())
        << "the producer must stay parked while the retained region satisfies reads";
    seeksAfterRetainedPrefix = state->seekPositions.size();
  }

  while (consumed < retainedBytes)
  {
    const ssize_t bytes = cache->Read(buffer.data(), buffer.size());
    ASSERT_GT(bytes, 0);
    ASSERT_LE(bytes, retainedBytes - consumed);
    if (consumed + bytes == retainedBytes)
    {
      EXPECT_LT(bytes, buffer.size())
          << "the last retained read should return only its covered boundary bytes";
      RecordProperty("boundary_read_bytes", std::to_string(bytes));
      RecordProperty("boundary_read_request_bytes", std::to_string(buffer.size()));
    }
    for (ssize_t i = 0; i < bytes; ++i)
      EXPECT_EQ(state->sourceData[consumed + i], buffer[i])
          << "retained byte differs at absolute source offset " << consumed + i;
    consumed += bytes;
  }

  RecordProperty("retained_read_seek_returned_before_alignment", "true");
  RecordProperty("retained_read_bytes", std::to_string(consumed));
  RecordProperty("physical_seek_delta_during_retained_reads",
                 std::to_string(seeksAfterRetainedPrefix - seeksBeforeRetainedVisit));
  ASSERT_TRUE(WaitForSeek(state)) << "consuming retained coverage must request exact replenishment";
  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(1U, state->seekPositions.size() - seeksBeforeRetainedVisit);
    EXPECT_EQ(retainedEnd, state->seekPositions.back());
    EXPECT_TRUE(state->seekActive);
  }
  RecordProperty("physical_seek_delta_for_frontier_alignment", "1");

  auto continuation = std::async(std::launch::async, [&cache]
  {
    char byte{};
    const ssize_t count = cache->Read(&byte, 1);
    return std::pair{count, byte};
  });
  ASSERT_TRUE(WaitForSeek(state)) << "reading beyond retained coverage must request alignment";
  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(retainedEnd, state->seekPositions.back())
        << "producer must align to the exact committed cache frontier";
    EXPECT_EQ(std::future_status::timeout, continuation.wait_for(0ms));
    state->releaseSeek = true;
    state->condition.notify_all();
  }

  ASSERT_EQ(std::future_status::ready, continuation.wait_for(1s));
  const auto [count, byte] = continuation.get();
  ASSERT_EQ(1, count);
  EXPECT_EQ(state->sourceData[retainedEnd], byte);
  {
    std::lock_guard lock(state->mutex);
    RecordProperty("producer_alignment_absolute_position",
                   std::to_string(state->seekPositions.back()));
    RecordProperty("physical_seek_count_after_replenishment",
                   std::to_string(state->seekPositions.size()));
    RecordProperty("continuation_source_read_position",
                   std::to_string(state->readPositions.back()));
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, SupersedingRetainedSeekRevokesBlockedProducerAlignment)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t distantPosition = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t position = 0; position < sourceLength; ++position)
    state->sourceData[position] = static_cast<char>((position * 37 + (position >> 12) * 101) & 0xff);
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://retained-alignment-supersession")));
  ASSERT_TRUE(WaitForPublishedCacheBytes(*cache, 8192))
      << "initial range must be published before leaving it";
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForPublishedCacheBytes(*cache, 8192))
      << "distant range must be published before leaving it";

  ScopedSeekRelease releaseOnExit{state};
  {
    std::lock_guard lock(state->mutex);
    state->blockSeek = true;
    state->releaseSeek = false;
    state->ignoreSeekCancellation = true;
  }
  ASSERT_TRUE(SeekBeforeSourceRelease(*cache, state, 0));
  XFILE::SCacheStatus status{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &status));
  const int64_t retainedBytes = static_cast<int64_t>(status.forward);
  const int64_t retainedFrontier = cache->GetPosition() + retainedBytes;
  ASSERT_GT(retainedBytes, 0);
  std::vector<char> buffer(8192);
  int64_t consumed = 0;
  while (consumed < retainedBytes)
  {
    const size_t request = static_cast<size_t>(
        std::min<int64_t>(buffer.size(), retainedBytes - consumed));
    const ssize_t bytes = cache->Read(buffer.data(), request);
    ASSERT_GT(bytes, 0);
    for (ssize_t i = 0; i < bytes; ++i)
      EXPECT_EQ(state->sourceData[consumed + i], buffer[i]);
    consumed += bytes;
  }
  ASSERT_TRUE(WaitForSeek(state));

  std::size_t obsoleteSeekCount;
  std::size_t readsAtRevoke;
  int64_t obsoleteFrontier;
  {
    std::lock_guard lock(state->mutex);
    obsoleteSeekCount = state->seekPositions.size();
    readsAtRevoke = state->readPositions.size();
    obsoleteFrontier = state->seekPositions.back();
    EXPECT_EQ(retainedFrontier, obsoleteFrontier);
  }

  // Switching back to the other retained range revokes the alignment, but the
  // controlled transport deliberately ignores cancellation until its explicit
  // latch is released. Cached data must remain independently readable meanwhile.
  ASSERT_TRUE(SeekBeforeSourceRelease(*cache, state, distantPosition));
  {
    std::lock_guard lock(state->mutex);
    ASSERT_TRUE(state->seekActive) << "the old physical source seek must remain latch-blocked";
    EXPECT_EQ(obsoleteSeekCount, state->seekPositions.size());
    EXPECT_EQ(readsAtRevoke, state->readPositions.size());
  }

  std::array<char, 4096> bytes{};
  ASSERT_EQ(static_cast<ssize_t>(bytes.size()), cache->Read(bytes.data(), bytes.size()));
  EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), state->sourceData.begin() + distantPosition));
  {
    std::lock_guard lock(state->mutex);
    EXPECT_TRUE(state->seekActive)
        << "retained bytes must be returned before the source alignment latch is released";
    EXPECT_EQ(readsAtRevoke, state->readPositions.size());
  }

  {
    std::lock_guard lock(state->mutex);
    state->releaseSeek = true;
    state->condition.notify_all();
  }
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(lock, 1s, [state] { return !state->seekActive; }));
    EXPECT_EQ(readsAtRevoke, state->readPositions.size());
  }

  char byte{};
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  ASSERT_EQ(1, cache->Read(&byte, 1));
  EXPECT_EQ(state->sourceData[0], byte);
  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(obsoleteSeekCount, state->seekPositions.size())
        << "multiple retained swaps must not issue another source seek before the frontier";
    EXPECT_EQ(readsAtRevoke, state->readPositions.size())
        << "a revoked source seek must not append data from its obsolete frontier";
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, FailedDeferredAlignmentPreservesCacheAndAllowsExplicitRecovery)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t distantPosition = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t position = 0; position < sourceLength; ++position)
    state->sourceData[position] = static_cast<char>((position * 37 + (position >> 12) * 101) & 0xff);
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://failed-retained-alignment")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 2));
  ASSERT_TRUE(WaitForSourcePositionAtLeast(state, distantPosition + 1));
  {
    std::lock_guard lock(state->mutex);
    state->terminalSeekFailures = 1;
  }

  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  XFILE::SCacheStatus status{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &status));
  const int64_t retainedBytes = static_cast<int64_t>(status.forward);
  std::vector<char> buffer(8192);
  int64_t consumed = 0;
  while (consumed < retainedBytes)
  {
    const size_t request = static_cast<size_t>(
        std::min<int64_t>(buffer.size(), retainedBytes - consumed));
    const ssize_t bytes = cache->Read(buffer.data(), request);
    ASSERT_GT(bytes, 0);
    for (ssize_t i = 0; i < bytes; ++i)
      EXPECT_EQ(state->sourceData[consumed + i], buffer[i]);
    consumed += bytes;
  }
  ASSERT_TRUE(WaitForEventCount(state, "seek-failure", 1));

  char byte{};
  EXPECT_LT(cache->Read(&byte, 1), 0)
      << "uncached continuation must report the failed physical alignment";

  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET))
      << "an explicit seek may re-establish a source position after alignment failure";
  ASSERT_EQ(1, cache->Read(&byte, 1));
  EXPECT_EQ(state->sourceData[distantPosition], byte);
  cache->Close();
}

TEST(TestFileCacheCancellation, CloseCancelsAndJoinsBlockedDeferredAlignment)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t distantPosition = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t position = 0; position < sourceLength; ++position)
    state->sourceData[position] = static_cast<char>((position * 37 + (position >> 12) * 101) & 0xff);
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://close-blocked-retained-alignment")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 2));
  ASSERT_TRUE(WaitForSourcePositionAtLeast(state, distantPosition + 1));
  {
    std::lock_guard lock(state->mutex);
    state->blockSeek = true;
    state->releaseSeek = false;
    state->ignoreSeekCancellation = true;
  }

  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  XFILE::SCacheStatus status{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &status));
  const int64_t retainedBytes = static_cast<int64_t>(status.forward);
  std::vector<char> buffer(8192);
  int64_t consumed = 0;
  while (consumed < retainedBytes)
  {
    const ssize_t bytes = cache->Read(buffer.data(), buffer.size());
    ASSERT_GT(bytes, 0);
    for (ssize_t i = 0; i < bytes; ++i)
      EXPECT_EQ(state->sourceData[consumed + i], buffer[i]);
    consumed += bytes;
  }
  ASSERT_TRUE(WaitForSeek(state));

  std::size_t cancellationCount;
  std::size_t closeCount;
  {
    std::lock_guard lock(state->mutex);
    cancellationCount = static_cast<std::size_t>(
        std::count(state->events.begin(), state->events.end(), "request-cancel"));
    closeCount = static_cast<std::size_t>(
        std::count(state->events.begin(), state->events.end(), "close"));
  }
  auto closing = std::async(std::launch::async, [&cache] { cache->Close(); });
  const bool cancellationRequested =
      WaitForEventCount(state, "request-cancel", cancellationCount + 1);
  const bool closeWaitsForSourceRetirement = closing.wait_for(0ms) == std::future_status::timeout;
  {
    std::lock_guard lock(state->mutex);
    state->releaseSeek = true;
    state->condition.notify_all();
  }
  ASSERT_EQ(std::future_status::ready, closing.wait_for(1s));
  closing.get();
  EXPECT_TRUE(cancellationRequested);
  EXPECT_TRUE(closeWaitsForSourceRetirement)
      << "Close must retain the source until the blocked alignment operation retires";
  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(closeCount + 1,
              static_cast<std::size_t>(
                  std::count(state->events.begin(), state->events.end(), "close")));
    EXPECT_FALSE(state->readActive);
  }
}

TEST(TestFileCacheCancellation, CacheSwapAtEofDoesNotReadFromUnrelatedSourcePosition)
{
  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 8 * 1024 * 1024;
  constexpr int64_t eofSpanPosition = 6 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.assign(sourceLength, 'E');
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://cache-swap-eof")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(eofSpanPosition, cache->Seek(eofSpanPosition, SEEK_SET));
  ASSERT_TRUE(WaitForSourcePosition(state, sourceLength));
  std::size_t readsBeforeEofSwap;
  std::size_t seeksBeforeEofSwap;
  {
    std::lock_guard lock(state->mutex);
    readsBeforeEofSwap = state->readPositions.size();
    seeksBeforeEofSwap = state->seekPositions.size();
  }
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  ASSERT_EQ(eofSpanPosition, cache->Seek(eofSpanPosition, SEEK_SET));

  std::vector<char> eofBytes(4096);
  ASSERT_EQ(static_cast<ssize_t>(eofBytes.size()), cache->Read(eofBytes.data(), eofBytes.size()));
  EXPECT_TRUE(std::all_of(eofBytes.begin(), eofBytes.end(), [](char value) { return value == 'E'; }));

  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(seeksBeforeEofSwap, state->seekPositions.size());
    EXPECT_EQ(readsBeforeEofSwap, state->readPositions.size());
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, PhysicalEofDoesNotStrandRetainedCacheContinuation)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_TRUE(settings);
  struct RestoreCacheMemory
  {
    std::shared_ptr<CSettings> settings;
    int value;
    ~RestoreCacheMemory() { settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, value); }
  } restore{settings, settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE)};
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, 2));

  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t tail = sourceLength - 4096;
  state->sourceLength = sourceLength;
  state->sourceData.resize(sourceLength);
  for (int64_t i = 0; i < sourceLength; ++i)
    state->sourceData[i] = static_cast<char>((i * 37 + (i >> 12) * 101) & 0xff);
  state->sourceSeekable = true;
  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://eof-retained-continuation")));
  char byte{};
  ASSERT_EQ(1, cache->Read(&byte, 1));
  ASSERT_EQ(tail, cache->Seek(tail, SEEK_SET));
  std::vector<char> buffer(8191);
  int64_t position = tail;
  while (position < sourceLength)
  {
    const ssize_t count = cache->Read(buffer.data(), buffer.size());
    ASSERT_GT(count, 0);
    ASSERT_LE(count, sourceLength - position);
    ASSERT_TRUE(std::equal(buffer.begin(), buffer.begin() + count,
                           state->sourceData.begin() + position));
    position += count;
  }
  ASSERT_EQ(0, cache->Read(&byte, 1)); // Proves cache EOF was published, not just cursor-at-end.
  std::size_t seeksBefore;
  {
    std::lock_guard lock(state->mutex);
    seeksBefore = state->seekPositions.size();
  }
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  XFILE::SCacheStatus status{};
  ASSERT_EQ(0, cache->IoControl(XFILE::IOControl::CACHE_STATUS, &status));
  const int64_t frontier = status.forward;
  ASSERT_GT(frontier, 1);
  ASSERT_LT(frontier, tail);
  position = 0;
  while (position < frontier)
  {
    const auto request = static_cast<size_t>(std::min<int64_t>(buffer.size(), frontier - position));
    const ssize_t count = cache->Read(buffer.data(), request);
    ASSERT_GT(count, 0);
    ASSERT_LE(count, frontier - position);
    ASSERT_TRUE(std::equal(buffer.begin(), buffer.begin() + count,
                           state->sourceData.begin() + position));
    position += count;
    if (position < frontier)
    {
      std::lock_guard lock(state->mutex);
      EXPECT_EQ(seeksBefore, state->seekPositions.size());
    }
  }
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(lock, 1s, [&] {
      return state->seekPositions.size() > seeksBefore;
    })) << "physical EOF must not strand a requested retained-cache alignment";
    ASSERT_EQ(seeksBefore + 1, state->seekPositions.size());
    EXPECT_EQ(frontier, state->seekPositions.back());
  }
  ASSERT_EQ(1, cache->Read(&byte, 1));
  EXPECT_EQ(state->sourceData[frontier], byte);
  cache->Close();
}

TEST(TestFileCacheCancellation, SourceSeekResetsEofOnNewlyActivatedCache)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_TRUE(settings);
  struct RestoreCacheMemory
  {
    std::shared_ptr<CSettings> settings;
    int value;
    ~RestoreCacheMemory() { settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, value); }
  } restore{settings, settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE)};
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE, 2));

  auto state = std::make_shared<SourceState>();
  constexpr int64_t sourceLength = 16 * 1024 * 1024;
  constexpr int64_t tail = sourceLength - 4096;
  constexpr int64_t resume = 8 * 1024 * 1024;
  state->sourceLength = sourceLength;
  state->sourceData.assign(sourceLength, 'R');
  state->sourceData[resume] = 'X';
  state->sourceSeekable = true;
  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://cache-swap-stale-eof")));
  char byte{};
  ASSERT_EQ(1, cache->Read(&byte, 1));
  ASSERT_EQ(tail, cache->Seek(tail, SEEK_SET));
  std::vector<char> buffer(8191);
  int64_t position = tail;
  while (position < sourceLength)
  {
    const ssize_t count = cache->Read(buffer.data(), buffer.size());
    ASSERT_GT(count, 0);
    ASSERT_LE(count, sourceLength - position);
    position += count;
  }
  ASSERT_EQ(0, cache->Read(&byte, 1));
  // Switch to the retained beginning without exhausting it. The inactive tail
  // cache still carries EOF, and the next uncached seek will reuse that cache.
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  std::size_t readStarts;
  {
    std::lock_guard lock(state->mutex);
    readStarts = state->readStarts;
    state->blockRead = true;
    state->releaseRead = false;
  }
  ASSERT_EQ(resume, cache->Seek(resume, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, readStarts + 1));
  std::promise<void> readEntering;
  auto entered = readEntering.get_future();
  auto consumer = std::async(std::launch::async, [&] {
    char value{};
    readEntering.set_value();
    const ssize_t count = cache->Read(&value, 1);
    return std::pair{count, value};
  });
  entered.wait();
  const auto pending = consumer.wait_for(100ms);
  {
    std::lock_guard lock(state->mutex);
    state->releaseRead = true;
    state->condition.notify_all();
  }
  const auto [count, value] = consumer.get();
  EXPECT_EQ(std::future_status::timeout, pending)
      << "EOF from the retired tail must not resolve the new generation's read";
  EXPECT_EQ(1, count);
  EXPECT_EQ('X', value);
  cache->Close();
}

TEST(TestFileCacheCancellation, TerminalSourceFailureIsNotRetried)
{
  auto state = std::make_shared<SourceState>();
  state->sourceLength = 128 * 1024;
  state->sourceData.assign(state->sourceLength, 'T');
  state->terminalReadFailure = true;

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n4://terminal-failure")));
  ASSERT_TRUE(WaitForReadExitCount(state, 1));

  {
    std::lock_guard lock(state->mutex);
    EXPECT_TRUE(state->seekPositions.empty());
    EXPECT_EQ(XFILE::FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE,
              state->lastReadStatus);
  }
  cache->Close();
}

TEST(TestFileCacheCancellation, CacheLocalSeekPreservesSourceGeneration)
{
  auto state = std::make_shared<SourceState>();
  state->sourceLength = 3;
  state->sourceSeekable = true;
  state->sourceData = "ABC";

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n3://cache-local-seek")));
  ASSERT_TRUE(WaitForReadExitCount(state, 1));

  char value = 0;
  ASSERT_EQ(1, cache->Read(&value, 1));
  ASSERT_EQ('A', value);
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));

  {
    std::lock_guard lock(state->mutex);
    ASSERT_TRUE(state->activeReadGeneration);
    EXPECT_TRUE(state->activeReadGeneration->IsCurrent());
    EXPECT_TRUE(state->seekGenerations.empty());
  }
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

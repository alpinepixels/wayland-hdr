/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/FileCache.h"
#include "filesystem/FileOperationStatus.h"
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
  bool closeWhileReadActive{false};
  std::shared_ptr<CTransportCancellation> cancellation;
  XFILE::FileOperationStatusCode lastReadStatus{XFILE::FileOperationStatusCode::UNKNOWN};
  XFILE::FileOperationStatusCode lastSeekStatus{XFILE::FileOperationStatusCode::UNKNOWN};
  unsigned int transientReadFailures{0};
  unsigned int transientSeekFailures{0};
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
                                       (m_state->cancellation &&
                                        m_state->cancellation->IsCancelled());
                              });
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

bool WaitForReadActive(const std::shared_ptr<SourceState>& state)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s, [state] { return state->readActive; });
}

bool WaitForSourcePosition(const std::shared_ptr<SourceState>& state, int64_t position)
{
  std::unique_lock lock(state->mutex);
  return state->condition.wait_for(lock, 1s,
                                   [state, position]
                                   { return state->sourcePosition == position; });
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

  auto cache = MakeCache(state, false);
  ASSERT_TRUE(cache->Open(CURL("n4://seek-retry-identity")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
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
  state->sourceData.assign(sourceLength, 'R');
  state->sourceSeekable = true;

  auto cache = MakeCache(state, false, XFILE::READ_MULTI_STREAM);
  ASSERT_TRUE(cache->Open(CURL("n5://cache-reuse")));
  ASSERT_TRUE(WaitForReadCount(state, 1));
  ASSERT_EQ(distantPosition, cache->Seek(distantPosition, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 2));

  std::size_t readsBeforeReuse;
  {
    std::lock_guard lock(state->mutex);
    readsBeforeReuse = state->readPositions.size();
  }
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));

  int64_t continuationPosition{-1};
  {
    std::lock_guard lock(state->mutex);
    ASSERT_EQ(2U, state->seekOperations.size());
    ASSERT_EQ(XFILE::SourceOperationKind::SEEK, state->seekOperations.back().kind);
    ASSERT_GT(state->seekPositions.back(), 0);
    ASSERT_LT(state->seekPositions.back(), sourceLength);

    continuationPosition = state->seekPositions.back();
  }

  // NETWORK_CACHE_REUSE_TEST_SYNC_20260902
  //
  // Seek() completion proves that the cache/source reposition operation has
  // completed, but it does not guarantee that the asynchronously-running
  // FileCache worker has already begun its first continuation read.
  //
  // Wait for positive evidence that a source read actually starts at the
  // physical cache-reuse continuation position. A stale read crossing the
  // seek boundary cannot satisfy this predicate unless it has the exact new
  // physical source position.
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(
        lock, 1s,
        [state, readsBeforeReuse, continuationPosition]
        {
          if (state->readPositions.size() <= readsBeforeReuse)
            return false;

          return std::find(state->readPositions.begin() + readsBeforeReuse,
                           state->readPositions.end(), continuationPosition) !=
                 state->readPositions.end();
        }));
  }
  cache->Close();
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
  ASSERT_EQ(0, cache->Seek(0, SEEK_SET));
  ASSERT_TRUE(WaitForReadCount(state, 3));

  // Hold the previous-generation read at the cache-swap boundary. It must be
  // revoked by the seek, but no replacement source read may start after the
  // EOF cache has become authoritative.
  {
    std::lock_guard lock(state->mutex);
    state->blockRead = true;
    state->releaseRead = false;
    state->condition.notify_all();
  }
  ASSERT_TRUE(WaitForReadActive(state));

  std::size_t readsBeforeEofSwap;
  std::size_t seeksBeforeEofSwap;
  {
    std::lock_guard lock(state->mutex);
    readsBeforeEofSwap = state->readPositions.size();
    seeksBeforeEofSwap = state->seekPositions.size();
  }
  ASSERT_EQ(eofSpanPosition, cache->Seek(eofSpanPosition, SEEK_SET));
  {
    std::unique_lock lock(state->mutex);
    ASSERT_TRUE(state->condition.wait_for(lock, 1s, [state] { return !state->readActive; }));
  }

  {
    std::lock_guard lock(state->mutex);
    EXPECT_EQ(seeksBeforeEofSwap, state->seekPositions.size());
    EXPECT_EQ(readsBeforeEofSwap, state->readPositions.size());
  }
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

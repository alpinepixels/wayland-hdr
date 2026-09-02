/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/CurlFile.h"
#include "filesystem/DllLibCurl.h"
#include "filesystem/File.h"
#include "filesystem/ImageFile.h"
#include "filesystem/MusicDatabaseFile.h"
#include "filesystem/NFSFile.h"
#include "filesystem/OverrideFile.h"
#include "filesystem/ShoutcastFile.h"
#include "filesystem/SourceOperation.h"
#include "filesystem/TransportCancellation.h"
#include "filesystem/UPnPFile.h"
#include "test/TestUtils.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
class CurlTestFile
{
public:
  CurlTestFile()
  {
    m_file = XBMC_CREATETEMPFILE(".txt");
    if (!m_file)
      return;

    const std::string payload(128 * 1024, 'x');
    if (m_file->Write(payload.data(), payload.size()) != static_cast<ssize_t>(payload.size()))
      return;

    m_file->Close();
    m_path = XBMC_TEMPFILEPATH(m_file);
  }

  ~CurlTestFile()
  {
    if (m_file)
      XBMC_DELETETEMPFILE(m_file);
  }

  bool IsValid() const { return m_file && !m_path.empty(); }
  const std::string& Path() const { return m_path; }

private:
  XFILE::CFile* m_file{nullptr};
  std::string m_path;
};

class PassthroughOverrideFile final : public COverrideFile
{
public:
  PassthroughOverrideFile() : COverrideFile(false) {}

protected:
  std::string TranslatePath(const CURL& url) override { return url.Get(); }
};
} // unnamed namespace

TEST(TestTransportCancellation, OperationResultIsScopedToExactOperation)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  const auto read = operations.Next(generation, SourceOperationKind::READ);
  const auto seek = operations.Next(generation, SourceOperationKind::SEEK);

  FileOperationResult result;
  SetOperationResult(result, read,
                     {FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE, -1, 0});

  EXPECT_TRUE(result.operation.Matches(read));
  EXPECT_FALSE(result.operation.Matches(seek));
  EXPECT_EQ(FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE, result.status.code);
}

TEST(TestTransportCancellation, RetryDecisionBindsFailedOperationToRetryChild)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  const auto failedRead = operations.Next(generation, SourceOperationKind::READ);
  const auto retry = operations.Next(generation, SourceOperationKind::RETRY,
                                     failedRead.sequence);
  const SourceRetryDecision decision{generation,
                                     failedRead,
                                     retry,
                                     1,
                                     FileOperationStatusCode::RETRYABLE_TRANSPORT_FAILURE,
                                     SourceRetryDecisionKind::RETRY,
                                     0,
                                     true};

  FileOperationResult retryResult;
  SetOperationResult(retryResult, decision.operation,
                     {FileOperationStatusCode::SUCCESS, 0, 206});
  EXPECT_TRUE(decision.failedOperation.Matches(failedRead));
  EXPECT_TRUE(decision.operation.Matches(retry));
  EXPECT_EQ(failedRead.sequence, decision.operation.parent);
  EXPECT_TRUE(retryResult.operation.Matches(decision.operation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, retryResult.status.code);
}

TEST(TestTransportCancellation, PrematureTransferHasExplicitOutcome)
{
  CCurlFile::CReadState state;
  state.m_buffer.Create(0);
  state.m_stillRunning = 0;
  state.m_fileSize = 2;
  state.m_filePos = 1;

  char buffer = 0;
  FileOperationStatus status;
  EXPECT_EQ(-1, state.Read(&buffer, 1, status));
  EXPECT_EQ(FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, status.code);
  EXPECT_EQ(CURLE_PARTIAL_FILE, status.transportCode);
}

TEST(TestTransportCancellation, CancelIsStickyUntilReset)
{
  CTransportCancellation cancellation;

  EXPECT_FALSE(cancellation.IsCancelled());
  EXPECT_FALSE(cancellation.Event().Wait(std::chrono::milliseconds::zero()));

  cancellation.Cancel();
  EXPECT_TRUE(cancellation.IsCancelled());
  EXPECT_TRUE(cancellation.Event().Wait(std::chrono::milliseconds::zero()));

  cancellation.Reset();
  EXPECT_FALSE(cancellation.IsCancelled());
  EXPECT_FALSE(cancellation.Event().Wait(std::chrono::milliseconds::zero()));
}

TEST(TestTransportCancellation, ConcurrentCancelDoesNotClearAuthority)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  std::vector<std::thread> cancellers;
  cancellers.reserve(8);

  for (int i = 0; i < 8; ++i)
    cancellers.emplace_back([cancellation] { cancellation->Cancel(); });

  for (auto& canceller : cancellers)
    canceller.join();

  EXPECT_TRUE(cancellation->IsCancelled());
  EXPECT_TRUE(cancellation->Event().Wait(std::chrono::milliseconds::zero()));
}

TEST(TestTransportCancellation, CurlReadStateObservesBoundAuthority)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile::CReadState state;
  state.SetTransportCancellation(cancellation);

  EXPECT_FALSE(state.IsTransportCancellationRequested());
  cancellation->Cancel();
  EXPECT_TRUE(state.IsTransportCancellationRequested());

  cancellation->Reset();
  EXPECT_FALSE(state.IsTransportCancellationRequested());
}

TEST(TestTransportCancellation, CancelledOperationCannotBeResurrectedByOuterReset)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile::CReadState state;
  state.SetTransportCancellation(cancellation);
  state.BeginOperation();
  state.CancelOperation();

  cancellation->Cancel();
  cancellation->Reset();

  EXPECT_TRUE(state.IsTransportCancellationRequested());

  state.BeginOperation();
  EXPECT_FALSE(state.IsTransportCancellationRequested());
}

TEST(TestTransportCancellation, MultisessionRotationKeepsCancelledStateRevoked)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile::CReadState active;
  CCurlFile::CReadState standby;
  active.SetTransportCancellation(cancellation);
  standby.SetTransportCancellation(cancellation);
  active.BeginOperation();
  standby.BeginOperation();

  active.CancelOperation();
  cancellation->Cancel();
  cancellation->Reset();

  EXPECT_TRUE(active.IsTransportCancellationRequested());
  EXPECT_FALSE(standby.IsTransportCancellationRequested());

  standby.BeginOperation();
  EXPECT_FALSE(standby.IsTransportCancellationRequested());
  EXPECT_TRUE(active.IsTransportCancellationRequested());
}

#if LIBCURL_VERSION_NUM >= 0x074400 // CURL_AT_LEAST_VERSION(7, 68, 0)
TEST(TestTransportCancellation, CurlPollWakeReleasesBlockedWait)
{
  CURLM* multi = g_curlInterface.multi_init();
  ASSERT_NE(nullptr, multi);

  CCurlFile::CReadState state;
  state.m_multiHandle = multi;

  auto poll = std::async(std::launch::async,
                         [multi]
                         {
                           int numfds = 0;
                           return g_curlInterface.multi_poll(multi, 1000, &numfds);
                         });

  std::this_thread::sleep_for(50ms);
  const auto wakeTime = std::chrono::steady_clock::now();
  state.Wake();

  ASSERT_EQ(std::future_status::ready, poll.wait_for(500ms));
  EXPECT_LT(std::chrono::steady_clock::now() - wakeTime, 500ms);
  EXPECT_EQ(CURLM_OK, poll.get());

  state.m_multiHandle = nullptr;
  EXPECT_EQ(CURLM_OK, g_curlInterface.multi_cleanup(multi));
}
#endif

TEST(TestTransportCancellation, CurlReadKeepsExistingNonCancelledBehavior)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile file;
  file.SetTransportCancellation(cancellation);

  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());
  ASSERT_TRUE(file.Open(CURL("file://" + fixture.Path())));

  std::string contents;
  EXPECT_TRUE(file.ReadData(contents));
  EXPECT_FALSE(contents.empty());

  file.Close();
}

TEST(TestTransportCancellation, CurlOperationResultCarriesIdentity)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  CCurlFile file;

  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());

  const auto openOperation = operations.Next(generation, SourceOperationKind::OPEN);
  FileOperationResult openResult;
  ASSERT_TRUE(file.Open(CURL("file://" + fixture.Path()), openOperation, openResult));
  EXPECT_TRUE(openResult.operation.Matches(openOperation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, openResult.status.code);

  const auto readOperation = operations.Next(generation, SourceOperationKind::READ);
  FileOperationResult readResult;
  char buffer = 0;
  ASSERT_GT(file.Read(&buffer, 1, readOperation, readResult), 0);
  EXPECT_TRUE(readResult.operation.Matches(readOperation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, readResult.status.code);

  const auto seekOperation = operations.Next(generation, SourceOperationKind::SEEK);
  FileOperationResult seekResult = readResult;
  EXPECT_EQ(-1, file.Seek(file.GetLength() + 1, SEEK_SET, seekOperation, seekResult));
  EXPECT_TRUE(seekResult.operation.Matches(seekOperation));
  EXPECT_EQ(FileOperationStatusCode::TERMINAL_TRANSPORT_FAILURE, seekResult.status.code);

  generations.Revoke();
  const auto staleOperation = operations.Next(generation, SourceOperationKind::READ);
  FileOperationResult staleResult = readResult;
  EXPECT_EQ(-1, file.Read(&buffer, 1, staleOperation, staleResult));
  EXPECT_TRUE(staleResult.operation.Matches(staleOperation));
  EXPECT_EQ(FileOperationStatusCode::STALE, staleResult.status.code);

  file.Close();
}

TEST(TestTransportCancellation, ShoutcastOperationResultPreservesOuterIdentity)
{
  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());

  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  CShoutcastFile file;

  const auto openOperation = operations.Next(generation, SourceOperationKind::OPEN);
  FileOperationResult openResult;
  ASSERT_TRUE(file.Open(CURL("file://" + fixture.Path()), openOperation, openResult));
  EXPECT_TRUE(openResult.operation.Matches(openOperation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, openResult.status.code);

  const auto outerRead = operations.Next(generation, SourceOperationKind::READ);
  FileOperationResult readResult;
  char buffer = 0;
  ASSERT_GT(file.Read(&buffer, 1, outerRead, readResult), 0);

  // The caller sees the logical Shoutcast read identity. Curl child
  // identities remain private to the transform and are visible in its
  // NETN8 lifecycle diagnostics.
  EXPECT_TRUE(readResult.operation.Matches(outerRead));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, readResult.status.code);

  file.Close();
}

TEST(TestTransportCancellation, UpnpResolverRejectsRevokedOperationAtRedirectBoundary)
{
  CUPnPFile file;
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  generations.Revoke();

  SourceOperationSequence operations;
  const auto operation = operations.Next(generation, SourceOperationKind::OPEN);
  FileOperationResult result;

  EXPECT_FALSE(static_cast<IFile&>(file).Open(CURL("upnp://device/object"), operation, result));
  EXPECT_TRUE(result.operation.Matches(operation));
  EXPECT_EQ(FileOperationStatusCode::STALE, result.status.code);
}

TEST(TestTransportCancellation, AdoptedWrapperPreservesOperationResultAndCancellationForwarding)
{
  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());

  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  auto cancellation = std::make_shared<CTransportCancellation>();
  PassthroughOverrideFile wrapper;
  wrapper.SetTransportCancellation(cancellation);

  const auto openOperation = operations.Next(generation, SourceOperationKind::OPEN);
  FileOperationResult openResult;
  ASSERT_TRUE(wrapper.Open(CURL("file://" + fixture.Path()), openOperation, openResult));
  EXPECT_TRUE(openResult.operation.Matches(openOperation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, openResult.status.code);

  const auto readOperation = operations.Next(generation, SourceOperationKind::READ);
  FileOperationResult readResult;
  char buffer = 0;
  ASSERT_GT(wrapper.Read(&buffer, 1, readOperation, readResult), 0);
  EXPECT_TRUE(readResult.operation.Matches(readOperation));
  EXPECT_EQ(FileOperationStatusCode::SUCCESS, readResult.status.code);

  wrapper.RequestCancel();
  wrapper.Close();
}

TEST(TestTransportCancellation, NfsBoundaryRejectsRevokedAndCancelledOperations)
{
  CNFSFile file;
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  SourceOperationSequence operations;
  char buffer = 0;

  generations.Revoke();
  const auto staleRead = operations.Next(generation, SourceOperationKind::READ);
  FileOperationResult staleResult;
  EXPECT_EQ(-1, file.Read(&buffer, 1, staleRead, staleResult));
  EXPECT_TRUE(staleResult.operation.Matches(staleRead));
  EXPECT_EQ(FileOperationStatusCode::STALE, staleResult.status.code);

  const auto currentGeneration = generations.Advance();
  auto cancellation = std::make_shared<CTransportCancellation>();
  file.SetTransportCancellation(cancellation);
  cancellation->Cancel();
  const auto cancelledSeek = operations.Next(currentGeneration, SourceOperationKind::SEEK);
  FileOperationResult cancelledResult;
  EXPECT_EQ(-1, file.Seek(0, SEEK_SET, cancelledSeek, cancelledResult));
  EXPECT_TRUE(cancelledResult.operation.Matches(cancelledSeek));
  EXPECT_EQ(FileOperationStatusCode::CANCELLED, cancelledResult.status.code);
}

TEST(TestTransportCancellation, CurlSeekKeepsFirstReadUsable)
{
  CCurlFile file;
  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());
  ASSERT_TRUE(file.Open(CURL("file://" + fixture.Path())));

  char initial = 0;
  ASSERT_GT(file.Read(&initial, 1), 0);
  constexpr int64_t seekPosition = 64 * 1024;
  ASSERT_EQ(seekPosition, file.Seek(seekPosition, SEEK_SET));

  char afterSeek = 0;
  EXPECT_GT(file.Read(&afterSeek, 1), 0);
  EXPECT_EQ(initial, afterSeek);

  file.Close();
}

TEST(TestTransportCancellation, CurlReadObservesCancellationAuthority)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile file;
  file.SetTransportCancellation(cancellation);
  cancellation->Cancel();

  CurlTestFile fixture;
  ASSERT_TRUE(fixture.IsValid());
  ASSERT_TRUE(file.Open(CURL("file://" + fixture.Path())));

  std::string contents;
  EXPECT_FALSE(file.ReadData(contents));

  file.Close();
}

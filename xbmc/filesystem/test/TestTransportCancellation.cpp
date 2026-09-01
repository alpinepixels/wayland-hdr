/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/CurlFile.h"
#include "filesystem/TransportCancellation.h"
#include "test/TestUtils.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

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

TEST(TestTransportCancellation, CurlReadKeepsExistingNonCancelledBehavior)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile file;
  file.SetTransportCancellation(cancellation);

  const std::string path = XBMC_REF_FILE_PATH("/xbmc/filesystem/test/reffile.txt");
  ASSERT_TRUE(file.Open(CURL("file://" + path)));

  std::string contents;
  EXPECT_TRUE(file.ReadData(contents));
  EXPECT_FALSE(contents.empty());

  file.Close();
}

TEST(TestTransportCancellation, CurlReadObservesCancellationAuthority)
{
  auto cancellation = std::make_shared<CTransportCancellation>();
  CCurlFile file;
  file.SetTransportCancellation(cancellation);
  cancellation->Cancel();

  const std::string path = XBMC_REF_FILE_PATH("/xbmc/filesystem/test/reffile.txt");
  ASSERT_TRUE(file.Open(CURL("file://" + path)));

  std::string contents;
  EXPECT_FALSE(file.ReadData(contents));

  file.Close();
}

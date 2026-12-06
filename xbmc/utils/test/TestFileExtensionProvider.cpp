/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "utils/FileExtensionProvider.h"
#include "utils/URIUtils.h"

#include <string>

#include <gtest/gtest.h>

TEST(TestFileExtensionProvider, GettersAnswerEmptyAfterDeinitialization)
{
  // Use local instances to avoid disturbing the global instance for other tests

  // Check non-empty content of list to prove "cold" deinitialization behavior without a doubt
  CFileExtensionProvider dummyProvider;
  dummyProvider.Initialize(CServiceBroker::GetAddonMgr());
  ASSERT_FALSE(dummyProvider.GetCompoundArchiveExtensions().empty())
      << "the test requires a non-empty list (compound archive extensions).";
  dummyProvider.Deinitialize();

  CFileExtensionProvider provider;
  provider.Initialize(CServiceBroker::GetAddonMgr());

  // One list warm, one cold, so both states are covered after deinitialization.
  const std::string warmed = provider.GetVideoExtensions();
  ASSERT_FALSE(warmed.empty()) << "the test requires a non-empty list (video extensions).";

  provider.Deinitialize();

  EXPECT_TRUE(provider.GetCompoundArchiveExtensions().empty()); // "cold" list
  EXPECT_TRUE(provider.GetVideoExtensions().empty());
}

TEST(TestFileExtensionProvider, PictureDetectionPreservesMatchingAcrossLifecycle)
{
  CFileExtensionProvider provider;
  auto check = [&provider]()
  {
    const std::string extensions = provider.GetPictureExtensions() + "|.tbn|.dds";
    for (const char* path : {"", "image.JPG", "image.png", "image.tbn", "image.DDS",
                             "movie.mkv", "archive.tar.gz", ".jpg", "image.jpg.",
                             "/folder.jpg/movie", "https://example.org/image.JPG"})
      EXPECT_EQ(provider.HasPictureExtension(path), URIUtils::HasExtension(path, extensions))
          << path;
  };

  check();
  provider.Initialize(CServiceBroker::GetAddonMgr());
  ASSERT_FALSE(provider.GetPictureExtensions().empty());
  check();
  EXPECT_TRUE(provider.HasPictureExtension("image.tbn"));
  EXPECT_TRUE(provider.HasPictureExtension("image.DDS"));
  provider.Deinitialize();
  EXPECT_TRUE(provider.GetPictureExtensions().empty());
  check();
  EXPECT_FALSE(provider.HasPictureExtension("image.jpg"));
  provider.Initialize(CServiceBroker::GetAddonMgr());
  check();
}

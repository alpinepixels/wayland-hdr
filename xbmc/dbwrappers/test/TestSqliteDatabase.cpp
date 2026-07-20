/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dbwrappers/dataset.h"
#include "dbwrappers/sqlitedataset.h"
#include "filesystem/Directory.h"
#include "platform/Filesystem.h"

#include <system_error>

#include <gtest/gtest.h>

namespace fs = KODI::PLATFORM::FILESYSTEM;

TEST(TestSqliteDatabase, FailedOpenReleasesProvisionalHandle)
{
  std::error_code ec;
  const std::string tempPath = fs::create_temp_directory(ec);
  ASSERT_FALSE(ec);

  dbiplus::SqliteDatabase database;
  database.setHostName(tempPath.c_str());
  database.setDatabase("does-not-exist");

  EXPECT_EQ(database.connect(false), dbiplus::DB_CONNECTION_DATABASE_NOT_FOUND);
  EXPECT_EQ(database.getHandle(), nullptr);

  EXPECT_TRUE(XFILE::CDirectory::RemoveRecursive(tempPath));
}

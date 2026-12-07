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

#include <memory>
#include <string_view>
#include <system_error>

#include <sqlite3.h>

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

TEST(TestSqliteDatabase, TransactionFailureRetainsNativeAuthority)
{
  std::error_code ec;
  const std::string tempPath = fs::create_temp_directory(ec);
  ASSERT_FALSE(ec);
  dbiplus::SqliteDatabase database;
  database.setHostName(tempPath.c_str());
  database.setDatabase("transaction-test");
  ASSERT_EQ(database.connect(true), dbiplus::DB_CONNECTION_OK);
  const char* denied = "BEGIN";
  auto* handle = database.getHandle();
  const auto authorizer = [](void* context, int action, const char* argument, const char*,
                             const char*, const char*) {
    const auto deniedOperation = *static_cast<const char**>(context);
    return action == SQLITE_TRANSACTION && argument && deniedOperation &&
                   std::string_view(argument) == deniedOperation
               ? SQLITE_DENY
               : SQLITE_OK;
  };
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, authorizer, &denied));
  EXPECT_THROW(database.start_transaction(), dbiplus::DbErrors);
  EXPECT_FALSE(database.in_transaction());
  denied = nullptr;
  ASSERT_NO_THROW(database.start_transaction());
  EXPECT_TRUE(database.in_transaction());
  denied = "COMMIT";
  EXPECT_THROW(database.commit_transaction(), dbiplus::DbErrors);
  EXPECT_TRUE(database.in_transaction());
  denied = "ROLLBACK";
  EXPECT_THROW(database.rollback_transaction(), dbiplus::DbErrors);
  EXPECT_TRUE(database.in_transaction());
  denied = nullptr;
  EXPECT_NO_THROW(database.rollback_transaction());
  EXPECT_FALSE(database.in_transaction());
  EXPECT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  database.disconnect();
  EXPECT_FALSE(database.in_transaction());
  EXPECT_TRUE(XFILE::CDirectory::RemoveRecursive(tempPath));
}

TEST(TestSqliteDatabase, SelectQueryMaterializesAndReleasesRows)
{
  std::error_code ec;
  const std::string tempPath = fs::create_temp_directory(ec);
  ASSERT_FALSE(ec);

  dbiplus::SqliteDatabase database;
  database.setHostName(tempPath.c_str());
  database.setDatabase("query-performance-test");
  ASSERT_EQ(database.connect(true), dbiplus::DB_CONNECTION_OK);

  std::unique_ptr<dbiplus::Dataset> dataset{database.CreateDataset()};
  ASSERT_NE(dataset, nullptr);
  ASSERT_TRUE(dataset->query("SELECT 1729 AS value UNION ALL SELECT 3141"));
  EXPECT_EQ(dataset->num_rows(), 2);
  EXPECT_TRUE(dataset->seek(1));
  dataset->close();

  ASSERT_TRUE(dataset->query("SELECT 2718 AS value WHERE 0"));
  EXPECT_EQ(dataset->num_rows(), 0);
  dataset->close();
  EXPECT_THROW(dataset->query("SELECT value FROM missing_table"), dbiplus::DbErrors);

  database.disconnect();
  EXPECT_TRUE(XFILE::CDirectory::RemoveRecursive(tempPath));
}

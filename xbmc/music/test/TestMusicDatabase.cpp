/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "dbwrappers/sqlitedataset.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "music/MusicDatabase.h"
#include "music/tags/MusicInfoTag.h"
#include "settings/AdvancedSettings.h"
#include "utils/SortUtils.h"

#include <sqlite3.h>

#include <gtest/gtest.h>

namespace
{
constexpr const char* DB_NAME = "TestMusicDatabase";

class PlaybackTestMusicDatabase : public CMusicDatabase
{
public:
  sqlite3* SqliteHandle()
  {
    return static_cast<dbiplus::SqliteDatabase*>(m_pDB.get())->getHandle();
  }
};

class TestMusicDatabase : public testing::Test
{
protected:
  void SetUp() override
  {
    m_settings.type = "sqlite3";
    m_settings.host = CSpecialProtocol::TranslatePath("special://temp/");
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED, m_db.Connect(DB_NAME, m_settings, true));
  }

  void TearDown() override
  {
    m_db.Close();
    XFILE::CFile::Delete(m_settings.host + DB_NAME + ".db");
  }

  void ExpectNoScratchTables()
  {
    EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' "
                                       "AND name IN ('tempDisco', 'tempAlbum')"));
  }

  DatabaseSettings m_settings;
  PlaybackTestMusicDatabase m_db;
};
} // namespace

TEST_F(TestMusicDatabase, DiscographyCleansUpAfterSuccess)
{
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO discography VALUES (2, 'Album', '2026', 'release')"));
  CFileItemList items;
  EXPECT_TRUE(m_db.GetArtistDiscography(2, items));
  EXPECT_EQ(1, items.Size());
  ExpectNoScratchTables();
}

TEST_F(TestMusicDatabase, DiscographyCleansUpAfterEmptyResult)
{
  CFileItemList items;
  EXPECT_TRUE(m_db.GetArtistDiscography(2, items));
  EXPECT_EQ(0, items.Size());
  ExpectNoScratchTables();
}

TEST_F(TestMusicDatabase, DiscographyCleansUpAfterQueryError)
{
  ASSERT_TRUE(m_db.ExecuteQuery("DROP TABLE discography"));
  CFileItemList items;
  EXPECT_FALSE(m_db.GetArtistDiscography(2, items));
  ExpectNoScratchTables();
}

TEST_F(TestMusicDatabase, DiscographyRecoversLeftoverTables)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE tempDisco (strAlbum TEXT)"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE tempAlbum (strAlbum TEXT)"));
  CFileItemList items;
  EXPECT_TRUE(m_db.GetArtistDiscography(2, items));
  EXPECT_EQ(0, items.Size());
  ExpectNoScratchTables();
}

TEST_F(TestMusicDatabase, FacetArtistCountDistinguishesFailureFromZero)
{
  CFileItemList items;
  ASSERT_TRUE(m_db.GetArtistsByWhere("musicdb://artists/", items, SortDescription(),
                                     CDatabase::Filter("1 = 0"), true));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(0, items.Get(0)->GetProperty("total").asInteger());
  items.Clear();
  EXPECT_FALSE(m_db.GetArtistsByWhere("musicdb://artists/", items, SortDescription(),
                                      CDatabase::Filter("missing_facet_column = 1"), true));
  EXPECT_EQ(0, items.Size());
}

TEST_F(TestMusicDatabase, FacetAlbumCountDistinguishesFailureFromZero)
{
  CFileItemList items;
  ASSERT_TRUE(m_db.GetAlbumsByWhere("musicdb://albums/", items, SortDescription(),
                                    CDatabase::Filter("1 = 0"), true));
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ(0, items.Get(0)->GetProperty("total").asInteger());
  items.Clear();
  EXPECT_FALSE(m_db.GetAlbumsByWhere("musicdb://albums/", items, SortDescription(),
                                     CDatabase::Filter("missing_facet_column = 1"), true));
  EXPECT_EQ(0, items.Size());
}

TEST_F(TestMusicDatabase, FacetMusicLabelEmptyQueryIsSuccessful)
{
  CFileItemList items;
  EXPECT_TRUE(m_db.GetMusicLabelsNav("musicdb://albums/", items, CDatabase::Filter("1 = 0")));
  EXPECT_EQ(0, items.Size());
  EXPECT_FALSE(m_db.GetMusicLabelsNav("musicdb://albums/", items,
                                      CDatabase::Filter("missing_facet_column = 1")));
  EXPECT_EQ(0, items.Size());
}

TEST_F(TestMusicDatabase, RangeQueryReturnsBothBounds)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value INTEGER)"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES (-5), (0), (12), (99)"));
  int lower = 101, upper = 102;
  ASSERT_TRUE(m_db.GetIntegerRange("range_test", "value", " WHERE value < 99", lower, upper));
  EXPECT_EQ(-5, lower);
  EXPECT_EQ(12, upper);
}

TEST_F(TestMusicDatabase, RangeQueryEmptyAndNullAreSuccessful)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value INTEGER)"));
  int lower = 101, upper = 102;
  ASSERT_TRUE(m_db.GetIntegerRange("range_test", "value", "", lower, upper));
  EXPECT_EQ(0, lower);
  EXPECT_EQ(0, upper);
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES (NULL), (NULL)"));
  lower = 101;
  upper = 102;
  ASSERT_TRUE(m_db.GetIntegerRange("range_test", "value", "", lower, upper));
  EXPECT_EQ(0, lower);
  EXPECT_EQ(0, upper);
}

TEST_F(TestMusicDatabase, RangeQueryFailureRetainsBothBoundsAndRecovers)
{
  int lower = 101, upper = 102;
  EXPECT_FALSE(m_db.GetIntegerRange("missing_range_table", "value", "", lower, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, upper);
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value INTEGER)"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES (0), (NULL)"));
  ASSERT_TRUE(m_db.GetIntegerRange("range_test", "value", "", lower, upper));
  EXPECT_EQ(0, lower);
  EXPECT_EQ(0, upper);
}

TEST_F(TestMusicDatabase, RangeQueryRejectsMalformedAndOverflowingBounds)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value TEXT)"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES ('12'), ('not a number')"));
  int lower = 101, upper = 102;
  EXPECT_FALSE(m_db.GetIntegerRange("range_test", "value", "", lower, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, upper);
  ASSERT_TRUE(m_db.ExecuteQuery("DELETE FROM range_test"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES ('1'), ('2147483648')"));
  EXPECT_FALSE(m_db.GetIntegerRange("range_test", "value", "", lower, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, upper);
}

TEST_F(TestMusicDatabase, RangeQueryRejectsMultipleAggregateRows)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value INTEGER)"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES (1), (2)"));
  int lower = 101, upper = 102;
  EXPECT_FALSE(m_db.GetIntegerRange("range_test", "value", " GROUP BY value", lower, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, upper);
}

TEST_F(TestMusicDatabase, RangeQueryPreservesPreparedDateExpression)
{
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE range_test (value TEXT)"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO range_test VALUES ('1969-12-31'), ('1970-01-02')"));
  const std::string field = m_db.PrepareSQL("CAST(strftime(\"%%s\", value) AS INTEGER)");
  int lower = 101, upper = 102;
  ASSERT_TRUE(m_db.GetIntegerRange("range_test", field, "", lower, upper));
  EXPECT_EQ(-86400, lower);
  EXPECT_EQ(86400, upper);
}

TEST_F(TestMusicDatabase, PlaybackProgressCommitsCountAndBookmark)
{
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO song (idSong,iTimesPlayed) VALUES (42,3)"));
  CFileItem item("musicdb://songs/42.mp3", false);
  item.SetDynPath("/books/story.m4b");
  item.GetMusicInfoTag()->SetAlbum("Story");
  const auto result = m_db.SavePlaybackProgress(item, true, 12000);
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->playCountChanged);
  EXPECT_TRUE(result->resumeChanged);
  EXPECT_EQ("4", m_db.GetSingleValue("SELECT iTimesPlayed FROM song WHERE idSong=42"));
  EXPECT_EQ("12000", m_db.GetSingleValue("SELECT bookmark FROM audiobook"));
  EXPECT_FALSE(m_db.InTransaction());
}

TEST_F(TestMusicDatabase, PlaybackProgressSkipsUnchangedAndAbsentBookmarks)
{
  CFileItem item("/books/story.m4b", false);
  auto result = m_db.SavePlaybackProgress(item, false, 0);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->resumeChanged);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM audiobook"));
  item.GetMusicInfoTag()->SetAlbum("Story");
  ASSERT_TRUE(m_db.SavePlaybackProgress(item, false, 1234));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER reject_rewrite BEFORE UPDATE ON audiobook "
                                "BEGIN SELECT RAISE(ABORT,'unnecessary write'); END"));
  result = m_db.SavePlaybackProgress(item, false, 1234);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->resumeChanged);
  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER reject_rewrite"));
  result = m_db.SavePlaybackProgress(item, false, 0);
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->resumeChanged);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT bookmark FROM audiobook"));
}

TEST_F(TestMusicDatabase, PlaybackProgressBookmarkFailureRollsBackCount)
{
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO song (idSong,iTimesPlayed) VALUES (42,3)"));
  CFileItem item("musicdb://songs/42.mp3", false);
  item.SetDynPath("/books/story.m4b");
  item.GetMusicInfoTag()->SetAlbum("Story");
  ASSERT_TRUE(m_db.SavePlaybackProgress(item, false, 100));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER reject_bookmark BEFORE UPDATE ON audiobook "
                                "BEGIN SELECT RAISE(ABORT,'write failure'); END"));
  EXPECT_FALSE(m_db.SavePlaybackProgress(item, true, 200));
  EXPECT_FALSE(m_db.InTransaction());
  EXPECT_EQ("3", m_db.GetSingleValue("SELECT iTimesPlayed FROM song WHERE idSong=42"));
  EXPECT_EQ("100", m_db.GetSingleValue("SELECT bookmark FROM audiobook"));
}

TEST_F(TestMusicDatabase, PlaybackProgressCommitFailureRollsBackBothWrites)
{
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO song (idSong,iTimesPlayed) VALUES (42,3)"));
  CFileItem item("musicdb://songs/42.mp3", false);
  item.SetDynPath("/books/story.m4b");
  item.GetMusicInfoTag()->SetAlbum("Story");
  ASSERT_TRUE(m_db.SavePlaybackProgress(item, false, 100));
  const auto denyCommit = [](void*, int action, const char* argument, const char*, const char*,
                             const char*) {
    return action == SQLITE_TRANSACTION && argument && std::string_view(argument) == "COMMIT"
               ? SQLITE_DENY : SQLITE_OK;
  };
  auto* handle = m_db.SqliteHandle();
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, denyCommit, nullptr));
  const auto result = m_db.SavePlaybackProgress(item, true, 200);
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  EXPECT_FALSE(result);
  EXPECT_FALSE(m_db.InTransaction());
  EXPECT_EQ("3", m_db.GetSingleValue("SELECT iTimesPlayed FROM song WHERE idSong=42"));
  EXPECT_EQ("100", m_db.GetSingleValue("SELECT bookmark FROM audiobook"));
}

TEST_F(TestMusicDatabase, PlaybackProgressRejectsExistingTransaction)
{
  CFileItem item("/books/story.m4b", false);
  m_db.BeginTransaction();
  ASSERT_TRUE(m_db.InTransaction());
  EXPECT_FALSE(m_db.SavePlaybackProgress(item, false, 0));
  EXPECT_TRUE(m_db.InTransaction());
  m_db.RollbackTransaction();
}

TEST_F(TestMusicDatabase, PlaybackProgressDistinguishesUnindexedFileFromMissingLibrarySong)
{
  CFileItem ordinary("/music/unindexed.mp3", false);
  auto result = m_db.SavePlaybackProgress(ordinary, true, std::nullopt);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->playCountChanged);
  CFileItem library("musicdb://songs/42.mp3", false);
  EXPECT_FALSE(m_db.SavePlaybackProgress(library, true, std::nullopt));
  EXPECT_FALSE(m_db.InTransaction());
}

TEST_F(TestMusicDatabase, PlaybackProgressSelectsExactChapter)
{
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO path (idPath,strPath) VALUES (42,'/books/')"));
  ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO song (idSong,idPath,strFileName,iStartOffset,iTimesPlayed) "
                                "VALUES (42,42,'story.m4b',0,3),(43,42,'story.m4b',1000,7)"));
  CFileItem item("/books/story.m4b", false);
  item.SetStartOffset(1000);
  const auto result = m_db.SavePlaybackProgress(item, true, std::nullopt);
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->playCountChanged);
  EXPECT_EQ("3", m_db.GetSingleValue("SELECT iTimesPlayed FROM song WHERE idSong=42"));
  EXPECT_EQ("8", m_db.GetSingleValue("SELECT iTimesPlayed FROM song WHERE idSong=43"));
}

TEST_F(TestMusicDatabase, PlaybackProgressLookupFailureDoesNotCreateBookmark)
{
  CFileItem item("/books/story.m4b", false);
  item.GetMusicInfoTag()->SetAlbum("Story");
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE audiobook RENAME TO old_audiobook"));
  EXPECT_FALSE(m_db.SavePlaybackProgress(item, false, 1234));
  EXPECT_FALSE(m_db.InTransaction());
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM old_audiobook"));
}

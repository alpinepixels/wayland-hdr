/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "cores/VideoSettings.h"
#include "dbwrappers/Database.h"
#include "dbwrappers/sqlitedataset.h"
#include "filesystem/Directory.h"
#include "platform/Filesystem.h"
#include "settings/AdvancedSettings.h"
#include "video/VideoDatabase.h"
#include "utils/StreamDetails.h"
#include "utils/SaveFileStateJob.h"

#include <chrono>
#include <future>
#include <string_view>
#include <system_error>

#include <sqlite3.h>

#include <gtest/gtest.h>

namespace
{
namespace fs = KODI::PLATFORM::FILESYSTEM;

class TestableVideoDatabase : public CVideoDatabase
{
public:
  using CDatabase::GetDBVersion;
  using CVideoDatabase::EnsureDownstreamVideoSettingsSchema;

  bool CommitTransaction() override { return CDatabase::CommitTransaction(); }

  sqlite3* SqliteHandle()
  {
    return static_cast<dbiplus::SqliteDatabase*>(m_pDB.get())->getHandle();
  }

  unsigned int datePreparations{0};
  bool useControlledDate{false};
  bool preparedWhileWriting{false};

protected:
  CDateTime GetDateAdded(const std::string& filename, CDateTime dateAdded) override
  {
    ++datePreparations;
    preparedWhileWriting |= InTransaction();
    if (useControlledDate && !dateAdded.IsValid())
      return CDateTime::FromDBDateTime("2020-01-02 03:04:05");
    return CVideoDatabase::GetDateAdded(filename, dateAdded);
  }
};

class TestVideoDatabaseDownstreamSchema : public ::testing::Test
{
protected:
  void SetUp() override
  {
    std::error_code error;
    m_tempPath = fs::create_temp_directory(error);
    ASSERT_FALSE(error);

    DatabaseSettings settings;
    settings.type = "sqlite3";
    settings.host = m_tempPath;
    ASSERT_EQ(m_database.Connect("MyVideos149", settings, true),
              CDatabase::ConnectionState::STATE_CONNECTED);
  }

  void TearDown() override
  {
    m_database.Close();
    EXPECT_TRUE(XFILE::CDirectory::RemoveRecursive(m_tempPath));
  }

  TestableVideoDatabase m_database;
  std::string m_tempPath;
};

TEST_F(TestVideoDatabaseDownstreamSchema, ExistingPlaybackFileDoesNotPrepareDateAgain)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/video.mkv"};
  const int id = m_database.AddFile(path);
  ASSERT_GT(id, 0);
  ASSERT_EQ(1u, m_database.datePreparations);

  // Exercise the same three native operations used by playback persistence.
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 25.0;
  bookmark.totalTimeInSeconds = 100.0;
  CStreamDetails streams;
  EXPECT_TRUE(m_database.UpdateLastPlayed(item).IsValid());
  EXPECT_TRUE(m_database.AddBookMarkToFile(path, bookmark, CBookmark::RESUME));
  EXPECT_TRUE(m_database.SetStreamDetailsForFile(streams, path));
  EXPECT_EQ(id, m_database.AddFile(path));
  EXPECT_EQ(1u, m_database.datePreparations);
  EXPECT_EQ(1, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
  EXPECT_EQ("2020-01-02 03:04:05", m_database.GetSingleValue("SELECT dateAdded FROM files"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, NewFileAndExplicitUpdateRetainDatePreparation)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/first.mkv"};
  const std::string otherPath{"https://example.invalid/second.mkv"};
  const int id = m_database.AddFile(path);
  ASSERT_GT(id, 0);
  ASSERT_GT(m_database.AddFile(otherPath), 0);
  EXPECT_EQ(2u, m_database.datePreparations);

  const auto changed = CDateTime::FromDBDateTime("2021-02-03 04:05:06");
  EXPECT_EQ(id, m_database.AddFile(path, "", changed));
  EXPECT_EQ(2u, m_database.datePreparations);
  EXPECT_EQ("2020-01-02 03:04:05",
            m_database.GetSingleValue("files", "dateAdded", "strFileName='first.mkv'"));
  EXPECT_EQ(id, m_database.AddOrUpdateFile(path, "", CVideoDatabase::FileRecord{.m_dateAdded = changed},
                                         CVideoDatabase::FileExistsAction::ACTION_UPDATE));
  EXPECT_EQ(3u, m_database.datePreparations);
  EXPECT_EQ("2021-02-03 04:05:06",
            m_database.GetSingleValue("files", "dateAdded", "strFileName='first.mkv'"));
  EXPECT_EQ(2, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackInsertionPreparesBeforeWriterAndPreservesRollback)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/prepared.mkv"};
  CFileItem item(path, false);
  const auto prepared = m_database.PreparePlayCountFile(item);
  ASSERT_TRUE(prepared);
  EXPECT_EQ(1u, m_database.datePreparations);
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  EXPECT_TRUE(m_database.UpdateLastPlayed(item, &*prepared).IsValid());
  EXPECT_EQ(1u, m_database.datePreparations);
  EXPECT_FALSE(m_database.preparedWhileWriting);
  m_database.RollbackTransaction();
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
  const auto retry = m_database.PreparePlaybackFile(path);
  ASSERT_TRUE(retry);
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  CBookmark bookmark;
  bookmark.timeInSeconds = 25.0;
  bookmark.totalTimeInSeconds = 100.0;
  EXPECT_TRUE(m_database.AddBookMarkToFile(path, bookmark, CBookmark::RESUME, &*retry));
  ASSERT_TRUE(m_database.CommitPlaybackStateTransaction());
  EXPECT_EQ(2u, m_database.datePreparations);
  const auto existing = m_database.PreparePlaybackFile(path);
  ASSERT_TRUE(existing);
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  CStreamDetails streams;
  EXPECT_TRUE(m_database.SetStreamDetailsForFile(streams, path, &*existing));
  ASSERT_TRUE(m_database.CommitPlaybackStateTransaction());
  EXPECT_EQ(2u, m_database.datePreparations);
  EXPECT_FALSE(m_database.preparedWhileWriting);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PreparedPlaybackFileRejectsWrongOrRetiredIdentity)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/prepared.mkv"};
  ASSERT_GT(m_database.AddFile(path), 0);
  const auto prepared = m_database.PreparePlaybackFile(path);
  ASSERT_TRUE(prepared);
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  EXPECT_FALSE(m_database.PreparePlaybackFile(path));
  CStreamDetails streams;
  EXPECT_FALSE(m_database.SetStreamDetailsForFile(streams, "https://example.invalid/other.mkv",
                                                  &*prepared));
  ASSERT_TRUE(m_database.ExecuteQuery("DELETE FROM files"));
  EXPECT_FALSE(m_database.SetStreamDetailsForFile(streams, path, &*prepared));
  m_database.RollbackTransaction();
  EXPECT_EQ(1u, m_database.datePreparations);
  EXPECT_FALSE(m_database.preparedWhileWriting);
}

TEST(TestVideoDatabaseOpen, ReadyDatabaseOpensWhileAnotherConnectionOwnsWriter)
{
  using namespace std::chrono_literals;
  auto& manager = CServiceBroker::GetDatabaseManager();
  if (!manager.CanOpen("MyVideos"))
  {
    ASSERT_TRUE(manager.Initialize());
  }
  ASSERT_TRUE(manager.CanOpen("MyVideos"));

  TestableVideoDatabase writer;
  ASSERT_TRUE(writer.Open());
  ASSERT_EQ(1, writer.GetSingleValueInt("SELECT schemaVersion FROM kodi_wayland_hdr_schema "
                                        "WHERE component='video_settings'"));
  // Hold a real SQLite RESERVED write transaction, not a synthetic mutex. A read/open is
  // allowed; BEGIN IMMEDIATE on a second connection is not.
  ASSERT_EQ(SQLITE_OK, sqlite3_exec(writer.SqliteHandle(), "BEGIN IMMEDIATE", nullptr, nullptr,
                                    nullptr));
  std::promise<void> entered;
  auto started = entered.get_future();
  auto reader = std::async(std::launch::async, [&entered] {
    entered.set_value();
    CVideoDatabase database;
    const bool opened = database.Open();
    if (opened)
      database.Close();
    return opened;
  });
  started.wait();
  const auto beforeWriterRelease = reader.wait_for(5s);
  // Always release the writer before waiting for the reader, including on the old implementation.
  const int rollback = sqlite3_exec(writer.SqliteHandle(), "ROLLBACK", nullptr, nullptr, nullptr);
  const bool opened = reader.get();
  EXPECT_EQ(SQLITE_OK, rollback);
  EXPECT_EQ(std::future_status::ready, beforeWriterRelease);
  EXPECT_TRUE(opened);
  writer.Close();
}

TEST_F(TestVideoDatabaseDownstreamSchema, NestedOpenDoesNotRunSchemaMaintenance)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
  int writes = 0;
  const auto authorizer = [](void* context, int action, const char*, const char*, const char*,
                             const char*) {
    if (action == SQLITE_TRANSACTION || action == SQLITE_CREATE_TABLE || action == SQLITE_ALTER_TABLE ||
        action == SQLITE_INSERT || action == SQLITE_UPDATE || action == SQLITE_DELETE)
    {
      ++*static_cast<int*>(context);
      return SQLITE_DENY;
    }
    return SQLITE_OK;
  };
  auto* handle = m_database.SqliteHandle();
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, authorizer, &writes));
  const bool opened = m_database.Open();
  EXPECT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  EXPECT_TRUE(opened);
  EXPECT_EQ(0, writes);
  if (opened)
    m_database.Close();
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackStateCommitFailureDoesNotPublishSuccess)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
  ASSERT_TRUE(m_database.ExecuteQuery("INSERT INTO settings (idFile) VALUES (42)"));
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  ASSERT_TRUE(m_database.ExecuteQuery("UPDATE settings SET Brightness=12 WHERE idFile=42"));
  // A denied native COMMIT must be reported as a failure and rolled back by the scoped commit.
  const auto authorizer = [](void*, int action, const char* argument, const char*, const char*,
                             const char*) {
    return action == SQLITE_TRANSACTION && argument && std::string_view(argument) == "COMMIT"
               ? SQLITE_DENY
               : SQLITE_OK;
  };
  auto* handle = m_database.SqliteHandle();
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, authorizer, nullptr));
  EXPECT_FALSE(m_database.CommitPlaybackStateTransaction());
  EXPECT_FALSE(m_database.InTransaction());
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  EXPECT_NE(12, m_database.GetSingleValueInt("SELECT Brightness FROM settings WHERE idFile=42"));
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  ASSERT_TRUE(m_database.ExecuteQuery("UPDATE settings SET Brightness=23 WHERE idFile=42"));
  EXPECT_TRUE(m_database.CommitPlaybackStateTransaction());
  EXPECT_EQ(23, m_database.GetSingleValueInt("SELECT Brightness FROM settings WHERE idFile=42"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, FreshDatabaseKeepsOfficialSchemaLineage)
{
  ASSERT_EQ(m_database.GetDBVersion(), 149);
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());

  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT COUNT(*) FROM pragma_table_info('settings') WHERE name='PeakDetection'"),
            0);
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT schemaVersion FROM kodi_wayland_hdr_schema "
                "WHERE component='video_settings'"),
            1);
}

TEST_F(TestVideoDatabaseDownstreamSchema, VersionOneTableGainsDebandColumnWithoutRaisingTheVersion)
{
  // Exactly what a version-1 build created.
  ASSERT_TRUE(m_database.ExecuteQuery(
      "CREATE TABLE kodi_wayland_hdr_schema "
      "(component VARCHAR(64) PRIMARY KEY, schemaVersion INTEGER NOT NULL)"));
  ASSERT_TRUE(m_database.ExecuteQuery(
      "INSERT INTO kodi_wayland_hdr_schema VALUES ('video_settings', 1)"));
  ASSERT_TRUE(m_database.ExecuteQuery(
      "CREATE TABLE kodi_wayland_hdr_video_settings "
      "(idFile INTEGER PRIMARY KEY, peakDetection INTEGER NOT NULL DEFAULT 1)"));
  ASSERT_TRUE(m_database.ExecuteQuery("INSERT INTO settings (idFile) VALUES (42)"));
  ASSERT_TRUE(m_database.ExecuteQuery(
      "INSERT INTO kodi_wayland_hdr_video_settings (idFile, peakDetection) VALUES (42, 0)"));

  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT COUNT(*) FROM pragma_table_info('kodi_wayland_hdr_video_settings') "
                "WHERE name='deband'"),
            1);
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT peakDetection FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            0);
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT deband FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            0);
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT schemaVersion FROM kodi_wayland_hdr_schema "
                "WHERE component='video_settings'"),
            1);
  // Idempotent: a second open neither fails nor adds the column again.
  EXPECT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
}

TEST_F(TestVideoDatabaseDownstreamSchema, DebandPresetRoundTripsAndInvalidFallsBackToOff)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());

  CVideoSettings written;
  written.m_DebandPreset = VS_DEBAND_HIGH;
  written.m_PeakDetectionPreference = VS_PEAKDETECTION_OFF;
  m_database.SetVideoSettings(42, written);

  CVideoSettings read;
  ASSERT_TRUE(m_database.GetVideoSettings(42, read));
  EXPECT_EQ(read.m_DebandPreset, VS_DEBAND_HIGH);
  EXPECT_EQ(read.m_PeakDetectionPreference, VS_PEAKDETECTION_OFF);

  ASSERT_TRUE(m_database.ExecuteQuery(
      "UPDATE kodi_wayland_hdr_video_settings SET deband=99 WHERE idFile=42"));
  ASSERT_TRUE(m_database.GetVideoSettings(42, read));
  EXPECT_EQ(read.m_DebandPreset, VS_DEBAND_OFF);
}

TEST_F(TestVideoDatabaseDownstreamSchema, MigratesLegacyPeakDetectionOnce)
{
  ASSERT_TRUE(m_database.ExecuteQuery(
      "ALTER TABLE settings ADD PeakDetection INTEGER DEFAULT 1"));
  ASSERT_TRUE(m_database.ExecuteQuery(
      "INSERT INTO settings (idFile, PeakDetection) VALUES (42, 2)"));

  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT peakDetection FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            2);

  ASSERT_TRUE(m_database.ExecuteQuery("UPDATE settings SET PeakDetection=0 WHERE idFile=42"));
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT peakDetection FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            2);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PeakDetectionRoundTripsOutsideOfficialSettingsTable)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());

  CVideoSettings written;
  written.m_PeakDetectionPreference = VS_PEAKDETECTION_OFF;
  m_database.SetVideoSettings(42, written);

  CVideoSettings read;
  ASSERT_TRUE(m_database.GetVideoSettings(42, read));
  EXPECT_EQ(read.m_PeakDetectionPreference, VS_PEAKDETECTION_OFF);
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT COUNT(*) FROM pragma_table_info('settings') WHERE name='PeakDetection'"),
            0);
}

TEST_F(TestVideoDatabaseDownstreamSchema, InvalidPersistedPreferenceFallsBackToAuto)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());

  CVideoSettings written;
  m_database.SetVideoSettings(42, written);
  ASSERT_TRUE(m_database.ExecuteQuery(
      "UPDATE kodi_wayland_hdr_video_settings SET peakDetection=99 WHERE idFile=42"));

  CVideoSettings read;
  ASSERT_TRUE(m_database.GetVideoSettings(42, read));
  EXPECT_EQ(read.m_PeakDetectionPreference, VS_PEAKDETECTION_AUTO);
}

TEST_F(TestVideoDatabaseDownstreamSchema, ErasingVideoSettingsAlsoErasesDownstreamValues)
{
  ASSERT_TRUE(m_database.EnsureDownstreamVideoSettingsSchema());

  CVideoSettings written;
  written.m_PeakDetectionPreference = VS_PEAKDETECTION_ON;
  m_database.SetVideoSettings(42, written);
  ASSERT_EQ(m_database.GetSingleValueInt(
                "SELECT COUNT(*) FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            1);

  m_database.EraseAllVideoSettings();
  EXPECT_EQ(m_database.GetSingleValueInt(
                "SELECT COUNT(*) FROM kodi_wayland_hdr_video_settings WHERE idFile=42"),
            0);
}

TEST_F(TestVideoDatabaseDownstreamSchema, NewerDownstreamSchemaFailsClosed)
{
  ASSERT_TRUE(m_database.ExecuteQuery(
      "CREATE TABLE kodi_wayland_hdr_schema "
      "(component VARCHAR(64) PRIMARY KEY, schemaVersion INTEGER NOT NULL)"));
  ASSERT_TRUE(m_database.ExecuteQuery(
      "INSERT INTO kodi_wayland_hdr_schema VALUES ('video_settings', 2)"));

  EXPECT_FALSE(m_database.EnsureDownstreamVideoSettingsSchema());
}

TEST_F(TestVideoDatabaseDownstreamSchema, StreamDetails149FieldsRoundTrip)
{
  CStreamDetails written;
  AudioStreamInfo audioInfo;
  audioInfo.codecName = "truehd";
  audioInfo.channels = 8;
  const auto audioLanguage = KODI::UTILS::CLanguageTag::TryParse("eng");
  ASSERT_TRUE(audioLanguage.has_value());
  audioInfo.language = *audioLanguage;
  audioInfo.flags =
      static_cast<StreamFlags>(StreamFlags::FLAG_DEFAULT | StreamFlags::FLAG_ORIGINAL);
  written.AddStream(new CStreamDetailAudio(audioInfo, CStreamDetail::MEDIA));

  SubtitleStreamInfo subtitleInfo;
  const auto subtitleLanguage = KODI::UTILS::CLanguageTag::TryParse("eng");
  ASSERT_TRUE(subtitleLanguage.has_value());
  subtitleInfo.language = *subtitleLanguage;
  subtitleInfo.flags = StreamFlags::FLAG_FORCED;
  written.AddStream(new CStreamDetailSubtitle(subtitleInfo, CStreamDetail::NFO));
  written.DetermineBestStreams();

  ASSERT_TRUE(m_database.SetStreamDetailsForFileId(written, 42));

  CVideoInfoTag tag;
  tag.m_iFileId = 42;
  ASSERT_TRUE(m_database.GetStreamDetails(tag));
  EXPECT_EQ(tag.m_streamDetails.GetSource(CStreamDetail::AUDIO, 1), CStreamDetail::MEDIA);
  EXPECT_EQ(tag.m_streamDetails.GetSource(CStreamDetail::SUBTITLE, 1), CStreamDetail::NFO);
  EXPECT_EQ(tag.m_streamDetails.GetVersion(CStreamDetail::AUDIO, 1),
            CStreamDetail::STREAM_DETAILS_VERSION);
  EXPECT_EQ(tag.m_streamDetails.GetAudioFlags(1), audioInfo.flags);
  EXPECT_EQ(tag.m_streamDetails.GetSubtitleFlags(1), subtitleInfo.flags);
}
} // unnamed namespace

TEST_F(TestVideoDatabaseDownstreamSchema,
       ExternalAudioLookupOnUnopenedDatabaseReturnsFalse)
{
  CVideoDatabase database;

  EXPECT_FALSE(
      database.GetUseAllExternalAudioForVideo(
          "/unavailable-database-regression/video.mkv"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressUsesDurableBookmarkNotPendingIntent)
{
  const std::string path{"https://example.invalid/progress-state.mkv"};
  m_database.useControlledDate = true;
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 25.0;
  bookmark.totalTimeInSeconds = 100.0;
  bookmark.playerState = "original";
  ASSERT_TRUE(m_database.SavePlaybackProgress(item, path, bookmark, false));
  bookmark.playerState = "replacement";
  bookmark.player = "VideoPlayer";
  bookmark.totalTimeInSeconds = 120.0;
  bookmark.thumbNailImage = "replacement-thumb";
  item.GetVideoInfoTag()->SetResumePoint(bookmark); // a snapshot already claiming the new state
  uint64_t generation{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, bookmark, generation));
  const auto result = m_database.SavePlaybackProgress(item, path, bookmark, false);
  CSaveFileState::CompletePendingResume(path, generation, true);
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->resumeChanged);
  CBookmark actual;
  ASSERT_TRUE(m_database.GetResumeBookMark(path, actual));
  EXPECT_EQ(bookmark.playerState, actual.playerState);
  EXPECT_EQ(bookmark.player, actual.player);
  EXPECT_EQ(bookmark.thumbNailImage, actual.thumbNailImage);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, actual.totalTimeInSeconds);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, actual.timeInSeconds);
  EXPECT_FALSE(m_database.preparedWhileWriting);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressUnchangedBookmarkDoesNotRewrite)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/progress-unchanged.mkv"};
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 20.0;
  bookmark.totalTimeInSeconds = 100.0;
  ASSERT_TRUE(m_database.SavePlaybackProgress(item, path, bookmark, false));
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_resume_update BEFORE UPDATE ON bookmark "
                                     "BEGIN SELECT RAISE(ABORT, 'unexpected rewrite'); END"));
  const auto result = m_database.SavePlaybackProgress(item, path, bookmark, false);
  ASSERT_TRUE(result);
  EXPECT_FALSE(result->resumeChanged);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressResumeWriteFailureRollsBackWatchedState)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/progress-rollback.mkv"};
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 20.0;
  bookmark.totalTimeInSeconds = 100.0;
  ASSERT_TRUE(m_database.SavePlaybackProgress(item, path, bookmark, false));
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_resume_update BEFORE UPDATE ON bookmark "
                                     "BEGIN SELECT RAISE(ABORT, 'resume failure'); END"));
  bookmark.timeInSeconds = 40.0;
  EXPECT_FALSE(m_database.SavePlaybackProgress(item, path, bookmark, true));
  EXPECT_FALSE(m_database.InTransaction());
  EXPECT_EQ(0, m_database.GetPlayCount(path));
  CBookmark actual;
  ASSERT_TRUE(m_database.GetResumeBookMark(path, actual));
  EXPECT_DOUBLE_EQ(20.0, actual.timeInSeconds);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressCommitFailureRollsBackBothWrites)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/progress-commit.mkv"};
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 20.0;
  bookmark.totalTimeInSeconds = 100.0;
  ASSERT_TRUE(m_database.SavePlaybackProgress(item, path, bookmark, false));
  const auto denyCommit = [](void*, int action, const char* argument, const char*, const char*,
                             const char*) {
    return action == SQLITE_TRANSACTION && argument && std::string_view(argument) == "COMMIT"
               ? SQLITE_DENY
               : SQLITE_OK;
  };
  auto* handle = m_database.SqliteHandle();
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, denyCommit, nullptr));
  bookmark.timeInSeconds = 50.0;
  const auto result = m_database.SavePlaybackProgress(item, path, bookmark, true);
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  EXPECT_FALSE(result);
  EXPECT_FALSE(m_database.InTransaction());
  EXPECT_EQ(0, m_database.GetPlayCount(path));
  CBookmark actual;
  ASSERT_TRUE(m_database.GetResumeBookMark(path, actual));
  EXPECT_DOUBLE_EQ(20.0, actual.timeInSeconds);
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressUsesDurableCountAndClearsResume)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/progress-clear.mkv"};
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 20.0;
  bookmark.totalTimeInSeconds = 100.0;
  ASSERT_TRUE(m_database.SavePlaybackProgress(item, path, bookmark, true));
  item.GetVideoInfoTag()->SetPlayCount(0);
  bookmark.timeInSeconds = -1.0;
  const auto result = m_database.SavePlaybackProgress(item, path, bookmark, true);
  ASSERT_TRUE(result);
  ASSERT_TRUE(result->playCount);
  EXPECT_EQ(2, *result->playCount);
  EXPECT_EQ(2, m_database.GetPlayCount(path));
  EXPECT_TRUE(result->resumeChanged);
  CBookmark actual;
  EXPECT_FALSE(m_database.GetResumeBookMark(path, actual));
  const auto noOp = m_database.SavePlaybackProgress(item, path, bookmark, false);
  ASSERT_TRUE(noOp);
  EXPECT_FALSE(noOp->resumeChanged);
  EXPECT_EQ(2, m_database.GetPlayCount(path));
}

TEST_F(TestVideoDatabaseDownstreamSchema, PlaybackProgressRejectsExistingTransaction)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/progress-nested.mkv"};
  CFileItem item(path, false);
  CBookmark bookmark;
  bookmark.timeInSeconds = 20.0;
  bookmark.totalTimeInSeconds = 100.0;
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  EXPECT_FALSE(m_database.SavePlaybackProgress(item, path, bookmark, true));
  EXPECT_TRUE(m_database.InTransaction());
  m_database.RollbackTransaction();
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesRoundTripPreservesExactMilliseconds)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-timeline.mkv"};
  using namespace std::chrono_literals;
  const std::vector<std::chrono::milliseconds> expected{1001ms, 16777217ms, 16777219ms};
  ASSERT_TRUE(m_database.SetStackTimes(path, expected));
  std::vector<std::chrono::milliseconds> actual;
  ASSERT_TRUE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ(expected, actual);
  EXPECT_FALSE(m_database.preparedWhileWriting);
  EXPECT_FALSE(m_database.InTransaction());
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesRejectsInvalidInputWithoutMutation)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-invalid.mkv"};
  using namespace std::chrono_literals;
  const std::vector<std::chrono::milliseconds> expected{1000ms, 2000ms};
  ASSERT_TRUE(m_database.SetStackTimes(path, expected));
  EXPECT_FALSE(m_database.SetStackTimes(path, {}));
  EXPECT_FALSE(m_database.SetStackTimes(path, {0ms, 1000ms}));
  EXPECT_FALSE(m_database.SetStackTimes(path, {-1ms}));
  EXPECT_FALSE(m_database.SetStackTimes(path, {1000ms, 1000ms}));
  EXPECT_FALSE(m_database.SetStackTimes(path, {2000ms, 1000ms}));
  std::vector<std::chrono::milliseconds> actual;
  ASSERT_TRUE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ(expected, actual);
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesFailedUpdateRetainsPreviousTimeline)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-update.mkv"};
  using namespace std::chrono_literals;
  const std::vector<std::chrono::milliseconds> expected{1000ms, 2000ms};
  ASSERT_TRUE(m_database.SetStackTimes(path, expected));
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_stack_update BEFORE UPDATE ON stacktimes "
                                     "BEGIN SELECT RAISE(ABORT, 'stack failure'); END"));
  EXPECT_FALSE(m_database.SetStackTimes(path, {1000ms, 3000ms}));
  EXPECT_FALSE(m_database.InTransaction());
  std::vector<std::chrono::milliseconds> actual;
  ASSERT_TRUE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ(expected, actual);
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesFailedFirstWriteRollsBackFile)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-insert.mkv"};
  using namespace std::chrono_literals;
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_stack_insert BEFORE INSERT ON stacktimes "
                                     "BEGIN SELECT RAISE(ABORT, 'stack failure'); END"));
  EXPECT_FALSE(m_database.SetStackTimes(path, {1000ms}));
  EXPECT_FALSE(m_database.InTransaction());
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM stacktimes"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesFailedCommitRetainsPreviousTimeline)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-commit.mkv"};
  using namespace std::chrono_literals;
  const std::vector<std::chrono::milliseconds> expected{1000ms, 2000ms};
  ASSERT_TRUE(m_database.SetStackTimes(path, expected));
  const auto denyCommit = [](void*, int action, const char* argument, const char*, const char*,
                             const char*) {
    return action == SQLITE_TRANSACTION && argument && std::string_view(argument) == "COMMIT"
               ? SQLITE_DENY
               : SQLITE_OK;
  };
  auto* handle = m_database.SqliteHandle();
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, denyCommit, nullptr));
  const bool persisted = m_database.SetStackTimes(path, {1000ms, 3000ms});
  ASSERT_EQ(SQLITE_OK, sqlite3_set_authorizer(handle, nullptr, nullptr));
  EXPECT_FALSE(persisted);
  EXPECT_FALSE(m_database.InTransaction());
  std::vector<std::chrono::milliseconds> actual;
  ASSERT_TRUE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ(expected, actual);
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesRejectsExistingTransaction)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-transaction.mkv"};
  using namespace std::chrono_literals;
  m_database.BeginTransaction();
  ASSERT_TRUE(m_database.InTransaction());
  EXPECT_FALSE(m_database.SetStackTimes(path, {1000ms}));
  EXPECT_TRUE(m_database.InTransaction());
  m_database.RollbackTransaction();
  EXPECT_EQ(0, m_database.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesMalformedOrDuplicateReadPreservesOutput)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-read.mkv"};
  using namespace std::chrono_literals;
  ASSERT_TRUE(m_database.SetStackTimes(path, {1000ms, 2000ms}));
  const std::vector<std::chrono::milliseconds> accepted{9000ms};
  auto actual = accepted;
  for (const std::string_view malformed : {"1.000,2junk", "1,0", "1,1", "1,nan", "1,-2",
                                           "9223372036854775.808", "1.000,2.0000", ""})
  {
    ASSERT_TRUE(m_database.ExecuteQuery("UPDATE stacktimes SET times='" +
                                        std::string(malformed) + "'"));
    EXPECT_FALSE(m_database.GetStackTimes(path, actual)) << malformed;
    EXPECT_EQ(accepted, actual);
  }
  ASSERT_TRUE(m_database.ExecuteQuery("UPDATE stacktimes SET times='1,2.5'"));
  ASSERT_TRUE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ((std::vector<std::chrono::milliseconds>{1000ms, 2500ms}), actual);
  // The production schema prevents duplicates. Verify that constraint before
  // simulating a damaged or legacy schema in this isolated test database only.
  EXPECT_FALSE(m_database.ExecuteQuery("INSERT INTO stacktimes SELECT idFile,times FROM stacktimes"));
  ASSERT_EQ(1, m_database.GetSingleValueInt("SELECT COUNT(*) FROM stacktimes"));
  ASSERT_TRUE(m_database.ExecuteQuery("DROP INDEX ix_stacktimes"));
  ASSERT_TRUE(m_database.ExecuteQuery("INSERT INTO stacktimes SELECT idFile,times FROM stacktimes"));
  EXPECT_FALSE(m_database.GetStackTimes(path, actual));
  EXPECT_EQ((std::vector<std::chrono::milliseconds>{1000ms, 2500ms}), actual);
  EXPECT_FALSE(m_database.SetStackTimes(path, {1000ms, 3000ms}));
  EXPECT_EQ(2, m_database.GetSingleValueInt("SELECT COUNT(*) FROM stacktimes"));
}

TEST_F(TestVideoDatabaseDownstreamSchema, StackTimesUnchangedAvoidsWrite)
{
  m_database.useControlledDate = true;
  const std::string path{"https://example.invalid/stack-unchanged.mkv"};
  using namespace std::chrono_literals;
  const std::vector<std::chrono::milliseconds> expected{1001ms, 2002ms};
  ASSERT_TRUE(m_database.SetStackTimes(path, expected));
  const auto datePreparations = m_database.datePreparations;
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_stack_update BEFORE UPDATE ON stacktimes "
                                     "BEGIN SELECT RAISE(ABORT, 'unnecessary update'); END"));
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_stack_insert BEFORE INSERT ON stacktimes "
                                     "BEGIN SELECT RAISE(ABORT, 'unnecessary insert'); END"));
  ASSERT_TRUE(m_database.ExecuteQuery("CREATE TRIGGER reject_stack_delete BEFORE DELETE ON stacktimes "
                                     "BEGIN SELECT RAISE(ABORT, 'unnecessary delete'); END"));
  EXPECT_TRUE(m_database.SetStackTimes(path, expected));
  EXPECT_EQ(datePreparations, m_database.datePreparations);
}

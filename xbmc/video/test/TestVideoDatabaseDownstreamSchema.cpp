/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoSettings.h"
#include "dbwrappers/Database.h"
#include "filesystem/Directory.h"
#include "platform/Filesystem.h"
#include "settings/AdvancedSettings.h"
#include "video/VideoDatabase.h"

#include <system_error>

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

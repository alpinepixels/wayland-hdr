/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "utils/SaveFileStateJob.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"

#include <gtest/gtest.h>

TEST(TestSaveFileStateJob, NewerPendingResumeSurvivesOlderCompletion)
{
  CFileItem item{"/tmp/playback-pending-resume-test.mkv", false};
  CBookmark first;
  first.timeInSeconds = 12.0;
  first.totalTimeInSeconds = 100.0;
  first.playerState = "first";
  uint64_t firstGeneration{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, first, firstGeneration));

  CBookmark latest;
  latest.timeInSeconds = 42.0;
  latest.totalTimeInSeconds = 100.0;
  latest.playerState = "latest";
  uint64_t latestGeneration{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, latest, latestGeneration));
  EXPECT_GT(latestGeneration, firstGeneration);

  CSaveFileState::CompletePendingResume(
      CSaveFileState::GetProgressTrackingFile(item), firstGeneration, true);

  CBookmark observed;
  ASSERT_TRUE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(42.0, observed.timeInSeconds);
  EXPECT_EQ("latest", observed.playerState);

  CVideoDatabase database;
  CBookmark databaseObserved;
  ASSERT_TRUE(database.GetResumeBookMark(item.GetPath(), databaseObserved));
  EXPECT_DOUBLE_EQ(42.0, databaseObserved.timeInSeconds);
  EXPECT_EQ("latest", databaseObserved.playerState);

  CVideoInfoTag* tag{item.GetVideoInfoTag()};
  ASSERT_NE(nullptr, tag);
  tag->m_strFileNameAndPath = item.GetPath();
  EXPECT_TRUE(database.GetResumePoint(*tag));
  EXPECT_DOUBLE_EQ(42.0, tag->GetResumePoint().timeInSeconds);

  CSaveFileState::CompletePendingResume(
      CSaveFileState::GetProgressTrackingFile(item), latestGeneration, false);
  ASSERT_TRUE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(42.0, observed.timeInSeconds);

  CSaveFileState::CompletePendingResume(
      CSaveFileState::GetProgressTrackingFile(item), latestGeneration, true);
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
}

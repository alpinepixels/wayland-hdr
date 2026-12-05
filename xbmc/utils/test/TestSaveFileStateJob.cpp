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

#include <string>
#include <vector>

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
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  ASSERT_TRUE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(42.0, observed.timeInSeconds);

  // Only a new submission may supersede a terminal failure.
  uint64_t replacementGeneration{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, latest, replacementGeneration));
  CSaveFileState::CompletePendingResume(item.GetPath(), replacementGeneration, true);
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_FALSE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
}

TEST(TestSaveFileStateJob, FailedResumeRetiresDatabaseOverlay)
{
  CFileItem item{"/tmp/resume-failure-overlay.mkv", false};
  CBookmark intent;
  intent.timeInSeconds = 31.0;
  intent.playerState = "failed-state";
  uint64_t generation{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, generation));
  CSaveFileState::CompletePendingResume(item.GetPath(), generation, false);
  CBookmark observed;
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  CVideoDatabase database;
  EXPECT_FALSE(database.GetResumeBookMark(item.GetPath(), observed));
  ASSERT_TRUE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(31.0, observed.timeInSeconds);
  EXPECT_EQ("failed-state", observed.playerState);
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, generation));
  CSaveFileState::CompletePendingResume(item.GetPath(), generation, true);
}

TEST(TestSaveFileStateJob, OlderFailureCannotRevokeNewResume)
{
  CFileItem item{"/tmp/resume-failure-superseded.mkv", false};
  CBookmark intent;
  intent.timeInSeconds = 10.0;
  uint64_t oldGeneration{0}, newGeneration{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, oldGeneration));
  intent.timeInSeconds = 22.0;
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, newGeneration));
  CSaveFileState::CompletePendingResume(item.GetPath(), oldGeneration, false);
  CBookmark observed;
  ASSERT_TRUE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(22.0, observed.timeInSeconds);
  EXPECT_FALSE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  CSaveFileState::CompletePendingResume(item.GetPath(), newGeneration, true);
}

TEST(TestSaveFileStateJob, NewResumeSupersedesFailedIntent)
{
  CFileItem item{"/tmp/resume-failure-replacement.mkv", false};
  CBookmark intent;
  intent.timeInSeconds = 40.0;
  uint64_t oldGeneration{0}, newGeneration{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, oldGeneration));
  CSaveFileState::CompletePendingResume(item.GetPath(), oldGeneration, false);
  intent.timeInSeconds = 0.0;
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, newGeneration));
  CSaveFileState::CompletePendingResume(item.GetPath(), oldGeneration, true);
  CBookmark observed;
  EXPECT_FALSE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  ASSERT_TRUE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_DOUBLE_EQ(0.0, observed.timeInSeconds);
  CSaveFileState::CompletePendingResume(item.GetPath(), newGeneration, true);
}

TEST(TestSaveFileStateJob, DuplicateCompletionCannotChangeTerminalFailure)
{
  CFileItem item{"/tmp/resume-failure-terminal.mkv", false};
  CBookmark intent;
  intent.timeInSeconds = 18.0;
  uint64_t generation{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, generation));
  CSaveFileState::CompletePendingResume(item.GetPath(), generation, false);
  CSaveFileState::CompletePendingResume(item.GetPath(), generation, true);
  CBookmark observed;
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  EXPECT_TRUE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, intent, generation));
  CSaveFileState::CompletePendingResume(item.GetPath(), generation, true);
}

TEST(TestSaveFileStateJob, CapacityReclaimsOnlyFailedIntent)
{
  CBookmark intent;
  intent.timeInSeconds = 12.0;
  const auto path = [](size_t i) { return "/tmp/resume-capacity-" + std::to_string(i) + ".mkv"; };
  std::vector<uint64_t> generations(256);
  for (size_t i = 0; i < generations.size(); ++i)
    ASSERT_TRUE(CSaveFileState::PublishPendingResume(CFileItem{path(i), false}, intent,
                                                    generations[i]));
  CFileItem replacement{path(256), false};
  uint64_t replacementGeneration{0};
  EXPECT_FALSE(CSaveFileState::PublishPendingResume(replacement, intent, replacementGeneration));
  CSaveFileState::CompletePendingResume(path(0), generations[0], false);
  CSaveFileState::CompletePendingResume(path(1), generations[1], false);
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(replacement, intent, replacementGeneration));
  CBookmark observed;
  EXPECT_FALSE(CSaveFileState::GetFailedResume(path(0), observed));
  EXPECT_TRUE(CSaveFileState::GetFailedResume(path(1), observed));
  for (size_t i = 2; i < generations.size(); ++i)
    EXPECT_TRUE(CSaveFileState::GetPendingResume(path(i), observed));
  for (size_t i = 2; i < generations.size(); ++i)
    CSaveFileState::CompletePendingResume(path(i), generations[i], true);
  CSaveFileState::CompletePendingResume(replacement.GetPath(), replacementGeneration, true);
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(CFileItem{path(1), false}, intent,
                                                  generations[1]));
  CSaveFileState::CompletePendingResume(path(1), generations[1], true);
}

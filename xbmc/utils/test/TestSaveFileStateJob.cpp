/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "ServiceBroker.h"
#include "application/ApplicationStackHelper.h"
#include "filesystem/StackDirectory.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingsComponent.h"
#include "utils/StreamDetails.h"
#include "utils/SaveFileStateJob.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoTag.h"

#include <chrono>
#include <memory>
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

namespace
{
using namespace std::chrono_literals;
using StackTimeline = CApplicationStackHelper::DiscStackTimeline;

std::string TimelineDatabaseFolder()
{
  return CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetDatabaseFolder();
}
} // namespace

TEST(TestSaveFileStateJob, DiscStackCapturesExactIndependentPartOffsets)
{
  CApplicationStackHelper helper;
  const std::vector<std::string> paths{"/tmp/stack-timing-disc1.iso", "/tmp/stack-timing-disc2.iso"};
  std::string stackPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(paths, stackPath));
  const std::string folder{TimelineDatabaseFolder()};
  const auto seed = std::make_shared<const StackTimeline>(StackTimeline{stackPath, {1234ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, seed));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, seed);
  ASSERT_EQ(1, helper.GetKnownStackParts());
  CFileItem second{helper.SetStackPartAsCurrent(1)};
  helper.IncreaseKnownStackParts();
  helper.SetStackPartOffsets(second, 1234ms, 5678ms);
  helper.SetStackTotalTime(5678ms);

  EXPECT_EQ(1234ms, helper.GetStackPartEndTime(0));
  EXPECT_EQ(5678ms, helper.GetStackPartEndTime(1));
  EXPECT_EQ(1234ms, helper.GetStackPartStartTime(1));
  EXPECT_EQ(0ms, helper.GetStackPartEndTime(-1));
  EXPECT_EQ(0, helper.GetStackPartNumberAtTime(1233ms));
  EXPECT_EQ(1, helper.GetStackPartNumberAtTime(1234ms));
  const auto captured{helper.CaptureDiscStackTimeline(second)};
  ASSERT_TRUE(captured);
  EXPECT_EQ(stackPath, captured->path);
  EXPECT_EQ((std::vector<std::chrono::milliseconds>{1234ms, 5678ms}), captured->times);
  helper.Clear();
  EXPECT_EQ((std::vector<std::chrono::milliseconds>{1234ms, 5678ms}), captured->times);
}

TEST(TestSaveFileStateJob, DiscStackUsesDurationOnlyForNextUnmeasuredPart)
{
  CApplicationStackHelper helper;
  const std::vector<std::string> paths{"/tmp/stack-dvd-disc1.iso", "/tmp/stack-dvd-disc2.iso"};
  std::string stackPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(paths, stackPath));
  const std::string folder{TimelineDatabaseFolder()};
  const auto seed = std::make_shared<const StackTimeline>(StackTimeline{stackPath, {1250ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, seed));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, seed);
  CFileItem second{helper.SetStackPartAsCurrent(1)};
  helper.IncreaseKnownStackParts();
  const auto unknown{helper.CaptureDiscStackTimeline(second)};
  ASSERT_TRUE(unknown);
  EXPECT_EQ(seed->times, unknown->times);
  auto* stream = new CStreamDetailVideo;
  stream->m_iDuration = 7;
  second.GetVideoInfoTag()->m_streamDetails.AddStream(stream);
  second.GetVideoInfoTag()->m_streamDetails.DetermineBestStreams();
  second.SetProperty("no_main_title", true);
  const auto menu{helper.CaptureDiscStackTimeline(second)};
  ASSERT_TRUE(menu);
  EXPECT_EQ(seed->times, menu->times);
  second.SetProperty("no_main_title", false);
  const auto captured{helper.CaptureDiscStackTimeline(second)};
  ASSERT_TRUE(captured);
  EXPECT_EQ((std::vector<std::chrono::milliseconds>{1250ms, 8250ms}), captured->times);
  EXPECT_EQ(8250ms, helper.GetStackTotalTime());
  EXPECT_EQ(1250ms, helper.GetStackPartStartTime(1));
  EXPECT_EQ(8250ms, helper.GetStackPartEndTime(1));
  EXPECT_FALSE(helper.CaptureDiscStackTimeline(CFileItem(paths[0], false)));
}

TEST(TestSaveFileStateJob, PendingDiscStackTimelineSurvivesClearAndRejectsOlderRetirement)
{
  CApplicationStackHelper helper;
  const auto first = std::make_shared<const StackTimeline>(StackTimeline{"stack://one", {1000ms}});
  const auto latest = std::make_shared<const StackTimeline>(StackTimeline{"stack://one", {1000ms, 2000ms}});
  const auto malformed = std::make_shared<const StackTimeline>(
      StackTimeline{"stack://one", {1000ms, 1000ms}});
  EXPECT_FALSE(helper.PublishPendingTimeline("database-a", malformed));
  ASSERT_TRUE(helper.PublishPendingTimeline("database-a", first));
  ASSERT_TRUE(helper.PublishPendingTimeline("database-a", latest));
  helper.Clear();
  helper.RetirePendingTimeline("database-a", first);
  EXPECT_EQ(latest, helper.GetPendingTimeline("database-a", latest->path));
  EXPECT_FALSE(helper.GetPendingTimeline("database-b", latest->path));
  EXPECT_FALSE(helper.GetPendingTimeline("database-a", "stack://different"));
  helper.RetirePendingTimeline("database-a", latest);
  EXPECT_FALSE(helper.GetPendingTimeline("database-a", latest->path));
}

TEST(TestSaveFileStateJob, DiscStackDoesNotInventTimingAcrossUnmeasuredDisc)
{
  CApplicationStackHelper helper;
  const std::vector<std::string> paths{"/tmp/stack-gap-disc1.iso", "/tmp/stack-gap-disc2.iso",
                                       "/tmp/stack-gap-disc3.iso"};
  std::string stackPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(paths, stackPath));
  const std::string folder{TimelineDatabaseFolder()};
  const auto seed = std::make_shared<const StackTimeline>(StackTimeline{stackPath, {1000ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, seed));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, seed);
  CFileItem third{helper.SetStackPartAsCurrent(2)};
  helper.IncreaseKnownStackParts();
  helper.IncreaseKnownStackParts();
  helper.SetStackPartOffsets(third, 1000ms, 2000ms);
  const auto captured{helper.CaptureDiscStackTimeline(third)};
  ASSERT_TRUE(captured);
  EXPECT_EQ(seed->times, captured->times);
  EXPECT_EQ(0ms, helper.GetStackPartEndTime(1));
  EXPECT_EQ(0, helper.GetStackPartNumberAtTime(1500ms));
}

TEST(TestSaveFileStateJob, ProfileTransitionClearsResumeAuthorityWithoutReusingGeneration)
{
  const CFileItem item{"/tmp/profile-transition-resume.mkv", false};
  CBookmark bookmark;
  bookmark.timeInSeconds = 12.0;
  uint64_t previous{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, bookmark, previous));
  CSaveFileState::CompletePendingResume(item.GetPath(), previous, false);
  CSaveFileState::ClearPendingResumes();
  CBookmark observed;
  EXPECT_FALSE(CSaveFileState::GetFailedResume(item.GetPath(), observed));
  EXPECT_FALSE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  uint64_t current{0};
  ASSERT_TRUE(CSaveFileState::PublishPendingResume(item, bookmark, current));
  EXPECT_GT(current, previous);
  CSaveFileState::CompletePendingResume(item.GetPath(), previous, true);
  EXPECT_TRUE(CSaveFileState::GetPendingResume(item.GetPath(), observed));
  CSaveFileState::CompletePendingResume(item.GetPath(), current, true);
}

TEST(TestSaveFileStateJob, ProfileTransitionClearsSharedDatabaseTimelineAuthority)
{
  CApplicationStackHelper helper;
  const std::string folder{"shared-database"};
  const auto timeline = std::make_shared<const StackTimeline>(
      StackTimeline{"stack://profile-transition", {1000ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, timeline));
  helper.ClearPendingTimelines();
  EXPECT_FALSE(helper.GetPendingTimeline(folder, timeline->path));
  const auto replacement = std::make_shared<const StackTimeline>(
      StackTimeline{timeline->path, {2000ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, replacement));
  helper.RetirePendingTimeline(folder, timeline);
  EXPECT_EQ(replacement, helper.GetPendingTimeline(folder, timeline->path));
}

TEST(TestSaveFileStateJob, StackFileIdentityRejectsEarlierPathGeneration)
{
  CApplicationStackHelper helper;
  const std::vector<std::string> paths{"/tmp/stack-id-part1.iso", "/tmp/stack-id-part2.iso"};
  std::string stackPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(paths, stackPath));
  const std::string folder{TimelineDatabaseFolder()};
  const auto seed = std::make_shared<const StackTimeline>(StackTimeline{stackPath, {1000ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, seed));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, seed);

  CFileItem first{helper.GetCurrentStackPart()};
  CFileItem snapshot;
  const auto before{helper.CaptureStackFileIdentity(first, snapshot)};
  ASSERT_TRUE(before.stackItem);
  ASSERT_TRUE(helper.SetStackFileIds(before, 17));

  first.SetDynPath("/tmp/stack-id-part1-resolved.iso");
  helper.SetStackPartPath(first);
  CFileItem current{helper.GetCurrentStackPart()};
  const auto after{helper.CaptureStackFileIdentity(current, snapshot)};
  ASSERT_EQ(before.stackItem, after.stackItem);
  EXPECT_NE(before.pathGeneration, after.pathGeneration);
  EXPECT_EQ(stackPath, after.oldPath);
  EXPECT_FALSE(helper.SetStackFileIds(before, 99));
  EXPECT_TRUE(helper.SetStackFileIds(after, 23));

  // Resolve back to the original path: equality of paths alone cannot authorize an older result.
  current.SetDynPath(paths[0]);
  helper.SetStackPartPath(current);
  current = helper.GetCurrentStackPart();
  const auto returned{helper.CaptureStackFileIdentity(current, snapshot)};
  ASSERT_EQ(before.stackItem, returned.stackItem);
  EXPECT_EQ(stackPath, snapshot.GetDynPath());
  EXPECT_FALSE(helper.SetStackFileIds(before, 100));
  EXPECT_FALSE(helper.SetStackFileIds(after, 101));
  EXPECT_TRUE(helper.SetStackFileIds(returned, 31));
  EXPECT_EQ(31, helper.GetStack(current)->GetVideoInfoTag()->m_iFileId);
}

TEST(TestSaveFileStateJob, StackFileIdentityRejectsReplacementAndInvalidId)
{
  CApplicationStackHelper helper;
  const std::vector<std::string> paths{"/tmp/stack-id-reopen1.iso", "/tmp/stack-id-reopen2.iso"};
  std::string stackPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(paths, stackPath));
  const std::string folder{TimelineDatabaseFolder()};
  const auto seed = std::make_shared<const StackTimeline>(StackTimeline{stackPath, {1000ms}});
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, seed));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  CFileItem current{helper.GetCurrentStackPart()};
  CFileItem snapshot;
  const auto previous{helper.CaptureStackFileIdentity(current, snapshot)};
  ASSERT_TRUE(previous.stackItem);
  EXPECT_TRUE(helper.SetStackFileIds(previous, 21));
  EXPECT_FALSE(helper.SetStackFileIds(previous, -1));
  EXPECT_EQ(21, helper.GetStack(current)->GetVideoInfoTag()->m_iFileId);

  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, seed);
  current = helper.GetCurrentStackPart();
  const auto replacement{helper.CaptureStackFileIdentity(current, snapshot)};
  ASSERT_TRUE(replacement.stackItem);
  EXPECT_NE(previous.stackItem, replacement.stackItem);
  EXPECT_FALSE(helper.SetStackFileIds(previous, 99));
  EXPECT_TRUE(helper.SetStackFileIds(replacement, 35));
  EXPECT_EQ(35, helper.GetStack(current)->GetVideoInfoTag()->m_iFileId);
}

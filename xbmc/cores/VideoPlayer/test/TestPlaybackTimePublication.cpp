/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/DataCacheCore.h"

#include <gtest/gtest.h>

TEST(TestPlaybackTimePublication, StoresQualifiedSnapshot)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot publication;
  publication.startTime = 100;
  publication.current = 12000;
  publication.min = 1000;
  publication.max = 90000;
  publication.timelineGeneration = 7;
  publication.playbackStateGeneration = 11;

  ASSERT_TRUE(cache.SetPlayTimes(publication));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.startTime, publication.startTime);
  EXPECT_EQ(stored.current, publication.current);
  EXPECT_EQ(stored.min, publication.min);
  EXPECT_EQ(stored.max, publication.max);
  EXPECT_EQ(stored.timelineGeneration, publication.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, publication.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, RejectsOlderTimeline)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot current;
  current.current = 80000;
  current.max = 100000;
  current.timelineGeneration = 8;
  current.playbackStateGeneration = 4;

  ASSERT_TRUE(cache.SetPlayTimes(current));

  PlaybackTimeSnapshot stale = current;
  stale.current = 12000;
  stale.timelineGeneration = 7;
  stale.playbackStateGeneration = 999;

  EXPECT_FALSE(cache.SetPlayTimes(stale));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.current, current.current);
  EXPECT_EQ(stored.timelineGeneration, current.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, current.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, RejectsOlderPlaybackStateOnSameTimeline)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot current;
  current.current = 50000;
  current.max = 100000;
  current.timelineGeneration = 12;
  current.playbackStateGeneration = 20;

  ASSERT_TRUE(cache.SetPlayTimes(current));

  PlaybackTimeSnapshot stale = current;
  stale.current = 49000;
  stale.playbackStateGeneration = 19;

  EXPECT_FALSE(cache.SetPlayTimes(stale));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.current, current.current);
  EXPECT_EQ(stored.timelineGeneration, current.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, current.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, AcceptsNewerPlaybackStateOnSameTimeline)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot first;
  first.current = 50000;
  first.max = 100000;
  first.timelineGeneration = 15;
  first.playbackStateGeneration = 30;

  ASSERT_TRUE(cache.SetPlayTimes(first));

  PlaybackTimeSnapshot newer = first;
  newer.current = 51000;
  newer.playbackStateGeneration = 31;

  ASSERT_TRUE(cache.SetPlayTimes(newer));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.current, newer.current);
  EXPECT_EQ(stored.timelineGeneration, newer.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, newer.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, NewTimelineSupersedesOldPlaybackStateGeneration)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot oldTimeline;
  oldTimeline.current = 80000;
  oldTimeline.max = 100000;
  oldTimeline.timelineGeneration = 21;
  oldTimeline.playbackStateGeneration = 500;

  ASSERT_TRUE(cache.SetPlayTimes(oldTimeline));

  PlaybackTimeSnapshot newTimeline;
  newTimeline.current = 10000;
  newTimeline.max = 100000;
  newTimeline.timelineGeneration = 22;
  newTimeline.playbackStateGeneration = 1;

  ASSERT_TRUE(cache.SetPlayTimes(newTimeline));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.current, newTimeline.current);
  EXPECT_EQ(stored.timelineGeneration, newTimeline.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, newTimeline.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, ResetClearsQualifiedGenerationWatermark)
{
  CDataCacheCore cache;

  PlaybackTimeSnapshot oldSession;
  oldSession.startTime = 100;
  oldSession.current = 80000;
  oldSession.min = 1000;
  oldSession.max = 100000;
  oldSession.timelineGeneration = 47;
  oldSession.playbackStateGeneration = 900;

  ASSERT_TRUE(cache.SetPlayTimes(oldSession));

  cache.Reset();

  const PlaybackTimeSnapshot reset = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(reset.startTime, 0);
  EXPECT_EQ(reset.current, 0);
  EXPECT_EQ(reset.min, 0);
  EXPECT_EQ(reset.max, 0);
  EXPECT_EQ(reset.timelineGeneration, 0U);
  EXPECT_EQ(reset.playbackStateGeneration, 0U);

  PlaybackTimeSnapshot newSession;
  newSession.current = 1000;
  newSession.max = 100000;
  newSession.timelineGeneration = 1;
  newSession.playbackStateGeneration = 1;

  EXPECT_TRUE(cache.SetPlayTimes(newSession));

  const PlaybackTimeSnapshot stored = cache.GetPlayTimesSnapshot();

  EXPECT_EQ(stored.current, newSession.current);
  EXPECT_EQ(stored.timelineGeneration, newSession.timelineGeneration);
  EXPECT_EQ(stored.playbackStateGeneration, newSession.playbackStateGeneration);
}

TEST(TestPlaybackTimePublication, GuiCacheSnapshotKeepsProgressDurationAndAbsenceCoherent)
{
  CDataCacheCore cache;
  PlaybackTimeSnapshot first;
  first.current = 10000;
  first.min = 0;
  first.max = 20000;
  first.timelineGeneration = 31;
  first.playbackStateGeneration = 4;
  ASSERT_TRUE(cache.SetPlayTimes(first));

  const auto noCache = cache.AcquireGuiCacheProgressSnapshot();
  EXPECT_FLOAT_EQ(noCache.playbackPercentage, 50.0f);
  EXPECT_EQ(noCache.playbackDuration, std::chrono::seconds(20));
  EXPECT_FALSE(noCache.cacheProgress);

  PlaybackTimeSnapshot next = first;
  next.current = 12000;
  next.playbackStateGeneration = 5;
  next.cacheOffsetPercentage = 10.0f;
  ASSERT_TRUE(cache.SetPlayTimes(next));

  const auto cached = cache.AcquireGuiCacheProgressSnapshot();
  EXPECT_FLOAT_EQ(cached.playbackPercentage, 60.0f);
  EXPECT_EQ(cached.playbackDuration, std::chrono::seconds(20));
  ASSERT_TRUE(cached.cacheProgress);
  EXPECT_FLOAT_EQ(*cached.cacheProgress, 70.0f);
}

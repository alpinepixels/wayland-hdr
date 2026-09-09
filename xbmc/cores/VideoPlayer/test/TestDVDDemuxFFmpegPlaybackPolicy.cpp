/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpegPlaybackPolicy.h"

#include <gtest/gtest.h>

TEST(TestDVDDemuxFFmpegPlaybackPolicy, NormalPlayback)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(DVD_PLAYSPEED_NORMAL, 4), AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, PauseBoundary)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(DVD_PLAYSPEED_PAUSE, 4), AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, BelowPauseUsesNonKey)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(DVD_PLAYSPEED_PAUSE - 1, 4), AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, ExactTwoTimesBoundary)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(2 * DVD_PLAYSPEED_NORMAL, 4), AVDISCARD_NONE);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, AboveTwoTimesUsesBidir)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(2 * DVD_PLAYSPEED_NORMAL + 1, 4), AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, ExactSmoothBoundaryUsesBidir)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(4 * DVD_PLAYSPEED_NORMAL, 4), AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, AboveSmoothBoundaryUsesNonKey)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(4 * DVD_PLAYSPEED_NORMAL + 1, 4), AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, BetweenTwoTimesAndSmoothLimitUsesBidir)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(3 * DVD_PLAYSPEED_NORMAL, 4), AVDISCARD_BIDIR);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, CustomSmoothLimitIsUsed)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(3 * DVD_PLAYSPEED_NORMAL, 5), AVDISCARD_BIDIR);
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(5 * DVD_PLAYSPEED_NORMAL + 1, 5), AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, SmoothLimitTwoPreservesBranchPriority)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(2 * DVD_PLAYSPEED_NORMAL + 1, 2), AVDISCARD_NONKEY);
}

TEST(TestDVDDemuxFFmpegPlaybackPolicy, SmoothLimitBelowTwoIsNotNormalized)
{
  EXPECT_EQ(ResolveFFmpegPlaybackDiscard(2 * DVD_PLAYSPEED_NORMAL, 1), AVDISCARD_NONKEY);
}

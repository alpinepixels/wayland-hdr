/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/TimeUtils.h"

#include <gtest/gtest.h>

TEST(TestTimeUtilsFrameTime, AdvancesOneRefreshPerRefreshWithoutDoubleSteps)
{
  // 120 Hz: 8.333 ms refreshes, which the millisecond step truncated to 8 ms.
  constexpr int64_t step = 8'333'333;
  int64_t frame = 0;
  unsigned int previousMs = 0;
  for (int i = 1; i <= 1200; ++i)
  {
    // Each update happens a little after its refresh, as a render pass does.
    frame = CTimeUtils::NextFrameTimeNs(frame, i * step - step + 500'000, step);
    const auto ms = static_cast<unsigned int>(frame / 1'000'000);
    if (i > 1)
    {
      // Every advance is one refresh: 8 or 9 ms, never a double step.
      EXPECT_GE(ms - previousMs, 8U);
      EXPECT_LE(ms - previousMs, 9U);
    }
    previousMs = ms;
  }
  // No drift after ten seconds.
  EXPECT_EQ(frame, 1200 * step);
}

TEST(TestTimeUtilsFrameTime, CatchesUpByWholeRefreshesAndHoldsWhenAhead)
{
  constexpr int64_t step = 16'666'667;
  // Three refreshes late: one update catches up to the first step at or after now.
  EXPECT_EQ(CTimeUtils::NextFrameTimeNs(0, 3 * step + 1, step), 4 * step);
  EXPECT_EQ(CTimeUtils::NextFrameTimeNs(0, 3 * step, step), 3 * step);
  // Already at or ahead of now, or no refresh known: unchanged.
  EXPECT_EQ(CTimeUtils::NextFrameTimeNs(5 * step, 3 * step, step), 5 * step);
  EXPECT_EQ(CTimeUtils::NextFrameTimeNs(7, 100, 0), 7);
}

TEST(TestTimeUtilsFrameTime, PassesShareTheirRefreshWhereverTheyRun)
{
  constexpr int64_t refresh = 8'333'333;
  constexpr int64_t vblank = 1'000'000'000;
  // PQ: passes run around the vblank (mean phase 0). Just after and just before it share a time.
  EXPECT_EQ(CTimeUtils::PassClusterTimeNs(vblank + 500'000, 500'000, refresh, 0), vblank);
  EXPECT_EQ(CTimeUtils::PassClusterTimeNs(vblank - 300'000, refresh - 300'000, refresh, 0),
            vblank);
  // SDR: passes run mid-refresh (mean 4.4 ms). Passes either side of half a refresh, which a
  // fixed vblank boundary split, share a time, and the next refresh is exactly one later.
  constexpr int64_t mean = 4'400'000;
  const int64_t a = CTimeUtils::PassClusterTimeNs(vblank + 4'100'000, 4'100'000, refresh, mean);
  const int64_t b = CTimeUtils::PassClusterTimeNs(vblank + 4'700'000, 4'700'000, refresh, mean);
  const int64_t c =
      CTimeUtils::PassClusterTimeNs(vblank + refresh + 4'200'000, 4'200'000, refresh, mean);
  EXPECT_EQ(a, vblank + mean);
  EXPECT_EQ(b, vblank + mean);
  EXPECT_EQ(c - a, refresh);
  // An invalid phase leaves the time unchanged.
  EXPECT_EQ(CTimeUtils::PassClusterTimeNs(123, refresh, refresh, 0), 123);
  EXPECT_EQ(CTimeUtils::PassClusterTimeNs(123, 5, 0, 0), 123);
}

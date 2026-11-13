/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/RefreshPassBudget.h"

#include <gtest/gtest.h>

using namespace KODI::UTILS;

TEST(TestRefreshPassBudget, EmptyWindowSummarisesToZero)
{
  const CRefreshPassBudgetSamples samples;
  const auto summary = samples.Summarise();
  EXPECT_EQ(summary.count, 0u);
  EXPECT_EQ(summary.p50Ns, 0);
  EXPECT_EQ(summary.p95Ns, 0);
  EXPECT_EQ(summary.maxNs, 0);
}

TEST(TestRefreshPassBudget, PercentilesFollowRetainedSamples)
{
  CRefreshPassBudgetSamples samples;
  for (int64_t value = 100; value >= 1; --value)
    samples.Add(value * 1000);

  const auto summary = samples.Summarise();
  EXPECT_EQ(summary.count, 100u);
  EXPECT_EQ(summary.p50Ns, 50'000);
  EXPECT_EQ(summary.p95Ns, 95'000);
  EXPECT_EQ(summary.maxNs, 100'000);
}

TEST(TestRefreshPassBudget, BoundKeepsCountingAndMaximum)
{
  CRefreshPassBudgetSamples samples(4);
  for (int64_t value : {10, 20, 30, 40, 500, 60})
    samples.Add(value);

  const auto summary = samples.Summarise();
  EXPECT_EQ(summary.count, 6u);
  EXPECT_EQ(summary.maxNs, 500);
  EXPECT_EQ(summary.p95Ns, 30);
}

TEST(TestRefreshPassBudget, NegativeSamplesAreIgnoredAndClearResets)
{
  CRefreshPassBudgetSamples samples;
  samples.Add(-5);
  EXPECT_EQ(samples.Count(), 0u);
  samples.Add(7);
  samples.Clear();
  EXPECT_EQ(samples.Count(), 0u);
  EXPECT_EQ(samples.Summarise().maxNs, 0);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/WaylandRuntimeStateProtocol.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol;

TEST(TestWaylandFullscreenBufferExtent, FractionalRoundingDriftUsesNativeMode)
{
  // 170%: 2160 / 1.7 = 1270.6 -> 1271 logical lines; 1271 x 1.7 rounds to 2161.
  EXPECT_EQ(ScaleExtent({2259, 1271}, 1.7), CSizeInt(3840, 2161));
  EXPECT_EQ(FullscreenBufferExtent({2259, 1271}, 1.7, {3840, 2160}), CSizeInt(3840, 2160));
  // 125% on 1440p: 2560 / 1.25 = 2048, 1440 / 1.25 = 1152 exactly.
  EXPECT_EQ(FullscreenBufferExtent({2048, 1152}, 1.25, {2560, 1440}), CSizeInt(2560, 1440));
  // 133% on 1080p: 1920 / (4/3) = 1440, 1080 / (4/3) = 810.
  EXPECT_EQ(FullscreenBufferExtent({1440, 810}, 4.0 / 3.0, {1920, 1080}), CSizeInt(1920, 1080));
}

TEST(TestWaylandFullscreenBufferExtent, ExactScalesAreUnchanged)
{
  EXPECT_EQ(FullscreenBufferExtent({1920, 1080}, 2.0, {3840, 2160}), CSizeInt(3840, 2160));
  EXPECT_EQ(FullscreenBufferExtent({2560, 1440}, 1.5, {3840, 2160}), CSizeInt(3840, 2160));
  EXPECT_EQ(FullscreenBufferExtent({3840, 2160}, 1.0, {3840, 2160}), CSizeInt(3840, 2160));
}

TEST(TestWaylandFullscreenBufferExtent, OtherOutputExtentsKeepTheScaledExtent)
{
  // A different output size, a rotated output and an unknown mode are not rounding drift.
  EXPECT_EQ(FullscreenBufferExtent({2259, 1271}, 1.7, {1920, 1080}), CSizeInt(3840, 2161));
  EXPECT_EQ(FullscreenBufferExtent({1271, 2259}, 1.7, {3840, 2160}), CSizeInt(2161, 3840));
  EXPECT_EQ(FullscreenBufferExtent({2259, 1271}, 1.7, {0, 0}), CSizeInt(3840, 2161));
  EXPECT_EQ(FullscreenBufferExtent({2259, 1271}, 0.0, {3840, 2160}), CSizeInt(0, 0));
}

TEST(TestWaylandFullscreenBufferExtent, WindowedExtentChangesRequireApplicationResize)
{
  EXPECT_TRUE(NeedsWindowedResize(false, false, {480, 320}, {841, 684},
                                 {720, 480}, {1262, 1026}));
  EXPECT_TRUE(NeedsWindowedResize(false, false, {841, 684}, {841, 684},
                                 {1262, 1026}, {841, 684}));
  EXPECT_TRUE(NeedsWindowedResize(false, false, {841, 684}, {1262, 1026},
                                 {1262, 1026}, {1262, 1026}));
  EXPECT_EQ(ScaleExtent({841, 684}, 1.5), CSizeInt(1262, 1026));
}

TEST(TestWaylandFullscreenBufferExtent, StateOnlyAndFullscreenChangesDoNotRequireWindowedResize)
{
  EXPECT_FALSE(NeedsWindowedResize(false, false, {841, 684}, {841, 684},
                                  {1262, 1026}, {1262, 1026}));
  EXPECT_FALSE(NeedsWindowedResize(true, false, {2560, 1440}, {841, 684},
                                  {3840, 2160}, {1262, 1026}));
  EXPECT_FALSE(NeedsWindowedResize(false, true, {841, 684}, {2560, 1440},
                                  {1262, 1026}, {3840, 2160}));
  EXPECT_FALSE(NeedsWindowedResize(true, true, {2560, 1440}, {1920, 1080},
                                  {3840, 2160}, {2880, 1620}));
}

TEST(TestWaylandFullscreenBufferExtent, NewlyAvailableFullscreenModeReconcilesOldGuiExtent)
{
  EXPECT_TRUE(NeedsFullscreenModeReconciliation(true, true, true, {1920, 1080},
                                                {3840, 2160}, {1920, 1080}, {3840, 2160}));
  EXPECT_TRUE(NeedsFullscreenModeReconciliation(true, true, true, {3840, 2160},
                                                {3840, 2160}, {1920, 1080}, {3840, 2160}));
  EXPECT_TRUE(NeedsFullscreenModeReconciliation(true, true, false, {3840, 2160},
                                                {1920, 1080}, {3840, 2160}, {1920, 1080}));
}

TEST(TestWaylandFullscreenBufferExtent, FullscreenReconciliationRequiresExactObservedMode)
{
  EXPECT_FALSE(NeedsFullscreenModeReconciliation(true, true, true, {1920, 1080},
                                                 {3840, 2160}, {1920, 1080}, {0, 0}));
  EXPECT_FALSE(NeedsFullscreenModeReconciliation(true, true, true, {1920, 1080},
                                                 {3840, 2160}, {1920, 1080}, {1920, 1080}));
  EXPECT_FALSE(NeedsFullscreenModeReconciliation(true, true, true, {1920, 1080},
                                                 {3840, 2160}, {3840, 2160}, {3840, 2160}));
  EXPECT_FALSE(NeedsFullscreenModeReconciliation(true, true, false, {3840, 2160},
                                                 {3840, 2160}, {1920, 1080}, {3840, 2160}));
  EXPECT_FALSE(NeedsFullscreenModeReconciliation(false, true, true, {1920, 1080},
                                                 {3840, 2160}, {1920, 1080}, {3840, 2160}));
}

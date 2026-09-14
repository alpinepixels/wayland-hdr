/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/PixelRatio.h"

#include <gtest/gtest.h>

namespace KODI::WINDOWING::WAYLAND
{
TEST(TestWaylandPixelRatio, InvalidPhysicalExtentUsesSquarePixels)
{
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(0, 1058, 3840, 2160), 1.0f);
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, -1, 3840, 2160), 1.0f);
}

TEST(TestWaylandPixelRatio, InvalidModeExtentUsesSquarePixels)
{
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, 1058, 0, 2160), 1.0f);
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, 1058, 3840, -1), 1.0f);
}

TEST(TestWaylandPixelRatio, ExactSquarePixelGeometryUsesOne)
{
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1920, 1080, 3840, 2160), 1.0f);
}

TEST(TestWaylandPixelRatio, QuantizedCurrentDisplayGeometryUsesOne)
{
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, 1058, 3840, 2160), 1.0f);
}

TEST(TestWaylandPixelRatio, GenuineDiscrepancyPreservesMeasuredRatio)
{
  constexpr float expected = (2000.0f / 3840.0f) / (1000.0f / 2160.0f);
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(2000, 1000, 3840, 2160), expected);
}

TEST(TestWaylandPixelRatio, AspectBelowQuantizationIntervalPreservesMeasuredRatio)
{
  constexpr float expected = (1882.0f / 1777.0f) / (1058.0f / 1000.0f);
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, 1058, 1777, 1000), expected);
}

TEST(TestWaylandPixelRatio, AspectAboveQuantizationIntervalPreservesMeasuredRatio)
{
  constexpr float expected = (1882.0f / 1781.0f) / (1058.0f / 1000.0f);
  EXPECT_FLOAT_EQ(CalculatePixelRatioForPhysicalSize(1882, 1058, 1781, 1000), expected);
}
} // namespace KODI::WINDOWING::WAYLAND

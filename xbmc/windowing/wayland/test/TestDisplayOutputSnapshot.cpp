/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/wayland/DisplayOutputSnapshot.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::WAYLAND;

TEST(TestDisplayOutputSnapshot, ConvertsExactModeValues)
{
  const auto mode = ConvertDisplayOutputMode({{3840, 2160}, 144000}, true, false);

  EXPECT_EQ(mode.pixelExtent, CSizeInt(3840, 2160));
  EXPECT_EQ(mode.refreshMilliHz, 144000);
  EXPECT_TRUE(mode.current);
  EXPECT_FALSE(mode.preferred);
}

TEST(TestDisplayOutputSnapshot, PreservesObservationFlagsIndependently)
{
  const auto current = ConvertDisplayOutputMode({{3840, 2160}, 144000}, true, false);
  const auto preferred = ConvertDisplayOutputMode({{3840, 2160}, 144000}, false, true);

  EXPECT_TRUE(current.Equivalent(preferred));
  EXPECT_NE(current, preferred);
}

TEST(TestDisplayOutputSnapshot, AdvertisedInventoryConversionIsDeterministic)
{
  const auto first = ConvertDisplayOutputMode({{1920, 1080}, 60000}, false, true);
  const auto second = ConvertDisplayOutputMode({{3840, 2160}, 144000}, true, false);

  EXPECT_EQ(first.pixelExtent, CSizeInt(1920, 1080));
  EXPECT_EQ(first.refreshMilliHz, 60000);
  EXPECT_EQ(second.pixelExtent, CSizeInt(3840, 2160));
  EXPECT_EQ(second.refreshMilliHz, 144000);
}

TEST(TestDisplayOutputSnapshot, SnapshotHasNoPresentationGeometryOrGeneration)
{
  const DisplayOutputSnapshot snapshot;
  EXPECT_FALSE(snapshot.generation.has_value());
}

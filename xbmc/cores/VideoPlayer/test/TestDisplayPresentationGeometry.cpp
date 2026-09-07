/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/DisplayOutput.h"
#include "windowing/PresentationGeometry.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;

namespace
{
PresentationGeometry FractionalGeometry()
{
  return {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7, PresentationGeneration{7},
          PresentationDrawableGeneration{3}};
}
PhysicalDisplayMode DesktopMode()
{
  return {{3840, 2160}, 144000, true, true};
}
} // namespace

TEST(TestDisplayPresentationGeometry, PreservesExactFractionalDrawableExtent)
{
  const auto geometry = FractionalGeometry();

  EXPECT_TRUE(geometry.IsValid());
  EXPECT_EQ(geometry.configuredExtent, CSizeInt(2259, 1271));
  EXPECT_EQ(geometry.logicalSurfaceExtent, CSizeInt(2259, 1271));
  EXPECT_EQ(geometry.drawableExtent, CSizeInt(3840, 2161));
  EXPECT_DOUBLE_EQ(geometry.scale, 1.7);
}

TEST(TestDisplayPresentationGeometry, PhysicalModeAndDrawableHaveSeparateDomains)
{
  const auto mode = DesktopMode();
  const auto geometry = FractionalGeometry();

  EXPECT_EQ(mode.pixelExtent, CSizeInt(3840, 2160));
  EXPECT_EQ(mode.refreshMilliHz, 144000);
  EXPECT_NE(geometry.drawableExtent, mode.pixelExtent);
}

TEST(TestDisplayPresentationGeometry, DrawableChangeDoesNotAlterPhysicalMode)
{
  const auto mode = DesktopMode();
  auto geometry = FractionalGeometry();
  geometry.drawableExtent = {3840, 2160};

  EXPECT_TRUE(mode.Equivalent(DesktopMode()));
  EXPECT_NE(geometry, FractionalGeometry());
  EXPECT_EQ(mode.pixelExtent, CSizeInt(3840, 2160));
}

TEST(TestDisplayPresentationGeometry, RefreshChangesPhysicalModeEquivalence)
{
  const auto first = DesktopMode();
  auto second = first;
  second.refreshMilliHz = 120000;

  EXPECT_FALSE(first.Equivalent(second));
  EXPECT_EQ(FractionalGeometry().drawableExtent, CSizeInt(3840, 2161));
}

TEST(TestDisplayPresentationGeometry, IdentitySupportsAbsentMetadata)
{
  const DisplayOutputIdentity identity{std::string{"wayland-42"}, std::nullopt,
                                       std::nullopt, std::nullopt, std::nullopt};

  EXPECT_TRUE(identity.HasBackendId());
  EXPECT_FALSE(identity.displayName.has_value());
  EXPECT_FALSE(identity.make.has_value());
  EXPECT_FALSE(identity.model.has_value());
  EXPECT_FALSE(identity.serial.has_value());
}

TEST(TestDisplayPresentationGeometry, FriendlyNameIsNotStableIdentity)
{
  const DisplayOutputIdentity first{std::string{"wayland-42"}, std::string{"Living room"},
                                    std::nullopt, std::nullopt, std::nullopt};
  const DisplayOutputIdentity renamed{std::string{"wayland-42"}, std::string{"TV"},
                                      std::nullopt, std::nullopt, std::nullopt};

  EXPECT_TRUE(first.HasBackendId());
  EXPECT_NE(first, renamed);
  EXPECT_EQ(first.backendId, renamed.backendId);
}

TEST(TestDisplayPresentationGeometry, GenerationsAreExplicitAndIndependent)
{
  const DisplayOutputSnapshot output{{std::string{"wayland-42"}, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt},
                                     DesktopMode(), std::nullopt, {}, std::nullopt,
                                     DisplayOutputGeneration{3}};
  auto geometry = FractionalGeometry();
  geometry.generation = PresentationGeneration{4};

  EXPECT_NE(output.generation->value, geometry.generation->value);
  EXPECT_EQ(output.currentMode->pixelExtent, CSizeInt(3840, 2160));
  EXPECT_EQ(geometry.drawableExtent, CSizeInt(3840, 2161));
}

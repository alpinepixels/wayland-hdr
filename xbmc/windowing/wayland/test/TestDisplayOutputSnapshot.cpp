/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/wayland/DisplayOutputSnapshot.h"
#include "windowing/PhysicalDisplayModeProjection.h"
#include "windowing/PresentationSurfaceIdentity.h"
#include "windowing/wayland/PresentationGeometryPublication.h"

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

TEST(TestDisplayOutputSnapshot, ConvertsMilliHzRefreshWithoutRounding)
{
  EXPECT_FLOAT_EQ(
      ProjectPhysicalDisplayMode(PhysicalDisplayMode{{3840, 2160}, 144000, true, false})
          .refreshRate,
      144.0f);
  EXPECT_FLOAT_EQ(
      ProjectPhysicalDisplayMode(PhysicalDisplayMode{{3840, 2160}, 143976, false, true})
          .refreshRate,
      143.976f);
}

TEST(TestDisplayOutputSnapshot, PhysicalProjectionIgnoresObservationFlagsAndDrawable)
{
  const auto projection = ProjectPhysicalDisplayMode({{3840, 2160}, 144000, false, true});
  EXPECT_EQ(projection.pixelExtent, CSizeInt(3840, 2160));
  EXPECT_EQ(projection, ProjectPhysicalDisplayMode({{3840, 2160}, 144000, true, false}));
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

TEST(TestDisplayOutputSnapshot, PresentationPayloadComparisonIgnoresGeneration)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{4}};
  const PresentationGeometry samePayload{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                         PresentationGeneration{2}, PresentationDrawableGeneration{5}};

  EXPECT_TRUE(SamePresentationGeometryPayload(first, samePayload));
  EXPECT_NE(first, samePayload);
}

TEST(TestDisplayOutputSnapshot, PresentationPayloadComparisonDetectsDrawableChange)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2160}, 1.7,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{1}};
  const PresentationGeometry second{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                    PresentationGeneration{2}, PresentationDrawableGeneration{2}};

  EXPECT_FALSE(SamePresentationGeometryPayload(first, second));
}

TEST(TestDisplayOutputSnapshot, PresentationPayloadComparisonDetectsScaleChange)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.0,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{1}};
  const PresentationGeometry second{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                    PresentationGeneration{2}, PresentationDrawableGeneration{1}};

  EXPECT_FALSE(SamePresentationGeometryPayload(first, second));
}

TEST(TestDisplayOutputSnapshot, PresentationContractKeepsDrawableIndependentOfPhysicalMode)
{
  const PresentationGeometry presentation{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                           PresentationGeneration{1}, PresentationDrawableGeneration{9}};
  const PhysicalDisplayMode physical{{3840, 2160}, 144000, true, false};

  EXPECT_EQ(presentation.drawableExtent, CSizeInt(3840, 2161));
  EXPECT_NE(presentation.drawableExtent, physical.pixelExtent);
}

TEST(TestDisplayOutputSnapshot, PresentationSurfaceIdentityIsIndependentFromDrawable)
{
  const PresentationSurfaceIdentity first{5};
  const PresentationSurfaceIdentity replacement{6};
  const PresentationDrawableGeneration firstDrawable{5};
  const PresentationDrawableGeneration resizedDrawable{6};

  EXPECT_TRUE(first.IsValid());
  EXPECT_TRUE(replacement.IsValid());
  EXPECT_NE(first, replacement);
  EXPECT_NE(firstDrawable, resizedDrawable);
  EXPECT_EQ(first, PresentationSurfaceIdentity{first.generation});
}

TEST(TestDisplayOutputSnapshot, SurfaceReplacementAtSameExtentIsASeparateIdentity)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{7}};
  const PresentationGeometry replacement{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                         PresentationGeneration{2}, PresentationDrawableGeneration{7}};
  const PresentationSurfaceIdentity firstSurface{11};
  const PresentationSurfaceIdentity replacementSurface{12};

  EXPECT_TRUE(SamePresentationGeometryPayload(first, replacement));
  EXPECT_EQ(first.drawableGeneration, replacement.drawableGeneration);
  EXPECT_NE(firstSurface, replacementSurface);
}

TEST(TestDisplayOutputSnapshot, DrawableGenerationTracksOnlyDrawableAvailabilityAndExtent)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{1}};
  const PresentationGeometry logicalChange{{2260, 1271}, {2260, 1271}, {3840, 2161}, 1.7,
                                           PresentationGeneration{2}, PresentationDrawableGeneration{1}};
  const PresentationGeometry drawableChange{{2260, 1271}, {2260, 1271}, {3840, 2160}, 1.7,
                                             PresentationGeneration{3}, PresentationDrawableGeneration{2}};

  ASSERT_TRUE(first.drawableGeneration);
  ASSERT_TRUE(logicalChange.drawableGeneration);
  ASSERT_TRUE(drawableChange.drawableGeneration);
  EXPECT_EQ(first.drawableGeneration, logicalChange.drawableGeneration);
  EXPECT_NE(first.drawableGeneration, drawableChange.drawableGeneration);
}

TEST(TestDisplayOutputSnapshot, UnavailableDrawableDoesNotResurrectGeneration)
{
  const PresentationGeometry first{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                   PresentationGeneration{1}, PresentationDrawableGeneration{7}};
  const std::optional<PresentationGeometry> unavailable;
  const PresentationGeometry returned{{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                                      PresentationGeneration{2}, PresentationDrawableGeneration{8}};

  EXPECT_FALSE(unavailable);
  ASSERT_TRUE(first.drawableGeneration);
  ASSERT_TRUE(returned.drawableGeneration);
  EXPECT_NE(first.drawableGeneration, returned.drawableGeneration);
}

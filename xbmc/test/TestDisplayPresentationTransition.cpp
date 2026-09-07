/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/DisplayPresentationTransition.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;

namespace
{
PhysicalDisplayMode Mode(std::int32_t refresh, bool current = true, bool preferred = true)
{
  return {{3840, 2160}, refresh, current, preferred};
}
PresentationGeometry Geometry(CSizeInt logical,
                              CSizeInt drawable,
                              double scale,
                              std::uint64_t generation = 1)
{
  return {{logical.Width(), logical.Height()}, logical, drawable, scale,
           PresentationGeneration{generation}, PresentationDrawableGeneration{generation}};
}
} // namespace

TEST(TestDisplayPresentationTransition, IdenticalObservationsAreUnchanged)
{
  const auto geometry = Geometry({3840, 2160}, {3840, 2160}, 1.0);
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(144000), geometry, geometry, true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
  EXPECT_FALSE(result.fullscreenChanged);
}

TEST(TestDisplayPresentationTransition, FractionalBackingChangeIsPresentationOnly)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(144000), Geometry({3840, 2160}, {3840, 2160}, 1.0),
      Geometry({2259, 1271}, {3840, 2161}, 1.7), true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::CHANGED);
  EXPECT_FALSE(result.fullscreenChanged);
}

TEST(TestDisplayPresentationTransition, DrawableChangeIsPresentationOnly)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(144000), Geometry({2259, 1271}, {3840, 2160}, 1.7),
      Geometry({2259, 1271}, {3840, 2161}, 1.7), true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::CHANGED);
}

TEST(TestDisplayPresentationTransition, RefreshChangeIsPhysicalOnly)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(120000), Geometry({2259, 1271}, {3840, 2161}, 1.7),
      Geometry({2259, 1271}, {3840, 2161}, 1.7), true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::CHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
}

TEST(TestDisplayPresentationTransition, PhysicalExtentChangeIsPhysicalOnly)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), PhysicalDisplayMode{{1920, 1080}, 120000, true, true},
      Geometry({2259, 1271}, {3840, 2161}, 1.7), Geometry({2259, 1271}, {3840, 2161}, 1.7),
      true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::CHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
}

TEST(TestDisplayPresentationTransition, ModeObservationFlagsDoNotChangeMode)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000, true, false), Mode(144000, false, true), std::nullopt, std::nullopt, true,
      true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
}

TEST(TestDisplayPresentationTransition, GenerationDoesNotChangeGeometry)
{
  const auto result = ClassifyDisplayPresentationTransition(
      std::nullopt, std::nullopt, Geometry({2259, 1271}, {3840, 2161}, 1.7, 1),
      Geometry({2259, 1271}, {3840, 2161}, 1.7, 2), true, true);

  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
}

TEST(TestDisplayPresentationTransition, ScaleChangesGeometryEvenWithSameDrawable)
{
  const auto result = ClassifyDisplayPresentationTransition(
      std::nullopt, std::nullopt, Geometry({2259, 1271}, {3840, 2161}, 1.0),
      Geometry({2259, 1271}, {3840, 2161}, 1.7), true, true);

  EXPECT_EQ(result.presentationGeometry, ObservationTransition::CHANGED);
}

TEST(TestDisplayPresentationTransition, ModeAbsenceIsExplicit)
{
  EXPECT_EQ(ClassifyPhysicalModeTransition(std::nullopt, std::nullopt),
            ObservationTransition::UNCHANGED);
  EXPECT_EQ(ClassifyPhysicalModeTransition(std::nullopt, Mode(144000)),
            ObservationTransition::BECAME_AVAILABLE);
  EXPECT_EQ(ClassifyPhysicalModeTransition(Mode(144000), std::nullopt),
            ObservationTransition::BECAME_UNAVAILABLE);
}

TEST(TestDisplayPresentationTransition, GeometryAbsenceIsExplicit)
{
  const auto geometry = Geometry({2259, 1271}, {3840, 2161}, 1.7);

  EXPECT_EQ(ClassifyPresentationGeometryTransition(std::nullopt, std::nullopt),
            ObservationTransition::UNCHANGED);
  EXPECT_EQ(ClassifyPresentationGeometryTransition(std::nullopt, geometry),
            ObservationTransition::BECAME_AVAILABLE);
  EXPECT_EQ(ClassifyPresentationGeometryTransition(geometry, std::nullopt),
            ObservationTransition::BECAME_UNAVAILABLE);
}

TEST(TestDisplayPresentationTransition, BothDomainsRemainIndependent)
{
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(120000), Geometry({2259, 1271}, {3840, 2160}, 1.0),
      Geometry({2259, 1271}, {3840, 2161}, 1.7), true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::CHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::CHANGED);
}

TEST(TestDisplayPresentationTransition, FullscreenIsIndependent)
{
  const auto geometry = Geometry({2259, 1271}, {3840, 2161}, 1.7);
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(144000), geometry, geometry, false, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
  EXPECT_TRUE(result.fullscreenChanged);
}

TEST(TestDisplayPresentationTransition, OddDrawableDoesNotBecomePhysicalMode)
{
  const auto geometry = Geometry({2259, 1271}, {3840, 2161}, 1.7);
  const auto result = ClassifyDisplayPresentationTransition(
      Mode(144000), Mode(144000), geometry, geometry, true, true);

  EXPECT_EQ(result.physicalMode, ObservationTransition::UNCHANGED);
  EXPECT_EQ(result.presentationGeometry, ObservationTransition::UNCHANGED);
  EXPECT_EQ(geometry.drawableExtent, CSizeInt(3840, 2161));
  EXPECT_EQ(Mode(144000).pixelExtent, CSizeInt(3840, 2160));
}

TEST(TestDisplayPresentationTransition, PresentationOnlyChangeAppliesDirectly)
{
  DisplayPresentationTransition transition;
  transition.presentationGeometry = ObservationTransition::CHANGED;

  EXPECT_EQ(ResolveDisplayTransitionAction(transition), DisplayTransitionAction::APPLY_DIRECTLY);
}

TEST(TestDisplayPresentationTransition, PhysicalModeChangeRequiresModeChange)
{
  DisplayPresentationTransition transition;
  transition.physicalMode = ObservationTransition::CHANGED;

  EXPECT_EQ(ResolveDisplayTransitionAction(transition), DisplayTransitionAction::MODE_CHANGE);
}

TEST(TestDisplayPresentationTransition, FullscreenChangeRequiresModeChange)
{
  DisplayPresentationTransition transition;
  transition.fullscreenChanged = true;

  EXPECT_EQ(ResolveDisplayTransitionAction(transition), DisplayTransitionAction::MODE_CHANGE);
}

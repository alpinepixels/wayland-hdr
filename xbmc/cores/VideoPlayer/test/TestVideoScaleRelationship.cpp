/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoScaleRelationship.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
CRect Rect(float width, float height)
{
  return {0.0F, 0.0F, width, height};
}
} // unnamed namespace

TEST(TestVideoScaleRelationship, ExactOneToOne)
{
  const auto result = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1920, 1080), 0);
  EXPECT_EQ(result.relationship, VideoScaleRelationship::ONE_TO_ONE);
  EXPECT_DOUBLE_EQ(result.scaleX, 1.0);
  EXPECT_DOUBLE_EQ(result.scaleY, 1.0);
}

TEST(TestVideoScaleRelationship, UniformUpscale)
{
  const auto result = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(3840, 2160), 0);
  EXPECT_EQ(result.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_DOUBLE_EQ(result.scaleX, 2.0);
  EXPECT_DOUBLE_EQ(result.scaleY, 2.0);
}

TEST(TestVideoScaleRelationship, UniformDownscale)
{
  const auto result = ResolveVideoScaleRelationship(Rect(3840, 2160), Rect(1920, 1080), 0);
  EXPECT_EQ(result.relationship, VideoScaleRelationship::DOWNSCALE);
  EXPECT_DOUBLE_EQ(result.scaleX, 0.5);
  EXPECT_DOUBLE_EQ(result.scaleY, 0.5);
}

TEST(TestVideoScaleRelationship, MixedScaling)
{
  const auto result = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(3840, 540), 0);
  EXPECT_EQ(result.relationship, VideoScaleRelationship::MIXED);
}

TEST(TestVideoScaleRelationship, OneUnchangedAxisUsesOtherAxis)
{
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1920, 2160), 0).relationship,
            VideoScaleRelationship::UPSCALE);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(960, 1080), 0).relationship,
            VideoScaleRelationship::DOWNSCALE);
}

TEST(TestVideoScaleRelationship, InvalidGeometryIsUnknown)
{
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(0, 1080), Rect(1920, 1080), 0).relationship,
            VideoScaleRelationship::UNKNOWN);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 0), Rect(1920, 1080), 0).relationship,
            VideoScaleRelationship::UNKNOWN);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(0, 1080), 0).relationship,
            VideoScaleRelationship::UNKNOWN);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1920, 0), 0).relationship,
            VideoScaleRelationship::UNKNOWN);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(std::numeric_limits<float>::quiet_NaN(), 1080),
                                          Rect(1920, 1080), 0)
                .relationship,
            VideoScaleRelationship::UNKNOWN);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1920, 1080), 45).relationship,
            VideoScaleRelationship::UNKNOWN);
}

TEST(TestVideoScaleRelationship, QuarterTurnMapsOppositeAxes)
{
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1080, 1920), 90).relationship,
            VideoScaleRelationship::ONE_TO_ONE);
  EXPECT_EQ(ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1080, 1920), 270).relationship,
            VideoScaleRelationship::ONE_TO_ONE);

  const auto upscale = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(2160, 3840), 90);
  EXPECT_EQ(upscale.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_DOUBLE_EQ(upscale.scaleX, 2.0);
  EXPECT_DOUBLE_EQ(upscale.scaleY, 2.0);

  const auto downscale = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(540, 960), 270);
  EXPECT_EQ(downscale.relationship, VideoScaleRelationship::DOWNSCALE);
  EXPECT_DOUBLE_EQ(downscale.scaleX, 0.5);
  EXPECT_DOUBLE_EQ(downscale.scaleY, 0.5);
}

TEST(TestVideoScaleRelationship, UsesEffectiveSourceRect)
{
  const auto sbs = ResolveVideoScaleRelationship(Rect(960, 1080), Rect(1920, 1080), 0);
  EXPECT_EQ(sbs.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_DOUBLE_EQ(sbs.scaleX, 2.0);

  const auto tab = ResolveVideoScaleRelationship(Rect(1920, 540), Rect(1920, 1080), 0);
  EXPECT_EQ(tab.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_DOUBLE_EQ(tab.scaleY, 2.0);

  const auto clipped = ResolveVideoScaleRelationship(Rect(1600, 900), Rect(800, 450), 0);
  EXPECT_EQ(clipped.relationship, VideoScaleRelationship::DOWNSCALE);
}

TEST(TestVideoScaleRelationship, ToleratesSmallRoundingErrorButNotMeaningfulScaling)
{
  const auto nearOne = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1920.05F, 1080), 0);
  EXPECT_EQ(nearOne.relationship, VideoScaleRelationship::ONE_TO_ONE);

  const auto beyondTolerance = ResolveVideoScaleRelationship(Rect(1920, 1080), Rect(1922, 1080), 0);
  EXPECT_EQ(beyondTolerance.relationship, VideoScaleRelationship::UPSCALE);
}

TEST(TestVideoScaleRelationship, NormalOrientationPixelToleranceBoundaries)
{
  const auto plus049 = ResolveVideoScaleRelationship(Rect(100, 100), Rect(100.49F, 100), 0);
  EXPECT_EQ(plus049.relationship, VideoScaleRelationship::ONE_TO_ONE);
  EXPECT_NE(plus049.scaleX, 1.0);

  const auto plus050 = ResolveVideoScaleRelationship(Rect(100, 100), Rect(100.50F, 100), 0);
  EXPECT_EQ(plus050.relationship, VideoScaleRelationship::ONE_TO_ONE);
  EXPECT_NE(plus050.scaleX, 1.0);

  const auto plus051 = ResolveVideoScaleRelationship(Rect(100, 100), Rect(100.51F, 100), 0);
  EXPECT_EQ(plus051.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_NE(plus051.scaleX, 1.0);
}

TEST(TestVideoScaleRelationship, QuarterTurnPixelToleranceUsesMappedAxis)
{
  const auto belowTolerance = ResolveVideoScaleRelationship(Rect(100, 50), Rect(50, 100.49F), 90);
  EXPECT_EQ(belowTolerance.relationship, VideoScaleRelationship::ONE_TO_ONE);
  EXPECT_NE(belowTolerance.scaleX, 1.0);

  const auto beyondTolerance = ResolveVideoScaleRelationship(Rect(100, 50), Rect(50, 100.51F), 90);
  EXPECT_EQ(beyondTolerance.relationship, VideoScaleRelationship::UPSCALE);
  EXPECT_NE(beyondTolerance.scaleX, 1.0);
}

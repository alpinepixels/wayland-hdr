/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/PresentationTargetFormatAlphaRequirements.h"
#include "cores/VideoPlayer/VideoGuiCompositionContract.h"

#include <gtest/gtest.h>
#include <type_traits>

using namespace KODI::VIDEO;

namespace
{
PresentationTargetOutputProjection Sdr()
{
  return {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
          OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709};
}

PresentationTargetOutputProjection Pq()
{
  return {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
          OutputColorTransfer::PQ, OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
}

PresentationTargetOutputProjection Hlg()
{
  return {OutputSurfaceEncoding::HLG, OutputColorPrimaries::BT2020,
          OutputColorTransfer::HLG, OutputColorRange::FULL, OutputEncoding::HLG_BT2020};
}
} // namespace

TEST(TestPresentationTargetFormatAlphaRequirements, UsesNeutralRgbWithUnknownPrecisionAndAlpha)
{
  const auto result = BuildPresentationTargetFormatAlphaRequirements(Sdr());

  ASSERT_TRUE(result);
  EXPECT_TRUE(result->IsStructurallyValid());
  EXPECT_EQ(result->componentModel, PresentationTargetComponentModel::RGB);
  EXPECT_EQ(result->precision, PresentationTargetPrecisionRequirement::UNKNOWN);
  EXPECT_EQ(result->alpha, PresentationTargetAlphaRequirement::UNKNOWN);
}

TEST(TestPresentationTargetFormatAlphaRequirements, UnknownRequirementsRemainRepresentable)
{
  const PresentationTargetFormatAlphaRequirements unknown;

  EXPECT_TRUE(unknown.IsStructurallyValid());
  EXPECT_EQ(unknown.componentModel, PresentationTargetComponentModel::UNKNOWN);
  EXPECT_EQ(unknown.precision, PresentationTargetPrecisionRequirement::UNKNOWN);
  EXPECT_EQ(unknown.alpha, PresentationTargetAlphaRequirement::UNKNOWN);
}

TEST(TestPresentationTargetFormatAlphaRequirements, OutputEncodingDoesNotDuplicateStorageFacts)
{
  const auto sdr = BuildPresentationTargetFormatAlphaRequirements(Sdr());
  const auto pq = BuildPresentationTargetFormatAlphaRequirements(Pq());
  const auto hlg = BuildPresentationTargetFormatAlphaRequirements(Hlg());

  ASSERT_TRUE(sdr);
  ASSERT_TRUE(pq);
  ASSERT_TRUE(hlg);
  EXPECT_EQ(*sdr, *pq);
  EXPECT_EQ(*pq, *hlg);
}

TEST(TestPresentationTargetFormatAlphaRequirements, SemanticOpacityDoesNotProvePhysicalAlpha)
{
  const auto requirements = BuildPresentationTargetFormatAlphaRequirements(Sdr());
  const auto semanticOpaque = VideoGuiCompositionResultAlpha::OPAQUE;

  ASSERT_TRUE(requirements);
  EXPECT_EQ(requirements->alpha, PresentationTargetAlphaRequirement::UNKNOWN);
  EXPECT_FALSE((std::is_same_v<decltype(semanticOpaque), decltype(requirements->alpha)>));
}

TEST(TestPresentationTargetFormatAlphaRequirements, AlphaRequirementValuesHaveIndependentEquality)
{
  auto required = PresentationTargetFormatAlphaRequirements{
      PresentationTargetComponentModel::RGB,
      PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::REQUIRED};
  auto notRequired = required;
  notRequired.alpha = PresentationTargetAlphaRequirement::NOT_REQUIRED;
  auto unknown = required;
  unknown.alpha = PresentationTargetAlphaRequirement::UNKNOWN;

  EXPECT_NE(required, notRequired);
  EXPECT_NE(required, unknown);
  EXPECT_NE(notRequired, unknown);
}

TEST(TestPresentationTargetFormatAlphaRequirements, InvalidOutputProjectionFailsClosed)
{
  PresentationTargetOutputProjection unknown;
  EXPECT_FALSE(BuildPresentationTargetFormatAlphaRequirements(unknown));
}

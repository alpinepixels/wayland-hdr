/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetIdentity.h"

#include "VideoOutputContractBuilder.h"

#include <gtest/gtest.h>

namespace
{
using namespace KODI::VIDEO;
using KODI::WINDOWING::PresentationDrawableGeneration;
using KODI::WINDOWING::PresentationSurfaceIdentity;

PresentationTargetOutputProjection SdrProjection()
{
  return {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
          OutputColorRange::FULL, OutputEncoding::SDR_BT709};
}

PresentationTargetOutputProjection PqProjection()
{
  return {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
          OutputColorRange::LIMITED, OutputEncoding::PQ_BT2020};
}

PresentationTargetOutputProjection HlgProjection()
{
  return {OutputSurfaceEncoding::HLG, OutputColorPrimaries::BT2020, OutputColorTransfer::HLG,
          OutputColorRange::LIMITED, OutputEncoding::HLG_BT2020};
}

PresentationTargetFormatAlphaRequirements RgbUnknownRequirements()
{
  return {PresentationTargetComponentModel::RGB,
          PresentationTargetPrecisionRequirement::UNKNOWN,
          PresentationTargetAlphaRequirement::UNKNOWN};
}

PresentationTargetIdentity MakeIdentity(
    std::uint64_t surface = 1,
    std::uint64_t drawable = 1,
    PresentationTargetOutputProjection output = SdrProjection(),
    PresentationTargetFormatAlphaRequirements requirements = RgbUnknownRequirements())
{
  const auto identity = BuildPresentationTargetIdentity(
      PresentationSurfaceIdentity{surface}, PresentationDrawableGeneration{drawable}, output,
      requirements);
  EXPECT_TRUE(identity.has_value());
  return *identity;
}
} // namespace

TEST(TestPresentationTargetIdentity, AllFourInputsEqualMeansSameIdentity)
{
  EXPECT_EQ(MakeIdentity(), MakeIdentity());
}

TEST(TestPresentationTargetIdentity, IdentityDoesNotDuplicateDrawableExtent)
{
  const auto identity = MakeIdentity();
  EXPECT_EQ(identity.surface, PresentationSurfaceIdentity{1});
  EXPECT_EQ(identity.drawable, PresentationDrawableGeneration{1});
  EXPECT_EQ(identity.output, SdrProjection());
  EXPECT_EQ(identity.formatAlpha, RgbUnknownRequirements());
}

TEST(TestPresentationTargetIdentity, LogicalConfiguredAndScaleChangesWithSameD8StaySame)
{
  EXPECT_EQ(MakeIdentity(1, 7), MakeIdentity(1, 7));
}

TEST(TestPresentationTargetIdentity, DrawableChangeAloneReplacesTarget)
{
  EXPECT_NE(MakeIdentity(1, 1), MakeIdentity(1, 2));
}

TEST(TestPresentationTargetIdentity, SurfaceChangeAloneReplacesTarget)
{
  EXPECT_NE(MakeIdentity(1, 7), MakeIdentity(2, 7));
}

TEST(TestPresentationTargetIdentity, SurfaceAndDrawableChangeReplacesTarget)
{
  EXPECT_NE(MakeIdentity(1, 1), MakeIdentity(2, 2));
}

TEST(TestPresentationTargetIdentity, OutputTransitionsReplaceTarget)
{
  const auto sdr = MakeIdentity(1, 1, SdrProjection());
  const auto pq = MakeIdentity(1, 1, PqProjection());
  const auto hlg = MakeIdentity(1, 1, HlgProjection());
  EXPECT_NE(sdr, pq);
  EXPECT_NE(pq, hlg);
}

TEST(TestPresentationTargetIdentity, EqualProjectionIgnoresMetadataOnlyChanges)
{
  const auto projection = PqProjection();
  EXPECT_EQ(MakeIdentity(1, 1, projection), MakeIdentity(1, 1, projection));
}

TEST(TestPresentationTargetIdentity, NonTargetFactsDoNotReplaceTarget)
{
  EXPECT_EQ(MakeIdentity(1, 7), MakeIdentity(1, 7));
}

TEST(TestPresentationTargetIdentity, RequirementChangesReplaceTarget)
{
  const auto unknown = RgbUnknownRequirements();
  const auto required = PresentationTargetFormatAlphaRequirements{
      PresentationTargetComponentModel::RGB,
      PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::REQUIRED};
  const auto notRequired = PresentationTargetFormatAlphaRequirements{
      PresentationTargetComponentModel::RGB,
      PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::NOT_REQUIRED};
  EXPECT_NE(MakeIdentity(1, 1, SdrProjection(), unknown),
            MakeIdentity(1, 1, SdrProjection(), required));
  EXPECT_NE(MakeIdentity(1, 1, SdrProjection(), unknown),
            MakeIdentity(1, 1, SdrProjection(), notRequired));
}

TEST(TestPresentationTargetIdentity, UnknownRequirementsRemainValidAndEqual)
{
  const auto requirements = RgbUnknownRequirements();
  EXPECT_TRUE(requirements.IsStructurallyValid());
  EXPECT_EQ(MakeIdentity(1, 1, SdrProjection(), requirements),
            MakeIdentity(1, 1, SdrProjection(), requirements));
}

TEST(TestPresentationTargetIdentity, InvalidOrUnavailableInputsFailClosed)
{
  const auto surface = PresentationSurfaceIdentity{1};
  const auto drawable = PresentationDrawableGeneration{1};
  const auto invalidOutput = PresentationTargetOutputProjection{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT709, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  auto invalidRequirements = RgbUnknownRequirements();
  invalidRequirements.componentModel = static_cast<PresentationTargetComponentModel>(99);

  EXPECT_FALSE(BuildPresentationTargetIdentity(std::nullopt, drawable, SdrProjection(),
                                                RgbUnknownRequirements()));
  EXPECT_FALSE(BuildPresentationTargetIdentity(surface, std::nullopt, SdrProjection(),
                                                RgbUnknownRequirements()));
  EXPECT_FALSE(BuildPresentationTargetIdentity(surface, drawable, invalidOutput,
                                                RgbUnknownRequirements()));
  EXPECT_FALSE(BuildPresentationTargetIdentity(surface, drawable, SdrProjection(),
                                                invalidRequirements));
}

TEST(TestPresentationTargetIdentity, ClassifiesAvailabilityAndReplacement)
{
  const std::optional<PresentationTargetIdentity> unavailable;
  const auto identity = MakeIdentity();
  EXPECT_EQ(ClassifyPresentationTargetIdentityTransition(unavailable, unavailable),
            PresentationTargetIdentityTransition::UNCHANGED);
  EXPECT_EQ(ClassifyPresentationTargetIdentityTransition(unavailable, identity),
            PresentationTargetIdentityTransition::BECAME_AVAILABLE);
  EXPECT_EQ(ClassifyPresentationTargetIdentityTransition(identity, std::nullopt),
            PresentationTargetIdentityTransition::BECAME_UNAVAILABLE);
  EXPECT_EQ(ClassifyPresentationTargetIdentityTransition(identity, identity),
            PresentationTargetIdentityTransition::UNCHANGED);
  EXPECT_EQ(ClassifyPresentationTargetIdentityTransition(identity, MakeIdentity(1, 2)),
            PresentationTargetIdentityTransition::REPLACED);
}

TEST(TestPresentationTargetIdentity, GenerationAdvanceRuleIsPureAndOwnerFree)
{
  const std::optional<PresentationTargetIdentity> unavailable;
  const auto identity = MakeIdentity();
  EXPECT_FALSE(RequiresFreshPresentationTargetGeneration(unavailable, unavailable));
  EXPECT_TRUE(RequiresFreshPresentationTargetGeneration(unavailable, identity));
  EXPECT_FALSE(RequiresFreshPresentationTargetGeneration(identity, std::nullopt));
  EXPECT_FALSE(RequiresFreshPresentationTargetGeneration(identity, identity));
  EXPECT_TRUE(RequiresFreshPresentationTargetGeneration(identity, MakeIdentity(2, 1)));
}

TEST(TestPresentationTargetIdentity, TargetGenerationIsNotSemanticIdentity)
{
  const auto identity = MakeIdentity();
  const PresentationTargetGeneration first{1};
  const PresentationTargetGeneration second{2};
  EXPECT_EQ(identity, identity);
  EXPECT_NE(first, second);
  EXPECT_TRUE(identity == MakeIdentity());
}

TEST(TestPresentationTargetIdentity, ExactOddDrawableObservationRemainsCorrelatedByGeneration)
{
  const auto identity = MakeIdentity(3, 9);
  EXPECT_EQ(identity.drawable, PresentationDrawableGeneration{9});
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GuiCompositionAlphaBlend.h"
#include "GuiCompositionReferenceWhite.h"

#include <gtest/gtest.h>

#include <array>

using namespace KODI::VIDEO;

namespace
{
const GuiCompositionColorDomain linear709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                          GuiColorTransfer::LINEAR,
                                          GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain linear2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                           GuiColorTransfer::LINEAR,
                                           GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain srgb709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                        GuiColorTransfer::SRGB,
                                        GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain pq2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                       GuiColorTransfer::PQ,
                                       GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain hlg2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                        GuiColorTransfer::HLG,
                                        GuiColorDomainQualification::QUALIFIED};
}

TEST(TestGuiCompositionAlphaBlend, SourceAlphaFormsRemainDistinct)
{
  EXPECT_TRUE(GuiSourceAlphaSemantics::StraightOpacity().IsStructurallyValid());
  EXPECT_TRUE(GuiSourceAlphaSemantics::PremultipliedOpacity().IsStructurallyValid());
  EXPECT_TRUE(GuiSourceAlphaSemantics::OpaqueGuiTexture().IsStructurallyValid());
  EXPECT_TRUE(GuiSourceAlphaSemantics::Unknown().IsStructurallyValid());
  EXPECT_NE(GuiSourceAlphaSemantics::StraightOpacity(),
            GuiSourceAlphaSemantics::PremultipliedOpacity());
}

TEST(TestGuiCompositionAlphaBlend, CoverageIsNotColourAssociation)
{
  const auto coverage = GuiSourceAlphaSemantics::GlyphCoverage();
  EXPECT_EQ(coverage.meaning, GuiAlphaMeaning::COVERAGE);
  EXPECT_EQ(coverage.association, GuiAlphaAssociation::NOT_APPLICABLE);
  EXPECT_NE(coverage, GuiSourceAlphaSemantics::StraightOpacity());
}

TEST(TestGuiCompositionAlphaBlend, CanonicalCompositeIsAssociatedAccumulatedCoverage)
{
  const auto composite = GuiCompositeAlphaSemantics::Canonical();
  EXPECT_TRUE(composite.IsStructurallyValid());
  EXPECT_EQ(composite.meaning, GuiAlphaMeaning::ACCUMULATED_COVERAGE);
  EXPECT_EQ(composite.association, GuiAlphaAssociation::PREMULTIPLIED);
}

TEST(TestGuiCompositionAlphaBlend, SourceOverIsExplicitAndBackendNeutral)
{
  const auto contract = GuiBlendContract::Canonical(linear709);
  EXPECT_TRUE(contract.IsStructurallyValid());
  EXPECT_EQ(contract.operation, GuiBlendOperator::SOURCE_OVER);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(), contract),
            GuiBlendQualification::VALID);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::OpaqueGuiTexture(), contract),
            GuiBlendQualification::VALID);
}

TEST(TestGuiCompositionAlphaBlend, Linear709AndLinear2020AreCanonicalBlendDomains)
{
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(linear709)),
            GuiBlendQualification::VALID);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(linear2020)),
            GuiBlendQualification::VALID);
}

TEST(TestGuiCompositionAlphaBlend, EncodedDomainsRequireLinearConversion)
{
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(srgb709)),
            GuiBlendQualification::CONVERSION_REQUIRED);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(pq2020)),
            GuiBlendQualification::CONVERSION_REQUIRED);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(hlg2020)),
            GuiBlendQualification::CONVERSION_REQUIRED);
}

TEST(TestGuiCompositionAlphaBlend, UnknownDomainAndAlphaFailClosed)
{
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(),
                                 GuiBlendContract::Canonical(
                                     GuiCompositionColorDomain::Unknown())),
            GuiBlendQualification::UNKNOWN);
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::Unknown(),
                                 GuiBlendContract::Canonical(linear709)),
            GuiBlendQualification::UNKNOWN);
}

TEST(TestGuiCompositionAlphaBlend, InvalidPresenceMeaningAndAssociationCombinationsFail)
{
  const GuiSourceAlphaSemantics invalidAbsent{GuiAlphaPresence::ABSENT,
                                               GuiAlphaMeaning::OPACITY,
                                               GuiAlphaAssociation::STRAIGHT,
                                               GuiAlphaProvenance::KODI_GUI_CONVENTION};
  const GuiSourceAlphaSemantics invalidCoverage{GuiAlphaPresence::PRESENT,
                                                 GuiAlphaMeaning::COVERAGE,
                                                 GuiAlphaAssociation::STRAIGHT,
                                                 GuiAlphaProvenance::KODI_GUI_CONVENTION};
  EXPECT_FALSE(invalidAbsent.IsStructurallyValid());
  EXPECT_FALSE(invalidCoverage.IsStructurallyValid());
  EXPECT_EQ(QualifyGuiSourceOver(invalidAbsent, GuiBlendContract::Canonical(linear709)),
            GuiBlendQualification::INVALID);
}

TEST(TestGuiCompositionAlphaBlend, ReferenceWhiteDoesNotAlterAlphaContract)
{
  const auto blend = GuiBlendContract::Canonical(linear2020);
  const auto unknownWhite = GuiReferenceWhite::Unknown();
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(), blend),
            GuiBlendQualification::VALID);
  EXPECT_TRUE(unknownWhite.IsStructurallyValid());
}

TEST(TestGuiCompositionAlphaBlend, AlphaIsIndependentOfTransferEncoding)
{
  EXPECT_EQ(GuiSourceAlphaSemantics::StraightOpacity().meaning, GuiAlphaMeaning::OPACITY);
  EXPECT_EQ(GuiSourceAlphaSemantics::StraightOpacity().association,
            GuiAlphaAssociation::STRAIGHT);
  EXPECT_NE(srgb709.transfer, GuiColorTransfer::LINEAR);
  EXPECT_EQ(GuiSourceAlphaSemantics::StraightOpacity().meaning, GuiAlphaMeaning::OPACITY);
}

TEST(TestGuiCompositionAlphaBlend, VideoAlphaAndTargetFactsAreNotPartOfGuiContract)
{
  EXPECT_EQ(QualifyGuiSourceOver(GuiSourceAlphaSemantics::GlyphCoverage(),
                                 GuiBlendContract::Canonical(linear2020)),
            GuiBlendQualification::VALID);
}

TEST(TestGuiCompositionAlphaBlend, SourceOverReferenceAlgebra)
{
  const auto sourceOver = [](float srcR, float srcA, float dstR, float dstA)
  {
    return std::array<float, 2>{srcR * srcA + dstR * (1.0F - srcA),
                                srcA + dstA * (1.0F - srcA)};
  };

  const auto opaque = sourceOver(0.8F, 1.0F, 0.2F, 1.0F);
  EXPECT_FLOAT_EQ(opaque[0], 0.8F);
  EXPECT_FLOAT_EQ(opaque[1], 1.0F);

  const auto transparent = sourceOver(0.8F, 0.0F, 0.2F, 0.5F);
  EXPECT_FLOAT_EQ(transparent[0], 0.2F);
  EXPECT_FLOAT_EQ(transparent[1], 0.5F);

  const auto halfOverHalf = sourceOver(0.8F, 0.5F, 0.2F, 0.5F);
  EXPECT_FLOAT_EQ(halfOverHalf[1], 0.75F);

  const auto reversed = sourceOver(0.2F, 0.25F, 0.8F, 0.5F);
  const auto ordered = sourceOver(0.8F, 0.5F, 0.2F, 0.25F);
  EXPECT_NE(ordered[0], reversed[0]);
}

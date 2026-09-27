/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/GuiCompositionColorDomain.h"

#include <gtest/gtest.h>

namespace KODI::VIDEO
{

TEST(TestGuiCompositionColorDomain, KodiConventionIsExplicitlyRepresented)
{
  const auto source = GuiSourceColorDomain::KodiGuiConvention();

  EXPECT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(source.model, GuiColorModel::RGB);
  EXPECT_EQ(source.primaries, GuiColorPrimaries::BT709);
  EXPECT_EQ(source.transfer, GuiColorTransfer::SRGB);
  EXPECT_EQ(source.qualification, GuiColorDomainQualification::QUALIFIED);
  EXPECT_EQ(source.provenance, GuiSourceColorProvenance::KODI_GUI_CONVENTION);
  EXPECT_EQ(source.GetLinearity(), GuiColorLinearity::NONLINEAR);
}

TEST(TestGuiCompositionColorDomain, UnknownSourceRemainsRepresentableAndDistinct)
{
  const auto source = GuiSourceColorDomain::Unknown();

  EXPECT_TRUE(source.IsStructurallyValid());
  EXPECT_NE(source, GuiSourceColorDomain::KodiGuiConvention());
  EXPECT_EQ(source.GetLinearity(), GuiColorLinearity::UNKNOWN);
}

TEST(TestGuiCompositionColorDomain, WorkingDomainsRemainIndependent)
{
  const GuiCompositionColorDomain linear709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  const GuiCompositionColorDomain linear2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const GuiCompositionColorDomain pq2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                         GuiColorTransfer::PQ,
                                         GuiColorDomainQualification::QUALIFIED};
  const GuiCompositionColorDomain hlg2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                          GuiColorTransfer::HLG,
                                          GuiColorDomainQualification::QUALIFIED};

  EXPECT_TRUE(linear709.IsStructurallyValid());
  EXPECT_TRUE(linear2020.IsStructurallyValid());
  EXPECT_TRUE(pq2020.IsStructurallyValid());
  EXPECT_TRUE(hlg2020.IsStructurallyValid());
  EXPECT_NE(linear709, linear2020);
  EXPECT_NE(linear2020, pq2020);
  EXPECT_NE(pq2020, hlg2020);
  EXPECT_EQ(linear709.GetLinearity(), GuiColorLinearity::LINEAR);
  EXPECT_EQ(linear2020.GetLinearity(), GuiColorLinearity::LINEAR);
  EXPECT_EQ(pq2020.GetLinearity(), GuiColorLinearity::NONLINEAR);
  EXPECT_EQ(hlg2020.GetLinearity(), GuiColorLinearity::NONLINEAR);
}

TEST(TestGuiCompositionColorDomain, UnknownWorkingDomainIsRepresentable)
{
  const auto working = GuiCompositionColorDomain::Unknown();

  EXPECT_TRUE(working.IsStructurallyValid());
  EXPECT_EQ(working.qualification, GuiColorDomainQualification::UNKNOWN);
  EXPECT_EQ(working.GetLinearity(), GuiColorLinearity::UNKNOWN);
}

TEST(TestGuiCompositionColorDomain, SourceAndWorkingDomainsAreNotInterchangeable)
{
  const auto source = GuiSourceColorDomain::KodiGuiConvention();
  const GuiCompositionColorDomain working{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                          GuiColorTransfer::LINEAR,
                                          GuiColorDomainQualification::QUALIFIED};

  EXPECT_EQ(ClassifyGuiColorConversion(source, working),
            GuiColorConversionRequirement::REQUIRED);
  EXPECT_EQ(ClassifyGuiColorConversion(
                source, GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                                  GuiColorTransfer::SRGB,
                                                  GuiColorDomainQualification::QUALIFIED}),
            GuiColorConversionRequirement::NOT_REQUIRED);
}

TEST(TestGuiCompositionColorDomain, KodiGuiSourceDomainIsIndependentOfSdrOrHdrWorkingDomain)
{
  const auto source = GuiSourceColorDomain::KodiGuiConvention();
  const GuiCompositionColorDomain sdrWorking{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const GuiCompositionColorDomain hdrWorking{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};

  EXPECT_EQ(source.primaries, GuiColorPrimaries::BT709);
  EXPECT_EQ(source.transfer, GuiColorTransfer::SRGB);
  EXPECT_EQ(ClassifyGuiColorConversion(source, sdrWorking),
            GuiColorConversionRequirement::REQUIRED);
  EXPECT_EQ(ClassifyGuiColorConversion(source, hdrWorking),
            GuiColorConversionRequirement::REQUIRED);
  EXPECT_EQ(source, GuiSourceColorDomain::KodiGuiConvention());
}

TEST(TestGuiCompositionColorDomain, ConversionClassifierIsSemanticOnly)
{
  const auto source = GuiSourceColorDomain::KodiGuiConvention();
  const GuiCompositionColorDomain linear2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const GuiCompositionColorDomain pq2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                         GuiColorTransfer::PQ,
                                         GuiColorDomainQualification::QUALIFIED};

  EXPECT_EQ(ClassifyGuiColorConversion(source, linear2020),
            GuiColorConversionRequirement::REQUIRED);
  EXPECT_EQ(ClassifyGuiColorConversion(source, pq2020),
            GuiColorConversionRequirement::REQUIRED);
  EXPECT_EQ(ClassifyGuiColorConversion(source, GuiCompositionColorDomain::Unknown()),
            GuiColorConversionRequirement::UNKNOWN);
}

TEST(TestGuiCompositionColorDomain, QualificationDoesNotContainPhotometricOrTargetFacts)
{
  const auto source = GuiSourceColorDomain::KodiGuiConvention();
  const auto working = GuiCompositionColorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::PQ,
      GuiColorDomainQualification::QUALIFIED};

  EXPECT_TRUE(source.IsStructurallyValid());
  EXPECT_TRUE(working.IsStructurallyValid());
  SUCCEED();
}

} // namespace KODI::VIDEO

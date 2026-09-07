/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GuiCompositionReferenceWhite.h"

#include <gtest/gtest.h>

#include <limits>

using namespace KODI::VIDEO;

namespace
{
OutputEnvironmentSnapshot Environment(float nits, GuiReferenceWhiteProvenance provenance)
{
  OutputEnvironmentSnapshot result;
  result.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  result.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  result.range = OutputColorRange::FULL;
  result.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  result.guiReferenceWhiteNits = nits;
  result.guiReferenceWhiteProvenance = provenance;
  return result;
}

const auto source = GuiSourceColorDomain::KodiGuiConvention();
const GuiCompositionColorDomain pq{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                   GuiColorTransfer::PQ,
                                   GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain sdr{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                    GuiColorTransfer::SRGB,
                                    GuiColorDomainQualification::QUALIFIED};
const GuiCompositionColorDomain hlg{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                    GuiColorTransfer::HLG,
                                    GuiColorDomainQualification::QUALIFIED};
} // namespace

TEST(TestGuiCompositionReferenceWhite, UnknownIsExplicit)
{
  const auto result = GuiReferenceWhite::Unknown();
  EXPECT_TRUE(result.IsStructurallyValid());
  EXPECT_EQ(result.qualification, GuiReferenceWhiteQualification::UNKNOWN);
  EXPECT_FALSE(result.nits);
  EXPECT_EQ(result.provenance, GuiReferenceWhiteProvenance::NONE);
}

TEST(TestGuiCompositionReferenceWhite, QualifiedPolicySourcesRemainDistinct)
{
  const auto system = ResolveGuiReferenceWhite(
      source, pq, Environment(250.0F, GuiReferenceWhiteProvenance::SYSTEM_POLICY));
  const auto user = ResolveGuiReferenceWhite(
      source, pq, Environment(250.0F, GuiReferenceWhiteProvenance::USER_POLICY));
  const auto fallback = ResolveGuiReferenceWhite(
      source, pq, Environment(203.0F, GuiReferenceWhiteProvenance::POLICY_FALLBACK));

  EXPECT_TRUE(system.IsStructurallyValid());
  EXPECT_EQ(system.provenance, GuiReferenceWhiteProvenance::SYSTEM_POLICY);
  EXPECT_EQ(user.provenance, GuiReferenceWhiteProvenance::USER_POLICY);
  EXPECT_EQ(fallback.provenance, GuiReferenceWhiteProvenance::POLICY_FALLBACK);
  EXPECT_NE(system, user);
  EXPECT_NE(user, fallback);
}

TEST(TestGuiCompositionReferenceWhite, DirectSdrRemainsPhotometricallyUnknown)
{
  const auto result = ResolveGuiReferenceWhite(
      source, sdr, Environment(203.0F, GuiReferenceWhiteProvenance::POLICY_FALLBACK));
  EXPECT_EQ(result, GuiReferenceWhite::Unknown());
}

TEST(TestGuiCompositionReferenceWhite, HlgDoesNotClaimPhotometryOrExecution)
{
  const auto result = ResolveGuiReferenceWhite(
      source, hlg, Environment(203.0F, GuiReferenceWhiteProvenance::POLICY_FALLBACK));
  EXPECT_EQ(result, GuiReferenceWhite::Unknown());
}

TEST(TestGuiCompositionReferenceWhite, UnknownEnvironmentDoesNotBecomeFallback)
{
  const auto result = ResolveGuiReferenceWhite(source, pq, {});
  EXPECT_EQ(result, GuiReferenceWhite::Unknown());
}

TEST(TestGuiCompositionReferenceWhite, InvalidLuminanceIsRejected)
{
  for (const float value : {0.0F, -1.0F, std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::quiet_NaN()})
  {
    const auto result = ResolveGuiReferenceWhite(
        source, pq, Environment(value, GuiReferenceWhiteProvenance::USER_POLICY));
    EXPECT_EQ(result, GuiReferenceWhite::Unknown());
  }
}

TEST(TestGuiCompositionReferenceWhite, ReferenceWhiteIsNotDisplayPeakOrSourceMetadata)
{
  auto environment = Environment(1000.0F, GuiReferenceWhiteProvenance::POLICY_FALLBACK);
  environment.displayQuery.peakLuminanceNits = 1000.0F;
  const auto result = ResolveGuiReferenceWhite(source, pq, environment);

  ASSERT_TRUE(result.nits);
  EXPECT_FLOAT_EQ(*result.nits, 1000.0F);
  EXPECT_EQ(result.provenance, GuiReferenceWhiteProvenance::POLICY_FALLBACK);
  EXPECT_NE(result.provenance, GuiReferenceWhiteProvenance::SYSTEM_POLICY);
}

TEST(TestGuiCompositionReferenceWhite, DomainsRemainPhotometricallyIndependent)
{
  EXPECT_EQ(source, GuiSourceColorDomain::KodiGuiConvention());
  EXPECT_EQ(pq.transfer, GuiColorTransfer::PQ);
  EXPECT_FALSE(pq == sdr);
}

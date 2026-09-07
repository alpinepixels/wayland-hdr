/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoGuiCompositionContract.h"
#include "VideoOutputContractBuilder.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoOutputContractBuildResult QualifiedOutput(OutputSurfaceEncoding encoding)
{
  VideoOutputContractBuildResult result;
  result.status = VideoOutputContractBuildStatus::VALID;
  result.contracts.surface.encoding = encoding;
  result.contracts.metadata.encoding = encoding;
  result.contracts.metadata.primaries = encoding == OutputSurfaceEncoding::SDR
                                             ? OutputColorPrimaries::BT709
                                             : OutputColorPrimaries::BT2020;
  result.contracts.metadata.transfer = encoding == OutputSurfaceEncoding::SDR
                                           ? OutputColorTransfer::SDR
                                           : encoding == OutputSurfaceEncoding::PQ
                                                 ? OutputColorTransfer::PQ
                                                 : OutputColorTransfer::HLG;
  return result;
}

GuiSourceColorDomain GuiSource() { return GuiSourceColorDomain::KodiGuiConvention(); }

GuiSourceColorDomain UnknownGuiSource() { return GuiSourceColorDomain::Unknown(); }

GuiCompositionColorDomain Linear709()
{
  return {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
          GuiColorDomainQualification::QUALIFIED};
}

GuiCompositionColorDomain Linear2020()
{
  return {GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
          GuiColorDomainQualification::QUALIFIED};
}

GuiReferenceWhite QualifiedWhite()
{
  return GuiReferenceWhite::Qualified(203.0F, GuiReferenceWhiteProvenance::POLICY_FALLBACK);
}
}

TEST(TestVideoGuiCompositionContract, DerivesLinear709ForSdr)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear709()));

  ASSERT_TRUE(result.IsQualified());
  EXPECT_EQ(result.workingDomain, Linear709());
  EXPECT_EQ(result.finalTransfer, OutputColorTransfer::SDR);
  EXPECT_EQ(result.referenceWhiteRequirement, GuiReferenceWhiteRequirement::NOT_REQUIRED_RELATIVE);
  EXPECT_EQ(result.resultAlpha, VideoGuiCompositionResultAlpha::OPAQUE);
  EXPECT_EQ(result.videoAlpha, VideoCompositionAlphaDisposition::OPAQUE_BASE);
}

TEST(TestVideoGuiCompositionContract, DerivesLinear2020AndRequiresWhiteForPq)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::PQ),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), QualifiedWhite(), GuiBlendContract::Canonical(Linear2020()));

  ASSERT_TRUE(result.IsQualified());
  EXPECT_EQ(result.workingDomain, Linear2020());
  EXPECT_EQ(result.finalTransfer, OutputColorTransfer::PQ);
  EXPECT_EQ(result.referenceWhiteRequirement,
            GuiReferenceWhiteRequirement::REQUIRED_PHOTOMETRIC);
  EXPECT_EQ(result.blendOperator, GuiBlendOperator::SOURCE_OVER);
  EXPECT_EQ(result.guiCompositeAlpha, GuiCompositeAlphaSemantics::Canonical());
}

TEST(TestVideoGuiCompositionContract, MissingPqWhiteRemainsUnknown)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::PQ),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear2020()));
  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::UNKNOWN);
}

TEST(TestVideoGuiCompositionContract, HlgKeepsUnknownPhotometryExplicit)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::HLG),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear2020()));
  EXPECT_EQ(result.workingDomain, Linear2020());
  EXPECT_EQ(result.finalTransfer, OutputColorTransfer::HLG);
  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::UNKNOWN);
}

TEST(TestVideoGuiCompositionContract, GuiOnlyAndVideoOnlyRemainRepresentable)
{
  const auto guiOnly = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::ABSENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear709()));
  ASSERT_TRUE(guiOnly.IsQualified());
  EXPECT_EQ(guiOnly.baseRole, VideoGuiCompositionBaseRole::TRANSPARENT_CONCEPTUAL_BASE);
  EXPECT_EQ(guiOnly.resultAlpha, VideoGuiCompositionResultAlpha::GUI_ACCUMULATED_COVERAGE);

  const auto videoOnly = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::PQ),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::ABSENT},
      std::nullopt, GuiReferenceWhite::Unknown(), GuiBlendContract{});
  ASSERT_TRUE(videoOnly.IsQualified());
  EXPECT_EQ(videoOnly.baseRole, VideoGuiCompositionBaseRole::OPAQUE_VIDEO);
  EXPECT_EQ(videoOnly.resultAlpha, VideoGuiCompositionResultAlpha::OPAQUE);
}

TEST(TestVideoGuiCompositionContract, UnknownGuiSourceDoesNotQualifyGuiComposition)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      UnknownGuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear709()));

  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::UNKNOWN);
  EXPECT_EQ(result.workingDomain, Linear709());
  EXPECT_EQ(result.videoAlpha, VideoCompositionAlphaDisposition::OPAQUE_BASE);
}

TEST(TestVideoGuiCompositionContract, UnknownGuiSourceDoesNotQualifyGuiOnlyComposition)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::ABSENT, VideoGuiCompositionLayerPresence::PRESENT},
      UnknownGuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear709()));

  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::UNKNOWN);
}

TEST(TestVideoGuiCompositionContract, VideoOnlyIgnoresUnusedUnknownGuiSource)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::ABSENT},
      UnknownGuiSource(), GuiReferenceWhite::Unknown(), GuiBlendContract{});

  ASSERT_TRUE(result.IsQualified());
  EXPECT_EQ(result.baseRole, VideoGuiCompositionBaseRole::OPAQUE_VIDEO);
}

TEST(TestVideoGuiCompositionContract, MalformedGuiSourceRemainsInvalid)
{
  const GuiSourceColorDomain malformed{GuiColorModel::UNKNOWN, GuiColorPrimaries::BT709,
                                       GuiColorTransfer::SRGB,
                                       GuiColorDomainQualification::QUALIFIED,
                                       GuiSourceColorProvenance::KODI_GUI_CONVENTION};
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      malformed, GuiReferenceWhite::Unknown(), GuiBlendContract::Canonical(Linear709()));

  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::INVALID);
}

TEST(TestVideoGuiCompositionContract, OutputTransferIsSeparateFromWorkingTransfer)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::PQ),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), QualifiedWhite(), GuiBlendContract::Canonical(Linear2020()));

  ASSERT_TRUE(result.IsQualified());
  EXPECT_EQ(result.workingDomain.transfer, GuiColorTransfer::LINEAR);
  EXPECT_EQ(result.finalTransfer, OutputColorTransfer::PQ);
}

TEST(TestVideoGuiCompositionContract, EncodedBlendDomainDoesNotQualify)
{
  const GuiCompositionColorDomain pq{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                     GuiColorTransfer::PQ,
                                     GuiColorDomainQualification::QUALIFIED};
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::PQ),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::PRESENT},
      GuiSource(), QualifiedWhite(), GuiBlendContract::Canonical(pq));
  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::INVALID);
}

TEST(TestVideoGuiCompositionContract, VideoSourceAlphaDoesNotEnableParticipation)
{
  const auto result = BuildVideoGuiCompositionContract(
      QualifiedOutput(OutputSurfaceEncoding::SDR),
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::ABSENT},
      std::nullopt, GuiReferenceWhite::Unknown(), GuiBlendContract{});
  ASSERT_TRUE(result.IsQualified());
  EXPECT_EQ(result.videoAlpha, VideoCompositionAlphaDisposition::OPAQUE_BASE);
  EXPECT_EQ(result.resultAlpha, VideoGuiCompositionResultAlpha::OPAQUE);
}

TEST(TestVideoGuiCompositionContract, UnknownOutputDoesNotInventWorkingDomain)
{
  VideoOutputContractBuildResult unknown;
  const auto result = BuildVideoGuiCompositionContract(
      unknown,
      {VideoGuiCompositionLayerPresence::PRESENT, VideoGuiCompositionLayerPresence::ABSENT},
      std::nullopt, GuiReferenceWhite::Unknown(), GuiBlendContract{});
  EXPECT_EQ(result.qualification, VideoGuiCompositionQualification::INVALID);
  EXPECT_EQ(result.workingDomain, GuiCompositionColorDomain::Unknown());
}

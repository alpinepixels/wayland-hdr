/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/LayeredVideoContribution.h"

#include <gtest/gtest.h>

namespace
{
constexpr SourceContributorIdentity PRIMARY{101, 7};
constexpr SourceContributorIdentity ENHANCEMENT{202, 7};

constexpr LayeredContributionAssociation PackedAssociation()
{
  return {{3, 44},
          7,
          LayeredContributionFormat::DOLBY_VISION,
          LayeredContributionAuthority::PACKED_ACCESS_UNIT,
          PRIMARY,
          PRIMARY};
}

constexpr LayeredContributionExternalFact ExternalFact(SourceContributorIdentity contributor,
                                                       LayeredContributionRole role)
{
  return {contributor,
          {3, 44},
          LayeredContributionFormat::DOLBY_VISION,
          LayeredContributionAuthority::CONTAINER_DEMUX,
          role,
          LayeredContributionValidityScope::ACCESS_UNIT};
}
} // unnamed namespace

TEST(TestLayeredVideoContribution, ValidPackedContributionIsAccepted)
{
  EXPECT_EQ(ValidateLayeredContributionAssociation(PackedAssociation(), PRIMARY, 7),
            LayeredContributionAssociationValidation::ACCEPTED);
}

TEST(TestLayeredVideoContribution, InvalidAssociationIdentityIsRejected)
{
  auto association = PackedAssociation();
  association.id.sequence = 0;
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::INVALID_ASSOCIATION_ID);
}

TEST(TestLayeredVideoContribution, StaleTimelineIsRejected)
{
  auto association = PackedAssociation();
  association.timelineGeneration = 8;
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::STALE_TIMELINE);
}

TEST(TestLayeredVideoContribution, MissingEnhancementIsRejected)
{
  auto association = PackedAssociation();
  association.enhancement.Reset();
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::MISSING_ENHANCEMENT_CONTRIBUTOR);
}

TEST(TestLayeredVideoContribution, UnsupportedFormatIsRejected)
{
  auto association = PackedAssociation();
  association.format = LayeredContributionFormat::OTHER;
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::UNSUPPORTED_FORMAT);
}

TEST(TestLayeredVideoContribution, PrimaryOnlyFallbackRemainsValid)
{
  EXPECT_EQ(ValidateLayeredContributionAssociation(std::nullopt, PRIMARY, 7),
            LayeredContributionAssociationValidation::PRIMARY_ONLY);
}

TEST(TestLayeredVideoContribution, EqualContributorsRequirePackedAuthority)
{
  auto association = PackedAssociation();
  association.authority = LayeredContributionAuthority::CONTAINER_DEMUX;
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::INVALID_CONTRIBUTOR_ROLES);

  association.enhancement = ENHANCEMENT;
  EXPECT_EQ(ValidateLayeredContributionAssociation(association, PRIMARY, 7),
            LayeredContributionAssociationValidation::ACCEPTED);
}

TEST(TestLayeredVideoContribution, ValidExternalAssociationMaterializesWithoutTimingFacts)
{
  const auto result = MaterializeLayeredContributionAssociation(
      PRIMARY, ExternalFact(PRIMARY, LayeredContributionRole::PRIMARY),
      ExternalFact(ENHANCEMENT, LayeredContributionRole::ENHANCEMENT), 7);

  ASSERT_TRUE(result.IsAccepted());
  ASSERT_TRUE(result.association);
  EXPECT_EQ(result.association->id, (LayeredContributionAssociationId{3, 44}));
  EXPECT_EQ(result.association->primary, PRIMARY);
  EXPECT_EQ(result.association->enhancement, ENHANCEMENT);
  EXPECT_EQ(result.association->timelineGeneration, 7U);
}

TEST(TestLayeredVideoContribution, MissingExternalAssociationRemainsPrimaryOnly)
{
  const auto result =
      MaterializeLayeredContributionAssociation(PRIMARY, std::nullopt, std::nullopt, 7);

  EXPECT_EQ(result.validation, LayeredContributionAssociationValidation::PRIMARY_ONLY);
  EXPECT_FALSE(result.association);
}

TEST(TestLayeredVideoContribution, StaleExternalAssociationIsRejected)
{
  const auto result = MaterializeLayeredContributionAssociation(
      PRIMARY, ExternalFact(PRIMARY, LayeredContributionRole::PRIMARY),
      ExternalFact(ENHANCEMENT, LayeredContributionRole::ENHANCEMENT), 8);

  EXPECT_EQ(result.validation, LayeredContributionAssociationValidation::STALE_TIMELINE);
  EXPECT_FALSE(result.association);
}

TEST(TestLayeredVideoContribution, StaleExternalAuthorityGenerationIsRejected)
{
  const auto result = MaterializeLayeredContributionAssociation(
      PRIMARY, ExternalFact(PRIMARY, LayeredContributionRole::PRIMARY),
      ExternalFact(ENHANCEMENT, LayeredContributionRole::ENHANCEMENT), 7, 4);

  EXPECT_EQ(result.validation,
            LayeredContributionAssociationValidation::STALE_AUTHORITY_GENERATION);
  EXPECT_FALSE(result.association);
}

TEST(TestLayeredVideoContribution, DuplicateExternalRolesAreRejected)
{
  const auto result = MaterializeLayeredContributionAssociation(
      PRIMARY, ExternalFact(PRIMARY, LayeredContributionRole::PRIMARY),
      ExternalFact(ENHANCEMENT, LayeredContributionRole::PRIMARY), 7);

  EXPECT_EQ(result.validation, LayeredContributionAssociationValidation::INVALID_CONTRIBUTOR_ROLES);
  EXPECT_FALSE(result.association);
}

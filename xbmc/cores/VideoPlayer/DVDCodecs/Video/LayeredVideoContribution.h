/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "SourceContributorIdentity.h"

#include <cstdint>
#include <optional>

/*! \brief The generic layered-video format named by an association provider. */
enum class LayeredContributionFormat : uint8_t
{
  DOLBY_VISION,
  LCEVC,
  SCALABLE_VIDEO,
  OTHER,
};

/*! \brief The source boundary that proved an association. */
enum class LayeredContributionAuthority : uint8_t
{
  PACKED_ACCESS_UNIT,
  CONTAINER_DEMUX,
};

/*! \brief Role asserted by an external access-unit association authority. */
enum class LayeredContributionRole : uint8_t
{
  PRIMARY,
  ENHANCEMENT,
};

/*! \brief The lifetime unit covered by an external association fact. */
enum class LayeredContributionValidityScope : uint8_t
{
  ACCESS_UNIT,
};

/*! \brief Reusable identity issued by a layered-contribution authority. */
struct LayeredContributionAssociationId
{
  uint64_t authorityGeneration{0};
  uint64_t sequence{0};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    return authorityGeneration != 0 && sequence != 0;
  }

  friend constexpr bool operator==(const LayeredContributionAssociationId&,
                                   const LayeredContributionAssociationId&) = default;
};

/*! \brief Immutable source association for exactly one primary/enhancement contribution pair.
 *
 * This is source provenance, not a decoder, presentation, renderer, or GPU
 * identity. PTS/DTS and packet ordering are intentionally absent.
 */
struct LayeredContributionAssociation
{
  LayeredContributionAssociationId id;
  uint64_t timelineGeneration{0};
  LayeredContributionFormat format{LayeredContributionFormat::OTHER};
  LayeredContributionAuthority authority{LayeredContributionAuthority::CONTAINER_DEMUX};
  SourceContributorIdentity primary;
  SourceContributorIdentity enhancement;

  friend constexpr bool operator==(const LayeredContributionAssociation&,
                                   const LayeredContributionAssociation&) = default;
};

/*! \brief A validated association fact supplied by an external demux authority.
 *
 * This is deliberately independent of FFmpeg's binary side-data layout. A
 * future FFmpeg adapter converts only a fully validated public packet fact to
 * this value at the demux boundary. It contains no timing or container-order
 * fallback because neither is association authority.
 */
struct LayeredContributionExternalFact
{
  SourceContributorIdentity contributor;
  LayeredContributionAssociationId id;
  LayeredContributionFormat format{LayeredContributionFormat::OTHER};
  LayeredContributionAuthority authority{LayeredContributionAuthority::CONTAINER_DEMUX};
  LayeredContributionRole role{LayeredContributionRole::PRIMARY};
  LayeredContributionValidityScope scope{LayeredContributionValidityScope::ACCESS_UNIT};
};

enum class LayeredContributionAssociationValidation
{
  PRIMARY_ONLY,
  ACCEPTED,
  INVALID_ASSOCIATION_ID,
  STALE_AUTHORITY_GENERATION,
  STALE_TIMELINE,
  MISSING_PRIMARY_CONTRIBUTOR,
  MISSING_ENHANCEMENT_CONTRIBUTOR,
  INVALID_CONTRIBUTOR_ROLES,
  UNSUPPORTED_FORMAT,
  UNSUPPORTED_AUTHORITY,
  PRIMARY_MISMATCH,
  INVALID_VALIDITY_SCOPE,
  MISMATCHED_EXTERNAL_FACTS,
};

struct LayeredContributionAssociationMaterialization
{
  LayeredContributionAssociationValidation validation{
      LayeredContributionAssociationValidation::MISSING_PRIMARY_CONTRIBUTOR};
  std::optional<LayeredContributionAssociation> association;

  [[nodiscard]] constexpr bool IsAccepted() const noexcept
  {
    return validation == LayeredContributionAssociationValidation::ACCEPTED &&
           association.has_value();
  }
};

[[nodiscard]] constexpr bool IsSupportedLayeredContributionFormat(
    LayeredContributionFormat format) noexcept
{
  switch (format)
  {
    case LayeredContributionFormat::DOLBY_VISION:
    case LayeredContributionFormat::LCEVC:
    case LayeredContributionFormat::SCALABLE_VIDEO:
      return true;
    case LayeredContributionFormat::OTHER:
      return false;
  }
  return false;
}

[[nodiscard]] constexpr LayeredContributionAssociationValidation
ValidateLayeredContributionAssociation(
    const std::optional<LayeredContributionAssociation>& association,
    const SourceContributorIdentity& primary,
    uint64_t activeTimelineGeneration,
    uint64_t activeAuthorityGeneration = 0) noexcept
{
  if (!primary.IsValid())
    return LayeredContributionAssociationValidation::MISSING_PRIMARY_CONTRIBUTOR;
  if (activeTimelineGeneration == 0 || primary.timelineGeneration != activeTimelineGeneration)
    return LayeredContributionAssociationValidation::STALE_TIMELINE;
  if (!association)
    return LayeredContributionAssociationValidation::PRIMARY_ONLY;

  const LayeredContributionAssociation& value = *association;
  if (!value.id.IsValid())
    return LayeredContributionAssociationValidation::INVALID_ASSOCIATION_ID;
  // Structural users such as immutable provenance pass zero because they do
  // not own a mutable authority lifecycle. A future ingress adapter supplies
  // its current non-zero authority generation and rejects stale facts here.
  if (activeAuthorityGeneration != 0 && value.id.authorityGeneration != activeAuthorityGeneration)
    return LayeredContributionAssociationValidation::STALE_AUTHORITY_GENERATION;
  if (!value.primary.IsValid())
    return LayeredContributionAssociationValidation::MISSING_PRIMARY_CONTRIBUTOR;
  if (!value.enhancement.IsValid())
    return LayeredContributionAssociationValidation::MISSING_ENHANCEMENT_CONTRIBUTOR;
  if (value.timelineGeneration == 0 || value.timelineGeneration != activeTimelineGeneration ||
      value.primary.timelineGeneration != value.timelineGeneration ||
      value.enhancement.timelineGeneration != value.timelineGeneration)
  {
    return LayeredContributionAssociationValidation::STALE_TIMELINE;
  }
  if (value.primary != primary)
    return LayeredContributionAssociationValidation::PRIMARY_MISMATCH;
  if (!IsSupportedLayeredContributionFormat(value.format))
    return LayeredContributionAssociationValidation::UNSUPPORTED_FORMAT;

  switch (value.authority)
  {
    case LayeredContributionAuthority::PACKED_ACCESS_UNIT:
      return value.primary == value.enhancement
                 ? LayeredContributionAssociationValidation::ACCEPTED
                 : LayeredContributionAssociationValidation::INVALID_CONTRIBUTOR_ROLES;
    case LayeredContributionAuthority::CONTAINER_DEMUX:
      return value.primary != value.enhancement
                 ? LayeredContributionAssociationValidation::ACCEPTED
                 : LayeredContributionAssociationValidation::INVALID_CONTRIBUTOR_ROLES;
  }
  return LayeredContributionAssociationValidation::UNSUPPORTED_AUTHORITY;
}

/*! \brief Materialize one immutable association from two external authority facts.
 *
 * This is a pure data boundary. It does not queue, match, decode, or otherwise
 * associate packets or frames. The two facts must already name the exact same
 * authority-issued access unit; a missing or invalid fact produces no value.
 */
[[nodiscard]] constexpr LayeredContributionAssociationMaterialization
MaterializeLayeredContributionAssociation(
    const SourceContributorIdentity& primary,
    const std::optional<LayeredContributionExternalFact>& primaryFact,
    const std::optional<LayeredContributionExternalFact>& enhancementFact,
    uint64_t activeTimelineGeneration,
    uint64_t activeAuthorityGeneration) noexcept
{
  if (!primary.IsValid())
    return {LayeredContributionAssociationValidation::MISSING_PRIMARY_CONTRIBUTOR, std::nullopt};
  if (activeTimelineGeneration == 0 || primary.timelineGeneration != activeTimelineGeneration)
    return {LayeredContributionAssociationValidation::STALE_TIMELINE, std::nullopt};
  if (!primaryFact && !enhancementFact)
    return {LayeredContributionAssociationValidation::PRIMARY_ONLY, std::nullopt};
  if (!primaryFact)
    return {LayeredContributionAssociationValidation::MISSING_PRIMARY_CONTRIBUTOR, std::nullopt};
  if (!enhancementFact)
    return {LayeredContributionAssociationValidation::MISSING_ENHANCEMENT_CONTRIBUTOR,
            std::nullopt};

  const auto& assertedPrimary = *primaryFact;
  const auto& assertedEnhancement = *enhancementFact;
  if (assertedPrimary.role != LayeredContributionRole::PRIMARY ||
      assertedEnhancement.role != LayeredContributionRole::ENHANCEMENT)
  {
    return {LayeredContributionAssociationValidation::INVALID_CONTRIBUTOR_ROLES, std::nullopt};
  }
  if (assertedPrimary.scope != LayeredContributionValidityScope::ACCESS_UNIT ||
      assertedEnhancement.scope != LayeredContributionValidityScope::ACCESS_UNIT)
  {
    return {LayeredContributionAssociationValidation::INVALID_VALIDITY_SCOPE, std::nullopt};
  }
  if (assertedPrimary.id != assertedEnhancement.id ||
      assertedPrimary.format != assertedEnhancement.format ||
      assertedPrimary.authority != assertedEnhancement.authority)
  {
    return {LayeredContributionAssociationValidation::MISMATCHED_EXTERNAL_FACTS, std::nullopt};
  }

  const LayeredContributionAssociation association{
      assertedPrimary.id,        activeTimelineGeneration,    assertedPrimary.format,
      assertedPrimary.authority, assertedPrimary.contributor, assertedEnhancement.contributor};
  const auto validation = ValidateLayeredContributionAssociation(
      association, primary, activeTimelineGeneration, activeAuthorityGeneration);
  return validation == LayeredContributionAssociationValidation::ACCEPTED
             ? LayeredContributionAssociationMaterialization{validation, association}
             : LayeredContributionAssociationMaterialization{validation, std::nullopt};
}

/*! \brief Compatibility materialization for facts whose authority lifetime is external.
 *
 * This overload validates the fact's structure and timeline. A future ingress
 * adapter with a current provider lifetime must use the overload above.
 */
[[nodiscard]] constexpr LayeredContributionAssociationMaterialization
MaterializeLayeredContributionAssociation(
    const SourceContributorIdentity& primary,
    const std::optional<LayeredContributionExternalFact>& primaryFact,
    const std::optional<LayeredContributionExternalFact>& enhancementFact,
    uint64_t activeTimelineGeneration) noexcept
{
  const uint64_t assertedAuthorityGeneration =
      primaryFact ? primaryFact->id.authorityGeneration : 0;
  return MaterializeLayeredContributionAssociation(
      primary, primaryFact, enhancementFact, activeTimelineGeneration, assertedAuthorityGeneration);
}

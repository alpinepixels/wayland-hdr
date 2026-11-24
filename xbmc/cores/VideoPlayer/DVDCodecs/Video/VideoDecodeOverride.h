/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/AppParams.h"
#include "cores/VideoPlayer/VideoSelectionPolicy.h"

#include <string_view>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::VIDEO::DECODE
{
enum class FfmpegProcessingRequirement
{
  NONE,
  STATIC_COLOUR_METADATA,
  DYNAMIC_HDR_METADATA,
  DOLBY_VISION_RPU,
  DOLBY_VISION_FEL,
  DEINTERLACING,
};

enum class FfmpegProcessingEvidenceState
{
  NOT_REQUIRED,
  SHARED_AVFRAME_METADATA_PATH,
  PACKED_FEL_PRIMARY_DECODER_PENDING,
  CONTAINER_ASSOCIATED_FEL_PRIMARY_DECODER_PENDING,
  SHARED_DEINTERLACING_PATH,
  UNKNOWN_MANDATORY,
  INCOMPATIBLE,
};

//! Stream facts available before the first decoded picture identifies FEL residual requirements.
enum class FfmpegFelContributorTopology
{
  NONE,
  PACKED_ACCESS_UNIT,
  CONTAINER_ASSOCIATED,
};

enum class FfmpegFelResidualEvidence
{
  NOT_REQUIRED_FROM_STREAM_CONFIGURATION,
  UNRESOLVED_UNTIL_PICTURE_METADATA,
};

struct FfmpegDolbyVisionFelFacts
{
  bool profile7{false};
  bool primaryOnly{false};
  FfmpegFelContributorTopology topology{FfmpegFelContributorTopology::NONE};
  FfmpegFelResidualEvidence residual{
      FfmpegFelResidualEvidence::NOT_REQUIRED_FROM_STREAM_CONFIGURATION};
};

//! The stream topology and decode intent are separate from the packed contributor's current
//! production switch. That switch is mutable playback state and is not decoder capability evidence.
[[nodiscard]] inline FfmpegDolbyVisionFelFacts ClassifyFfmpegDolbyVisionFelFacts(
    bool profile7,
    bool enhancementLayerPresent,
    bool rpuPresent,
    bool containerAssociated,
    bool primaryOnly)
{
  FfmpegDolbyVisionFelFacts facts;
  facts.profile7 = profile7;
  facts.primaryOnly = profile7 && primaryOnly;
  if (!profile7)
    return facts;

  facts.topology = containerAssociated ? FfmpegFelContributorTopology::CONTAINER_ASSOCIATED
                                       : FfmpegFelContributorTopology::PACKED_ACCESS_UNIT;
  if (!facts.primaryOnly && enhancementLayerPresent && rpuPresent)
    facts.residual = FfmpegFelResidualEvidence::UNRESOLVED_UNTIL_PICTURE_METADATA;
  return facts;
}

//! Stream processing facts are distinct from decoder availability and renderer importability.
struct FfmpegProcessingFact
{
  FfmpegProcessingRequirement requirement{FfmpegProcessingRequirement::NONE};
  FfmpegProcessingEvidenceState evidence{FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY};
};

//! Convert explicit processing facts to the provisional-policy dimension.
//!
//! NOT_REQUIRED means this stream imposes no decoder-specific requirement. SHARED_PATH_AVAILABLE
//! means an existing FFmpeg consumer path is present. Neither state is C3 final qualification.
[[nodiscard]] inline KODI::VIDEO::SELECTION::CapabilityState
ResolveFfmpegProcessingCapability(const std::vector<FfmpegProcessingFact>& facts)
{
  using KODI::VIDEO::SELECTION::CapabilityState;
  if (facts.empty())
    return CapabilityState::UNKNOWN;

  bool hasRequirement = false;
  bool unknownRequirement = false;
  bool incompatibleRequirement = false;
  bool primaryProcessingPending = false;
  for (const auto& fact : facts)
  {
    if (fact.requirement == FfmpegProcessingRequirement::NONE)
    {
      if (fact.evidence != FfmpegProcessingEvidenceState::NOT_REQUIRED)
        unknownRequirement = true;
      continue;
    }

    hasRequirement = true;
    switch (fact.evidence)
    {
      case FfmpegProcessingEvidenceState::NOT_REQUIRED:
      case FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY:
        unknownRequirement = true;
        break;
      case FfmpegProcessingEvidenceState::INCOMPATIBLE:
        incompatibleRequirement = true;
        break;
      case FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH:
        if (fact.requirement != FfmpegProcessingRequirement::STATIC_COLOUR_METADATA &&
            fact.requirement != FfmpegProcessingRequirement::DYNAMIC_HDR_METADATA &&
            fact.requirement != FfmpegProcessingRequirement::DOLBY_VISION_RPU)
          unknownRequirement = true;
        break;
      case FfmpegProcessingEvidenceState::PACKED_FEL_PRIMARY_DECODER_PENDING:
      case FfmpegProcessingEvidenceState::CONTAINER_ASSOCIATED_FEL_PRIMARY_DECODER_PENDING:
        if (fact.requirement == FfmpegProcessingRequirement::DOLBY_VISION_FEL)
          primaryProcessingPending = true;
        else
          unknownRequirement = true;
        break;
      case FfmpegProcessingEvidenceState::SHARED_DEINTERLACING_PATH:
        if (fact.requirement != FfmpegProcessingRequirement::DEINTERLACING)
          unknownRequirement = true;
        break;
    }
  }
  if (incompatibleRequirement)
    return CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED;
  if (unknownRequirement)
    return CapabilityState::UNKNOWN;
  if (primaryProcessingPending)
    return CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING;
  return hasRequirement ? CapabilityState::SHARED_PATH_AVAILABLE : CapabilityState::NOT_REQUIRED;
}

//! Build the per-stream processing facts using stream hints and current shared-path ownership.
[[nodiscard]] inline std::vector<FfmpegProcessingFact> MakeFfmpegProcessingFacts(
    bool staticColourMetadata,
    bool dynamicHdrMetadata,
    bool dolbyVisionRpu,
    const FfmpegDolbyVisionFelFacts& dolbyVisionFel,
    bool interlaced,
    bool sharedAvFrameMetadataPathAvailable,
    bool sharedDeinterlacingPathAvailable)
{
  std::vector<FfmpegProcessingFact> facts;
  const auto metadataEvidence = sharedAvFrameMetadataPathAvailable
                                    ? FfmpegProcessingEvidenceState::SHARED_AVFRAME_METADATA_PATH
                                    : FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY;
  if (staticColourMetadata)
    facts.push_back(
        {FfmpegProcessingRequirement::STATIC_COLOUR_METADATA, metadataEvidence});
  if (dynamicHdrMetadata)
    facts.push_back({FfmpegProcessingRequirement::DYNAMIC_HDR_METADATA, metadataEvidence});
  if (dolbyVisionRpu)
    facts.push_back({FfmpegProcessingRequirement::DOLBY_VISION_RPU, metadataEvidence});
  if (dolbyVisionFel.profile7 && !dolbyVisionFel.primaryOnly &&
      dolbyVisionFel.residual ==
          FfmpegFelResidualEvidence::UNRESOLVED_UNTIL_PICTURE_METADATA)
  {
    const auto felEvidence =
        dolbyVisionFel.topology == FfmpegFelContributorTopology::CONTAINER_ASSOCIATED
            ? FfmpegProcessingEvidenceState::CONTAINER_ASSOCIATED_FEL_PRIMARY_DECODER_PENDING
            : FfmpegProcessingEvidenceState::PACKED_FEL_PRIMARY_DECODER_PENDING;
    facts.push_back({FfmpegProcessingRequirement::DOLBY_VISION_FEL,
                     felEvidence});
  }
  if (interlaced)
    facts.push_back({FfmpegProcessingRequirement::DEINTERLACING,
                     sharedDeinterlacingPathAvailable
                         ? FfmpegProcessingEvidenceState::SHARED_DEINTERLACING_PATH
                         : FfmpegProcessingEvidenceState::UNKNOWN_MANDATORY});
  if (facts.empty())
    facts.push_back(
        {FfmpegProcessingRequirement::NONE, FfmpegProcessingEvidenceState::NOT_REQUIRED});
  return facts;
}

//! FFmpeg/GetFormat owner evidence available at one format-negotiation callback.
//!
//! These facts authorize only a provisional backend attempt. Exact renderer import/upload
//! compatibility remains UNKNOWN here and is validated by the renderer's normal importer.
struct FfmpegBackendFormatEvidence
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  KODI::VIDEO::SELECTION::CapabilityState compiledAndRegistered{
      KODI::VIDEO::SELECTION::CapabilityState::UNKNOWN};
  KODI::VIDEO::SELECTION::CapabilityState operationalAvailability{
      KODI::VIDEO::SELECTION::CapabilityState::UNKNOWN};
  KODI::VIDEO::SELECTION::CapabilityState streamRequirements{
      KODI::VIDEO::SELECTION::CapabilityState::UNKNOWN};
  std::vector<FfmpegProcessingFact> processingFacts;
};

template<typename Result>
struct DecoderCandidateAttempt
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  Result result;
};

//! Try the policy-produced sequence once, stopping at the first successful admission.
//! Candidate construction and cleanup stay with the production owner supplied by the caller.
template<typename Result, typename TryCandidate>
[[nodiscard]] std::optional<DecoderCandidateAttempt<Result>> TryDecoderCandidatesInPolicyOrder(
    const std::vector<StartupDecodeOverride>& candidates, TryCandidate&& tryCandidate)
{
  for (const auto candidate : candidates)
  {
    auto result = tryCandidate(candidate);
    if (result)
      return DecoderCandidateAttempt<Result>{candidate, std::move(*result)};
  }
  return std::nullopt;
}

//! Adapt the currently offered FFmpeg formats and registered decoder owners to C1's provisional
//! resolver. A positive result means only that a candidate may be attempted now; it does not
//! qualify future frames or their renderer import path.
inline KODI::VIDEO::SELECTION::DecoderAttemptOrderResult ResolveFfmpegDecoderAttemptOrder(
    const KODI::RENDERING::CGraphicsSessionAuthority& graphicsSession,
    StartupDecodeOverride requested,
    const std::vector<FfmpegBackendFormatEvidence>& evidence)
{
  std::vector<KODI::VIDEO::SELECTION::DecoderPreparationCapability> capabilities;
  capabilities.reserve(evidence.size());
  for (const auto& candidate : evidence)
  {
    capabilities.push_back({candidate.backend,
                            candidate.compiledAndRegistered,
                            candidate.operationalAvailability,
                            candidate.streamRequirements,
                            ResolveFfmpegProcessingCapability(candidate.processingFacts),
                            KODI::VIDEO::SELECTION::CapabilityState::UNKNOWN});
  }
  return KODI::VIDEO::SELECTION::ResolveProvisionalDecoderAttemptOrder(
      graphicsSession, requested, capabilities);
}

enum class HardwareNegotiationFailureAction
{
  REOPEN,
  TERMINAL,
};

constexpr bool AllowsVulkanCandidate(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::AUTO || mode == StartupDecodeOverride::VULKAN;
}

constexpr bool AllowsHardwareCandidate(StartupDecodeOverride mode,
                                       std::string_view backend) noexcept
{
  return mode == StartupDecodeOverride::AUTO ||
         (mode == StartupDecodeOverride::VAAPI && backend == "vaapi");
}

constexpr bool RequiresExactHardwareCandidate(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::VAAPI || mode == StartupDecodeOverride::VULKAN;
}

constexpr HardwareNegotiationFailureAction ResolveHardwareNegotiationFailure(
    StartupDecodeOverride mode) noexcept
{
  return RequiresExactHardwareCandidate(mode) ? HardwareNegotiationFailureAction::TERMINAL
                                               : HardwareNegotiationFailureAction::REOPEN;
}

constexpr bool RequiresSoftwareOnly(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::SOFTWARE;
}

constexpr bool RequiresFfmpegDecodePath(StartupDecodeOverride mode) noexcept
{
  return mode != StartupDecodeOverride::AUTO;
}
} // namespace KODI::VIDEO::DECODE

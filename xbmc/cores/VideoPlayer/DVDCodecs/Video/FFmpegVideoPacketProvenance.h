/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LayeredVideoContribution.h"

#include <cstddef>
#include <cstdint>

extern "C"
{
#include <libavutil/buffer.h>
}

// Stored by value in AVPacket::opaque_ref. decoderEpoch qualifies a decoder
// lifetime only; it must never be used to identify the compressed contributor.
struct FFmpegVideoPacketProvenance
{
  SourceContributorIdentity contributor;
  uint32_t decoderEpoch{0};
  enum class LayeredAssociationState : uint8_t
  {
    NONE,
    PRESENT,
  };
  LayeredAssociationState layeredAssociationState{LayeredAssociationState::NONE};
  LayeredContributionAssociation layeredAssociation;

  [[nodiscard]] constexpr bool HasLayeredAssociation() const noexcept
  {
    return layeredAssociationState == LayeredAssociationState::PRESENT;
  }
};

enum class FFmpegVideoPacketProvenanceResult
{
  VALID,
  MISSING,
  MALFORMED,
  INVALID_CONTRIBUTOR,
  INVALID_LAYERED_ASSOCIATION,
};

[[nodiscard]] constexpr FFmpegVideoPacketProvenanceResult GetFFmpegVideoPacketProvenanceResult(
    bool hasOpaqueMetadata,
    const FFmpegVideoPacketProvenance* provenance,
    std::size_t payloadSize) noexcept
{
  if (!hasOpaqueMetadata)
    return FFmpegVideoPacketProvenanceResult::MISSING;

  if (provenance == nullptr || payloadSize != sizeof(FFmpegVideoPacketProvenance))
    return FFmpegVideoPacketProvenanceResult::MALFORMED;

  if (!provenance->contributor.IsValid())
    return FFmpegVideoPacketProvenanceResult::INVALID_CONTRIBUTOR;

  switch (provenance->layeredAssociationState)
  {
    case FFmpegVideoPacketProvenance::LayeredAssociationState::NONE:
      break;
    case FFmpegVideoPacketProvenance::LayeredAssociationState::PRESENT:
      if (ValidateLayeredContributionAssociation(provenance->layeredAssociation,
                                                 provenance->layeredAssociation.primary,
                                                 provenance->contributor.timelineGeneration) !=
              LayeredContributionAssociationValidation::ACCEPTED ||
          (provenance->contributor != provenance->layeredAssociation.primary &&
           provenance->contributor != provenance->layeredAssociation.enhancement))
      {
        return FFmpegVideoPacketProvenanceResult::INVALID_LAYERED_ASSOCIATION;
      }
      break;
    default:
      return FFmpegVideoPacketProvenanceResult::INVALID_LAYERED_ASSOCIATION;
  }

  return FFmpegVideoPacketProvenanceResult::VALID;
}

[[nodiscard]] inline const FFmpegVideoPacketProvenance* GetFFmpegVideoPacketProvenance(
    const AVBufferRef* opaqueRef) noexcept
{
  const bool hasOpaqueMetadata = opaqueRef != nullptr;
  const std::size_t payloadSize = hasOpaqueMetadata ? opaqueRef->size : 0;
  const auto* provenance =
      hasOpaqueMetadata && payloadSize == sizeof(FFmpegVideoPacketProvenance)
          ? reinterpret_cast<const FFmpegVideoPacketProvenance*>(opaqueRef->data)
          : nullptr;

  return GetFFmpegVideoPacketProvenanceResult(hasOpaqueMetadata, provenance, payloadSize) ==
                 FFmpegVideoPacketProvenanceResult::VALID
             ? provenance
             : nullptr;
}

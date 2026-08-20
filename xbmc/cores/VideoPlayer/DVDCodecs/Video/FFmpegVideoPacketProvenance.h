/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "SourceContributorIdentity.h"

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
};

enum class FFmpegVideoPacketProvenanceResult
{
  VALID,
  MISSING,
  MALFORMED,
  INVALID_CONTRIBUTOR,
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

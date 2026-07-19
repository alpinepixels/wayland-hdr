/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioPacketIdentity.h"

#include <cstddef>

enum class AudioPacketProvenanceResult
{
  VALID,
  MISSING,
  MALFORMED,
  INVALID_IDENTITY,
};

[[nodiscard]] constexpr AudioPacketProvenanceResult GetAudioPacketProvenanceResult(
    bool hasOpaqueMetadata,
    const AudioPacketIdentity* packetIdentity,
    std::size_t payloadSize) noexcept
{
  if (!hasOpaqueMetadata)
    return AudioPacketProvenanceResult::MISSING;

  if (packetIdentity == nullptr || payloadSize != sizeof(AudioPacketIdentity))
    return AudioPacketProvenanceResult::MALFORMED;

  if (!packetIdentity->IsValid())
    return AudioPacketProvenanceResult::INVALID_IDENTITY;

  return AudioPacketProvenanceResult::VALID;
}

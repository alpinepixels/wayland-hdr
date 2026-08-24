/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AEStream.h"

enum class AudioTransportStatus
{
  ACCEPTED,
  PARTIAL,
  WOULD_BLOCK,
  REVOKED,
  SINK_UNAVAILABLE,
  ERROR,
};

struct AudioTransportResult
{
  AudioTransportStatus status{AudioTransportStatus::SINK_UNAVAILABLE};
  unsigned int acceptedFrames{0};
};

struct AudioTransportWaitState
{
  IAEStream::DataReadinessHandle readiness;
  IAEStream::DataReadiness::Generation readinessGeneration{0};
  uint64_t cancellationGeneration{0};

  void Reset() noexcept
  {
    readiness.reset();
    readinessGeneration = 0;
    cancellationGeneration = 0;
  }

  explicit operator bool() const noexcept
  {
    return static_cast<bool>(readiness);
  }
};

[[nodiscard]] constexpr AudioTransportResult ClassifyAudioTransportResult(
    bool revoked,
    unsigned int requestedFrames,
    const IAEStream::DataResult& aeResult) noexcept
{
  if (revoked)
    return {AudioTransportStatus::REVOKED, aeResult.frames};

  if (aeResult.status == IAEStream::DataStatus::ERROR)
    return {AudioTransportStatus::ERROR, aeResult.frames};

  if (aeResult.frames == 0)
    return {AudioTransportStatus::WOULD_BLOCK, 0};

  if (aeResult.frames < requestedFrames)
    return {AudioTransportStatus::PARTIAL, aeResult.frames};

  return {AudioTransportStatus::ACCEPTED, aeResult.frames};
}

[[nodiscard]] constexpr const char* AudioTransportStatusName(
    AudioTransportStatus status) noexcept
{
  switch (status)
  {
    case AudioTransportStatus::ACCEPTED:
      return "accepted";

    case AudioTransportStatus::PARTIAL:
      return "partial";

    case AudioTransportStatus::WOULD_BLOCK:
      return "would-block";

    case AudioTransportStatus::REVOKED:
      return "revoked";

    case AudioTransportStatus::SINK_UNAVAILABLE:
      return "sink-unavailable";

    case AudioTransportStatus::ERROR:
      return "error";
  }

  return "unknown";
}

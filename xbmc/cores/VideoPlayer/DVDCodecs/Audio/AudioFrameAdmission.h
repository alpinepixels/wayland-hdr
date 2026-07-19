/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioPacketIdentity.h"

#include <cstdint>

enum class AudioFrameAdmissionResult
{
  ADMITTED,
  INVALID_IDENTITY,
  STALE_TIMELINE,
};

[[nodiscard]] constexpr AudioFrameAdmissionResult GetAudioFrameAdmissionResult(
    const AudioPacketIdentity& identity, uint64_t activeTimelineGeneration) noexcept
{
  if (!identity.IsValid())
    return AudioFrameAdmissionResult::INVALID_IDENTITY;

  if (identity.timelineGeneration != activeTimelineGeneration)
    return AudioFrameAdmissionResult::STALE_TIMELINE;

  return AudioFrameAdmissionResult::ADMITTED;
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI::APPLICATION
{
//! Scheduling bound only; does not grant rendering or presentation authority.
inline float RetainedGuiFeedbackWaitBoundMs(float ordinaryBoundMs,
                                            float refreshHz,
                                            float maximumBoundMs,
                                            std::optional<uint64_t> selectionStepDelayNs)
{
  if (!selectionStepDelayNs || *selectionStepDelayNs == 0 || !std::isfinite(refreshHz) ||
      refreshHz <= 0.0f)
    return ordinaryBoundMs;

  return std::min({1000.0f / refreshHz, maximumBoundMs,
                   static_cast<float>(*selectionStepDelayNs) / 1'000'000.0f});
}
} // namespace KODI::APPLICATION

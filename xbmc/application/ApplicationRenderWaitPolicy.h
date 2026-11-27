/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "guilib/GUIProcessingObservation.h"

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
//! Only a currently certified clean GUI pass may relax the historical activity hold.
inline float SettledGuiWaitBoundMs(float ordinaryBoundMs,
                                   bool cleanWindow,
                                   bool guiActive,
                                   float refreshHz)
{
  if (!cleanWindow)
    return ordinaryBoundMs;

  constexpr float MAINTENANCE_BOUND_MS = 1000.0f / 60.0f;
  if (!guiActive)
    return MAINTENANCE_BOUND_MS;

  // Recent rendering can signal intermittent animation. Recheck within one
  // refresh, without imposing a one-millisecond poll on already settled work.
  if (!std::isfinite(refreshHz) || refreshHz <= 0.0f)
    return ordinaryBoundMs;

  return std::max(ordinaryBoundMs, std::min(1000.0f / refreshHz, MAINTENANCE_BOUND_MS));
}
//! Opt-in bounded experiment: the collector reports positive obligations only.
//! Both ceilings retain polling for skin conditions and other as yet
//! unqualified producers. Neither certifies deadline completeness.
inline float SettledGuiPilotWaitBoundMs(
    float historicalBoundMs,
    bool eligible,
    bool pendingWork,
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool longIdleExperiment = false)
{
  if (!eligible || pendingWork || !observation || observation->requiresCadence ||
      observation->skippedOrNestedTraversal)
    return historicalBoundMs;

  const float pollBoundMs = longIdleExperiment ? 500.0f : 100.0f;
  if (!observation->earliestDeadline)
    return pollBoundMs;

  const float remainingMs = std::chrono::duration<float, std::milli>(
                                *observation->earliestDeadline - now).count();
  return std::clamp(remainingMs, 0.0f, pollBoundMs);
}
} // namespace KODI::APPLICATION

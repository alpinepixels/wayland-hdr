/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "KWinOutputTransactionLifecycle.h"

namespace KODI::WINDOWING::WAYLAND
{
enum class KWinNativeSubmitResult
{
  REJECTED,
  SUBMITTED,
  UNCERTAIN
};

// Called only by the native configuration owner after token/proxy authority checks.
// The template permits testing the exact marshalling sequence without a compositor.
template<typename Configuration, typename Device, typename Mode, typename MarkSubmitted,
         typename Cancel>
[[nodiscard]] KWinNativeSubmitResult SubmitKWinPreparedConfiguration(
    Configuration& configuration,
    const Device& device,
    const Mode* mode,
    const KWinTransactionIntent& intent,
    bool& applyIssued,
    MarkSubmitted markSubmitted,
    Cancel cancel)
{
  using Result = KWinNativeSubmitResult;
  if (applyIssued || !configuration || !device ||
      (!intent.changeMode && !intent.changeHdr && !intent.targetWcg) ||
      (intent.changeMode && (!mode || !*mode)))
    return Result::REJECTED;

  // Preflight all requested operations before marshalling any of them.
  try
  {
    if ((intent.changeHdr && !configuration.can_set_high_dynamic_range()) ||
        (intent.targetWcg && !configuration.can_set_wide_color_gamut()))
      return Result::REJECTED;

    if (intent.changeMode)
      configuration.mode(device, *mode);
    if (intent.changeHdr)
      configuration.set_high_dynamic_range(device, intent.hdr ? 1u : 0u);
    if (intent.targetWcg)
      configuration.set_wide_color_gamut(device, *intent.targetWcg ? 1u : 0u);
  }
  catch (...)
  {
    // Even a partially marshalled configuration has not been applied.
    cancel();
    return Result::REJECTED;
  }

  if (!markSubmitted())
  {
    cancel();
    return Result::REJECTED;
  }

  // Record one-shot admission before apply; an exception cannot retract apply.
  applyIssued = true;
  try
  {
    configuration.apply();
  }
  catch (...)
  {
    return Result::UNCERTAIN;
  }
  return Result::SUBMITTED;
}
} // namespace KODI::WINDOWING::WAYLAND

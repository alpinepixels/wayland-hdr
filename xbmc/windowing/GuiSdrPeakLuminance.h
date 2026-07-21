/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cmath>
#include <optional>

namespace KODI::WINDOWING
{

enum class GuiSdrPeakSource
{
  SYSTEM,
  USER_SETTING,
  FALLBACK,
};

struct GuiSdrPeakLuminance
{
  float nits{203.0F};
  float normalizedPq{203.0F / 10000.0F};
  GuiSdrPeakSource source{GuiSdrPeakSource::FALLBACK};

  bool operator==(const GuiSdrPeakLuminance&) const = default;
};

[[nodiscard]] inline GuiSdrPeakLuminance ResolveGuiSdrPeakLuminance(
    bool useSystemValue, std::optional<float> systemNits, std::optional<int> userPercentage)
{
  if (useSystemValue && systemNits && std::isfinite(*systemNits) && *systemNits > 0.0F &&
      *systemNits < 10000.0F)
    return {*systemNits, *systemNits / 10000.0F, GuiSdrPeakSource::SYSTEM};

  if (userPercentage && *userPercentage >= 0 && *userPercentage <= 100)
  {
    const float nits = 80.0F * std::exp(0.025257F * *userPercentage);
    return {nits, nits / 10000.0F, GuiSdrPeakSource::USER_SETTING};
  }

  return {};
}

} // namespace KODI::WINDOWING

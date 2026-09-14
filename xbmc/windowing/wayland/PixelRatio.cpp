/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PixelRatio.h"

namespace KODI::WINDOWING::WAYLAND
{
float CalculatePixelRatioForPhysicalSize(const std::int32_t physicalWidth,
                                         const std::int32_t physicalHeight,
                                         const std::int32_t modeWidth,
                                         const std::int32_t modeHeight)
{
  if (physicalWidth <= 0 || physicalHeight <= 0 || modeWidth <= 0 || modeHeight <= 0)
    return 1.0f;

  const double minPhysicalAspect =
      (static_cast<double>(physicalWidth) - 0.5) / (static_cast<double>(physicalHeight) + 0.5);
  const double maxPhysicalAspect =
      (static_cast<double>(physicalWidth) + 0.5) / (static_cast<double>(physicalHeight) - 0.5);
  const double modeAspect = static_cast<double>(modeWidth) / static_cast<double>(modeHeight);

  if (modeAspect >= minPhysicalAspect && modeAspect <= maxPhysicalAspect)
    return 1.0f;

  const float physicalPixelWidth =
      static_cast<float>(physicalWidth) / static_cast<float>(modeWidth);
  const float physicalPixelHeight =
      static_cast<float>(physicalHeight) / static_cast<float>(modeHeight);
  return physicalPixelWidth / physicalPixelHeight;
}
} // namespace KODI::WINDOWING::WAYLAND

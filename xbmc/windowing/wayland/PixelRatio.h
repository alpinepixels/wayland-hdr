/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::WINDOWING::WAYLAND
{
float CalculatePixelRatioForPhysicalSize(std::int32_t physicalWidth,
                                         std::int32_t physicalHeight,
                                         std::int32_t modeWidth,
                                         std::int32_t modeHeight);
}

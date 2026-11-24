/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/StringUtils.h"

#include <cstdint>
#include <string>

namespace KODI::UTILS
{

inline std::string FormatGpuPercent(double value)
{
  return StringUtils::Format("{:.0f}%", value);
}

inline std::string FormatGpuMemoryMiB(uint64_t bytes)
{
  return StringUtils::Format("{:.1f} MiB", static_cast<double>(bytes) / 1048576.0);
}

inline std::string FormatGpuPowerWatts(double watts)
{
  return StringUtils::Format("{:.1f} W", watts);
}

inline std::string FormatGpuClockMHz(uint64_t hertz)
{
  return StringUtils::Format("{:.0f} MHz", static_cast<double>(hertz) / 1000000.0);
}

} // namespace KODI::UTILS

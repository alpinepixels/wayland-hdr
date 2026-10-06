/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/AppParams.h"

#include <string_view>

namespace KODI::VIDEO::DECODE
{
constexpr bool AllowsVulkanCandidate(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::AUTO || mode == StartupDecodeOverride::VULKAN;
}

constexpr bool AllowsHardwareCandidate(StartupDecodeOverride mode,
                                       std::string_view backend) noexcept
{
  return mode == StartupDecodeOverride::AUTO ||
         (mode == StartupDecodeOverride::VAAPI && backend == "vaapi");
}

constexpr bool RequiresExactHardwareCandidate(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::VAAPI || mode == StartupDecodeOverride::VULKAN;
}

constexpr bool RequiresSoftwareOnly(StartupDecodeOverride mode) noexcept
{
  return mode == StartupDecodeOverride::SOFTWARE;
}

constexpr bool RequiresFfmpegDecodePath(StartupDecodeOverride mode) noexcept
{
  return mode != StartupDecodeOverride::AUTO;
}
} // namespace KODI::VIDEO::DECODE

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace KODI::PLATFORM::LINUX
{
enum class AnvVideoDecodeStartupResult
{
  NOT_APPLICABLE,
  EXTERNAL_CONFIGURATION,
  ENABLED,
  FAILED,
};

inline bool IsDrmRenderNode(std::string_view name)
{
  constexpr std::string_view prefix{"renderD"};
  if (!name.starts_with(prefix) || name.size() == prefix.size())
    return false;

  name.remove_prefix(prefix.size());
  return std::all_of(name.begin(), name.end(),
                     [](char c) { return c >= '0' && c <= '9'; });
}

// Use kernel device identity without loading a Vulkan ICD before its environment is prepared.
inline bool HasIntelDrmRenderNode(const std::filesystem::path& drmClass = "/sys/class/drm")
{
  std::error_code error;
  for (std::filesystem::directory_iterator entry(drmClass, error), end;
       !error && entry != end; entry.increment(error))
  {
    if (!IsDrmRenderNode(entry->path().filename().string()))
      continue;

    std::ifstream vendorFile(entry->path() / "device" / "vendor");
    std::string vendor;
    if (vendorFile >> vendor && vendor == "0x8086")
      return true;
  }
  return false;
}

// Prepare the driver's capability at renderer startup, not when a stream chooses a decoder.
// An inherited ANV_DEBUG, including an empty value, is an explicit external override.
template<typename ProbeIntel, typename EnableDecode>
AnvVideoDecodeStartupResult PrepareAnvVideoDecodeStartup(bool vulkanRenderer,
                                                         const char* inherited,
                                                         ProbeIntel&& probeIntel,
                                                         EnableDecode&& enableDecode)
{
  if (!vulkanRenderer)
    return AnvVideoDecodeStartupResult::NOT_APPLICABLE;
  if (inherited)
    return AnvVideoDecodeStartupResult::EXTERNAL_CONFIGURATION;
  if (!probeIntel())
    return AnvVideoDecodeStartupResult::NOT_APPLICABLE;

  return enableDecode() ? AnvVideoDecodeStartupResult::ENABLED
                        : AnvVideoDecodeStartupResult::FAILED;
}
} // namespace KODI::PLATFORM::LINUX

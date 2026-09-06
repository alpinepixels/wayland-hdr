/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplayOutputSnapshot.h"

#include <stdexcept>

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

namespace
{
std::optional<std::string> PresentIfNonEmpty(const std::string& value)
{
  if (value.empty())
    return std::nullopt;
  return value;
}

std::optional<CSizeInt> PresentIfValidPhysicalSize(const CSizeInt& size)
{
  if (size.Width() <= 0 || size.Height() <= 0)
    return std::nullopt;
  return size;
}
} // namespace

PhysicalDisplayMode ConvertDisplayOutputMode(const COutput::Mode& mode,
                                             bool current,
                                             bool preferred)
{
  return {mode.size, mode.refreshMilliHz, current, preferred};
}

float ConvertDisplayOutputRefreshRate(std::int32_t refreshMilliHz)
{
  return static_cast<float>(refreshMilliHz) / 1000.0f;
}

DisplayOutputSnapshot BuildDisplayOutputSnapshot(const COutput& output)
{
  DisplayOutputSnapshot snapshot;
  snapshot.identity.backendId = std::to_string(output.GetGlobalName());
  snapshot.identity.make = PresentIfNonEmpty(output.GetMake());
  snapshot.identity.model = PresentIfNonEmpty(output.GetModel());
  snapshot.physicalMillimeterExtent = PresentIfValidPhysicalSize(output.GetPhysicalSize());

  std::optional<COutput::Mode> currentMode;
  try
  {
    currentMode = output.GetCurrentMode();
  }
  catch (const std::runtime_error&)
  {
    // The compositor has not supplied a current mode yet.
  }

  std::optional<COutput::Mode> preferredMode;
  try
  {
    preferredMode = output.GetPreferredMode();
  }
  catch (const std::runtime_error&)
  {
    // The compositor has not supplied a preferred mode.
  }

  for (const auto& mode : output.GetModes())
  {
    const bool current = currentMode && mode == *currentMode;
    const bool preferred = preferredMode && mode == *preferredMode;
    snapshot.advertisedModes.emplace_back(ConvertDisplayOutputMode(mode, current, preferred));
  }

  if (currentMode)
    snapshot.currentMode = ConvertDisplayOutputMode(*currentMode, true, preferredMode && *currentMode == *preferredMode);
  if (preferredMode)
    snapshot.preferredMode = ConvertDisplayOutputMode(*preferredMode, currentMode && *preferredMode == *currentMode, true);

  // COutput has no physical-output publication owner or generation.
  return snapshot;
}

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI

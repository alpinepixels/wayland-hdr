/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfiguration.h"

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
enum class NativeColorMode : std::uint32_t
{
  DEFAULT_SDR = 0,
  BT2100_HDR = 1,
  NATIVE_SDR = 2,
};

// These are native colour modes, not independent HDR and WCG switches.
// NATIVE_SDR selects EDID primaries, not necessarily a wide physical gamut.
[[nodiscard]] inline bool SupportsColor(const Monitor& monitor, NativeColorMode color)
{
  const auto value = static_cast<std::uint32_t>(color);
  return value <= 2 && monitor.supportedColorModes &&
         std::find(monitor.supportedColorModes->begin(), monitor.supportedColorModes->end(), value) !=
             monitor.supportedColorModes->end();
}

// HDR permission must be supplied by the caller. Returning to SDR from HDR requires
// an explicit SDR preference (e.g. the captured native baseline). No guessed WCG bit.
[[nodiscard]] inline std::optional<NativeColorMode> ResolvePlaybackColorMode(
    const Monitor& monitor, bool hdr, std::optional<NativeColorMode> sdrPreference)
{
  if (!monitor.colorMode || *monitor.colorMode > 2)
    return std::nullopt;
  const auto current = static_cast<NativeColorMode>(*monitor.colorMode);
  if (!SupportsColor(monitor, current))
    return std::nullopt;
  if (hdr)
    return SupportsColor(monitor, NativeColorMode::BT2100_HDR)
               ? std::optional{NativeColorMode::BT2100_HDR} : std::nullopt;
  if (current != NativeColorMode::BT2100_HDR)
    return current;
  if (!sdrPreference || *sdrPreference == NativeColorMode::BT2100_HDR ||
      !SupportsColor(monitor, *sdrPreference))
    return std::nullopt;
  return sdrPreference;
}

struct NativeConfigurationChange
{
  MonitorIdentity target;
  std::optional<std::string> modeId;
  std::optional<NativeColorMode> color;
};

struct PreparedConfiguration
{
  MonitorIdentity target;
  Configuration baseline;
  Configuration desired;
  Mode originalMode;
  Mode desiredMode;
};

[[nodiscard]] inline bool SameModeIdentity(const Mode& a, const Mode& b)
{
  return a.id == b.id && a.width == b.width && a.height == b.height &&
         a.refreshHz == b.refreshHz && a.interlaced == b.interlaced &&
         a.variableRefresh == b.variableRefresh;
}

// Deliberately conservative: array ordering must also match. A different ordering
// can cause deferral, never an authorization to overwrite a foreign layout.
[[nodiscard]] inline bool SameConfiguration(Configuration a, Configuration b)
{
  a.serial = b.serial;
  return a == b;
}

// Only same-raster refresh changes and explicit native colour changes are supported.
// Layout, scale, transforms, mirrors, unrelated outputs and leases are not mutated.
// A mirrored target is deferred for any mutation in this initial implementation.
[[nodiscard]] inline std::optional<PreparedConfiguration> PrepareNativeConfiguration(
    const Snapshot& state, const NativeConfigurationChange& request)
{
  const auto baseline = ReconstructConfiguration(state);
  if (!baseline)
    return std::nullopt;
  const auto monitor = std::find_if(state.monitors.begin(), state.monitors.end(),
                                    [&](const Monitor& m) { return m.identity == request.target; });
  if (monitor == state.monitors.end())
    return std::nullopt;
  const auto oldMode = std::find_if(monitor->modes.begin(), monitor->modes.end(),
                                    [](const Mode& m) { return m.current; });
  if (oldMode == monitor->modes.end())
    return std::nullopt;
  auto desired = *baseline;
  for (auto& group : desired.logicalMonitors)
  {
    for (auto& output : group.monitors)
    {
      if (output.identity != request.target)
        continue;
      const auto selected = std::find_if(monitor->modes.begin(), monitor->modes.end(),
          [&](const Mode& m) { return m.id == request.modeId.value_or(output.modeId); });
      if (selected == monitor->modes.end() || selected->width != oldMode->width ||
          selected->height != oldMode->height || selected->interlaced != oldMode->interlaced ||
          std::find(selected->supportedScales.begin(), selected->supportedScales.end(), group.scale) ==
              selected->supportedScales.end())
        return std::nullopt;
      if (request.color && !SupportsColor(*monitor, *request.color))
        return std::nullopt;
      const auto color = request.color ? static_cast<std::uint32_t>(*request.color) : output.colorMode;
      if (group.monitors.size() != 1 && (output.modeId != selected->id || output.colorMode != color))
        return std::nullopt;
      output.modeId = selected->id;
      output.colorMode = color;
      return PreparedConfiguration{request.target, *baseline, std::move(desired), *oldMode, *selected};
    }
  }
  return std::nullopt;
}

// Restoration is based on a fresh observation, never the original serial. The
// previous desired layout must still be exactly observed; foreign mutations are
// not overwritten. The transaction owner must independently prove lifetime,
// fresh observation and ownership before this function can be used for submission.
[[nodiscard]] inline std::optional<PreparedConfiguration> PrepareNativeRestoration(
    const Snapshot& state, const PreparedConfiguration& applied)
{
  const auto current = ReconstructConfiguration(state);
  if (!current || !SameConfiguration(*current, applied.desired))
    return std::nullopt;
  for (const auto& group : applied.baseline.logicalMonitors)
  {
    for (const auto& output : group.monitors)
    {
      if (output.identity != applied.target)
        continue;
      auto restore = PrepareNativeConfiguration(state, {applied.target, output.modeId,
          static_cast<NativeColorMode>(output.colorMode)});
      if (!restore || !SameModeIdentity(restore->originalMode, applied.desiredMode) ||
          !SameModeIdentity(restore->desiredMode, applied.originalMode) ||
          !SameConfiguration(restore->desired, applied.baseline))
        return std::nullopt;
      return restore;
    }
  }
  return std::nullopt;
}
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

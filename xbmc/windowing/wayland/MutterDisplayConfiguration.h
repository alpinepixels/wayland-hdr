/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// Native DisplayConfig identities and values. No shared policy, Wayland authority or
// transaction ownership is implied by a successfully decoded snapshot.
struct MonitorIdentity
{
  std::string connector;
  std::string vendor;
  std::string product;
  std::string serial;
  bool operator==(const MonitorIdentity&) const = default;
};

struct Mode
{
  std::string id;
  std::int32_t width{};
  std::int32_t height{};
  double refreshHz{};
  double preferredScale{};
  std::vector<double> supportedScales;
  bool current{};
  bool preferred{};
  bool interlaced{};
  bool variableRefresh{};
  bool operator==(const Mode&) const = default;
};

struct Monitor
{
  MonitorIdentity identity;
  std::vector<Mode> modes;
  std::optional<bool> underscanning; // absence means unsupported in Mutter 51.1
  std::optional<bool> forLease;
  std::optional<std::uint32_t> colorMode;
  std::optional<std::vector<std::uint32_t>> supportedColorModes;
  std::optional<std::uint32_t> rgbRange; // 0 is native UNKNOWN, not AUTO
  bool operator==(const Monitor&) const = default;
};

struct LogicalMonitor
{
  std::int32_t x{};
  std::int32_t y{};
  double scale{};
  std::uint32_t transform{};
  bool primary{};
  std::vector<MonitorIdentity> monitors;
  bool operator==(const LogicalMonitor&) const = default;
};

struct Snapshot
{
  std::uint32_t serial{}; // opaque server serial; zero and wrap are not locally invalid
  std::vector<Monitor> monitors;
  std::vector<LogicalMonitor> logicalMonitors;
  std::uint32_t layoutMode{1}; // documented absence means logical
  bool supportsChangingLayoutMode{};
  bool globalScaleRequired{};
  bool operator==(const Snapshot&) const = default;
};

struct MonitorConfiguration
{
  MonitorIdentity identity;
  std::string modeId;
  std::optional<bool> underscanning;
  std::uint32_t colorMode{};
  std::uint32_t rgbRange{};
  bool operator==(const MonitorConfiguration&) const = default;
};

struct LogicalConfiguration
{
  std::int32_t x{};
  std::int32_t y{};
  double scale{};
  std::uint32_t transform{};
  bool primary{};
  std::vector<MonitorConfiguration> monitors;
  bool operator==(const LogicalConfiguration&) const = default;
};

struct Configuration
{
  std::uint32_t serial{};
  std::uint32_t layoutMode{1};
  // Only include layout-mode in ApplyMonitorsConfig when supported by the server.
  bool submitLayoutMode{};
  std::vector<LogicalConfiguration> logicalMonitors;
  std::vector<MonitorIdentity> monitorsForLease;
  bool operator==(const Configuration&) const = default;
};

[[nodiscard]] inline bool PositiveFinite(double value)
{
  return std::isfinite(value) && value > 0.0;
}

// Reconstruct the exact observed *configurable* state, not a saved desktop layout or
// arbitrary set of D-Bus properties. This is a baseline payload model, not authorization
// to submit it. Only the 51.1 contract is supported here; unknown active colour/range
// values cannot be safely restored by this implementation.
[[nodiscard]] inline std::optional<Configuration> ReconstructConfiguration(const Snapshot& state)
{
  if ((state.layoutMode != 1 && state.layoutMode != 2) ||
      (!state.supportsChangingLayoutMode && state.layoutMode != 1) ||
      state.logicalMonitors.empty())
    return std::nullopt;

  Configuration result;
  result.serial = state.serial;
  result.layoutMode = state.layoutMode;
  result.submitLayoutMode = state.supportsChangingLayoutMode;

  std::set<std::string> connectors;
  for (const auto& monitor : state.monitors)
  {
    if (monitor.identity.connector.empty() ||
        !connectors.insert(monitor.identity.connector).second || !monitor.forLease)
      return std::nullopt;

    std::set<std::string> modes;
    for (const auto& mode : monitor.modes)
    {
      if (mode.id.empty() || !modes.insert(mode.id).second || mode.width <= 0 ||
          mode.height <= 0 || !PositiveFinite(mode.refreshHz) ||
          !PositiveFinite(mode.preferredScale) || mode.supportedScales.empty() ||
          !std::all_of(mode.supportedScales.begin(), mode.supportedScales.end(), PositiveFinite))
        return std::nullopt;
    }
    if (*monitor.forLease)
      result.monitorsForLease.push_back(monitor.identity);
  }

  std::set<std::string> active;
  unsigned int primaries = 0;
  for (const auto& logical : state.logicalMonitors)
  {
    if (!PositiveFinite(logical.scale) || logical.transform > 7 || logical.monitors.empty() ||
        (state.globalScaleRequired && logical.scale != state.logicalMonitors.front().scale))
      return std::nullopt;
    primaries += logical.primary ? 1 : 0;
    LogicalConfiguration group{logical.x, logical.y, logical.scale, logical.transform,
                               logical.primary, {}};
    for (const auto& identity : logical.monitors)
    {
      const auto monitor = std::find_if(state.monitors.begin(), state.monitors.end(),
                                        [&](const Monitor& value) { return value.identity == identity; });
      if (monitor == state.monitors.end() || !active.insert(identity.connector).second ||
          *monitor->forLease || !monitor->colorMode || !monitor->supportedColorModes ||
          !monitor->rgbRange || *monitor->colorMode > 2 || *monitor->rgbRange > 3)
        return std::nullopt;
      const auto& colors = *monitor->supportedColorModes;
      if (std::find(colors.begin(), colors.end(), *monitor->colorMode) == colors.end())
        return std::nullopt;
      const auto mode = std::find_if(monitor->modes.begin(), monitor->modes.end(),
                                     [](const Mode& value) { return value.current; });
      if (mode == monitor->modes.end() ||
          std::count_if(monitor->modes.begin(), monitor->modes.end(),
                        [](const Mode& value) { return value.current; }) != 1)
        return std::nullopt;
      // Both values originated from Mutter's float scale representation, exported as double.
      if (std::find(mode->supportedScales.begin(), mode->supportedScales.end(), logical.scale) ==
          mode->supportedScales.end())
        return std::nullopt;
      group.monitors.push_back({identity, mode->id, monitor->underscanning, *monitor->colorMode,
                                *monitor->rgbRange});
    }
    result.logicalMonitors.push_back(std::move(group));
  }
  if (primaries != 1)
    return std::nullopt;
  return result;
}
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

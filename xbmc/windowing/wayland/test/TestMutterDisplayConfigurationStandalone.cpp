/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfiguration.h"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;

int main()
{
  unsigned int count = 0;
  auto check = [&](bool value, const char* message) {
    if (!value)
    {
      std::cerr << "FAIL: " << message << '\n';
      std::exit(1);
    }
    ++count;
  };

  const MonitorIdentity tv{"HDMI-1", "TCL", "C845", "tv"};
  const MonitorIdentity avr{"HDMI-2", "DEN", "AVR", "avr"};
  const MonitorIdentity lease{"DP-1", "ABC", "LEASE", "lease"};
  const MonitorIdentity inactive{"HDMI-3", "ABC", "OFF", "off"};
  const Mode fast{"3840x2160@144.000", 3840, 2160, 144.0, 1.0, {1.0, 2.0}, true, true, false, false};
  const Mode film{"3840x2160@23.976", 3840, 2160, 23.976, 1.0, {1.0, 2.0}, false, false, false, false};
  Mode variable = film;
  variable.id += "+vrr";
  variable.variableRefresh = true;
  Snapshot state{0,
      {{tv, {fast, film, variable}, false, false, 2, std::vector<std::uint32_t>{0, 1, 2}, 2},
       {avr, {fast}, true, false, 1, std::vector<std::uint32_t>{0, 1}, 3},
       {lease, {}, {}, true, {}, {}, {}},
       {inactive, {}, {}, false, {}, {}, {}}},
      {{0, 0, 1.0, 0, true, {tv}}, {3840, 0, 2.0, 2, false, {avr}}},
      1, true, false};
  const auto cfg = ReconstructConfiguration(state);
  check(cfg.has_value(), "valid native snapshot");
  check(cfg->serial == 0, "serial zero preserved");
  check(cfg->submitLayoutMode && cfg->layoutMode == 1, "layout mode preserved");
  check(cfg->logicalMonitors.size() == 2, "both logical monitors retained");
  check(cfg->logicalMonitors[0].monitors[0] == MonitorConfiguration{tv, fast.id, false, 2, 2}, "native SDR and full RGB retained");
  check(cfg->logicalMonitors[1] == LogicalConfiguration{3840, 0, 2.0, 2, false, {{avr, fast.id, true, 1, 3}}}, "unrelated HDR monitor retained exactly");
  check(cfg->monitorsForLease == std::vector<MonitorIdentity>{lease}, "lease retained, inactive output not enabled");
  auto changed = state;
  changed.monitors[0].modes[0].current = false;
  changed.monitors[0].modes[2].current = true;
  check(ReconstructConfiguration(changed)->logicalMonitors[0].monitors[0].modeId == variable.id, "equal numeric rates retain exact VRR identity");
  changed = state;
  changed.supportsChangingLayoutMode = false;
  check(!ReconstructConfiguration(changed)->submitLayoutMode, "fixed layout omits layout-mode");
  changed.layoutMode = 2;
  check(!ReconstructConfiguration(changed), "unrepresentable fixed physical layout rejected");
  changed.supportsChangingLayoutMode = true;
  check(ReconstructConfiguration(changed)->layoutMode == 2, "configurable physical layout retained");
  changed = state;
  changed.monitors[0].rgbRange = 0;
  changed.monitors[0].underscanning.reset();
  check(ReconstructConfiguration(changed)->logicalMonitors[0].monitors[0] == MonitorConfiguration{tv, fast.id, {}, 2, 0}, "unknown RGB not confused with auto; unsupported underscan omitted");
  changed = state;
  changed.logicalMonitors = {{0, 0, 1.0, 0, true, {tv, avr}}};
  check(ReconstructConfiguration(changed)->logicalMonitors[0].monitors.size() == 2, "mirror membership retained");
  auto reject = [&](auto edit, const char* message) {
    auto invalid = state;
    edit(invalid);
    check(!ReconstructConfiguration(invalid), message);
  };
  reject([](auto& s) { s.monitors[0].colorMode.reset(); }, "missing active colour");
  reject([](auto& s) { s.monitors[0].rgbRange.reset(); }, "missing active RGB range");
  reject([](auto& s) { s.monitors[0].colorMode = 8; }, "unknown active colour");
  reject([](auto& s) { s.monitors[0].rgbRange = 8; }, "unknown active RGB enum");
  reject([](auto& s) { s.monitors[0].supportedColorModes = std::vector<std::uint32_t>{0}; }, "unsupported current colour");
  reject([](auto& s) { s.monitors[0].supportedColorModes.reset(); }, "missing supported colours");
  reject([](auto& s) { s.monitors[2].forLease.reset(); }, "missing lease fact");
  reject([](auto& s) { s.monitors[0].forLease = true; }, "active leased monitor");
  reject([](auto& s) { s.monitors[0].modes[0].current = false; }, "no active mode");
  reject([](auto& s) { s.monitors[0].modes[1].current = true; }, "ambiguous current mode");
  reject([](auto& s) { s.monitors[0].modes[1].id = s.monitors[0].modes[0].id; }, "duplicate native mode");
  reject([](auto& s) { s.monitors[0].modes[1].refreshHz = std::numeric_limits<double>::quiet_NaN(); }, "nonfinite refresh");
  reject([](auto& s) { s.monitors[1].identity.connector = s.monitors[0].identity.connector; }, "duplicate connector");
  reject([](auto& s) { s.logicalMonitors[0].monitors[0].serial = "replacement"; }, "mismatched physical identity");
  reject([](auto& s) { s.logicalMonitors[1].monitors.push_back(s.logicalMonitors[0].monitors[0]); }, "duplicate active membership");
  reject([](auto& s) { s.logicalMonitors[0].scale = 3.0; }, "unsupported current scale");
  reject([](auto& s) { s.logicalMonitors[0].transform = 8; }, "unknown transform");
  reject([](auto& s) { s.logicalMonitors[1].primary = true; }, "multiple primary groups");
  reject([](auto& s) { s.logicalMonitors[0].primary = false; }, "no primary group");
  reject([](auto& s) { s.globalScaleRequired = true; }, "contradictory global scale");
  reject([](auto& s) { s.logicalMonitors.clear(); }, "headless not eligible for mutation");
  std::cout << "PASS: " << count << " native configuration checks\n";
}

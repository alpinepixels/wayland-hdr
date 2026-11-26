/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigProjection.h"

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
  const auto native = NativeColorMode::NATIVE_SDR;
  const auto hdr = NativeColorMode::BT2100_HDR;
  const auto sdr = NativeColorMode::DEFAULT_SDR;
  check(ResolvePlaybackColorMode(state.monitors[0], true, {}) == hdr, "explicit HDR");
  check(ResolvePlaybackColorMode(state.monitors[0], false, sdr) == native, "retain current native SDR");
  check(ResolvePlaybackColorMode(state.monitors[1], false, sdr) == sdr, "explicit default SDR");
  check(!ResolvePlaybackColorMode(state.monitors[1], false, {}), "no guessed SDR preference");
  check(!ResolvePlaybackColorMode(state.monitors[1], false, native), "unsupported SDR native");
  check(!ResolvePlaybackColorMode(state.monitors[1], false, hdr), "HDR cannot be SDR preference");
  const auto plan = PrepareNativeConfiguration(state, {tv, film.id, hdr});
  check(plan.has_value(), "combined mode and colour plan");
  check(plan->baseline == *ReconstructConfiguration(state), "exact baseline");
  check(plan->desired.logicalMonitors[0].monitors[0] == MonitorConfiguration{tv, film.id, false, 1, 2}, "exact target change");
  check(plan->desired.logicalMonitors[1] == plan->baseline.logicalMonitors[1], "unrelated group unchanged");
  check(plan->desired.monitorsForLease == plan->baseline.monitorsForLease, "leases unchanged");
  check(plan->desired.serial == state.serial && plan->desired.layoutMode == state.layoutMode, "serial and layout retained");
  auto onlyMode = PrepareNativeConfiguration(state, {tv, film.id, {}});
  check(onlyMode && onlyMode->desired.logicalMonitors[0].monitors[0].colorMode == 2, "refresh-only retains native SDR");
  auto onlyColor = PrepareNativeConfiguration(state, {tv, {}, hdr});
  check(onlyColor && onlyColor->desired.logicalMonitors[0].monitors[0].modeId == fast.id, "HDR-only retains mode");
  auto vrr = PrepareNativeConfiguration(state, {tv, variable.id, {}});
  check(vrr && vrr->desiredMode.variableRefresh && vrr->desiredMode.id == variable.id, "exact VRR mode identity");
  check(!PrepareNativeConfiguration(state, {inactive, film.id, hdr}), "inactive output rejected");
  check(!PrepareNativeConfiguration(state, {lease, film.id, hdr}), "leased output rejected");
  check(!PrepareNativeConfiguration(state, {tv, "missing", hdr}), "unknown mode rejected");
  check(!PrepareNativeConfiguration(state, {avr, {}, native}), "unsupported colour rejected");
  check(!PrepareNativeConfiguration(state, {tv, {}, static_cast<NativeColorMode>(99)}), "unknown colour rejected");
  auto changed = state;
  changed.monitors[0].modes[1].width = 1920;
  check(!PrepareNativeConfiguration(changed, {tv, film.id, hdr}), "raster mutation deferred");
  changed = state;
  changed.monitors[0].modes[1].supportedScales = {2.0};
  check(!PrepareNativeConfiguration(changed, {tv, film.id, hdr}), "scale incompatible mode rejected");
  changed = state;
  changed.monitors[0].modes[1].interlaced = true;
  check(!PrepareNativeConfiguration(changed, {tv, film.id, hdr}), "scan change rejected");
  changed = state;
  changed.logicalMonitors = {{0, 0, 1.0, 0, true, {tv, avr}}};
  check(!PrepareNativeConfiguration(changed, {tv, film.id, hdr}), "mirror mutation deferred");
  changed = state;
  changed.monitors[0].supportedColorModes = std::vector<std::uint32_t>{0, 2};
  check(!ResolvePlaybackColorMode(changed.monitors[0], true, {}), "HDR unsupported");
  changed = state;
  changed.serial = 27;
  changed.monitors[0].modes[0].current = false;
  changed.monitors[0].modes[1].current = true;
  changed.monitors[0].colorMode = 1;
  check(ResolvePlaybackColorMode(changed.monitors[0], false, native) == native, "explicit native SDR return");
  const auto restore = PrepareNativeRestoration(changed, *plan);
  check(restore && restore->desired.serial == 27, "restoration uses fresh serial");
  check(SameConfiguration(restore->desired, plan->baseline), "exact native baseline restored");
  check(restore->desired.logicalMonitors[0].monitors[0].colorMode == 2, "native SDR not replaced by default");
  auto rejectRestore = [&](auto edit, const char* message) {
    auto external = changed;
    edit(external);
    check(!PrepareNativeRestoration(external, *plan), message);
  };
  rejectRestore([](auto& s) { s.monitors[1].colorMode = 0; }, "foreign colour change preserved");
  rejectRestore([](auto& s) { s.logicalMonitors[1].x += 20; }, "foreign layout change preserved");
  rejectRestore([](auto& s) { s.monitors[2].forLease = false; }, "foreign lease change preserved");
  rejectRestore([](auto& s) { s.monitors[0].modes[0].refreshHz = 120; }, "reused baseline mode ID rejected");
  rejectRestore([](auto& s) { s.monitors[0].modes[1].refreshHz = 24; }, "reused current mode ID rejected");
  rejectRestore([](auto& s) { s.monitors[0].supportedColorModes = std::vector<std::uint32_t>{0, 1}; }, "baseline colour no longer supported");
  rejectRestore([](auto& s) { s.monitors[0].rgbRange = 3; }, "foreign RGB range change preserved");
  rejectRestore([](auto& s) { s.monitors[0].underscanning = true; }, "foreign underscanning change preserved");
  check(!PrepareNativeRestoration(state, *plan), "unapplied plan not restorable");
  std::cout << "PASS: " << count << " native projection and restoration checks\n";
}

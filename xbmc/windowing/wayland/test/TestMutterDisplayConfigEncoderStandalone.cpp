/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigEncoder.h"

#include <cstdlib>
#include <iostream>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;
namespace
{
void Check(bool value, const char* message)
{
  if (!value)
  {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}
void ReadOutput(DETAIL::Reader& monitors, const MonitorConfiguration& expected)
{
  auto m = monitors.Container(DBUS_TYPE_STRUCT);
  Check(m.String() == expected.identity.connector, "connector");
  Check(m.String() == expected.modeId, "mode ID");
  const auto p = DETAIL::ReadProperties(m);
  Check(DETAIL::BoolProperty(p, "underscanning") == expected.underscanning, "underscan");
  Check(DETAIL::UintProperty(p, "color-mode") == expected.colorMode, "native colour");
  Check(DETAIL::UintProperty(p, "rgb-range") == expected.rgbRange, "RGB range");
  Check(p.size() == (expected.underscanning ? 3u : 2u), "exact property keys");
  m.RequireEnd();
}
void ReadMessage(DBusMessage* message, const Configuration& expected, ApplyMethod method)
{
  Check(message != nullptr, "message allocated");
  Check(dbus_message_has_signature(message, APPLY_CONFIG_SIGNATURE), "exact wire signature");
  Check(dbus_message_has_destination(message, ":1.42"), "unique owner");
  Check(!dbus_message_get_auto_start(message), "no D-Bus service autostart");
  Check(dbus_message_is_method_call(message, "org.gnome.Mutter.DisplayConfig", "ApplyMonitorsConfig"), "method");
  Check(dbus_message_has_path(message, "/org/gnome/Mutter/DisplayConfig"), "path");
  DETAIL::Reader r(message);
  Check(r.Uint() == expected.serial, "serial");
  Check(r.Uint() == static_cast<std::uint32_t>(method), "method enum");
  auto groups = r.Container(DBUS_TYPE_ARRAY);
  for (const auto& expectedGroup : expected.logicalMonitors)
  {
    auto g = groups.Container(DBUS_TYPE_STRUCT);
    Check(g.Int() == expectedGroup.x && g.Int() == expectedGroup.y, "position");
    Check(g.Double() == expectedGroup.scale && g.Uint() == expectedGroup.transform &&
          g.Bool() == expectedGroup.primary, "logical properties");
    auto monitors = g.Container(DBUS_TYPE_ARRAY);
    for (const auto& expectedMonitor : expectedGroup.monitors)
      ReadOutput(monitors, expectedMonitor);
    monitors.RequireEnd();
    g.RequireEnd();
  }
  groups.RequireEnd();
  const auto p = DETAIL::ReadProperties(r);
  Check(DETAIL::UintProperty(p, "layout-mode") ==
        (expected.submitLayoutMode ? std::optional{expected.layoutMode} : std::nullopt), "layout mode");
  auto lease = p.at("monitors-for-lease");
  auto ids = lease.Container(DBUS_TYPE_ARRAY);
  for (const auto& expectedId : expected.monitorsForLease)
    Check(DETAIL::Identity(ids) == expectedId, "lease identity");
  ids.RequireEnd();
  lease.RequireEnd();
  Check(p.size() == (expected.submitLayoutMode ? 2u : 1u), "global property count");
  r.RequireEnd();
}
} // namespace
int main()
{
  const MonitorIdentity tv{"HDMI-1", "TCL", "C845", "tv"};
  const MonitorIdentity avr{"HDMI-2", "DEN", "AVR", "avr"};
  const MonitorIdentity lease{"DP-1", "ABC", "LEASE", "lease"};
  const Mode fast{"144", 3840, 2160, 144.0, 1.0, {1.0, 2.0}, true, true, false, false};
  const Mode film{"23.976", 3840, 2160, 23.976, 1.0, {1.0, 2.0}, false, false, false, false};
  Snapshot state{42,
      {{tv, {fast, film}, false, false, 2, std::vector<std::uint32_t>{0, 1, 2}, 2},
       {avr, {fast}, {}, false, 1, std::vector<std::uint32_t>{0, 1}, 0},
       {lease, {}, {}, true, {}, {}, {}}},
      {{0, 0, 1.0, 0, true, {tv}}, {-1920, 0, 2.0, 2, false, {avr}}}, 1, true, false};
  auto plan = PrepareNativeConfiguration(state, {tv, film.id, NativeColorMode::BT2100_HDR});
  Check(plan.has_value(), "combined plan");
  std::string error;
  for (auto method : {ApplyMethod::VERIFY, ApplyMethod::TEMPORARY})
  {
    auto message = EncodeApplyConfiguration(":1.42", method, *plan, error);
    Check(message && error.empty(), "encode plan");
    ReadMessage(message.get(), plan->desired, method);
  }
  Check(!EncodeApplyConfiguration("org.gnome.Mutter.DisplayConfig", ApplyMethod::TEMPORARY, *plan, error), "well-known owner rejected");
  Check(!EncodeApplyConfiguration(":1.42", static_cast<ApplyMethod>(2), *plan, error), "persistent request rejected");
  auto bad = *plan;
  ++bad.desired.serial;
  Check(!EncodeApplyConfiguration(":1.42", ApplyMethod::TEMPORARY, bad, error), "mixed serial rejected");
  bad = *plan;
  bad.desired.logicalMonitors[0].monitors[0].modeId = std::string("bad\0id", 6);
  Check(!EncodeApplyConfiguration(":1.42", ApplyMethod::TEMPORARY, bad, error), "embedded NUL rejected");
  state.supportsChangingLayoutMode = false;
  state.monitors.pop_back();
  plan = PrepareNativeConfiguration(state, {tv, {}, NativeColorMode::BT2100_HDR});
  Check(plan.has_value(), "fixed layout plan");
  auto message = EncodeApplyConfiguration(":1.42", ApplyMethod::TEMPORARY, *plan, error);
  ReadMessage(message.get(), plan->desired, ApplyMethod::TEMPORARY);
  std::cout << "PASS: native D-Bus apply serialization fixtures\n";
}

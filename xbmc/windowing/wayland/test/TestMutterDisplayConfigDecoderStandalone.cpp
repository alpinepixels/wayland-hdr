/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigDecoder.h"

#include <cstdlib>
#include <iostream>
#include <memory>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;
namespace
{
void Check(bool condition, const char* message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
struct Writer
{
  DBusMessageIter iter{};
  template<typename T> void Basic(int type, T value)
  {
    Check(dbus_message_iter_append_basic(&iter, type, &value), "append basic");
  }
  void String(const char* v) { Basic(DBUS_TYPE_STRING, v); }
  void Uint(std::uint32_t v) { Basic(DBUS_TYPE_UINT32, v); }
  void Int(std::int32_t v) { Basic(DBUS_TYPE_INT32, v); }
  void Double(double v) { Basic(DBUS_TYPE_DOUBLE, v); }
  void Bool(bool v) { Basic(DBUS_TYPE_BOOLEAN, dbus_bool_t(v)); }
  template<typename F> void Container(int type, const char* signature, F write)
  {
    Writer child;
    Check(dbus_message_iter_open_container(&iter, type, signature, &child.iter), "open container");
    write(child);
    Check(dbus_message_iter_close_container(&iter, &child.iter), "close container");
  }
  template<typename F> void Array(const char* signature, F write)
  { Container(DBUS_TYPE_ARRAY, signature, write); }
  template<typename F> void Struct(F write) { Container(DBUS_TYPE_STRUCT, nullptr, write); }
  template<typename F> void Prop(const char* key, const char* signature, F write)
  {
    Container(DBUS_TYPE_DICT_ENTRY, nullptr, [&](Writer& entry) {
      entry.String(key);
      entry.Container(DBUS_TYPE_VARIANT, signature, write);
    });
  }
  void Identity(const char* connector, const char* serial)
  {
    Struct([&](Writer& w) { w.String(connector); w.String("TCL"); w.String("C845"); w.String(serial); });
  }
};
// A synthetic method return using Mutter 51.1's real wire types, not a running service.
Message Fixture(int fault = 0)
{
  Message message(dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN), dbus_message_unref);
  Check(bool(message), "allocate reply");
  Writer root;
  dbus_message_iter_init_append(message.get(), &root.iter);
  root.Uint(42);
  root.Array("((ssss)a(siiddada{sv})a{sv})", [&](Writer& monitors) {
    monitors.Struct([&](Writer& monitor) {
      monitor.Identity("HDMI-1", "123");
      monitor.Array("(siiddada{sv})", [&](Writer& modes) {
        modes.Struct([&](Writer& mode) {
          mode.String("exact-vrr-id"); mode.Int(3840); mode.Int(2160);
          mode.Double(23.976); mode.Double(1.0);
          mode.Array("d", [](Writer& scales) { scales.Double(1.0); });
          mode.Array("{sv}", [&](Writer& properties) {
            properties.Prop("is-current", "b", [](Writer& v) { v.Bool(true); });
            properties.Prop("refresh-rate-mode", "s", [](Writer& v) { v.String("variable"); });
            if (fault == 1)
              properties.Prop("is-current", "b", [](Writer& v) { v.Bool(false); });
          });
        });
      });
      monitor.Array("{sv}", [&](Writer& p) {
        p.Prop("is-for-lease", "b", [](Writer& v) { v.Bool(false); });
        p.Prop("color-mode", "u", [](Writer& v) { v.Uint(2); });
        if (fault == 2)
          p.Prop("rgb-range", "s", [](Writer& v) { v.String("full"); });
        else if (fault != 3)
          p.Prop("rgb-range", "u", [](Writer& v) { v.Uint(2); });
        if (fault == 4)
          p.Prop("supported-color-modes", "as", [](Writer& v) { v.Array("s", [](Writer&) {}); });
        else
          p.Prop("supported-color-modes", "au", [](Writer& v) { v.Array("u", [](Writer& a) { a.Uint(0); a.Uint(1); a.Uint(2); }); });
        p.Prop("is-underscanning", "b", [](Writer& v) { v.Bool(false); });
        p.Prop("display-name", "s", [](Writer& v) { v.String("descriptive only"); });
      });
    });
  });
  root.Array("(iiduba(ssss)a{sv})", [&](Writer& groups) {
    groups.Struct([&](Writer& group) {
      group.Int(0); group.Int(0); group.Double(1.0); group.Uint(0); group.Bool(true);
      group.Array("(ssss)", [&](Writer& ids) { ids.Identity("HDMI-1", fault == 5 ? "other" : "123"); });
      group.Array("{sv}", [](Writer&) {});
    });
  });
  root.Array("{sv}", [](Writer& p) {
    p.Prop("layout-mode", "u", [](Writer& v) { v.Uint(1); });
    p.Prop("supports-changing-layout-mode", "b", [](Writer& v) { v.Bool(true); });
  });
  return message;
}
} // namespace
int main()
{
  std::string error;
  auto message = Fixture();
  Check(dbus_message_has_signature(message.get(), CURRENT_STATE_SIGNATURE), "fixture exact signature");
  auto state = DecodeCurrentState(message.get(), error);
  Check(state.has_value() && error.empty(), "decode method return");
  message.reset(); // all parsed facts must be owned independently of the reply
  Check(state->serial == 42 && state->monitors.size() == 1, "serial and inventory");
  const auto& mode = state->monitors.front().modes.front();
  Check(mode.id == "exact-vrr-id" && mode.refreshHz == 23.976 && mode.variableRefresh && !mode.preferred, "native mode and optional flags");
  auto config = ReconstructConfiguration(*state);
  Check(config.has_value() && config->submitLayoutMode, "reconstruct decoded snapshot");
  Check(config->logicalMonitors[0].monitors[0] == MonitorConfiguration{{"HDMI-1", "TCL", "C845", "123"}, "exact-vrr-id", false, 2, 2}, "exact configurable fields");
  for (int fault : {1, 2, 4})
  {
    auto bad = Fixture(fault);
    Check(!DecodeCurrentState(bad.get(), error) && !error.empty(), "malformed variant rejected");
  }
  for (int fault : {3, 5})
  {
    auto bad = Fixture(fault);
    auto decoded = DecodeCurrentState(bad.get(), error);
    Check(decoded && !ReconstructConfiguration(*decoded), "incomplete or inconsistent snapshot cannot reconstruct");
  }
  Check(!DecodeCurrentState(nullptr, error), "null reply rejected");
  Message wrong(dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN), dbus_message_unref);
  Check(!DecodeCurrentState(wrong.get(), error), "wrong signature rejected");
  std::cout << "PASS: native D-Bus decoder and reconstruction fixtures\n";
}

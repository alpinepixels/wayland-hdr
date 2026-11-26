/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigDecoder.h"
#include "MutterDisplayConfigProjection.h"

#include <memory>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
enum class ApplyMethod : std::uint32_t
{
  VERIFY = 0,
  TEMPORARY = 1,
};
using ApplyMessage = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

namespace DETAIL
{
class ApplyWriter
{
public:
  explicit ApplyWriter(DBusMessage* message) { dbus_message_iter_init_append(message, &m_iter); }
  void String(const std::string& v)
  {
    if (v.find('\0') != std::string::npos || !dbus_validate_utf8(v.c_str(), nullptr))
      throw std::runtime_error("invalid D-Bus string");
    Basic(DBUS_TYPE_STRING, v.c_str());
  }
  void Uint(std::uint32_t v) { Basic(DBUS_TYPE_UINT32, v); }
  void Int(std::int32_t v) { Basic(DBUS_TYPE_INT32, v); }
  void Double(double v) { Basic(DBUS_TYPE_DOUBLE, v); }
  void Bool(bool v) { Basic(DBUS_TYPE_BOOLEAN, dbus_bool_t(v)); }
  template<typename F> void Container(int type, const char* signature, F write)
  {
    ApplyWriter child;
    if (!dbus_message_iter_open_container(&m_iter, type, signature, &child.m_iter))
      throw std::runtime_error("cannot open D-Bus container");
    try
    {
      write(child);
      if (!dbus_message_iter_close_container(&m_iter, &child.m_iter))
        throw std::runtime_error("cannot close D-Bus container");
    }
    catch (...)
    {
      dbus_message_iter_abandon_container_if_open(&m_iter, &child.m_iter);
      throw;
    }
  }
  template<typename F> void Array(const char* sig, F write)
  { Container(DBUS_TYPE_ARRAY, sig, write); }
  template<typename F> void Struct(F write) { Container(DBUS_TYPE_STRUCT, nullptr, write); }
  template<typename F> void Prop(const char* key, const char* sig, F write)
  {
    Container(DBUS_TYPE_DICT_ENTRY, nullptr, [&](ApplyWriter& e) {
      e.String(key);
      e.Container(DBUS_TYPE_VARIANT, sig, write);
    });
  }

private:
  ApplyWriter() = default;
  template<typename T> void Basic(int type, T value)
  {
    if (!dbus_message_iter_append_basic(&m_iter, type, &value))
      throw std::runtime_error("cannot append D-Bus value");
  }
  DBusMessageIter m_iter{};
};
} // namespace DETAIL

// Serializes a prepared native configuration only. No connection or send occurs.
// A unique bus owner is mandatory; the later owner must establish that it is the
// compositor serving our Wayland connection. Never request persistent configuration.
[[nodiscard]] inline ApplyMessage EncodeApplyConfiguration(
    const std::string& uniqueOwner, ApplyMethod method, const PreparedConfiguration& prepared,
    std::string& error)
{
  error.clear();
  ApplyMessage message(nullptr, dbus_message_unref);
  if (uniqueOwner.empty() || uniqueOwner.front() != ':' ||
      uniqueOwner.find('\0') != std::string::npos ||
      !dbus_validate_bus_name(uniqueOwner.c_str(), nullptr) ||
      (method != ApplyMethod::VERIFY && method != ApplyMethod::TEMPORARY) ||
      prepared.baseline.serial != prepared.desired.serial)
  {
    error = "invalid apply owner, method or serial";
    return message;
  }
  try
  {
    message.reset(dbus_message_new_method_call(uniqueOwner.c_str(),
        "/org/gnome/Mutter/DisplayConfig", "org.gnome.Mutter.DisplayConfig", "ApplyMonitorsConfig"));
    if (!message)
      throw std::runtime_error("cannot allocate ApplyMonitorsConfig message");
    dbus_message_set_auto_start(message.get(), false);
    const auto& config = prepared.desired;
    DETAIL::ApplyWriter root(message.get());
    root.Uint(config.serial);
    root.Uint(static_cast<std::uint32_t>(method));
    root.Array("(iiduba(ssa{sv}))", [&](auto& groups) {
      for (const auto& group : config.logicalMonitors)
        groups.Struct([&](auto& g) {
          g.Int(group.x); g.Int(group.y); g.Double(group.scale); g.Uint(group.transform);
          g.Bool(group.primary);
          g.Array("(ssa{sv})", [&](auto& monitors) {
            for (const auto& output : group.monitors)
              monitors.Struct([&](auto& m) {
                m.String(output.identity.connector); m.String(output.modeId);
                m.Array("{sv}", [&](auto& p) {
                  if (output.underscanning)
                    p.Prop("underscanning", "b", [&](auto& v) { v.Bool(*output.underscanning); });
                  p.Prop("color-mode", "u", [&](auto& v) { v.Uint(output.colorMode); });
                  p.Prop("rgb-range", "u", [&](auto& v) { v.Uint(output.rgbRange); });
                });
              });
          });
        });
    });
    root.Array("{sv}", [&](auto& p) {
      if (config.submitLayoutMode)
        p.Prop("layout-mode", "u", [&](auto& v) { v.Uint(config.layoutMode); });
      p.Prop("monitors-for-lease", "a(ssss)", [&](auto& v) {
        v.Array("(ssss)", [&](auto& ids) {
          for (const auto& identity : config.monitorsForLease)
            ids.Struct([&](auto& i) {
              i.String(identity.connector); i.String(identity.vendor);
              i.String(identity.product); i.String(identity.serial);
            });
        });
      });
    });
    if (!dbus_message_has_signature(message.get(), APPLY_CONFIG_SIGNATURE))
      throw std::runtime_error("invalid ApplyMonitorsConfig signature");
    return message;
  }
  catch (const std::runtime_error& e)
  {
    error = e.what();
    message.reset();
    return message;
  }
}
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

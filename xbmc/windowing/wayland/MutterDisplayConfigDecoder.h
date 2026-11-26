/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "MutterDisplayConfiguration.h"

#include <dbus/dbus.h>
#include <map>
#include <stdexcept>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
inline constexpr char CURRENT_STATE_SIGNATURE[] =
    "ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv}";
inline constexpr char APPLY_CONFIG_SIGNATURE[] = "uua(iiduba(ssa{sv}))a{sv}";

namespace DETAIL
{
// Reader is a non-owning iterator, used only while the caller retains the message.
class Reader
{
public:
  explicit Reader(DBusMessage* message) { dbus_message_iter_init(message, &m_iter); }
  explicit Reader(DBusMessageIter iter) : m_iter(iter) {}

  bool End() { return dbus_message_iter_get_arg_type(&m_iter) == DBUS_TYPE_INVALID; }
  void RequireEnd()
  {
    if (!End())
      throw std::runtime_error("unexpected trailing D-Bus value");
  }
  Reader Container(int type)
  {
    Require(type);
    DBusMessageIter child;
    dbus_message_iter_recurse(&m_iter, &child);
    dbus_message_iter_next(&m_iter);
    return Reader(child);
  }
  std::string String()
  {
    const char* value{};
    Basic(DBUS_TYPE_STRING, value);
    return value;
  }
  std::uint32_t Uint() { std::uint32_t v{}; Basic(DBUS_TYPE_UINT32, v); return v; }
  std::int32_t Int() { std::int32_t v{}; Basic(DBUS_TYPE_INT32, v); return v; }
  double Double() { double v{}; Basic(DBUS_TYPE_DOUBLE, v); return v; }
  bool Bool() { dbus_bool_t v{}; Basic(DBUS_TYPE_BOOLEAN, v); return v != 0; }
  Reader UintArray()
  {
    Require(DBUS_TYPE_ARRAY);
    if (dbus_message_iter_get_element_type(&m_iter) != DBUS_TYPE_UINT32)
      throw std::runtime_error("unexpected D-Bus array element type");
    return Container(DBUS_TYPE_ARRAY);
  }

private:
  void Require(int type)
  {
    if (dbus_message_iter_get_arg_type(&m_iter) != type)
      throw std::runtime_error("unexpected D-Bus value type");
  }
  template<typename T> void Basic(int type, T& value)
  {
    Require(type);
    dbus_message_iter_get_basic(&m_iter, &value);
    dbus_message_iter_next(&m_iter);
  }
  DBusMessageIter m_iter{};
};

using Properties = std::map<std::string, Reader>;
inline Properties ReadProperties(Reader& parent)
{
  auto array = parent.Container(DBUS_TYPE_ARRAY);
  Properties properties;
  while (!array.End())
  {
    auto entry = array.Container(DBUS_TYPE_DICT_ENTRY);
    auto key = entry.String();
    auto value = entry.Container(DBUS_TYPE_VARIANT);
    entry.RequireEnd();
    if (!properties.emplace(std::move(key), value).second)
      throw std::runtime_error("duplicate D-Bus property");
  }
  return properties;
}

template<typename T, typename F>
std::optional<T> Property(const Properties& properties, const char* key, F decode)
{
  auto found = properties.find(key);
  if (found == properties.end())
    return std::nullopt;
  auto reader = found->second;
  T value = decode(reader);
  reader.RequireEnd();
  return value;
}
inline std::optional<bool> BoolProperty(const Properties& p, const char* key)
{
  return Property<bool>(p, key, [](Reader& r) { return r.Bool(); });
}
inline std::optional<std::uint32_t> UintProperty(const Properties& p, const char* key)
{
  return Property<std::uint32_t>(p, key, [](Reader& r) { return r.Uint(); });
}
inline MonitorIdentity Identity(Reader& parent)
{
  auto value = parent.Container(DBUS_TYPE_STRUCT);
  MonitorIdentity identity{value.String(), value.String(), value.String(), value.String()};
  value.RequireEnd();
  return identity;
}
inline Mode ReadMode(Reader& parent)
{
  auto r = parent.Container(DBUS_TYPE_STRUCT);
  Mode mode;
  mode.id = r.String();
  mode.width = r.Int();
  mode.height = r.Int();
  mode.refreshHz = r.Double();
  mode.preferredScale = r.Double();
  auto scales = r.Container(DBUS_TYPE_ARRAY);
  while (!scales.End())
    mode.supportedScales.push_back(scales.Double());
  const auto p = ReadProperties(r);
  mode.current = BoolProperty(p, "is-current").value_or(false);
  mode.preferred = BoolProperty(p, "is-preferred").value_or(false);
  mode.interlaced = BoolProperty(p, "is-interlaced").value_or(false);
  const auto refresh = Property<std::string>(p, "refresh-rate-mode", [](Reader& v) { return v.String(); });
  if (refresh && *refresh != "fixed" && *refresh != "variable")
    throw std::runtime_error("unknown native refresh-rate mode");
  mode.variableRefresh = refresh && *refresh == "variable";
  r.RequireEnd();
  return mode;
}
inline Monitor ReadMonitor(Reader& parent)
{
  auto r = parent.Container(DBUS_TYPE_STRUCT);
  Monitor monitor;
  monitor.identity = Identity(r);
  auto modes = r.Container(DBUS_TYPE_ARRAY);
  while (!modes.End())
    monitor.modes.push_back(ReadMode(modes));
  const auto p = ReadProperties(r);
  monitor.underscanning = BoolProperty(p, "is-underscanning");
  monitor.forLease = BoolProperty(p, "is-for-lease");
  monitor.colorMode = UintProperty(p, "color-mode");
  monitor.rgbRange = UintProperty(p, "rgb-range");
  monitor.supportedColorModes = Property<std::vector<std::uint32_t>>(
      p, "supported-color-modes", [](Reader& v) {
        auto colors = v.UintArray();
        std::vector<std::uint32_t> result;
        while (!colors.End())
          result.push_back(colors.Uint());
        return result;
      });
  r.RequireEnd();
  return monitor;
}
inline LogicalMonitor ReadLogicalMonitor(Reader& parent)
{
  auto r = parent.Container(DBUS_TYPE_STRUCT);
  LogicalMonitor logical;
  logical.x = r.Int();
  logical.y = r.Int();
  logical.scale = r.Double();
  logical.transform = r.Uint();
  logical.primary = r.Bool();
  auto monitors = r.Container(DBUS_TYPE_ARRAY);
  while (!monitors.End())
    logical.monitors.push_back(Identity(monitors));
  // Mutter 51.1 produces an empty logical properties dictionary. Future unknown
  // properties could encode configuration semantics we cannot reconstruct.
  if (!ReadProperties(r).empty())
    throw std::runtime_error("unsupported logical monitor properties");
  r.RequireEnd();
  return logical;
}
} // namespace DETAIL

// Pure decode: no connection, no call, no inferred output or presentation authority.
[[nodiscard]] inline std::optional<Snapshot> DecodeCurrentState(DBusMessage* reply,
                                                                std::string& error)
{
  error.clear();
  if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN ||
      !dbus_message_has_signature(reply, CURRENT_STATE_SIGNATURE))
  {
    error = "not a GetCurrentState method return with the expected signature";
    return std::nullopt;
  }
  try
  {
    DETAIL::Reader r(reply);
    Snapshot state;
    state.serial = r.Uint();
    auto monitors = r.Container(DBUS_TYPE_ARRAY);
    while (!monitors.End())
      state.monitors.push_back(DETAIL::ReadMonitor(monitors));
    auto logical = r.Container(DBUS_TYPE_ARRAY);
    while (!logical.End())
      state.logicalMonitors.push_back(DETAIL::ReadLogicalMonitor(logical));
    const auto p = DETAIL::ReadProperties(r);
    state.layoutMode = DETAIL::UintProperty(p, "layout-mode").value_or(1);
    state.supportsChangingLayoutMode = DETAIL::BoolProperty(p, "supports-changing-layout-mode").value_or(false);
    state.globalScaleRequired = DETAIL::BoolProperty(p, "global-scale-required").value_or(false);
    r.RequireEnd();
    return state;
  }
  catch (const std::runtime_error& e)
  {
    error = e.what();
    return std::nullopt;
  }
}
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

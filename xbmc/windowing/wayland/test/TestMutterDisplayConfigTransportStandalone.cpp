/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigTransport.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>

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
Message Fixture(DBusMessage* call, std::uint32_t color)
{
  Message message(dbus_message_new_method_return(call), dbus_message_unref);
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
          });
        });
      });
      monitor.Array("{sv}", [&](Writer& p) {
        p.Prop("is-for-lease", "b", [](Writer& v) { v.Bool(false); });
        p.Prop("color-mode", "u", [&](Writer& v) { v.Uint(color); });
        p.Prop("rgb-range", "u", [](Writer& v) { v.Uint(2); });
        p.Prop("supported-color-modes", "au", [](Writer& v) {
          v.Array("u", [](Writer& a) { a.Uint(0); a.Uint(1); a.Uint(2); });
        });
        p.Prop("is-underscanning", "b", [](Writer& v) { v.Bool(false); });
        p.Prop("display-name", "s", [](Writer& v) { v.String("descriptive only"); });
      });
    });
  });
  root.Array("(iiduba(ssss)a{sv})", [&](Writer& groups) {
    groups.Struct([&](Writer& group) {
      group.Int(0); group.Int(0); group.Double(1.0); group.Uint(0); group.Bool(true);
      group.Array("(ssss)", [&](Writer& ids) { ids.Identity("HDMI-1", "123"); });
      group.Array("{sv}", [](Writer&) {});
    });
  });
  root.Array("{sv}", [](Writer& p) {
    p.Prop("layout-mode", "u", [](Writer& v) { v.Uint(1); });
    p.Prop("supports-changing-layout-mode", "b", [](Writer& v) { v.Bool(true); });
  });
  return message;
}

PrivateBus Connect()
{
  PrivateBus bus(dbus_bus_get_private(DBUS_BUS_SESSION, nullptr));
  Check(bool(bus), "private test connection");
  dbus_connection_set_exit_on_disconnect(bus.get(), false);
  return bus;
}

// This service owns only a unique name on the private test bus. Never acquire
// org.gnome.Mutter.DisplayConfig or contact the real desktop.
struct Service
{
  PrivateBus bus{Connect()};
  std::uint32_t color{2};
  unsigned reads{}, verifies{}, applies{};
  bool rejectVerify{}, malformedApply{}, dropApply{};
  const char* applyError{};
  const char* applyErrorText{};
  bool mutateOnError{};
  void Pump()
  {
    Check(dbus_connection_read_write(bus.get(), 0), "service connected");
    for (unsigned i = 0; i < 16; ++i)
    {
      Message call(dbus_connection_pop_message(bus.get()), dbus_message_unref);
      if (!call) return;
      if (dbus_message_get_type(call.get()) != DBUS_MESSAGE_TYPE_METHOD_CALL) continue;
      Check(!dbus_message_get_auto_start(call.get()), "autostart disabled");
      Check(dbus_message_has_destination(call.get(), dbus_bus_get_unique_name(bus.get())), "unique destination");
      Check(dbus_message_has_path(call.get(), "/org/gnome/Mutter/DisplayConfig"), "exact object path");
      Message reply(nullptr, dbus_message_unref);
      if (dbus_message_is_method_call(call.get(), "org.gnome.Mutter.DisplayConfig", "GetCurrentState"))
      {
        Check(dbus_message_has_signature(call.get(), ""), "read signature");
        ++reads;
        reply = Fixture(call.get(), color);
      }
      else
      {
        Check(dbus_message_is_method_call(call.get(), "org.gnome.Mutter.DisplayConfig", "ApplyMonitorsConfig"), "known apply method");
        Check(dbus_message_has_signature(call.get(), APPLY_CONFIG_SIGNATURE), "apply signature");
        DETAIL::Reader reader(call.get());
        Check(reader.Uint() == 42, "native serial");
        auto method = reader.Uint();
        auto groups = reader.Container(DBUS_TYPE_ARRAY);
        auto group = groups.Container(DBUS_TYPE_STRUCT);
        Check(group.Int() == 0 && group.Int() == 0 && group.Double() == 1.0 && group.Uint() == 0 && group.Bool(), "preserve layout");
        auto outputs = group.Container(DBUS_TYPE_ARRAY);
        auto output = outputs.Container(DBUS_TYPE_STRUCT);
        Check(output.String() == "HDMI-1" && output.String() == "exact-vrr-id", "preserve mode");
        auto properties = DETAIL::ReadProperties(output);
        const auto desired = DETAIL::UintProperty(properties, "color-mode");
        Check(desired && (*desired == 1 || *desired == 2), "valid desired color");
        Check(DETAIL::UintProperty(properties, "rgb-range") == 2, "preserve range");
        Check(method <= 1, "no persistent writes");
        if (method == 0)
        {
          ++verifies;
          if (rejectVerify)
            reply.reset(dbus_message_new_error(call.get(), DBUS_ERROR_FAILED, "rejected verify"));
        }
        else
        {
          ++applies;
          if (!applyError || mutateOnError)
            color = *desired;
          if (dropApply) continue;
          if (applyError)
            reply.reset(dbus_message_new_error(call.get(), applyError, applyErrorText));
          else if (malformedApply) reply = Fixture(call.get(), color);
        }
        if (!reply) reply.reset(dbus_message_new_method_return(call.get()));
      }
      Check(bool(reply) && dbus_connection_send(bus.get(), reply.get(), nullptr), "send service reply");
    }
  }
};
} // namespace

int main()
{
  // Require the launcher to opt in; it must use dbus-run-session.
  Check(std::getenv("KODI_MUTTER_PRIVATE_BUS_TEST") != nullptr, "private test bus opt-in required");
  using Owner = MutterDisplayConfigTransactionOwner;
  using State = NativeTransactionState;
  using Result = NativeTransactionResult;
  const MonitorIdentity target{"HDMI-1", "TCL", "C845", "123"};
  const NativeConfigurationChange hdr{target, {}, NativeColorMode::BT2100_HDR};
  Service service;
  const NativeOwnerIdentity identity{dbus_bus_get_unique_name(service.bus.get()), 1, 1};
  auto now = Owner::Clock::now();
  auto drive = [&](MutterDisplayConfigTransport& transport, bool authorized = true) {
    for (unsigned i = 0; i < 3000; ++i)
    {
      transport.Pump(Owner::Clock::now(), identity, authorized);
      service.Pump();
      if (transport.Transaction().State() != State::PENDING) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(false, "bounded drive completes");
  };
  {
    MutterDisplayConfigTransport transport(Connect(), identity);
    auto& owner = transport.Transaction();
    Check(owner.Begin(1, hdr, now), "begin real bus transaction");
    drive(transport);
    Check(owner.Result() == Result::VERIFIED && owner.HasBaseline(), "verified mutation through wire");
    Check(service.reads == 3 && service.verifies == 1 && service.applies == 1 && service.color == 1, "exact read/verify/read/apply/read sequence");
    Check(owner.BeginRestore(1, Owner::Clock::now()), "begin restore");
    drive(transport);
    Check(owner.Result() == Result::VERIFIED && !owner.HasBaseline() && service.color == 2, "native restoration through wire");
    Check(service.reads == 6 && service.verifies == 2 && service.applies == 2, "exact restore sequence");
    service.rejectVerify = true;
    Check(owner.Begin(2, hdr, Owner::Clock::now()), "begin rejected verify");
    drive(transport);
    Check(owner.Result() == Result::REJECTED && service.applies == 2, "verify error cannot apply");
    Check(owner.Failure() && owner.Failure()->phase == NativeCommandKind::VERIFY &&
          owner.Failure()->reason == "NATIVE_METHOD_FAILED" &&
          owner.Failure()->detail == "org.freedesktop.DBus.Error.Failed: rejected verify",
          "retain correlated VERIFY rejection name and text");
    service.rejectVerify = false;
    Check(owner.Begin(2, hdr, Owner::Clock::now()), "begin revoked request");
    Check(!owner.Failure(), "new transaction does not inherit previous diagnostic");
    transport.Pump(Owner::Clock::now(), identity, false);
    Check(owner.Result() == Result::REVOKED && service.applies == 2, "revocation prevents send");
    // An old in-flight READ must not retain the slot after explicit revocation.
    Check(owner.Begin(2, hdr, Owner::Clock::now()), "begin read to revoke");
    transport.Pump(Owner::Clock::now(), identity, true);
    owner.Revoke();
    Check(owner.Begin(3, hdr, Owner::Clock::now()), "new session after revoked read");
    drive(transport);
    Check(owner.Result() == Result::VERIFIED && service.applies == 3,
          "obsolete pending reply cannot prevent newer request");
    Check(owner.BeginRestore(3, Owner::Clock::now()), "restore newer request");
    drive(transport);
    Check(owner.Result() == Result::VERIFIED && service.color == 2 && service.applies == 4,
          "restoration after superseded read");
    transport.Pump(Owner::Clock::now(), std::nullopt, true);
    Check(owner.State() == State::LOST && !owner.Begin(3, hdr, Owner::Clock::now()), "lost association terminal");
  }
  for (const char* reason : {"The requested configuration is based on stale information",
                             "Monitor configuration via D-Bus is disabled",
                             "Invalid layout mode specified"})
  {
    MutterDisplayConfigTransport transport(Connect(), identity);
    auto& owner = transport.Transaction();
    service.applyError = DBUS_ERROR_ACCESS_DENIED;
    service.applyErrorText = reason;
    Check(owner.Begin(3, hdr, Owner::Clock::now()), "begin pre-mutation denial");
    drive(transport);
    Check(owner.State() == State::IDLE && owner.Result() == Result::APPLY_DENIED &&
          !owner.MayHaveUnverifiedMutation() && !owner.HasBaseline() &&
          owner.DeniedBaseline() && !owner.CompletedSnapshot() && service.color == 2,
          "exact native denial terminates without attributing mutation");
  }
  for (const char* name : {DBUS_ERROR_INVALID_ARGS, DBUS_ERROR_ACCESS_DENIED})
  {
    MutterDisplayConfigTransport transport(Connect(), identity);
    auto& owner = transport.Transaction();
    service.applyError = name;
    service.applyErrorText = "native apply failed";
    service.mutateOnError = true;
    Check(owner.Begin(3, hdr, Owner::Clock::now()), "begin ambiguous server error");
    drive(transport);
    Check(owner.State() == State::UNCERTAIN && owner.MayHaveUnverifiedMutation() &&
          !owner.DeniedBaseline() && service.color == 1,
          "ambiguous server error cannot release possible mutation");
    service.color = 2;
  }
  service.applyError = nullptr;
  service.applyErrorText = nullptr;
  service.mutateOnError = false;
  {
    MutterDisplayConfigTransport transport(Connect(), identity);
    service.malformedApply = true;
    Check(transport.Transaction().Begin(3, hdr, Owner::Clock::now()), "begin malformed apply reply");
    drive(transport);
    Check(transport.Transaction().State() == State::UNCERTAIN &&
          transport.Transaction().MayHaveUnverifiedMutation() && service.color == 1,
          "malformed apply reply preserves uncertain mutation");
    service.malformedApply = false;
    service.color = 2;
  }
  {
    MutterDisplayConfigTransport transport(Connect(), identity);
    service.dropApply = true;
    const auto before = service.applies;
    Check(transport.Transaction().Begin(4, hdr, Owner::Clock::now()), "begin missing apply reply");
    for (unsigned i = 0; i < 3000 && service.applies == before; ++i)
    {
      transport.Pump(Owner::Clock::now(), identity, true);
      service.Pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(service.applies == before + 1, "apply reached service");
    transport.Pump(Owner::Clock::now() + std::chrono::seconds(6), identity, true);
    Check(transport.Transaction().State() == State::UNCERTAIN &&
          transport.Transaction().MayHaveUnverifiedMutation(), "timeout preserves possible mutation");
  }
  std::cout << "PASS: private D-Bus asynchronous transport fixtures\n";
}

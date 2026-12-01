/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigDiscovery.h"

#include <cstdlib>
#include <iostream>
#include <thread>
#include <unistd.h>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;
namespace
{
using Discovery = MutterDisplayConfigDiscovery;
using Message = ApplyMessage;
unsigned checks{};
void Check(bool ok, const char* message)
{
  if (!ok)
  {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
  ++checks;
}
PrivateBus Connect()
{
  PrivateBus bus(dbus_bus_get_private(DBUS_BUS_SESSION, nullptr));
  Check(bool(bus), "private connection");
  dbus_connection_set_exit_on_disconnect(bus.get(), false);
  return bus;
}
const PeerCredentials peer{static_cast<std::uint32_t>(getpid()),
                           static_cast<std::uint32_t>(getuid())};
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
Message Fixture(DBusMessage* call, std::uint32_t color, bool fixed = false)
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
          mode.String(fixed ? "exact-fixed-id" : "exact-vrr-id"); mode.Int(3840); mode.Int(2160);
          mode.Double(23.976); mode.Double(1.0);
          mode.Array("d", [](Writer& scales) { scales.Double(1.0); });
          mode.Array("{sv}", [&](Writer& properties) {
            properties.Prop("is-current", "b", [](Writer& v) { v.Bool(true); });
            properties.Prop("refresh-rate-mode", "s", [&](Writer& v) { v.String(fixed ? "fixed" : "variable"); });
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


struct Service
{
  PrivateBus bus{Connect()};
  bool allowed{true}, malformed{}, drop{};
  unsigned reads{}, snapshotReads{};
  bool notifyDuringSnapshot{}, permissionDuringSnapshot{}, malformedSnapshot{};
  bool allowApply{}, notifyBeforeApply{}, revokeBeforeApply{}, revokeAfterApply{}, loseBeforeApply{};
  unsigned verifies{}, applies{};
  std::uint32_t color{2};
  std::string client;
  void Claim()
  {
    Check(dbus_bus_request_name(bus.get(), Discovery::SERVICE, DBUS_NAME_FLAG_DO_NOT_QUEUE,
                                nullptr) == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER, "claim name");
  }
  void Release()
  {
    Check(dbus_bus_release_name(bus.get(), Discovery::SERVICE, nullptr) ==
          DBUS_RELEASE_NAME_REPLY_RELEASED, "release name");
  }
  void Send(Message msg)
  {
    Check(bool(msg), "message allocation");
    Check(dbus_connection_send(bus.get(), msg.get(), nullptr), "send fixture message");
  }
  void Pump()
  {
    Check(dbus_connection_read_write(bus.get(), 0), "service connected");
    for (unsigned i = 0; i < 32; ++i)
    {
      Message call(dbus_connection_pop_message(bus.get()), dbus_message_unref);
      if (!call) return;
      if (dbus_message_get_type(call.get()) != DBUS_MESSAGE_TYPE_METHOD_CALL) continue;
      if (allowApply)
      {
        const char* sender = dbus_message_get_sender(call.get());
        Check(sender != nullptr, "client unique sender");
        if (client.empty()) client = sender;
        Check(client == sender, "discovery and transaction share one connection");
      }
      if (dbus_message_is_method_call(call.get(), Discovery::SERVICE, "GetCurrentState"))
      {
        Check(dbus_message_has_path(call.get(), Discovery::PATH) &&
              dbus_message_has_destination(call.get(), dbus_bus_get_unique_name(bus.get())) &&
              dbus_message_has_signature(call.get(), "") &&
              !dbus_message_get_auto_start(call.get()), "exact idle snapshot request");
        ++snapshotReads;
        if (notifyDuringSnapshot) NotifyMonitor();
        if (permissionDuringSnapshot) NotifyPermission();
        if (allowApply && verifies > applies)
        {
          if (notifyBeforeApply) { notifyBeforeApply = false; NotifyMonitor(); }
          if (revokeBeforeApply) { revokeBeforeApply = false; allowed = false; NotifyPermission(); }
          if (loseBeforeApply) { loseBeforeApply = false; Release(); }
        }
        Send(malformedSnapshot ? Message(dbus_message_new_method_return(call.get()), dbus_message_unref)
                               : Fixture(call.get(), color, allowApply));
        continue;
      }
      if (allowApply && dbus_message_is_method_call(call.get(), Discovery::SERVICE,
                                                   "ApplyMonitorsConfig"))
      {
        Check(dbus_message_has_path(call.get(), Discovery::PATH) &&
              dbus_message_has_destination(call.get(), dbus_bus_get_unique_name(bus.get())) &&
              !dbus_message_get_auto_start(call.get()) &&
              dbus_message_has_signature(call.get(), APPLY_CONFIG_SIGNATURE), "exact native apply");
        DETAIL::Reader reader(call.get());
        Check(reader.Uint() == 42, "same native serial");
        const auto method = reader.Uint();
        auto groups = reader.Container(DBUS_TYPE_ARRAY);
        auto group = groups.Container(DBUS_TYPE_STRUCT);
        Check(group.Int() == 0 && group.Int() == 0 && group.Double() == 1.0 &&
              group.Uint() == 0 && group.Bool(), "preserved layout");
        auto outputs = group.Container(DBUS_TYPE_ARRAY);
        auto output = outputs.Container(DBUS_TYPE_STRUCT);
        Check(output.String() == "HDMI-1" && output.String() == "exact-fixed-id", "preserved mode");
        const auto properties = DETAIL::ReadProperties(output);
        const auto desired = DETAIL::UintProperty(properties, "color-mode");
        Check(desired && (*desired == 1 || *desired == 2), "exact native colour");
        Check(DETAIL::UintProperty(properties, "rgb-range") == 2, "preserved range");
        Check(method <= 1 && allowed, "only authorized verify or temporary apply");
        if (method == 0)
          ++verifies;
        else
        {
          ++applies;
          color = *desired;
          // Own mutation notification must not cancel the post-apply witness.
          NotifyMonitor();
          if (revokeAfterApply)
          {
            revokeAfterApply = false;
            allowed = false;
            NotifyPermission();
          }
        }
        Send(Message(dbus_message_new_method_return(call.get()), dbus_message_unref));
        continue;
      }
      Check(dbus_message_is_method_call(call.get(), "org.freedesktop.DBus.Properties", "Get") &&
            dbus_message_has_path(call.get(), Discovery::PATH), "read-only property method");
      Check(dbus_message_has_destination(call.get(), dbus_bus_get_unique_name(bus.get())),
            "unique destination");
      Check(!dbus_message_get_auto_start(call.get()), "no service auto-start");
      const char *iface = nullptr, *property = nullptr;
      Check(dbus_message_has_signature(call.get(), "ss") &&
            dbus_message_get_args(call.get(), nullptr, DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID) &&
            std::string_view(iface) == Discovery::SERVICE &&
            std::string_view(property) == Discovery::PERMISSION, "exact permission property");
      ++reads;
      if (drop) continue;
      Message reply(dbus_message_new_method_return(call.get()), dbus_message_unref);
      Check(bool(reply), "allocate property reply");
      DBusMessageIter root{}, variant{};
      dbus_message_iter_init_append(reply.get(), &root);
      Check(dbus_message_iter_open_container(&root, DBUS_TYPE_VARIANT, malformed ? "s" : "b",
                                             &variant), "property variant");
      const dbus_bool_t value = allowed;
      const char* bad = "true";
      Check(malformed ? dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &bad) :
                        dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value),
            "append permission");
      Check(dbus_message_iter_close_container(&root, &variant), "close property variant");
      Send(std::move(reply));
    }
  }
  void NotifyPermission()
  {
    Message msg(dbus_message_new_signal(Discovery::PATH, "org.freedesktop.DBus.Properties",
                                        "PropertiesChanged"), dbus_message_unref);
    Check(bool(msg), "allocate permission notification");
    DBusMessageIter root{}, array{};
    dbus_message_iter_init_append(msg.get(), &root);
    const char* iface = Discovery::SERVICE;
    const char* property = Discovery::PERMISSION;
    Check(dbus_message_iter_append_basic(&root, DBUS_TYPE_STRING, &iface), "notification iface");
    Check(dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &array) &&
          dbus_message_iter_close_container(&root, &array), "empty changed dict");
    Check(dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "s", &array) &&
          dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &property) &&
          dbus_message_iter_close_container(&root, &array), "invalidated permission");
    Send(std::move(msg));
  }
  void NotifyMonitor()
  {
    Send(Message(dbus_message_new_signal(Discovery::PATH, Discovery::SERVICE, "MonitorsChanged"),
                 dbus_message_unref));
  }
};

template<typename Predicate>
void Until(Discovery& d, Service& s, Predicate done, const char* message)
{
  const auto end = Discovery::Clock::now() + std::chrono::seconds(5);
  while (!done() && Discovery::Clock::now() < end)
  {
    s.Pump();
    d.Pump(Discovery::Clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Check(done(), message);
}
void PumpFor(Discovery& d, Service& s)
{
  for (unsigned i = 0; i < 40; ++i)
  {
    s.Pump();
    d.Pump(Discovery::Clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
void QualifiedAndRevoked()
{
  Service s;
  s.Claim();
  Discovery d(Connect(), 1, 2, peer, false);
  Check(!d.CanAuthorize(), "not authorized before discovery");
  Until(d, s, [&] { return d.Ready(); }, "discovery completes");
  Check(d.CanAuthorize() && d.Gate().Current() &&
        d.Gate().Current()->uniqueBusOwner == dbus_bus_get_unique_name(s.bus.get()),
        "exact real bus peer qualified");
  const auto revision = d.MonitorRevision();
  // Spoofed monitor notification from another unique owner must be ignored.
  Service spoof;
  spoof.NotifyMonitor();
  PumpFor(d, spoof);
  Check(d.MonitorRevision() == revision && d.CanAuthorize(), "unrelated sender ignored");
  s.NotifyMonitor();
  Until(d, s, [&] { return d.MonitorRevision() != revision; }, "monitor change observed");
  s.allowed = false;
  s.NotifyPermission();
  Until(d, s, [&] { return !d.CanAuthorize(); }, "permission immediately withdrawn");
  Until(d, s, [&] { return d.Ready(); }, "permission re-read completes");
  Check(!d.Allowed() && d.Gate().Current().has_value(), "denied without identity loss");
  s.allowed = true;
  s.NotifyPermission();
  Until(d, s, [&] { return d.CanAuthorize(); }, "permission requalified");
  s.Release();
  Until(d, s, [&] { return d.Invalid(); }, "name loss invalidates association");
  Check(!d.CanAuthorize() && !d.Gate().Current(), "no stale authorization");
  s.Claim();
  PumpFor(d, s);
  Check(d.Invalid(), "same unique name reacquisition remains terminal");
}
void SnapshotObservation()
{
  Service s;
  s.Claim();
  Discovery d(Connect(), 1, 2, peer, false);
  Check(!d.RequestSnapshot(), "no read before association");
  Until(d, s, [&] { return d.CanAuthorize(); }, "snapshot discovery completes");
  const auto start = Discovery::Clock::now();
  Check(d.RequestSnapshot() && !d.RequestSnapshot() && !d.CanAuthorize(),
        "single idle read; no admission while pending");
  Until(d, s, [&] { return d.Ready(); }, "idle read completes");
  auto observation = d.TakeObservation();
  Check(observation && observation->owner == *d.Gate().Current() &&
        observation->state.serial == 42 && observation->observedAt >= start &&
        observation->monitorRevision == d.MonitorRevision() &&
        observation->permissionRevision == d.PermissionRevision(), "correlated snapshot");
  Check(!d.TakeObservation(), "single consumption");
  s.notifyDuringSnapshot = true;
  Check(d.RequestSnapshot(), "read across monitor change");
  Until(d, s, [&] { return d.Ready(); }, "changed snapshot returns");
  Check(!d.TakeObservation(), "same serial notification invalidates read");
  s.notifyDuringSnapshot = false;
  Check(d.RequestSnapshot(), "read after monitor change");
  Until(d, s, [&] { return d.Ready(); }, "fresh snapshot returns");
  s.NotifyMonitor();
  auto revision = d.MonitorRevision();
  Until(d, s, [&] { return d.MonitorRevision() != revision; }, "idle evidence invalidated");
  Check(!d.TakeObservation(), "unconsumed observation invalidated");
  s.allowed = false;
  s.permissionDuringSnapshot = true;
  Check(d.RequestSnapshot(), "read across permission change");
  Until(d, s, [&] { return d.Ready(); }, "permission re-read completes");
  Check(!d.CanAuthorize() && !d.TakeObservation(), "revoked permission invalidates read");
  s.permissionDuringSnapshot = false;
  Check(d.RequestSnapshot(), "read-only observation allowed while denied");
  Until(d, s, [&] { return d.Ready(); }, "denied read completes");
  Check(d.TakeObservation().has_value() && !d.CanAuthorize(), "read does not grant permission");
  s.allowed = true;
  Check(d.RequestSnapshot(), "request before permission signal");
  s.NotifyPermission();
  Until(d, s, [&] { return d.CanAuthorize(); }, "permission restored");
  // Depending on signal arrival, the read was discarded or preceded the signal.
  PumpFor(d, s);
  Check(d.CanAuthorize(), "permission remains qualified after idle read");
  s.malformedSnapshot = true;
  Check(d.RequestSnapshot(), "malformed read requested");
  Until(d, s, [&] { return d.Invalid(); }, "malformed snapshot fails closed");
  Check(!d.TakeObservation() && !d.CanAuthorize(), "malformed read cannot authorize");
}
Discovery::Observation ReadAdmission(Discovery& d, Service& s)
{
  Until(d, s, [&] { return d.CanAuthorize(); }, "permission before admission");
  Check(d.RequestSnapshot(), "request admission snapshot");
  Until(d, s, [&] { return d.Ready(); }, "admission read completes");
  const auto snapshot = d.TakeObservation();
  Check(snapshot.has_value(), "correlated admission snapshot");
  return *snapshot;
}
void CompleteTransaction(Discovery& d, Service& s, bool authorized = true,
                         bool revokeAfterVerify = false)
{
  const auto end = Discovery::Clock::now() + std::chrono::seconds(6);
  while (d.Transaction()->State() == NativeTransactionState::PENDING && Discovery::Clock::now() < end)
  {
    s.Pump();
    d.Pump(Discovery::Clock::now());
    // Production samples worker authorization only after incoming dispatch.
    d.ProgressDispatchedTransaction(Discovery::Clock::now(),
                                    authorized && (!revokeAfterVerify || s.verifies == 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Check(d.Transaction()->State() != NativeTransactionState::PENDING, "native transaction completes");
  // Flush any inadvertently queued native send before checking mutation counts.
  for (unsigned i = 0; i < 10; ++i)
  {
    d.Pump(Discovery::Clock::now());
    // Production samples worker authorization only after incoming dispatch.
    d.ProgressDispatchedTransaction(Discovery::Clock::now(),
                                    authorized && (!revokeAfterVerify || s.verifies == 0));
    s.Pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
void JoinedTransaction()
{
  Service s;
  s.allowApply = true;
  s.Claim();
  Discovery d(Connect(), 8, 2, peer, false);
  auto observation = ReadAdmission(d, s);
  const NativeConfigurationChange hdr{observation.state.monitors.front().identity,
                                       std::nullopt, NativeColorMode::BT2100_HDR};
  Check(!d.BeginRestoration(1, observation, Discovery::Clock::now()), "no unowned restoration");
  auto fabricated = observation;
  fabricated.state.serial++;
  Check(!d.BeginTransaction(1, hdr, fabricated, Discovery::Clock::now()), "fabricated admission rejected");
  Check(d.BeginTransaction(1, hdr, observation, Discovery::Clock::now()), "joined admission");
  Check(!d.RequestSnapshot(), "no idle read during transaction");
  const auto readsBeforeDispatch = s.snapshotReads;
  PumpFor(d, s);
  Check(d.Transaction()->State() == NativeTransactionState::PENDING &&
        s.snapshotReads == readsBeforeDispatch && s.verifies == 0 && s.applies == 0,
        "incoming discovery dispatch alone cannot advance native submission");
  s.revokeAfterApply = true;
  CompleteTransaction(d, s);
  Check(d.Transaction()->Result() == NativeTransactionResult::VERIFIED &&
        d.Transaction()->HasBaseline() && d.Transaction()->CompletedSnapshot() &&
        s.applies == 1 && s.color == 1, "exact cleanup despite post-apply revocation");
  Check(!d.BeginRestoration(1, observation, Discovery::Clock::now()), "stale admission rejected");
  s.allowed = true;
  s.NotifyPermission();
  observation = ReadAdmission(d, s);
  Check(d.BeginRestoration(1, observation, Discovery::Clock::now()), "owned restoration admitted");
  CompleteTransaction(d, s);
  Check(d.Transaction()->Result() == NativeTransactionResult::VERIFIED &&
        !d.Transaction()->HasBaseline() && s.applies == 2 && s.verifies == 2 && s.color == 2,
        "original native SDR restored on same connection");
}
void JoinedRevocation()
{
  for (unsigned scenario = 0; scenario < 5; ++scenario)
  {
    Service s;
    s.allowApply = true;
    s.Claim();
    Discovery d(Connect(), 9 + scenario, 2, peer, false);
    const auto observation = ReadAdmission(d, s);
    const NativeConfigurationChange hdr{observation.state.monitors.front().identity,
                                         std::nullopt, NativeColorMode::BT2100_HDR};
    Check(d.BeginTransaction(1, hdr, observation, Discovery::Clock::now()), "revocation admission");
    s.notifyBeforeApply = scenario == 0;
    s.revokeBeforeApply = scenario == 1;
    s.loseBeforeApply = scenario == 2;
    CompleteTransaction(d, s, scenario != 3, scenario == 4);
    Check(d.Transaction()->Result() == (scenario == 2 ? NativeTransactionResult::OWNER_LOST :
                                                       NativeTransactionResult::REVOKED) &&
          s.verifies == (scenario == 3 ? 0u : 1u) && s.applies == 0 && s.color == 2 &&
          !d.Transaction()->MayHaveUnverifiedMutation(), "revocation prevents temporary apply");
    Check(!d.BeginTransaction(1, hdr, observation, Discovery::Clock::now()), "old observation not reusable");
  }
}
void JoinedDiscoveryLoss()
{
  Service s;
  s.allowApply = true;
  s.Claim();
  Discovery d(Connect(), 20, 2, peer, false);
  const auto observation = ReadAdmission(d, s);
  const NativeConfigurationChange hdr{observation.state.monitors.front().identity,
                                       std::nullopt, NativeColorMode::BT2100_HDR};
  Check(d.BeginTransaction(1, hdr, observation, Discovery::Clock::now()), "loss admission");
  CompleteTransaction(d, s);
  Check(d.Transaction()->HasBaseline(), "verified baseline before service loss");
  s.Release();
  Until(d, s, [&] { return d.Invalid(); }, "idle discovery detects name loss");
  Check(d.Transaction()->State() == NativeTransactionState::LOST &&
        d.Transaction()->HasBaseline() && !d.CanAuthorize(),
        "idle discovery loss invalidates native owner without dropping baseline");
}
void NegativeCases()
{
  Service s;
  {
    Discovery d(Connect(), 1, 2, peer, false);
    Until(d, s, [&] { return d.Invalid(); }, "absent service fails closed");
    Check(!d.CanAuthorize() && s.reads == 0, "no property request without owner");
  }
  s.Claim();
  {
    Discovery d(Connect(), 2, 2, peer, true);
    PumpFor(d, s);
    Check(d.Invalid() && s.reads == 0, "KWin takes precedence");
  }
  {
    const PeerCredentials mismatch{peer.pid + 1, peer.uid};
    Discovery d(Connect(), 3, 2, mismatch, false);
    Until(d, s, [&] { return d.Invalid(); }, "wrong PID rejected");
    Check(s.reads == 0, "no permission query of wrong process");
  }
  {
    const PeerCredentials mismatch{peer.pid, peer.uid + 1};
    Discovery d(Connect(), 4, 2, mismatch, false);
    Until(d, s, [&] { return d.Invalid(); }, "wrong UID rejected");
    Check(s.reads == 0, "no permission query of wrong user");
  }
  {
    s.malformed = true;
    Discovery d(Connect(), 5, 2, peer, false);
    Until(d, s, [&] { return d.Invalid(); }, "malformed permission rejected");
    Check(!d.CanAuthorize(), "malformed response cannot authorize");
    s.malformed = false;
  }
  {
    s.allowed = false;
    Discovery d(Connect(), 6, 2, peer, false);
    Until(d, s, [&] { return d.Ready(); }, "permission denial still discovers identity");
    Check(!d.CanAuthorize(), "initial denial respected");
    d.ObserveEnvironment(6, 3, peer, false);
    Check(d.Invalid() && !d.Gate().Current(), "Wayland generation invalidates discovery");
  }
  {
    s.drop = true;
    Discovery d(Connect(), 7, 2, peer, false);
    Until(d, s, [&] { return d.Invalid(); }, "permission timeout fails closed");
    Check(!d.CanAuthorize(), "no permission after timeout");
  }
}
} // namespace
int main()
{
  const char* guard = std::getenv("KODI_MUTTER_PRIVATE_BUS_TEST");
  Check(guard && std::string_view(guard) == "1", "private bus test guard");
  Check(std::getenv("DBUS_SESSION_BUS_ADDRESS") != nullptr, "private session address");
  QualifiedAndRevoked();
  NegativeCases();
  SnapshotObservation();
  JoinedTransaction();
  JoinedRevocation();
  JoinedDiscoveryLoss();
  std::cout << "PASS: private D-Bus discovery and permission fixtures (" << checks << " checks)\n";
}

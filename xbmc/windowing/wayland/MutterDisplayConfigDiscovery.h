/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigAssociation.h"
#include "MutterDisplayConfigTransport.h"

#include <chrono>
#include <limits>
#include <memory>
#include <string_view>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// The registered private bus is exclusively dispatched by this owner. Discovery
// and idle reads cannot mutate the desktop. A separately admitted native
// transaction shares this queue, so service signals are consumed before send.
// Connection establishment is outside the pump; no service is auto-started.
class MutterDisplayConfigDiscovery
{
public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  static constexpr const char* SERVICE = "org.gnome.Mutter.DisplayConfig";
  static constexpr const char* PATH = "/org/gnome/Mutter/DisplayConfig";
  static constexpr const char* PERMISSION = "ApplyMonitorsConfigAllowed";

  MutterDisplayConfigDiscovery(PrivateBus bus, std::uint64_t busLifetime,
                               std::uint64_t waylandLifetime,
                               std::optional<PeerCredentials> peer, bool kwinPresent)
    : m_bus(std::move(bus)), m_busLifetime(busLifetime), m_waylandLifetime(waylandLifetime),
      m_gate(busLifetime, waylandLifetime, peer, kwinPresent), m_expectedPeer(peer)
  {
    if (m_gate.Invalid() || !m_bus || !dbus_connection_get_is_connected(m_bus.get()) ||
        !dbus_bus_get_unique_name(m_bus.get()))
    {
      Fail("initial bus or association invalid");
      return;
    }
    dbus_connection_set_exit_on_disconnect(m_bus.get(), false);
    m_filter = dbus_connection_add_filter(m_bus.get(), Filter, this, nullptr);
    if (!m_filter)
      Fail("cannot install message filter");
  }

  ~MutterDisplayConfigDiscovery()
  {
    m_transport.reset();
    Cancel();
    if (m_filter)
      dbus_connection_remove_filter(m_bus.get(), Filter, this);
  }
  MutterDisplayConfigDiscovery(const MutterDisplayConfigDiscovery&) = delete;
  MutterDisplayConfigDiscovery& operator=(const MutterDisplayConfigDiscovery&) = delete;

  [[nodiscard]] const MutterAssociationGate& Gate() const { return m_gate; }
  [[nodiscard]] bool Invalid() const { return m_gate.Invalid(); }
  [[nodiscard]] std::string FailureDescription() const
  {
    return m_failure.empty() ? "association invalidated" : m_failure;
  }
  [[nodiscard]] bool Ready() const { return !Invalid() && m_step == Step::READY; }
  [[nodiscard]] bool Allowed() const { return Ready() && m_permission; }
  [[nodiscard]] std::uint64_t MonitorRevision() const { return m_monitorRevision; }
  [[nodiscard]] std::uint64_t PermissionRevision() const { return m_permissionRevision; }

  struct Observation
  {
    NativeOwnerIdentity owner;
    Snapshot state;
    Time observedAt;
    std::uint64_t monitorRevision{};
    std::uint64_t permissionRevision{};
    bool operator==(const Observation&) const = default;
  };

  // Idle observation only. The caller must not request an idle read while a
  // native mutation is in flight. A fresh read never grants mutation ownership.
  [[nodiscard]] bool RequestSnapshot()
  {
    if (!Ready() || !m_dispatchComplete || m_pending || !m_gate.Current() ||
        (m_transport && m_transport->Transaction().State() == NativeTransactionState::PENDING))
      return false;
    m_observation.reset();
    m_admissibleObservation.reset();
    m_step = Step::SNAPSHOT_READ;
    return true;
  }

  // A notification invalidates unread evidence even if the serial is unchanged.
  [[nodiscard]] std::optional<Observation> TakeObservation()
  {
    if (!Ready() || !m_dispatchComplete || !m_observation || !m_gate.Current() ||
        m_observation->owner != *m_gate.Current() ||
        m_observation->monitorRevision != m_monitorRevision ||
        m_observation->permissionRevision != m_permissionRevision)
      return std::nullopt;
    auto result = std::move(m_observation);
    m_observation.reset();
    m_admissibleObservation = result;
    return result;
  }

  // Admission is bound to a consumed, correlated idle observation. The shared
  // policy layer must additionally prove exact output, intent and session identity.
  [[nodiscard]] bool BeginTransaction(std::uint64_t session, NativeConfigurationChange request,
                                      const Observation& admitted, Time now)
  {
    if (!AdmissionCurrent(admitted) || !EnsureTransport() ||
        !m_transport->Transaction().Begin(session, std::move(request), now, admitted.state))
      return false;
    BindAdmission(admitted);
    return true;
  }

  [[nodiscard]] bool BeginRestoration(std::uint64_t session, const Observation& admitted,
                                      Time now)
  {
    if (!AdmissionCurrent(admitted) || !m_transport ||
        !m_transport->Transaction().BeginRestore(session, now, admitted.state))
      return false;
    BindAdmission(admitted);
    return true;
  }

  [[nodiscard]] const MutterDisplayConfigTransactionOwner* Transaction() const
  {
    return m_transport ? &m_transport->Transaction() : nullptr;
  }

  [[nodiscard]] bool ReleaseBaseline(std::uint64_t session)
  {
    return !m_transport || m_transport->Transaction().ReleaseBaseline(session);
  }

  void RevokeTransaction()
  {
    if (m_transport)
      m_transport->Transaction().Revoke();
  }

  // Pump() drains the private bus without shared publication locks. Only the
  // native owner may then progress a transaction, with fresh authorization at
  // the possible-send boundary. A changed monitor/permission revision revokes
  // admission before a send; accepted mutations retain their cleanup read.
  void ProgressDispatchedTransaction(Time now, bool playbackAuthorized)
  {
    if (m_transport)
      m_transport->PumpDispatched(now, m_gate.Current(),
          playbackAuthorized && CanAuthorize() &&
          m_admittedMonitorRevision == m_monitorRevision &&
          m_admittedPermissionRevision == m_permissionRevision,
          m_dispatchComplete);
  }

  void ObserveEnvironment(std::uint64_t busLifetime, std::uint64_t waylandLifetime,
                          std::optional<PeerCredentials> peer, bool kwinPresent)
  {
    m_gate.ObserveEnvironment(busLifetime, waylandLifetime, peer, kwinPresent);
    if (Invalid())
      Fail("environment association changed");
  }

  void Pump(Time now)
  {
    if (Invalid())
      return;
    if (!dbus_connection_read_write(m_bus.get(), 0) ||
        !dbus_connection_get_is_connected(m_bus.get()))
    {
      Fail("bus disconnected");
      return;
    }
    for (unsigned i = 0; i < 32 &&
         dbus_connection_get_dispatch_status(m_bus.get()) == DBUS_DISPATCH_DATA_REMAINS; ++i)
    {
      if (dbus_connection_dispatch(m_bus.get()) == DBUS_DISPATCH_NEED_MEMORY)
      {
        Fail("dispatch out of memory");
        return;
      }
    }
    if (Invalid())
    {
      Fail("association invalidated during dispatch");
      return;
    }
    if (m_pending && now >= m_deadline)
    {
      Fail("discovery request deadline exceeded");
      return;
    }
    // Never qualify while queued owner-change signals remain undispatched.
    if (dbus_connection_get_dispatch_status(m_bus.get()) != DBUS_DISPATCH_COMPLETE)
    {
      m_dispatchComplete = false;
      return;
    }
    m_dispatchComplete = true;
    if (m_pending)
    {
      if (!dbus_pending_call_get_completed(m_pending.get()))
        return;
      ApplyMessage reply(dbus_pending_call_steal_reply(m_pending.get()), dbus_message_unref);
      const auto serial = m_serial;
      Cancel();
      Complete(reply.get(), serial);
      return;
    }
    if (m_step == Step::READY)
      return;
    Send(now);
  }

  // Ready() describes a completed discovery; submission also needs a drained
  // dispatch queue on this owner pass, and all other transaction authorization.
  [[nodiscard]] bool CanAuthorize() const { return Allowed() && m_dispatchComplete; }

private:
  [[nodiscard]] bool AdmissionCurrent(const Observation& admitted) const
  {
    return CanAuthorize() && m_gate.Current() && admitted.owner == *m_gate.Current() &&
           m_admissibleObservation == admitted &&
           dbus_connection_get_dispatch_status(m_bus.get()) == DBUS_DISPATCH_COMPLETE &&
           admitted.observedAt != Time{} && admitted.monitorRevision == m_monitorRevision &&
           admitted.permissionRevision == m_permissionRevision;
  }
  [[nodiscard]] bool EnsureTransport()
  {
    if (!m_transport && m_gate.Current())
      m_transport.reset(new MutterDisplayConfigTransport(m_bus.get(), *m_gate.Current()));
    return bool(m_transport);
  }
  void BindAdmission(const Observation& admitted)
  {
    m_admittedMonitorRevision = admitted.monitorRevision;
    m_admittedPermissionRevision = admitted.permissionRevision;
    m_admissibleObservation.reset();
  }

  enum class Step { OWNER_MATCH, DISPLAY_MATCH, FIRST_OWNER, PID, UID, PERMISSION_READ,
                    FINAL_OWNER, READY, SNAPSHOT_READ, INVALID };
  struct PendingDeleter
  {
    void operator()(DBusPendingCall* p) const { if (p) dbus_pending_call_unref(p); }
  };
  static constexpr const char* DAEMON = "org.freedesktop.DBus";
  static constexpr const char* DAEMON_PATH = "/org/freedesktop/DBus";
  static constexpr const char* PROPERTIES = "org.freedesktop.DBus.Properties";
  static constexpr const char* OWNER_MATCH =
      "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
      "member='NameOwnerChanged',path='/org/freedesktop/DBus',"
      "arg0='org.gnome.Mutter.DisplayConfig'";
  static constexpr const char* DISPLAY_MATCH =
      "type='signal',path='/org/gnome/Mutter/DisplayConfig'";

  void Cancel()
  {
    if (m_pending)
      dbus_pending_call_cancel(m_pending.get());
    m_pending.reset();
    m_serial = 0;
  }
  void Fail(std::string reason)
  {
    if (m_failure.empty())
      m_failure = "step=" + std::to_string(static_cast<int>(m_step)) + " " + reason +
                  " expected_pid=" + std::to_string(m_expectedPeer ? m_expectedPeer->pid : 0) +
                  " expected_uid=" + std::to_string(m_expectedPeer ? m_expectedPeer->uid : 0) +
                  " observed_pid=" + std::to_string(m_peer.pid) +
                  " observed_uid=" + std::to_string(m_peer.uid);
    m_gate.OwnerChanged();
    m_step = Step::INVALID;
    m_permission = false;
    m_observation.reset();
    m_admissibleObservation.reset();
    m_dispatchComplete = false;
    Cancel();
    if (m_transport)
      m_transport->LoseOwner();
  }
  static DBusHandlerResult Filter(DBusConnection*, DBusMessage* msg, void* data)
  {
    static_cast<MutterDisplayConfigDiscovery*>(data)->Signal(msg);
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
  void Signal(DBusMessage* msg)
  {
    if (Invalid() || dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL)
      return;
    if (dbus_message_has_sender(msg, DAEMON) && dbus_message_has_path(msg, DAEMON_PATH) &&
        dbus_message_is_signal(msg, DAEMON, "NameOwnerChanged"))
    {
      const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING,
                                &oldOwner, DBUS_TYPE_STRING, &newOwner, DBUS_TYPE_INVALID) &&
          std::string_view(name) == SERVICE)
        m_gate.OwnerChanged();
      return;
    }
    if (m_firstOwner.empty() || !dbus_message_has_sender(msg, m_firstOwner.c_str()) ||
        !dbus_message_has_path(msg, PATH))
      return;
    if (dbus_message_is_signal(msg, SERVICE, "MonitorsChanged"))
    {
      if (!dbus_message_has_signature(msg, "") ||
          m_monitorRevision == std::numeric_limits<std::uint64_t>::max())
        m_gate.OwnerChanged();
      else
        ++m_monitorRevision;
      m_observation.reset();
      m_admissibleObservation.reset();
    }
    else if (dbus_message_is_signal(msg, PROPERTIES, "PropertiesChanged"))
    {
      // Do not trust a signal payload as a permission grant. Re-read the
      // property on every matching interface notification (including invalidation).
      DBusMessageIter iter{};
      const char* iface = nullptr;
      if (!dbus_message_has_signature(msg, "sa{sv}as") ||
          !dbus_message_iter_init(msg, &iter))
      {
        m_gate.OwnerChanged();
        return;
      }
      dbus_message_iter_get_basic(&iter, &iface);
      if (std::string_view(iface) != SERVICE)
        return;
      if (m_permissionRevision == std::numeric_limits<std::uint64_t>::max())
      {
        m_gate.OwnerChanged();
        return;
      }
      ++m_permissionRevision;
      m_observation.reset();
      m_admissibleObservation.reset();
      m_permission = false;
      if (m_step == Step::READY || (m_step == Step::SNAPSHOT_READ && !m_pending))
        m_step = Step::PERMISSION_READ;
    }
  }

  void Send(Time now)
  {
    const char* method = nullptr;
    const char* arg = nullptr;
    switch (m_step)
    {
      case Step::OWNER_MATCH: method = "AddMatch"; arg = OWNER_MATCH; break;
      case Step::DISPLAY_MATCH: method = "AddMatch"; arg = DISPLAY_MATCH; break;
      case Step::FIRST_OWNER:
      case Step::FINAL_OWNER: method = "GetNameOwner"; arg = SERVICE; break;
      case Step::PID: method = "GetConnectionUnixProcessID"; arg = m_firstOwner.c_str(); break;
      case Step::UID: method = "GetConnectionUnixUser"; arg = m_firstOwner.c_str(); break;
      case Step::PERMISSION_READ: method = "Get"; arg = SERVICE; break;
      case Step::SNAPSHOT_READ: method = "GetCurrentState"; break;
      default: Fail("invalid send stage"); return;
    }
    const bool property = m_step == Step::PERMISSION_READ;
    const bool snapshot = m_step == Step::SNAPSHOT_READ;
    const bool service = property || snapshot;
    ApplyMessage message(dbus_message_new_method_call(
        service ? m_firstOwner.c_str() : DAEMON, service ? PATH : DAEMON_PATH,
        property ? PROPERTIES : snapshot ? SERVICE : DAEMON, method), dbus_message_unref);
    if (!message)
    {
      Fail("cannot allocate request");
      return;
    }
    dbus_message_set_auto_start(message.get(), false);
    const char* permission = PERMISSION;
    const bool encoded = snapshot || (property ?
        dbus_message_append_args(message.get(), DBUS_TYPE_STRING, &arg, DBUS_TYPE_STRING,
                                 &permission, DBUS_TYPE_INVALID) :
        dbus_message_append_args(message.get(), DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID));
    if (!encoded)
    {
      Fail("cannot encode request");
      return;
    }
    if (property)
      m_readPermissionRevision = m_permissionRevision;
    if (snapshot)
    {
      m_snapshotMonitorRevision = m_monitorRevision;
      m_snapshotPermissionRevision = m_permissionRevision;
      m_snapshotRequestedAt = now;
    }
    DBusPendingCall* pending = nullptr;
    const bool queued = dbus_connection_send_with_reply(m_bus.get(), message.get(), &pending, 2000);
    m_pending.reset(pending);
    m_serial = dbus_message_get_serial(message.get());
    m_deadline = now + std::chrono::seconds(2);
    if (!queued || !m_pending || !m_serial)
      Fail("cannot queue request");
  }

  void Complete(DBusMessage* reply, dbus_uint32_t serial)
  {
    const bool service = m_step == Step::PERMISSION_READ || m_step == Step::SNAPSHOT_READ;
    if (!reply || !serial || dbus_message_get_reply_serial(reply) != serial ||
        dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN ||
        !dbus_message_has_sender(reply, service ? m_firstOwner.c_str() : DAEMON))
    {
      Fail("invalid reply" + std::string(": ") + (reply && dbus_message_get_error_name(reply) ? dbus_message_get_error_name(reply) : "no D-Bus error name"));
      return;
    }
    switch (m_step)
    {
      case Step::OWNER_MATCH:
      case Step::DISPLAY_MATCH:
        if (!dbus_message_has_signature(reply, "")) { Fail("invalid match reply"); return; }
        m_step = m_step == Step::OWNER_MATCH ? Step::DISPLAY_MATCH : Step::FIRST_OWNER;
        return;
      case Step::FIRST_OWNER:
      case Step::FINAL_OWNER:
      {
        const char* name = nullptr;
        if (!dbus_message_has_signature(reply, "s") ||
            !dbus_message_get_args(reply, nullptr, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) ||
            !IsUniqueOwner(name)) { Fail("invalid unique owner reply"); return; }
        if (m_step == Step::FIRST_OWNER)
        {
          m_firstOwner = name;
          m_step = Step::PID;
          return;
        }
        if (m_firstOwner != name) { Fail("owner changed during discovery"); return; }
        if (m_readPermissionRevision != m_permissionRevision)
        {
          m_step = Step::PERMISSION_READ;
          return;
        }
        if (!m_gate.Current() && !m_gate.Qualify({m_busLifetime, m_waylandLifetime,
                                                 m_firstOwner, name, m_peer}))
        { Fail("association qualification failed"); return; }
        m_permission = m_observedPermission;
        m_step = Step::READY;
        return;
      }
      case Step::PID:
      case Step::UID:
      {
        dbus_uint32_t value{};
        if (!dbus_message_has_signature(reply, "u") ||
            !dbus_message_get_args(reply, nullptr, DBUS_TYPE_UINT32, &value, DBUS_TYPE_INVALID))
        { Fail("invalid credential reply"); return; }
        if (m_step == Step::PID) { m_peer.pid = value; m_step = Step::UID; }
        else
        {
          m_peer.uid = value;
          if (!m_expectedPeer || m_peer != *m_expectedPeer) { Fail("Wayland and D-Bus peer mismatch"); return; }
          m_step = Step::PERMISSION_READ;
        }
        return;
      }
      case Step::SNAPSHOT_READ:
      {
        if (!m_gate.Current()) { Fail("snapshot without qualified owner"); return; }
        // A permission notification while reading must go through the full
        // permission requalification path before another observation is admitted.
        if (m_snapshotPermissionRevision != m_permissionRevision)
        {
          m_step = Step::PERMISSION_READ;
          return;
        }
        m_step = Step::READY;
        if (m_snapshotMonitorRevision != m_monitorRevision)
          return;
        std::string error;
        auto state = DecodeCurrentState(reply, error);
        if (!state) { Fail("snapshot decoder rejected state" + std::string(": ") + error); return; }
        m_observation = Observation{*m_gate.Current(), std::move(*state), m_snapshotRequestedAt,
                                    m_monitorRevision, m_permissionRevision};
        return;
      }
      case Step::PERMISSION_READ:
      {
        DBusMessageIter outer{}, inner{};
        if (!dbus_message_has_signature(reply, "v") || !dbus_message_iter_init(reply, &outer))
        { Fail("invalid permission reply"); return; }
        dbus_message_iter_recurse(&outer, &inner);
        if (dbus_message_iter_get_arg_type(&inner) != DBUS_TYPE_BOOLEAN)
        { Fail("permission variant is not boolean"); return; }
        dbus_bool_t value{};
        dbus_message_iter_get_basic(&inner, &value);
        m_observedPermission = value;
        m_step = Step::FINAL_OWNER;
        return;
      }
      default: Fail("invalid completion stage"); return;
    }
  }

  PrivateBus m_bus;
  const std::uint64_t m_busLifetime;
  const std::uint64_t m_waylandLifetime;
  MutterAssociationGate m_gate;
  const std::optional<PeerCredentials> m_expectedPeer;
  Step m_step{Step::OWNER_MATCH};
  std::unique_ptr<DBusPendingCall, PendingDeleter> m_pending;
  dbus_uint32_t m_serial{};
  Time m_deadline{};
  std::string m_firstOwner;
  std::string m_failure;
  PeerCredentials m_peer;
  std::uint64_t m_permissionRevision{}, m_readPermissionRevision{}, m_monitorRevision{1};
  std::uint64_t m_snapshotMonitorRevision{}, m_snapshotPermissionRevision{};
  Time m_snapshotRequestedAt{};
  std::optional<Observation> m_observation;
  std::optional<Observation> m_admissibleObservation;
  bool m_filter{}, m_permission{}, m_observedPermission{}, m_dispatchComplete{};
  std::uint64_t m_admittedMonitorRevision{}, m_admittedPermissionRevision{};
  std::unique_ptr<MutterDisplayConfigTransport> m_transport;
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

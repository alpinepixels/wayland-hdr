/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigEncoder.h"
#include "MutterDisplayConfigTransactionOwner.h"

#include <memory>
#include <string_view>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// The caller supplies a dedicated, registered private connection. Connection
// setup and compositor/Wayland association belong to the backend, not this pump.
// Standalone transport owns its connection. Discovery can instead own the
// connection and dispatch both control and transaction replies in one queue.
// All calls are owner-thread only.
struct PrivateBusDeleter
{
  void operator()(DBusConnection* bus) const
  {
    if (bus)
    {
      dbus_connection_close(bus);
      dbus_connection_unref(bus);
    }
  }
};
using PrivateBus = std::unique_ptr<DBusConnection, PrivateBusDeleter>;

class MutterDisplayConfigDiscovery;

class MutterDisplayConfigTransport
{
public:
  using Owner = MutterDisplayConfigTransactionOwner;
  using Time = Owner::Time;

  MutterDisplayConfigTransport(PrivateBus bus, NativeOwnerIdentity identity)
    : m_ownedBus(std::move(bus)), m_bus(m_ownedBus.get()),
      m_identity(std::move(identity)), m_owner(m_identity)
  {
    Initialize();
  }
  ~MutterDisplayConfigTransport() { CancelPending(); }
  MutterDisplayConfigTransport(const MutterDisplayConfigTransport&) = delete;
  MutterDisplayConfigTransport& operator=(const MutterDisplayConfigTransport&) = delete;

  [[nodiscard]] Owner& Transaction() { return m_owner; }

  // 'qualifiedOwner' must be the current independently established service and
  // Wayland lifetime, not a cached desktop-name guess. Loss/replacement is
  // terminal for this object; a new backend lifetime needs a new transport.
  // Authorization must be evaluated by the caller in this owner pass.
  void Pump(Time now, const std::optional<NativeOwnerIdentity>& qualifiedOwner, bool authorized)
  {
    if (!m_ownedBus || !m_bus || !dbus_connection_read_write(m_bus, 0))
    {
      LoseOwner();
      return;
    }
    // Standalone mode only. In production discovery drains this same queue
    // before admitting any command, including the final possible-send step.
    for (unsigned int i = 0; i < 16 &&
         dbus_connection_get_dispatch_status(m_bus) == DBUS_DISPATCH_DATA_REMAINS; ++i)
    {
      if (dbus_connection_dispatch(m_bus) == DBUS_DISPATCH_NEED_MEMORY)
        break;
    }
    PumpDispatched(now, qualifiedOwner, authorized,
                   dbus_connection_get_dispatch_status(m_bus) == DBUS_DISPATCH_COMPLETE);
  }

private:
  friend class MutterDisplayConfigDiscovery;

  // Discovery owns this transport, and destroys it before closing its bus.
  // No borrowed connection is closed or independently dispatched here.
  MutterDisplayConfigTransport(DBusConnection* bus, NativeOwnerIdentity identity)
    : m_bus(bus), m_identity(std::move(identity)), m_owner(m_identity)
  {
    Initialize();
  }

  void Initialize()
  {
    if (m_bus)
      dbus_connection_set_exit_on_disconnect(m_bus, false);
    if (!m_bus || !dbus_connection_get_is_connected(m_bus) ||
        !dbus_bus_get_unique_name(m_bus) ||
        !dbus_validate_bus_name(m_identity.uniqueBusOwner.c_str(), nullptr) ||
        m_identity.uniqueBusOwner.find('\0') != std::string::npos)
      m_owner.OwnerLost();
  }

  void LoseOwner()
  {
    m_owner.OwnerLost();
    CancelPending();
  }

  void PumpDispatched(Time now, const std::optional<NativeOwnerIdentity>& qualifiedOwner,
                      bool authorized, bool dispatchComplete)
  {
    if (!qualifiedOwner || *qualifiedOwner != m_identity || !m_bus ||
        !dbus_connection_get_is_connected(m_bus))
    {
      LoseOwner();
      return;
    }
    m_owner.Tick(now);
    // A dispatch budget exhausted by queued signals is not a permission
    // decision. Do not consume a reply or send a command until drained.
    if (!dispatchComplete ||
        dbus_connection_get_dispatch_status(m_bus) != DBUS_DISPATCH_COMPLETE)
    {
      if (m_owner.State() != NativeTransactionState::PENDING)
        CancelPending();
      return;
    }
    if (!authorized)
      m_owner.Revoke();
    if (m_owner.State() != NativeTransactionState::PENDING)
    {
      CancelPending();
      return;
    }
    if (m_pending && !m_owner.IsDispatched(*m_command))
      CancelPending();
    if (m_pending)
    {
      if (!dbus_pending_call_get_completed(m_pending.get()))
        return;
      ApplyMessage reply(dbus_pending_call_steal_reply(m_pending.get()), dbus_message_unref);
      auto command = std::move(m_command);
      const auto serial = m_serial;
      CancelPending();
      Complete(*command, serial, reply.get(), now);
      // In particular, never submit APPLY in the same pass as processing the
      // fresh pre-apply observation. Require a new authorization evaluation.
      return;
    }
    if (auto command = m_owner.Take(now, authorized))
      Send(std::move(*command), now);
  }

  struct PendingDeleter
  {
    void operator()(DBusPendingCall* call) const { if (call) dbus_pending_call_unref(call); }
  };

  static bool IsRead(NativeCommandKind kind)
  {
    return kind == NativeCommandKind::READ || kind == NativeCommandKind::PREAPPLY_READ ||
           kind == NativeCommandKind::OBSERVE;
  }

  void CancelPending()
  {
    if (m_pending)
      dbus_pending_call_cancel(m_pending.get());
    m_pending.reset();
    m_command.reset();
    m_serial = 0;
  }

  void Send(NativeCommand command, Time now)
  {
    ApplyMessage message(nullptr, dbus_message_unref);
    std::string error = "command owner mismatch";
    if (command.owner == m_identity)
    {
      if (IsRead(command.kind))
      {
        error = "cannot allocate GetCurrentState message";
        message.reset(dbus_message_new_method_call(m_identity.uniqueBusOwner.c_str(),
            "/org/gnome/Mutter/DisplayConfig", "org.gnome.Mutter.DisplayConfig", "GetCurrentState"));
        if (message)
          dbus_message_set_auto_start(message.get(), false);
      }
      else if (command.plan)
      {
        message = EncodeApplyConfiguration(m_identity.uniqueBusOwner,
            command.kind == NativeCommandKind::VERIFY ? ApplyMethod::VERIFY : ApplyMethod::TEMPORARY,
            *command.plan, error);
      }
      else
        error = "missing prepared configuration";
    }
    if (!message)
    {
      m_owner.NotSent(command, now, std::move(error));
      return;
    }
    // Store the command before crossing the possible-send boundary. A successful
    // enqueue without a pending handle is not evidence of non-submission.
    m_command = std::make_unique<NativeCommand>(std::move(command));
    DBusPendingCall* pending = nullptr;
    const bool queued = dbus_connection_send_with_reply(m_bus, message.get(), &pending, 4000);
    m_pending.reset(pending);
    m_serial = dbus_message_get_serial(message.get());
    if (!queued || !m_pending || !m_serial)
    {
      // Conservative even on allocation failure: do not erase a possible apply.
      Complete(*m_command, m_serial, nullptr, now);
      CancelPending();
    }
  }

  // Audited Mutter 51.1 ApplyMonitorsConfig handler: these exact
  // AccessDenied errors return before the native apply call. InvalidArgs
  // is ALSO used after the native apply call, so it is never sufficient.
  // Unknown error names/text/signatures retain the conservative uncertainty.
  static bool IsPreMutationDenial(DBusMessage* reply)
  {
    if (!dbus_message_is_error(reply, DBUS_ERROR_ACCESS_DENIED) ||
        !dbus_message_has_signature(reply, "s"))
      return false;
    const char* message = nullptr;
    if (!dbus_message_get_args(reply, nullptr, DBUS_TYPE_STRING, &message, DBUS_TYPE_INVALID) ||
        !message)
      return false;
    const std::string_view text(message);
    return text == "The requested configuration is based on stale information" ||
           text == "Monitor configuration via D-Bus is disabled" ||
           text == "Invalid layout mode specified";
  }

  static std::string ReplyFailure(DBusMessage* reply, bool correlated)
  {
    if (!reply)
      return "no D-Bus reply or pending handle";
    // A bus-generated error (e.g. NoReply) need not come from the compositor.
    // Retain its diagnostic text, but never use it to establish native denial.
    std::string detail = correlated ? "" : "uncorrelated reply: ";
    if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR)
    {
      if (const char* name = dbus_message_get_error_name(reply))
        detail += name;
      const char* message = nullptr;
      if (dbus_message_has_signature(reply, "s") &&
          dbus_message_get_args(reply, nullptr, DBUS_TYPE_STRING, &message, DBUS_TYPE_INVALID) && message)
      {
        detail += ": ";
        detail += message;
      }
    }
    else
    {
      detail += "unexpected D-Bus reply signature: ";
      detail += dbus_message_get_signature(reply);
    }
    return detail;
  }

  void Complete(const NativeCommand& command, dbus_uint32_t serial, DBusMessage* reply, Time now)
  {
    const bool correlated = reply && serial && dbus_message_get_reply_serial(reply) == serial &&
        dbus_message_has_sender(reply, m_identity.uniqueBusOwner.c_str());
    const bool exact = correlated && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
    if (correlated && command.kind == NativeCommandKind::APPLY_TEMPORARY &&
        IsPreMutationDenial(reply))
    {
      m_owner.ApplyDenied(command, now, ReplyFailure(reply, correlated));
      return;
    }
    if (IsRead(command.kind))
    {
      std::string error;
      const auto snapshot = exact ? DecodeCurrentState(reply, error) : std::nullopt;
      if (snapshot)
        m_owner.SnapshotReply(command, *snapshot, now);
      else
        m_owner.ReadFailed(command, now, exact ? std::move(error) : ReplyFailure(reply, correlated));
    }
    else
    {
      const bool success = exact && dbus_message_has_signature(reply, "");
      m_owner.MethodReply(command, success, now, success ? std::string{} : ReplyFailure(reply, correlated));
    }
  }

  PrivateBus m_ownedBus;
  DBusConnection* const m_bus{};
  const NativeOwnerIdentity m_identity;
  Owner m_owner;
  std::unique_ptr<DBusPendingCall, PendingDeleter> m_pending;
  std::unique_ptr<NativeCommand> m_command;
  dbus_uint32_t m_serial{};
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

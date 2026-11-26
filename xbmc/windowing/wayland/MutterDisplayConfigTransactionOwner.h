/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigProjection.h"

#include <chrono>
#include <limits>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// A single instance is scoped to one externally qualified D-Bus/Wayland lifetime.
// All calls must be serialized on the application owner. The transport must bind
// replies to the exact command and unique sender, never merely to a method name.
struct NativeOwnerIdentity
{
  std::string uniqueBusOwner;
  std::uint64_t busLifetime{};
  std::uint64_t waylandLifetime{};
  bool operator==(const NativeOwnerIdentity&) const = default;
};

enum class NativeCommandKind { READ, VERIFY, PREAPPLY_READ, APPLY_TEMPORARY, OBSERVE };
struct NativeCommand
{
  NativeOwnerIdentity owner;
  std::uint64_t ticket{};
  std::uint64_t session{};
  NativeCommandKind kind{};
  std::optional<PreparedConfiguration> plan;
};

enum class NativeTransactionState { IDLE, PENDING, UNCERTAIN, FOREIGN_CHANGE, LOST };
enum class NativeTransactionResult
{
  NONE, NO_CHANGE, VERIFIED, REJECTED, APPLY_DENIED, REVOKED, TIMEOUT, UNPROVEN_MUTATION,
  FOREIGN_CHANGE, OWNER_LOST
};

class MutterDisplayConfigTransactionOwner
{
public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;

  explicit MutterDisplayConfigTransactionOwner(NativeOwnerIdentity owner) : m_owner(std::move(owner))
  {
    if (m_owner.uniqueBusOwner.size() < 2 || m_owner.uniqueBusOwner.front() != ':' ||
        !m_owner.busLifetime || !m_owner.waylandLifetime)
      m_state = NativeTransactionState::LOST;
  }
  MutterDisplayConfigTransactionOwner(const MutterDisplayConfigTransactionOwner&) = delete;
  MutterDisplayConfigTransactionOwner& operator=(const MutterDisplayConfigTransactionOwner&) = delete;

  [[nodiscard]] NativeTransactionState State() const { return m_state; }
  [[nodiscard]] NativeTransactionResult Result() const { return m_result; }
  [[nodiscard]] const NativeOwnerIdentity& Identity() const { return m_owner; }
  [[nodiscard]] bool HasBaseline() const { return m_applied.has_value(); }
  [[nodiscard]] bool OwnsDisplaySession(std::uint64_t session) const
  {
    return session && m_applied && m_session == session;
  }
  [[nodiscard]] bool MayHaveUnverifiedMutation() const { return m_mutationOutstanding; }
  [[nodiscard]] const std::optional<PreparedConfiguration>& Applied() const { return m_applied; }
  // Explicit application-session close, never a new session implicitly replacing
  // a retained baseline. Uncertain possible sends cannot be abandoned here.
  [[nodiscard]] bool ReleaseBaseline(std::uint64_t session)
  {
    if (!session || m_mutationOutstanding || m_state == NativeTransactionState::PENDING ||
        m_state == NativeTransactionState::UNCERTAIN ||
        (m_applied && m_session != session))
      return false;
    m_applied.reset();
    m_lastObserved.reset();
    m_session = 0;
    if (m_state != NativeTransactionState::LOST)
      Finish(NativeTransactionResult::NONE);
    return true;
  }
  // Correlated terminal observation, including a successful restoration. The
  // integration layer must still match the shared request and output authority.
  [[nodiscard]] const std::optional<Snapshot>& CompletedSnapshot() const
  {
    return m_completedSnapshot;
  }
  // Only a correlated, source-qualified pre-mutation denial supplies this
  // witness. It is the pre-apply baseline, NOT a fresh physical observation.
  [[nodiscard]] const std::optional<Snapshot>& DeniedBaseline() const { return m_deniedBaseline; }
  [[nodiscard]] Time DeniedAt() const { return m_deniedAt; }

  // Transport may discard a revoked or superseded pending reply without
  // touching the newer command or its deadline.
  [[nodiscard]] bool IsDispatched(const NativeCommand& command) const { return Matches(command); }

  [[nodiscard]] bool Begin(std::uint64_t session, NativeConfigurationChange request, Time now,
                           std::optional<Snapshot> admittedSnapshot = std::nullopt)
  {
    if (!CanBegin(session) || request.target.connector.empty() ||
        (m_applied && request.target != m_applied->target))
      return false;
    m_session = session;
    m_request = std::move(request);
    m_admittedSnapshot = std::move(admittedSnapshot);
    m_completedSnapshot.reset();
    m_deniedBaseline.reset();
    m_deniedAt = {};
    m_restore = false;
    m_result = NativeTransactionResult::NONE;
    return Queue(NativeCommandKind::READ, now);
  }

  [[nodiscard]] bool BeginRestore(std::uint64_t session, Time now,
                                  std::optional<Snapshot> admittedSnapshot = std::nullopt)
  {
    if (!CanBegin(session) || !m_applied)
      return false;
    m_session = session;
    m_restore = true;
    m_admittedSnapshot = std::move(admittedSnapshot);
    m_completedSnapshot.reset();
    m_deniedBaseline.reset();
    m_deniedAt = {};
    m_request.reset();
    m_result = NativeTransactionResult::NONE;
    return Queue(NativeCommandKind::READ, now);
  }

  // Taking APPLY is the irrevocable *possible send* boundary. If the transport
  // cannot prove no send occurred, all errors after this boundary are uncertain.
  // The caller revalidates the current shared authorization in this same pass.
  [[nodiscard]] std::optional<NativeCommand> Take(Time now, bool authorized)
  {
    Tick(now);
    if (m_state != NativeTransactionState::PENDING || !m_command || m_dispatched)
      return std::nullopt;
    if (!authorized && m_command->kind != NativeCommandKind::OBSERVE)
    {
      Finish(NativeTransactionResult::REVOKED);
      return std::nullopt;
    }
    m_dispatched = true;
    if (m_command->kind == NativeCommandKind::APPLY_TEMPORARY)
      m_mutationOutstanding = true;
    return m_command;
  }

  // Only transport-proven local non-submission may clear possible-send status.
  void NotSent(const NativeCommand& command, Time now)
  {
    Tick(now);
    if (!Matches(command))
      return;
    if (command.kind == NativeCommandKind::APPLY_TEMPORARY)
      m_mutationOutstanding = false;
    Fail(NativeTransactionResult::REJECTED);
  }

  // The transport must have proved a terminal server rejection before
  // native mutation. Do not use this for InvalidArgs, timeout or generic errors.
  void ApplyDenied(const NativeCommand& command, Time now)
  {
    Tick(now);
    if (!Matches(command) || command.kind != NativeCommandKind::APPLY_TEMPORARY ||
        !m_mutationOutstanding || !m_preparedFrom)
      return;
    m_deniedBaseline = m_preparedFrom;
    m_deniedAt = now;
    m_mutationOutstanding = false;
    Finish(NativeTransactionResult::APPLY_DENIED);
  }

  void MethodReply(const NativeCommand& command, bool success, Time now)
  {
    Tick(now);
    if (!Matches(command) || (command.kind != NativeCommandKind::VERIFY &&
                              command.kind != NativeCommandKind::APPLY_TEMPORARY))
      return;
    if (!success)
    {
      Fail(NativeTransactionResult::REJECTED);
      return;
    }
    (void)Queue(command.kind == NativeCommandKind::VERIFY ? NativeCommandKind::PREAPPLY_READ
                                                          : NativeCommandKind::OBSERVE, now);
  }

  void SnapshotReply(const NativeCommand& command, const Snapshot& state, Time now)
  {
    Tick(now);
    if (!Matches(command) || (command.kind != NativeCommandKind::READ &&
                              command.kind != NativeCommandKind::PREAPPLY_READ &&
                              command.kind != NativeCommandKind::OBSERVE))
      return;
    if (command.kind == NativeCommandKind::OBSERVE)
    {
      CompleteObservation(state);
      return;
    }
    if (command.kind == NativeCommandKind::PREAPPLY_READ)
    {
      if (!m_preparedFrom || state != *m_preparedFrom)
      {
        if (m_applied)
          Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
        else
          Finish(NativeTransactionResult::FOREIGN_CHANGE);
        return;
      }
      (void)Queue(NativeCommandKind::APPLY_TEMPORARY, now);
      return;
    }
    // Do not silently rebase an intent selected from an earlier shared observation.
    // Compare the whole native snapshot, including same-serial external changes.
    if (m_admittedSnapshot && state != *m_admittedSnapshot)
    {
      if (m_applied)
        Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
      else
        Finish(NativeTransactionResult::FOREIGN_CHANGE);
      return;
    }
    // An opaque server serial need not increase. Exact equality to our previous
    // verified snapshot is required for a new owned write or restoration.
    if (m_applied && (!m_lastObserved || state != *m_lastObserved))
    {
      Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
      return;
    }
    m_plan = m_restore ? PrepareNativeRestoration(state, *m_applied)
                       : PrepareNativeConfiguration(state, *m_request);
    if (!m_plan)
    {
      Finish(NativeTransactionResult::REJECTED);
      return;
    }
    if (SameConfiguration(m_plan->baseline, m_plan->desired))
    {
      m_completedSnapshot = state;
      Finish(NativeTransactionResult::NO_CHANGE);
      return;
    }
    // Construct an exact expected observation, retaining even the inactive
    // inventory and all unrelated mode facts. Normalization is not guessed.
    m_preparedFrom = state;
    m_expected = state;
    for (auto& monitor : m_expected->monitors)
    {
      if (monitor.identity != m_plan->target)
        continue;
      for (auto& mode : monitor.modes)
        mode.current = mode.id == m_plan->desiredMode.id;
      for (const auto& group : m_plan->desired.logicalMonitors)
        for (const auto& output : group.monitors)
          if (output.identity == m_plan->target)
            monitor.colorMode = output.colorMode;
    }
    (void)Queue(NativeCommandKind::VERIFY, now);
  }

  void ReadFailed(const NativeCommand& command, Time now)
  {
    Tick(now);
    if (Matches(command) && (command.kind == NativeCommandKind::READ ||
                             command.kind == NativeCommandKind::PREAPPLY_READ ||
                             command.kind == NativeCommandKind::OBSERVE))
      Fail(NativeTransactionResult::REJECTED);
  }

  // Never cancel cleanup observation after a possible mutation. Revocation only
  // closes pre-submission admission; a later restore needs its own authorization.
  void Revoke()
  {
    if (m_state == NativeTransactionState::PENDING && !m_mutationOutstanding)
      Finish(NativeTransactionResult::REVOKED);
  }

  void Tick(Time now)
  {
    if (m_state == NativeTransactionState::PENDING && now >= m_deadline)
      Fail(NativeTransactionResult::TIMEOUT);
  }

  void OwnerLost()
  {
    // Retain any baseline or uncertain mutation evidence for diagnostics. This
    // instance can never admit another request, even if the name is reacquired.
    Block(NativeTransactionState::LOST, NativeTransactionResult::OWNER_LOST);
  }

private:
  static constexpr auto PHASE_TIMEOUT = std::chrono::seconds(5);

  [[nodiscard]] bool CanBegin(std::uint64_t session) const
  {
    return session && m_state == NativeTransactionState::IDLE &&
           (!m_applied || session == m_session);
  }

  [[nodiscard]] bool Queue(NativeCommandKind kind, Time now)
  {
    if (m_ticket == std::numeric_limits<std::uint64_t>::max())
    {
      OwnerLost();
      return false;
    }
    m_state = NativeTransactionState::PENDING;
    m_command = NativeCommand{m_owner, ++m_ticket, m_session, kind,
        (kind == NativeCommandKind::VERIFY || kind == NativeCommandKind::APPLY_TEMPORARY)
            ? m_plan : std::nullopt};
    m_dispatched = false;
    m_deadline = now + PHASE_TIMEOUT;
    return true;
  }

  [[nodiscard]] bool Matches(const NativeCommand& command) const
  {
    return m_state == NativeTransactionState::PENDING && m_command && m_dispatched &&
           command.owner == m_owner && command.ticket == m_command->ticket &&
           command.session == m_command->session && command.kind == m_command->kind;
  }

  void CompleteObservation(const Snapshot& state)
  {
    if (!m_plan || !m_expected)
    {
      Fail(NativeTransactionResult::UNPROVEN_MUTATION);
      return;
    }
    auto expected = *m_expected;
    expected.serial = state.serial;
    const auto actual = ReconstructConfiguration(state);
    // Mutter 51.1 may rebuild the monitor configuration without bumping its
    // hardware inventory serial. Freshness is the correlated post-apply read.
    if (state != expected || !actual ||
        !SameConfiguration(*actual, m_plan->desired))
    {
      Fail(NativeTransactionResult::UNPROVEN_MUTATION);
      return;
    }
    if (!m_applied)
      m_applied = m_plan;
    else
    {
      m_applied->desired = m_plan->desired;
      m_applied->desiredMode = m_plan->desiredMode;
    }
    m_lastObserved = state;
    if (SameConfiguration(m_applied->baseline, m_applied->desired) &&
        SameModeIdentity(m_applied->originalMode, m_applied->desiredMode))
    {
      m_applied.reset();
      m_lastObserved.reset();
    }
    m_mutationOutstanding = false;
    m_completedSnapshot = state;
    Finish(NativeTransactionResult::VERIFIED);
  }

  void Fail(NativeTransactionResult result)
  {
    if (m_mutationOutstanding)
      Block(NativeTransactionState::UNCERTAIN, NativeTransactionResult::UNPROVEN_MUTATION);
    else
      Finish(result);
  }

  void Block(NativeTransactionState state, NativeTransactionResult result)
  {
    m_state = state;
    m_result = result;
    m_command.reset();
    m_dispatched = false;
  }

  void Finish(NativeTransactionResult result)
  {
    Block(NativeTransactionState::IDLE, result);
    m_plan.reset();
    m_expected.reset();
    m_preparedFrom.reset();
    m_admittedSnapshot.reset();
    m_request.reset();
  }

  const NativeOwnerIdentity m_owner;
  NativeTransactionState m_state{NativeTransactionState::IDLE};
  NativeTransactionResult m_result{NativeTransactionResult::NONE};
  std::uint64_t m_ticket{};
  std::uint64_t m_session{};
  bool m_restore{};
  bool m_dispatched{};
  bool m_mutationOutstanding{};
  Time m_deadline{};
  std::optional<NativeCommand> m_command;
  std::optional<NativeConfigurationChange> m_request;
  std::optional<PreparedConfiguration> m_plan;
  std::optional<PreparedConfiguration> m_applied;
  std::optional<Snapshot> m_expected;
  std::optional<Snapshot> m_preparedFrom;
  std::optional<Snapshot> m_lastObserved;
  std::optional<Snapshot> m_admittedSnapshot;
  std::optional<Snapshot> m_completedSnapshot;
  std::optional<Snapshot> m_deniedBaseline;
  Time m_deniedAt{};
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

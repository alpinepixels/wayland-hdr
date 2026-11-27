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

struct NativeTransactionFailure
{
  NativeCommandKind phase{};
  std::uint64_t ticket{};
  std::string reason;
  std::string detail;
};

// Preferred scale is a recommendation, not part of ApplyMonitorsConfig's
// active configuration. Keep the serial, identities, all supported scales,
// active scale, mode facts and all other catalogue properties exact.
[[nodiscard]] inline bool SameSnapshotExceptPreferredScale(const Snapshot& expected,
                                                           const Snapshot& actual)
{
  if (expected == actual)
    return true;
  if (expected.monitors.size() != actual.monitors.size())
    return false;
  auto normalized = actual;
  for (std::size_t i = 0; i < expected.monitors.size(); ++i)
  {
    if (expected.monitors[i].modes.size() != actual.monitors[i].modes.size())
      return false;
    for (std::size_t j = 0; j < expected.monitors[i].modes.size(); ++j)
    {
      if (!PositiveFinite(actual.monitors[i].modes[j].preferredScale))
        return false;
      normalized.monitors[i].modes[j].preferredScale = expected.monitors[i].modes[j].preferredScale;
    }
  }
  return normalized == expected;
}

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
  [[nodiscard]] const std::optional<NativeTransactionFailure>& Failure() const { return m_failure; }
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
  [[nodiscard]] Time CompletedAt() const { return m_completedAt; }
  [[nodiscard]] bool VerifiedForSession(std::uint64_t session) const
  {
    return session && session == m_session && m_state == NativeTransactionState::IDLE &&
           m_result == NativeTransactionResult::VERIFIED && !m_mutationOutstanding &&
           m_completedSnapshot && m_completedAt != Time{};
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
    m_completedAt = {};
    m_deniedBaseline.reset();
    m_deniedAt = {};
    m_restore = false;
    m_result = NativeTransactionResult::NONE;
    m_failure.reset();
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
    m_completedAt = {};
    m_deniedBaseline.reset();
    m_deniedAt = {};
    m_request.reset();
    m_result = NativeTransactionResult::NONE;
    m_failure.reset();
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
      RecordFailure("AUTHORIZATION_REVOKED");
      Finish(NativeTransactionResult::REVOKED);
      return std::nullopt;
    }
    m_dispatched = true;
    if (m_command->kind == NativeCommandKind::APPLY_TEMPORARY)
      m_mutationOutstanding = true;
    return m_command;
  }

  // Only transport-proven local non-submission may clear possible-send status.
  void NotSent(const NativeCommand& command, Time now, std::string detail = {})
  {
    Tick(now);
    if (!Matches(command))
      return;
    if (command.kind == NativeCommandKind::APPLY_TEMPORARY)
      m_mutationOutstanding = false;
    RecordFailure("LOCAL_NOT_SENT", std::move(detail));
    Fail(NativeTransactionResult::REJECTED);
  }

  // The transport must have proved a terminal server rejection before
  // native mutation. Do not use this for InvalidArgs, timeout or generic errors.
  void ApplyDenied(const NativeCommand& command, Time now, std::string detail = {})
  {
    Tick(now);
    if (!Matches(command) || command.kind != NativeCommandKind::APPLY_TEMPORARY ||
        !m_mutationOutstanding || !m_preparedFrom)
      return;
    RecordFailure("NATIVE_PRE_MUTATION_DENIAL", std::move(detail));
    m_deniedBaseline = m_preparedFrom;
    m_deniedAt = now;
    m_mutationOutstanding = false;
    Finish(NativeTransactionResult::APPLY_DENIED);
  }

  void MethodReply(const NativeCommand& command, bool success, Time now, std::string detail = {})
  {
    Tick(now);
    if (!Matches(command) || (command.kind != NativeCommandKind::VERIFY &&
                              command.kind != NativeCommandKind::APPLY_TEMPORARY))
      return;
    if (!success)
    {
      RecordFailure("NATIVE_METHOD_FAILED", std::move(detail));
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
      CompleteObservation(state, now);
      return;
    }
    if (command.kind == NativeCommandKind::PREAPPLY_READ)
    {
      if (!m_preparedFrom || !SameSnapshotExceptPreferredScale(*m_preparedFrom, state))
      {
        RecordFailure("PREAPPLY_SNAPSHOT_CHANGED", m_preparedFrom
                          ? DescribeSnapshotDifference(*m_preparedFrom, state) : "missing prepared snapshot");
        if (m_applied)
          Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
        else
          Finish(NativeTransactionResult::FOREIGN_CHANGE);
        return;
      }
      m_preparedFrom = state; // retain the actual pre-send observation
      (void)Queue(NativeCommandKind::APPLY_TEMPORARY, now);
      return;
    }
    // Do not silently rebase an intent selected from an earlier shared observation.
    // Compare all configuration and catalogue facts, including same-serial
    // external changes, except the non-configurable preferred-scale recommendation.
    if (m_admittedSnapshot && !SameSnapshotExceptPreferredScale(*m_admittedSnapshot, state))
    {
      RecordFailure("ADMITTED_SNAPSHOT_CHANGED", DescribeSnapshotDifference(*m_admittedSnapshot, state));
      if (m_applied)
        Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
      else
        Finish(NativeTransactionResult::FOREIGN_CHANGE);
      return;
    }
    // An opaque server serial need not increase. The previous verified snapshot
    // must match, except for a preferred-scale recommendation, before an owned write.
    if (m_applied && (!m_lastObserved || !SameSnapshotExceptPreferredScale(*m_lastObserved, state)))
    {
      RecordFailure("OWNED_SNAPSHOT_CHANGED", m_lastObserved
                        ? DescribeSnapshotDifference(*m_lastObserved, state) : "missing owned snapshot");
      Block(NativeTransactionState::FOREIGN_CHANGE, NativeTransactionResult::FOREIGN_CHANGE);
      return;
    }
    m_plan = m_restore ? PrepareNativeRestoration(state, *m_applied)
                       : PrepareNativeConfiguration(state, *m_request);
    if (!m_plan)
    {
      RecordFailure(m_restore ? "RESTORATION_PROJECTION_REJECTED" : "CONFIGURATION_PROJECTION_REJECTED");
      Finish(NativeTransactionResult::REJECTED);
      return;
    }
    if (SameConfiguration(m_plan->baseline, m_plan->desired))
    {
      m_completedSnapshot = state;
      Finish(NativeTransactionResult::NO_CHANGE);
      return;
    }
    // Predict the configurable state and selected physical mode identities.
    // The observed catalogue is independently validated after the possible send.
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

  void ReadFailed(const NativeCommand& command, Time now, std::string detail = {})
  {
    Tick(now);
    if (Matches(command) && (command.kind == NativeCommandKind::READ ||
                             command.kind == NativeCommandKind::PREAPPLY_READ ||
                             command.kind == NativeCommandKind::OBSERVE))
    {
      RecordFailure("NATIVE_READ_FAILED", std::move(detail));
      Fail(NativeTransactionResult::REJECTED);
    }
  }

  // Never cancel cleanup observation after a possible mutation. Revocation only
  // closes pre-submission admission; a later restore needs its own authorization.
  void Revoke()
  {
    if (m_state == NativeTransactionState::PENDING && !m_mutationOutstanding)
    {
      RecordFailure("AUTHORIZATION_REVOKED");
      Finish(NativeTransactionResult::REVOKED);
    }
  }

  void Tick(Time now)
  {
    if (m_state == NativeTransactionState::PENDING && now >= m_deadline)
    {
      RecordFailure("PHASE_TIMEOUT");
      Fail(NativeTransactionResult::TIMEOUT);
    }
  }

  void OwnerLost()
  {
    // Retain any baseline or uncertain mutation evidence for diagnostics. This
    // instance can never admit another request, even if the name is reacquired.
    RecordFailure("NATIVE_OWNER_LOST");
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

  void RecordFailure(std::string reason, std::string detail = {})
  {
    if (m_command)
      m_failure = NativeTransactionFailure{m_command->kind, m_command->ticket,
                                            std::move(reason), std::move(detail)};
  }

  // The full snapshot still gates all pre-submission and subsequent owned writes.
  // Name the first differing field rather than discarding the rejection evidence.
  [[nodiscard]] static std::string DescribeSnapshotDifference(const Snapshot& expected,
                                                               const Snapshot& actual)
  {
    if (expected.serial != actual.serial)
      return "serial expected=" + std::to_string(expected.serial) +
             " observed=" + std::to_string(actual.serial);
    if (expected.layoutMode != actual.layoutMode) return "layoutMode";
    if (expected.supportsChangingLayoutMode != actual.supportsChangingLayoutMode)
      return "supportsChangingLayoutMode";
    if (expected.globalScaleRequired != actual.globalScaleRequired) return "globalScaleRequired";
    if (expected.logicalMonitors.size() != actual.logicalMonitors.size())
      return "logicalMonitors.count";
    for (std::size_t i = 0; i < expected.logicalMonitors.size(); ++i)
    {
      const auto& a = expected.logicalMonitors[i];
      const auto& b = actual.logicalMonitors[i];
      const auto prefix = "logicalMonitors[" + std::to_string(i) + "].";
      if (a.monitors != b.monitors) return prefix + "members/order";
      if (a.x != b.x) return prefix + "x";
      if (a.y != b.y) return prefix + "y";
      if (a.scale != b.scale) return prefix + "scale";
      if (a.transform != b.transform) return prefix + "transform";
      if (a.primary != b.primary) return prefix + "primary";
    }
    if (expected.monitors.size() != actual.monitors.size()) return "monitors.count";
    for (std::size_t i = 0; i < expected.monitors.size(); ++i)
    {
      const auto& a = expected.monitors[i];
      const auto& b = actual.monitors[i];
      const auto prefix = a.identity.connector + ".";
      if (a.identity != b.identity) return prefix + "identity/order";
      if (a.underscanning != b.underscanning) return prefix + "underscanning";
      if (a.forLease != b.forLease) return prefix + "forLease";
      if (a.colorMode != b.colorMode) return prefix + "colorMode";
      if (a.rgbRange != b.rgbRange) return prefix + "rgbRange";
      if (a.supportedColorModes != b.supportedColorModes) return prefix + "supportedColorModes";
      if (a.modes.size() != b.modes.size()) return prefix + "modes.count";
      for (std::size_t j = 0; j < a.modes.size(); ++j)
      {
        const auto& x = a.modes[j];
        const auto& y = b.modes[j];
        const auto mode = prefix + "mode[" + x.id + "].";
        if (x.id != y.id) return mode + "id/order";
        if (x.width != y.width) return mode + "width";
        if (x.height != y.height) return mode + "height";
        if (x.refreshHz != y.refreshHz) return mode + "refreshHz";
        if (x.interlaced != y.interlaced) return mode + "interlaced";
        if (x.variableRefresh != y.variableRefresh) return mode + "variableRefresh";
        if (x.current != y.current) return mode + "current";
        if (x.preferred != y.preferred) return mode + "preferred";
        if (x.preferredScale != y.preferredScale) return mode + "preferredScale";
        if (x.supportedScales != y.supportedScales) return mode + "supportedScales";
      }
    }
    return "no difference";
  }

  // Only the correlated post-apply read may introduce a refreshed capability
  // inventory. Keep all monitor identities, configurable properties (including
  // inactive outputs), layout and selected physical mode facts invariant.
  // Never infer a selected mode from its ID alone. ReconstructConfiguration
  // independently validates the observed active modes, scales and colours.
  [[nodiscard]] static std::optional<std::string> VerifyAppliedObservation(
      const Snapshot& expected, const Snapshot& actual)
  {
    if (expected.layoutMode != actual.layoutMode ||
        expected.supportsChangingLayoutMode != actual.supportsChangingLayoutMode ||
        expected.globalScaleRequired != actual.globalScaleRequired ||
        expected.logicalMonitors != actual.logicalMonitors)
      return "layout: " + DescribeSnapshotDifference(expected, actual);
    if (expected.monitors.size() != actual.monitors.size()) return "monitors.count";
    for (const auto& a : expected.monitors)
    {
      const auto prefix = a.identity.connector + ".";
      const auto found = std::find_if(actual.monitors.begin(), actual.monitors.end(),
                                     [&](const Monitor& m) { return m.identity == a.identity; });
      if (found == actual.monitors.end()) return prefix + "identity";
      const auto& b = *found;
      if (a.underscanning != b.underscanning) return prefix + "underscanning";
      if (a.forLease != b.forLease) return prefix + "forLease";
      if (a.colorMode != b.colorMode) return prefix + "colorMode";
      if (a.rgbRange != b.rgbRange) return prefix + "rgbRange";
      if (b.supportedColorModes &&
          std::any_of(b.supportedColorModes->begin(), b.supportedColorModes->end(),
                      [](auto color) { return color > 2; }))
        return prefix + "unknown supportedColorModes";
      const auto current = [](const Mode& mode) { return mode.current; };
      if (std::count_if(a.modes.begin(), a.modes.end(), current) !=
          std::count_if(b.modes.begin(), b.modes.end(), current))
        return prefix + "current mode count";
      for (const auto& mode : a.modes)
      {
        if (!mode.current) continue;
        const auto observed = std::find_if(b.modes.begin(), b.modes.end(),
            [&](const Mode& m) { return m.current && SameModeIdentity(mode, m); });
        if (observed == b.modes.end()) return prefix + "current mode identity[" + mode.id + "]";
      }
    }
    return std::nullopt;
  }

  void CompleteObservation(const Snapshot& state, Time now)
  {
    if (!m_plan || !m_expected)
    {
      RecordFailure("MISSING_EXPECTED_OBSERVATION");
      Fail(NativeTransactionResult::UNPROVEN_MUTATION);
      return;
    }
    auto expected = *m_expected;
    expected.serial = state.serial;
    const auto actual = ReconstructConfiguration(state);
    // Mutter 51.1 may rebuild the monitor configuration without bumping its
    // hardware inventory serial. Freshness is the correlated post-apply read.
    auto mismatch = VerifyAppliedObservation(expected, state);
    if (!actual && !mismatch)
      mismatch = "observed configuration cannot be reconstructed: " +
                 DescribeSnapshotDifference(expected, state);
    if (actual && !SameConfiguration(*actual, m_plan->desired) && !mismatch)
      mismatch = "configurable state differs: " + DescribeSnapshotDifference(expected, state);
    if (mismatch)
    {
      RecordFailure("POSTAPPLY_SNAPSHOT_MISMATCH", *mismatch);
      Fail(NativeTransactionResult::UNPROVEN_MUTATION);
      return;
    }
    // Keep the original session baseline, but require the newly observed
    // inventory to still support its exact restoration before granting ownership.
    auto applied = m_applied.value_or(*m_plan);
    applied.desired = m_plan->desired;
    applied.desiredMode = m_plan->desiredMode;
    const bool restored = SameConfiguration(applied.baseline, applied.desired) &&
                          SameModeIdentity(applied.originalMode, applied.desiredMode);
    if (!restored && !PrepareNativeRestoration(state, applied))
    {
      RecordFailure("POSTAPPLY_SNAPSHOT_MISMATCH", "original session baseline no longer restorable: " +
                    DescribeSnapshotDifference(expected, state));
      Fail(NativeTransactionResult::UNPROVEN_MUTATION);
      return;
    }
    m_applied = std::move(applied);
    m_lastObserved = state;
    if (SameConfiguration(m_applied->baseline, m_applied->desired) &&
        SameModeIdentity(m_applied->originalMode, m_applied->desiredMode))
    {
      m_applied.reset();
      m_lastObserved.reset();
    }
    m_mutationOutstanding = false;
    m_completedSnapshot = state;
    m_completedAt = now;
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
  std::optional<NativeTransactionFailure> m_failure;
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
  Time m_deniedAt{}, m_completedAt{};
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

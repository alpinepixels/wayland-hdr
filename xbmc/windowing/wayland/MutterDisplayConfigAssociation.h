/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigTransactionOwner.h"

#include <sys/socket.h>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
struct PeerCredentials
{
  std::uint32_t pid{};
  std::uint32_t uid{};
  bool operator==(const PeerCredentials&) const = default;
};

// The descriptor must come from Kodi's actual connected wl_display, not a
// second connection to a socket chosen from environment variables.
[[nodiscard]] inline std::optional<PeerCredentials> ReadWaylandPeer(int fd)
{
  sockaddr_storage address{};
  socklen_t addressSize = sizeof(address);
  if (getpeername(fd, reinterpret_cast<sockaddr*>(&address), &addressSize) != 0 ||
      address.ss_family != AF_UNIX)
    return std::nullopt;
  struct ucred credentials{};
  socklen_t size = sizeof(credentials);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 ||
      size != sizeof(credentials) || credentials.pid <= 0 ||
      credentials.uid == static_cast<uid_t>(-1))
    return std::nullopt;
  return PeerCredentials{static_cast<std::uint32_t>(credentials.pid),
                         static_cast<std::uint32_t>(credentials.uid)};
}

[[nodiscard]] inline bool IsUniqueOwner(const std::string& name)
{
  if (name.size() < 4 || name.size() > 255 || name.front() != ':')
    return false;
  bool element = false;
  bool dot = false;
  for (std::size_t i = 1; i < name.size(); ++i)
  {
    const char c = name[i];
    if (c == '.')
    {
      if (!element)
        return false;
      dot = true;
      element = false;
    }
    else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '_' || c == '-')
      element = true;
    else
      return false;
  }
  return dot && element;
}

// Discovery must subscribe to NameOwnerChanged before its first GetNameOwner.
// The D-Bus credentials must be obtained for that exact unique owner from the
// bus daemon; the final name lookup must be correlated to the same attempt.
// This structure is evidence supplied by discovery, not a discovery mechanism.
struct ServiceAssociationProof
{
  std::uint64_t busLifetime{};
  std::uint64_t waylandLifetime{};
  std::string firstOwner;
  std::string finalOwner;
  PeerCredentials servicePeer;
};

// One gate per bus/Wayland lifetime. Any relevant owner change is terminal,
// including a loss followed by reacquisition of the same unique name. The
// caller must discard the old transport and use a fresh bus lifetime to retry.
class MutterAssociationGate
{
public:
  MutterAssociationGate(std::uint64_t busLifetime,
                        std::uint64_t waylandLifetime,
                        std::optional<PeerCredentials> waylandPeer,
                        bool kwinNativePresent)
    : m_busLifetime(busLifetime),
      m_waylandLifetime(waylandLifetime),
      m_waylandPeer(waylandPeer),
      m_invalid(!busLifetime || !waylandLifetime || !waylandPeer ||
                !waylandPeer->pid || kwinNativePresent)
  {
  }

  MutterAssociationGate(const MutterAssociationGate&) = delete;
  MutterAssociationGate& operator=(const MutterAssociationGate&) = delete;

  [[nodiscard]] bool Qualify(const ServiceAssociationProof& proof)
  {
    if (m_invalid || m_identity)
      return false;
    if (proof.busLifetime != m_busLifetime || proof.waylandLifetime != m_waylandLifetime ||
        !IsUniqueOwner(proof.firstOwner) || proof.firstOwner != proof.finalOwner ||
        proof.servicePeer != *m_waylandPeer)
    {
      Invalidate();
      return false;
    }
    m_identity = NativeOwnerIdentity{proof.firstOwner, m_busLifetime, m_waylandLifetime};
    return true;
  }

  // The caller must only forward a correlated signal for the DisplayConfig
  // well-known name, or terminal connection loss. Never infer permission from
  // desktop names, installed packages, or the mere existence of a bus name.
  void OwnerChanged() { Invalidate(); }

  void ObserveEnvironment(std::uint64_t busLifetime,
                          std::uint64_t waylandLifetime,
                          std::optional<PeerCredentials> peer,
                          bool kwinNativePresent)
  {
    if (busLifetime != m_busLifetime || waylandLifetime != m_waylandLifetime ||
        peer != m_waylandPeer || kwinNativePresent)
      Invalidate();
  }

  [[nodiscard]] const std::optional<NativeOwnerIdentity>& Current() const { return m_identity; }
  [[nodiscard]] bool Invalid() const { return m_invalid; }

private:
  void Invalidate()
  {
    m_invalid = true;
    m_identity.reset();
  }

  const std::uint64_t m_busLifetime;
  const std::uint64_t m_waylandLifetime;
  const std::optional<PeerCredentials> m_waylandPeer;
  bool m_invalid;
  std::optional<NativeOwnerIdentity> m_identity;
};

// This evidence must be produced from completed wl_output events associated
// with the current surface, not a user-facing display label. The generation
// must change on removal/recreation and changes of surface-output association.
struct WaylandOutputEvidence
{
  std::uint64_t waylandLifetime{};
  std::uint64_t associationGeneration{};
  std::uint32_t globalName{};
  std::string connector;
  bool operator==(const WaylandOutputEvidence&) const = default;
};

// Stable surface/output association. Mode and colour publications do not
// change this identity; an ambiguous/absent selection or surface replacement does.
// Serialize calls at the caller's event-to-application publication boundary.
class WaylandOutputAssociationTracker
{
public:
  explicit WaylandOutputAssociationTracker(std::uint64_t lifetime) : m_lifetime(lifetime) {}

  void SetSurface(std::uint64_t surface)
  {
    if (surface != m_surface)
    {
      m_surface = surface;
      m_current.reset();
      m_suspended.reset();
    }
  }
  // Only a submitted native transaction may suspend a zero-entered-output
  // association. No current evidence is exposed during the gap. Registry
  // removal, ambiguity, a different output or surface replacement revokes it.
  void Suspend()
  {
    if (m_current)
      m_suspended = std::move(m_current);
    m_current.reset();
  }
  void DiscardSuspended() { m_suspended.reset(); }
  void Observe(std::uint32_t global, const std::string& connector)
  {
    if (!m_lifetime || !m_surface || !global || connector.empty())
    {
      m_current.reset();
      m_suspended.reset();
      return;
    }
    if (m_suspended && m_suspended->globalName == global &&
        m_suspended->connector == connector)
    {
      m_current = std::move(m_suspended);
      m_suspended.reset();
      return;
    }
    m_suspended.reset();
    if (m_current && m_current->globalName == global && m_current->connector == connector)
      return;
    m_current.reset();
    if (m_generation == std::numeric_limits<std::uint64_t>::max())
      return;
    m_current = WaylandOutputEvidence{m_lifetime, ++m_generation, global, connector};
  }
  void Remove(std::uint32_t global)
  {
    if (m_current && m_current->globalName == global)
      m_current.reset();
    if (m_suspended && m_suspended->globalName == global)
      m_suspended.reset();
  }
  [[nodiscard]] std::uint64_t Surface() const { return m_surface; }
  [[nodiscard]] const std::optional<WaylandOutputEvidence>& Current() const { return m_current; }

private:
  const std::uint64_t m_lifetime;
  std::uint64_t m_surface{}, m_generation{};
  std::optional<WaylandOutputEvidence> m_current, m_suspended;
};

struct QualifiedMonitorAssociation
{
  NativeOwnerIdentity owner;
  WaylandOutputEvidence output;
  MonitorIdentity monitor;
  bool operator==(const QualifiedMonitorAssociation&) const = default;
};

// Require a complete reconstructable native snapshot for the already
// associated service. Mirrored targets are not independently adaptable.
// Connector matching alone grants no physical mutation or presentation authority.
[[nodiscard]] inline std::optional<QualifiedMonitorAssociation> AssociateMonitor(
    const MutterAssociationGate& gate,
    const NativeOwnerIdentity& snapshotOwner,
    const WaylandOutputEvidence& output,
    const Snapshot& snapshot)
{
  if (!gate.Current() || *gate.Current() != snapshotOwner ||
      output.waylandLifetime != snapshotOwner.waylandLifetime ||
      !output.associationGeneration || !output.globalName || output.connector.empty())
    return std::nullopt;

  const auto configuration = ReconstructConfiguration(snapshot);
  if (!configuration)
    return std::nullopt;

  for (const auto& logical : configuration->logicalMonitors)
  {
    for (const auto& monitor : logical.monitors)
    {
      if (monitor.identity.connector != output.connector)
        continue;
      if (logical.monitors.size() != 1)
        return std::nullopt;
      return QualifiedMonitorAssociation{snapshotOwner, output, monitor.identity};
    }
  }
  return std::nullopt;
}
// Read-only physical colour evidence does not require reconstructing every monitor's
// writable configuration. The caller must supply the exact correlated read and
// current surface/output evidence. This grants no native configuration authority.
[[nodiscard]] inline std::optional<bool> ObservePhysicalHdr(
    const MutterAssociationGate& gate,
    const NativeOwnerIdentity& snapshotOwner,
    const WaylandOutputEvidence& output,
    const Snapshot& snapshot,
    std::int32_t width, std::int32_t height, std::int32_t refreshMilliHz)
{
  if (!gate.Current() || *gate.Current() != snapshotOwner ||
      output.waylandLifetime != snapshotOwner.waylandLifetime ||
      !output.associationGeneration || !output.globalName || output.connector.empty() ||
      width <= 0 || height <= 0 || refreshMilliHz <= 0)
    return std::nullopt;

  const Monitor* monitor = nullptr;
  for (const auto& candidate : snapshot.monitors)
  {
    if (candidate.identity.connector != output.connector)
      continue;
    if (monitor)
      return std::nullopt;
    monitor = &candidate;
  }
  if (!monitor || monitor->forLease != std::optional<bool>{false} ||
      !monitor->colorMode || *monitor->colorMode > 2)
    return std::nullopt;
  if (monitor->supportedColorModes &&
      std::find(monitor->supportedColorModes->begin(), monitor->supportedColorModes->end(),
                *monitor->colorMode) == monitor->supportedColorModes->end())
    return std::nullopt;

  // An independently associated active monitor, not an inactive or mirrored output.
  bool active = false;
  for (const auto& logical : snapshot.logicalMonitors)
    for (const auto& identity : logical.monitors)
    {
      if (identity.connector != output.connector)
        continue;
      if (active || logical.monitors.size() != 1 || identity != monitor->identity)
        return std::nullopt;
      active = true;
    }
  if (!active)
    return std::nullopt;

  const Mode* current = nullptr;
  for (const auto& mode : monitor->modes)
  {
    if (!mode.current)
      continue;
    if (current)
      return std::nullopt;
    current = &mode;
  }
  if (!current || current->width != width || current->height != height ||
      !PositiveFinite(current->refreshHz) ||
      current->refreshHz * 1000.0 > std::numeric_limits<std::int32_t>::max())
    return std::nullopt;
  const auto difference = std::llround(current->refreshHz * 1000.0) - refreshMilliHz;
  if (difference < -1 || difference > 1)
    return std::nullopt;
  return *monitor->colorMode == static_cast<std::uint32_t>(NativeColorMode::BT2100_HDR);
}
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

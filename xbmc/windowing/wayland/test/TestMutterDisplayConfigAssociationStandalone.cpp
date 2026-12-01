/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigAssociation.h"

#include <cstdlib>
#include <iostream>
#include <unistd.h>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;
namespace
{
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
const PeerCredentials peer{1234, 1000};
const ServiceAssociationProof proof{1, 2, ":1.42", ":1.42", peer};
const WaylandOutputEvidence output{2, 3, 4, "HDMI-1"};

Monitor MakeMonitor(const std::string& connector, const std::string& serial)
{
  Monitor monitor;
  monitor.identity = {connector, "TCL", "C845", serial};
  monitor.modes.push_back({"mode", 3840, 2160, 144.0, 1.0, {1.0},
                           true, true, false, false});
  monitor.forLease = false;
  monitor.colorMode = 0;
  monitor.supportedColorModes = std::vector<std::uint32_t>{0, 1, 2};
  monitor.rgbRange = 2;
  return monitor;
}
Snapshot MakeSnapshot()
{
  Snapshot state;
  state.serial = 42;
  state.monitors = {MakeMonitor("HDMI-1", "123"), MakeMonitor("HDMI-2", "456")};
  state.logicalMonitors = {{0, 0, 1.0, 0, true, {state.monitors[0].identity}},
                           {3840, 0, 1.0, 0, false, {state.monitors[1].identity}}};
  return state;
}
}
int main()
{
  Check(IsUniqueOwner(":1.42"), "valid unique name");
  Check(IsUniqueOwner(":a-b._9"), "valid unique name elements");
  for (const auto& name : {"", "org.gnome.Mutter.DisplayConfig", ":1", ":.1",
                           ":1.", ":1..2", ":1/2.3", ":1.2 "})
    Check(!IsUniqueOwner(name), "invalid unique name");
  Check(!IsUniqueOwner(std::string(":1.") + std::string(253, 'a')), "too long");
  Check(!IsUniqueOwner(std::string(":1.2\0x", 6)), "embedded nul");

  Check(!ReadWaylandPeer(-1), "invalid descriptor");
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  Check(fd >= 0, "create unconnected socket");
  Check(!ReadWaylandPeer(fd), "unconnected descriptor rejected");
  close(fd);
  int pair[2]{};
  Check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "create socket pair");
  Check(ReadWaylandPeer(pair[0]) == PeerCredentials{static_cast<std::uint32_t>(getpid()),
                                                    static_cast<std::uint32_t>(getuid())},
        "real kernel peer credentials");
  close(pair[0]);
  close(pair[1]);

  MutterAssociationGate gate(1, 2, peer, false);
  Check(!gate.Current(), "no authority before proof");
  Check(gate.Qualify(proof), "same process, same unique owner");
  Check(gate.Current() == NativeOwnerIdentity{":1.42", 1, 2}, "exact native identity");
  Check(!gate.Qualify(proof) && gate.Current().has_value(), "no replacement by duplicate");
  gate.ObserveEnvironment(1, 2, peer, false);
  Check(gate.Current().has_value(), "unchanged environment");

  for (int fault = 0; fault < 6; ++fault)
  {
    MutterAssociationGate bad(1, 2, peer, false);
    auto p = proof;
    switch (fault)
    {
      case 0: p.servicePeer.pid++; break;
      case 1: p.servicePeer.uid++; break;
      case 2: p.finalOwner = ":1.43"; break;
      case 3: p.busLifetime++; break;
      case 4: p.waylandLifetime++; break;
      case 5: p.firstOwner = p.finalOwner = "org.gnome.Mutter.DisplayConfig"; break;
    }
    Check(!bad.Qualify(p) && bad.Invalid() && !bad.Current(), "mismatched proof fails closed");
    Check(!bad.Qualify(proof), "failed lifetime cannot be recycled");
  }
  MutterAssociationGate absent(1, 2, std::nullopt, false);
  Check(!absent.Qualify(proof), "missing peer");
  MutterAssociationGate zero(1, 2, PeerCredentials{0, 1000}, false);
  Check(!zero.Qualify(proof), "missing pid");
  MutterAssociationGate noBus(0, 2, peer, false);
  Check(!noBus.Qualify(proof), "missing bus generation");
  MutterAssociationGate noWayland(1, 0, peer, false);
  Check(!noWayland.Qualify(proof), "missing Wayland generation");
  MutterAssociationGate kde(1, 2, peer, true);
  Check(!kde.Qualify(proof), "KWin route takes precedence");
  MutterAssociationGate raced(1, 2, peer, false);
  raced.OwnerChanged();
  Check(!raced.Qualify(proof), "name changed during discovery");

  auto state = MakeSnapshot();
  auto identity = *gate.Current();
  auto associated = AssociateMonitor(gate, identity, output, state);
  Check(associated && associated->monitor == state.monitors[0].identity, "exact connector");
  auto other = output;
  other.connector = "HDMI-2";
  Check(AssociateMonitor(gate, identity, other, state)->monitor == state.monitors[1].identity,
        "select second connector");
  other.connector = "TCL C845";
  Check(!AssociateMonitor(gate, identity, other, state), "display label is not connector");
  other.connector = "HDMI-";
  Check(!AssociateMonitor(gate, identity, other, state), "no prefix matching");
  other = output;
  other.waylandLifetime++;
  Check(!AssociateMonitor(gate, identity, other, state), "wrong Wayland lifetime");
  other = output;
  other.associationGeneration = 0;
  Check(!AssociateMonitor(gate, identity, other, state), "missing association generation");
  other = output;
  other.globalName = 0;
  Check(!AssociateMonitor(gate, identity, other, state), "missing registry identity");
  auto stale = identity;
  stale.busLifetime++;
  Check(!AssociateMonitor(gate, stale, output, state), "wrong snapshot service");
  auto changed = state;
  changed.monitors[0].identity.serial = "new";
  changed.logicalMonitors[0].monitors[0] = changed.monitors[0].identity;
  auto replacement = AssociateMonitor(gate, identity, output, changed);
  Check(replacement && replacement != associated, "replacement monitor is a different identity");
  other = output;
  other.associationGeneration++;
  Check(AssociateMonitor(gate, identity, other, state) != associated,
        "recreated surface/output association is different");
  changed = state;
  changed.logicalMonitors[0].monitors.push_back(changed.monitors[1].identity);
  changed.logicalMonitors.pop_back();
  Check(!AssociateMonitor(gate, identity, output, changed), "mirrored target");
  changed = state;
  changed.logicalMonitors.pop_back();
  other = output;
  other.connector = "HDMI-2";
  Check(!AssociateMonitor(gate, identity, other, changed), "inactive monitor");
  changed.monitors[1].forLease = true;
  Check(!AssociateMonitor(gate, identity, other, changed), "leased monitor");
  changed = state;
  changed.monitors[1].identity.connector = "HDMI-1";
  Check(!AssociateMonitor(gate, identity, output, changed), "duplicate connector");
  changed = state;
  changed.monitors[1].colorMode.reset();
  Check(!AssociateMonitor(gate, identity, output, changed), "unreconstructable unrelated monitor");

  const auto observe = [&](const Snapshot& s) {
    return ObservePhysicalHdr(gate, identity, output, s, 3840, 2160, 144000);
  };
  Check(observe(state) == std::optional<bool>{false}, "confirmed SDR is not unknown");
  auto mixed = state;
  mixed.monitors[0].colorMode = 1;
  mixed.monitors[0].modes[0].supportedScales.push_back(1.6666666269302368);
  mixed.monitors[1].modes[0].supportedScales.push_back(2.0);
  mixed.logicalMonitors[0].scale = 1.6666666269302368;
  mixed.logicalMonitors[1].scale = 2.0;
  mixed.logicalMonitors[1].x = 2304;
  mixed.monitors.push_back(MakeMonitor("HDMI-3", "789"));
  mixed.monitors[2].modes[0].supportedScales.push_back(2.0);
  mixed.logicalMonitors.push_back({4224, 0, 2.0, 0, false, {mixed.monitors[2].identity}});
  Check(AssociateMonitor(gate, identity, output, mixed).has_value(), "mixed-scale native association");
  Check(observe(mixed) == std::optional<bool>{true}, "mixed-scale physical HDR witness");
  changed = mixed;
  changed.monitors[2].colorMode.reset();
  Check(!AssociateMonitor(gate, identity, output, changed), "unrelated output prevents native write");
  Check(observe(changed) == std::optional<bool>{true}, "unrelated write qualification does not revoke HDR");
  changed = mixed;
  changed.monitors[0].modes[0].variableRefresh = true;
  Check(observe(changed) == std::optional<bool>{true}, "observed VRR mode is not a native write grant");
  changed = mixed;
  changed.monitors[0].colorMode.reset();
  Check(!observe(changed), "missing colour evidence remains unknown");
  changed = mixed;
  changed.monitors[0].colorMode = 9;
  Check(!observe(changed), "unknown colour enum is not SDR");
  changed = mixed;
  changed.monitors[0].supportedColorModes = std::vector<std::uint32_t>{0, 2};
  Check(!observe(changed), "contradictory colour observation rejected");
  changed = mixed;
  changed.monitors[0].forLease = true;
  Check(!observe(changed), "leased output rejected");
  changed = mixed;
  changed.logicalMonitors.erase(changed.logicalMonitors.begin());
  Check(!observe(changed), "inactive output rejected");
  changed = mixed;
  changed.logicalMonitors[0].monitors.push_back(changed.monitors[1].identity);
  Check(!observe(changed), "mirrored output rejected");
  changed = mixed;
  changed.monitors[1].identity.connector = "HDMI-1";
  Check(!observe(changed), "ambiguous connector rejected");
  changed = mixed;
  changed.monitors[0].modes.push_back(changed.monitors[0].modes[0]);
  Check(!observe(changed), "ambiguous current mode rejected");
  Check(!ObservePhysicalHdr(gate, identity, output, mixed, 1920, 1080, 144000),
        "wrong physical raster rejected");
  Check(!ObservePhysicalHdr(gate, identity, output, mixed, 3840, 2160, 120000),
        "wrong physical refresh rejected");
  Check(ObservePhysicalHdr(gate, identity, output, mixed, 3840, 2160, 143999) ==
        std::optional<bool>{true}, "native refresh rounding allowed");
  Check(!ObservePhysicalHdr(gate, stale, output, mixed, 3840, 2160, 144000),
        "stale native owner rejected");

  gate.OwnerChanged();
  Check(!observe(mixed), "owner loss revokes physical HDR witness");
  Check(gate.Invalid() && !gate.Current(), "name loss revokes authority");
  Check(!gate.Qualify(proof), "same unique name reacquisition cannot revive old lifetime");
  Check(!AssociateMonitor(gate, identity, output, state), "stale snapshot cannot revive authority");
  for (int fault = 0; fault < 5; ++fault)
  {
    MutterAssociationGate fresh(1, 2, peer, false);
    Check(fresh.Qualify(proof), "initial association");
    switch (fault)
    {
      case 0: fresh.ObserveEnvironment(2, 2, peer, false); break;
      case 1: fresh.ObserveEnvironment(1, 3, peer, false); break;
      case 2: fresh.ObserveEnvironment(1, 2, PeerCredentials{999, 1000}, false); break;
      case 3: fresh.ObserveEnvironment(1, 2, std::nullopt, false); break;
      case 4: fresh.ObserveEnvironment(1, 2, peer, true); break;
    }
    Check(fresh.Invalid() && !fresh.Current(), "environment loss invalidates");
  }
  WaylandOutputAssociationTracker tracker(2);
  tracker.Observe(7, "HDMI-1");
  Check(!tracker.Current(), "no surface no association");
  tracker.SetSurface(10);
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current().has_value(), "first association");
  const auto first = *tracker.Current();
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current() == first, "mode/colour update retains association");
  tracker.Remove(8);
  Check(tracker.Current() == first, "unrelated removal preserves association");
  tracker.Observe(0, "");
  Check(!tracker.Current(), "ambiguous or absent selection revokes association");
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > first.associationGeneration,
        "leave and re-enter between owner passes creates new association");
  const auto second = *tracker.Current();
  tracker.Remove(7);
  Check(!tracker.Current(), "selected output removal revokes association");
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > second.associationGeneration,
        "reused registry name cannot revive association");
  const auto third = *tracker.Current();
  tracker.SetSurface(11);
  Check(!tracker.Current(), "surface replacement revokes association");
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > third.associationGeneration,
        "new surface creates new association");
  const auto fourth = *tracker.Current();
  tracker.Observe(7, "DP-1");
  Check(tracker.Current()->associationGeneration > fourth.associationGeneration,
        "connector replacement changes association");
  tracker.SetSurface(0);
  Check(!tracker.Current(), "surface destruction revokes association");
  // Native submitted-transaction suspension preserves identity, but publishes
  // no evidence until the same still-live output is independently observed.
  tracker.SetSurface(20);
  tracker.Observe(7, "HDMI-1");
  const auto suspended = *tracker.Current();
  tracker.Suspend();
  Check(!tracker.Current(), "temporary absence has no current evidence");
  tracker.Suspend();
  tracker.Remove(8);
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current() == suspended, "same live output re-enters submitted transaction");
  tracker.Suspend();
  tracker.Remove(7);
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > suspended.associationGeneration,
        "registry removal while suspended revokes retained association");
  auto prior = *tracker.Current();
  tracker.Suspend();
  tracker.SetSurface(21);
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > prior.associationGeneration,
        "surface replacement while suspended revokes retained association");
  prior = *tracker.Current();
  tracker.Suspend();
  tracker.Observe(8, "HDMI-2");
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > prior.associationGeneration,
        "different output during gap revokes retained association");
  prior = *tracker.Current();
  tracker.Suspend();
  tracker.Observe(0, "");
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > prior.associationGeneration,
        "ambiguous association during gap revokes retained association");
  prior = *tracker.Current();
  tracker.Suspend();
  tracker.DiscardSuspended();
  tracker.Observe(7, "HDMI-1");
  Check(tracker.Current()->associationGeneration > prior.associationGeneration,
        "terminal transaction cannot revive suspended association");
  std::cout << "PASS: " << checks << " native compositor association checks\n";
}

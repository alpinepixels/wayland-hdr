/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterDisplayConfigTransactionOwner.h"

#include <cstdlib>
#include <iostream>

using namespace KODI::WINDOWING::WAYLAND::MUTTER;
using Owner = MutterDisplayConfigTransactionOwner;
using Kind = NativeCommandKind;
using State = NativeTransactionState;
using Result = NativeTransactionResult;

int main()
{
  unsigned int count = 0;
  auto check = [&](bool value, const char* message) {
    if (!value)
    {
      std::cerr << "FAIL: " << message << '\n';
      std::exit(1);
    }
    ++count;
  };
  const Owner::Time now{};
  const auto late = now + std::chrono::seconds(6);
  const NativeOwnerIdentity identity{":1.25", 2, 3};
  const MonitorIdentity tv{"HDMI-1", "TCL", "C845", "tv"};
  const MonitorIdentity avr{"HDMI-2", "DEN", "AVR", "avr"};
  const Mode fast{"fast", 3840, 2160, 144.0, 1.0, {1.0}, true, true, false, false};
  const Mode film{"film", 3840, 2160, 23.976, 1.0, {1.0}, false, false, false, false};
  const Mode mid{"mid", 3840, 2160, 120.0, 1.0, {1.0}, false, false, false, false};
  const Snapshot baseline{7,
      {{tv, {fast, film, mid}, false, false, 2, std::vector<std::uint32_t>{0, 1, 2}, 2},
       {avr, {fast}, true, false, 1, std::vector<std::uint32_t>{0, 1}, 3}},
      {{0, 0, 1.0, 0, true, {tv}}, {3840, 0, 1.0, 0, false, {avr}}}, 1, true, false};
  const NativeConfigurationChange request{tv, film.id, NativeColorMode::BT2100_HDR};
  auto hdr = baseline;
  hdr.serial = 8;
  hdr.monitors[0].modes[0].current = false;
  hdr.monitors[0].modes[1].current = true;
  hdr.monitors[0].colorMode = 1;
  auto hdr2 = hdr;
  hdr2.serial = 9;
  hdr2.monitors[0].modes[1].current = false;
  hdr2.monitors[0].modes[2].current = true;
  auto restored = baseline;
  restored.serial = 10;

  auto take = [&](Owner& o, Kind kind, bool authorized = true) {
    auto c = o.Take(now, authorized);
    check(c && c->kind == kind && c->owner == identity, "exact next command");
    check(!o.Take(now, true), "one dispatch per command");
    return *c;
  };
  auto prepare = [&](Owner& o, const Snapshot& state) {
    auto read = take(o, Kind::READ);
    o.SnapshotReply(read, state, now);
    return take(o, Kind::VERIFY);
  };
  auto submit = [&](Owner& o, const Snapshot& state) {
    auto verify = prepare(o, state);
    o.MethodReply(verify, true, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    o.SnapshotReply(fresh, state, now);
    return take(o, Kind::APPLY_TEMPORARY);
  };
  auto complete = [&](Owner& o, const NativeCommand& apply, const Snapshot& state) {
    check(o.MayHaveUnverifiedMutation(), "possible mutation retained");
    o.MethodReply(apply, true, now);
    auto observe = take(o, Kind::OBSERVE, false);
    o.SnapshotReply(observe, state, now);
    check(o.State() == State::IDLE && o.Result() == Result::VERIFIED &&
          !o.MayHaveUnverifiedMutation(), "exact fresh observation verifies mutation");
  };
  auto first = [&](Owner& o) {
    check(o.Begin(1, request, now), "begin session adaptation");
    auto apply = submit(o, baseline);
    check(!o.HasBaseline(), "no baseline ownership from mere send");
    complete(o, apply, hdr);
    check(o.HasBaseline(), "verified baseline retained");
  };

  {
    Owner o(identity);
    check(o.Begin(1, request, now, baseline), "begin admitted snapshot check");
    auto read = take(o, Kind::READ);
    auto foreign = baseline;
    ++foreign.serial;
    o.SnapshotReply(read, foreign, now);
    check(o.Result() == Result::FOREIGN_CHANGE && o.Failure() &&
          o.Failure()->phase == Kind::READ && o.Failure()->reason == "ADMITTED_SNAPSHOT_CHANGED",
          "record exact first-read failure without changing ownership");
    check(o.Begin(2, request, now, baseline) && !o.Failure(), "new request clears diagnostic");
    auto verify = prepare(o, baseline);
    o.MethodReply(verify, false, now, "native verify error");
    check(o.Result() == Result::REJECTED && o.Failure() && o.Failure()->phase == Kind::VERIFY &&
          o.Failure()->detail == "native verify error" && !o.MayHaveUnverifiedMutation(),
          "record VERIFY rejection before submission");
  }
  {
    Owner o(identity);
    first(o);
    check(!o.ReleaseBaseline(2) && o.OwnsDisplaySession(1), "wrong session cannot release baseline");
    check(o.ReleaseBaseline(1) && !o.HasBaseline(), "explicit no-restore session end releases baseline");
    check(o.Begin(2, request, now), "successor session admitted after explicit release");
    check(!o.ReleaseBaseline(2), "pending command cannot release baseline");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin uncertain release control");
    auto apply = submit(o, baseline);
    o.MethodReply(apply, false, now);
    check(o.State() == State::UNCERTAIN && !o.ReleaseBaseline(1),
          "uncertain possible send cannot be released");
  }
  {
    Owner o(identity);
    first(o);
    check(o.Identity() == identity && o.OwnsDisplaySession(1) &&
          !o.OwnsDisplaySession(2) && !o.OwnsDisplaySession(0),
          "exact native owner and display session identity");
    check(!o.Begin(2, request, now), "foreign session rejected");
    check(!o.Begin(1, {avr, film.id, {}}, now), "target change rejected");
    check(o.Begin(1, {tv, mid.id, {}}, now), "second adaptation");
    auto apply = submit(o, hdr);
    complete(o, apply, hdr2);
    check(o.Applied()->baseline.serial == baseline.serial &&
          o.Applied()->originalMode.id == fast.id && o.Applied()->desiredMode.id == mid.id,
          "original session baseline survives successive mutations");
    check(o.BeginRestore(1, now), "restore owned session");
    auto restore = submit(o, hdr2);
    check(restore.plan && restore.plan->desired.serial == hdr2.serial &&
          SameConfiguration(restore.plan->desired, *ReconstructConfiguration(baseline)),
          "exact restoration with fresh serial");
    complete(o, restore, restored);
    check(!o.HasBaseline() && !o.OwnsDisplaySession(1),
          "verified restoration releases baseline and session ownership");
    check(!o.BeginRestore(1, now), "cannot restore twice");
    check(o.Begin(2, request, now), "new session admitted after restoration");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin before stale reply");
    auto read = take(o, Kind::READ);
    auto stale = read;
    ++stale.ticket;
    o.SnapshotReply(stale, baseline, now);
    stale = read;
    ++stale.owner.waylandLifetime;
    o.SnapshotReply(stale, baseline, now);
    stale = read;
    stale.owner.uniqueBusOwner = ":1.26";
    o.SnapshotReply(stale, baseline, now);
    stale = read;
    ++stale.session;
    o.SnapshotReply(stale, baseline, now);
    check(!o.Take(now, true), "stale and foreign replies cannot advance");
    o.SnapshotReply(read, baseline, now);
    auto verify = take(o, Kind::VERIFY);
    o.MethodReply(verify, true, now);
    o.SnapshotReply(read, baseline, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    o.SnapshotReply(fresh, baseline, now);
    check(!o.Take(now, false) && o.Result() == Result::REVOKED && !o.HasBaseline(),
          "authorization revoked before apply");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin verify rejection");
    auto verify = prepare(o, baseline);
    o.MethodReply(verify, false, now);
    check(o.State() == State::IDLE && o.Result() == Result::REJECTED &&
          !o.MayHaveUnverifiedMutation(), "verify failure never mutates");
    check(o.Begin(1, request, now), "begin read timeout");
    auto read = take(o, Kind::READ);
    o.Tick(late);
    o.SnapshotReply(read, baseline, late);
    check(o.State() == State::IDLE && o.Result() == Result::TIMEOUT, "late read ignored");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin apply timeout");
    auto apply = submit(o, baseline);
    o.Tick(late);
    o.MethodReply(apply, true, late);
    check(o.State() == State::UNCERTAIN && o.MayHaveUnverifiedMutation() &&
          !o.Begin(1, request, late) && !o.BeginRestore(1, late), "timeout quarantines possible send");
    o.OwnerLost();
    check(o.State() == State::LOST && o.MayHaveUnverifiedMutation(), "owner loss retains uncertainty");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin not sent");
    auto apply = submit(o, baseline);
    o.NotSent(apply, now);
    check(o.State() == State::IDLE && !o.MayHaveUnverifiedMutation(), "proved local failure safe");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin failed apply reply");
    auto apply = submit(o, baseline);
    o.MethodReply(apply, false, now);
    check(o.State() == State::UNCERTAIN && !o.HasBaseline(), "apply error is not verified rollback");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin conclusive denial");
    auto apply = submit(o, baseline);
    auto stale = apply;
    ++stale.ticket;
    o.ApplyDenied(stale, now);
    check(o.State() == State::PENDING && o.MayHaveUnverifiedMutation(),
          "foreign denial cannot release possible send");
    o.ApplyDenied(apply, now);
    check(o.State() == State::IDLE && o.Result() == Result::APPLY_DENIED &&
          !o.HasBaseline() && !o.MayHaveUnverifiedMutation() &&
          o.DeniedBaseline() == baseline && o.DeniedAt() == now &&
          !o.CompletedSnapshot(), "denial preserves prestate without claiming physical verification");
    check(o.Begin(2, request, now) && !o.DeniedBaseline(),
          "terminal denial permits new admission without stale evidence");
  }
  {
    Owner o(identity);
    first(o);
    check(o.BeginRestore(1, now), "begin denied restoration");
    const auto apply = submit(o, hdr);
    o.ApplyDenied(apply, now);
    check(o.Result() == Result::APPLY_DENIED && o.OwnsDisplaySession(1) &&
          o.DeniedBaseline() == hdr && !o.MayHaveUnverifiedMutation(),
          "denied restoration retains original verified baseline");
    check(o.BeginRestore(1, now), "restoration remains possible after definitive denial");
    complete(o, submit(o, hdr), restored);
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin late denial");
    auto apply = submit(o, baseline);
    o.Tick(late);
    o.ApplyDenied(apply, late);
    check(o.State() == State::UNCERTAIN && o.MayHaveUnverifiedMutation() &&
          !o.DeniedBaseline(), "late denial cannot release timed-out command");
  }
  for (int scenario = 0; scenario < 5; ++scenario)
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin observation mismatch case");
    auto apply = submit(o, baseline);
    o.Revoke();
    o.MethodReply(apply, true, now);
    auto observe = take(o, Kind::OBSERVE, false);
    auto actual = hdr;
    if (scenario == 0) actual = baseline;
    if (scenario == 1) actual.monitors[1].colorMode = 0;
    if (scenario == 2) actual.monitors[0].modes[1].refreshHz = 24;
    if (scenario == 3) actual.logicalMonitors[1].x += 20;
    if (scenario == 4) actual.monitors[0].colorMode = 2;
    o.SnapshotReply(observe, actual, now);
    check(o.State() == State::UNCERTAIN && o.MayHaveUnverifiedMutation() &&
          !o.HasBaseline(), "mismatch cannot grant restoration authority");
  }
  {
    Owner o(identity);
    first(o);
    check(o.BeginRestore(1, now), "begin restore after foreign change");
    auto read = take(o, Kind::READ);
    auto external = hdr;
    ++external.serial;
    o.SnapshotReply(read, external, now);
    check(o.State() == State::FOREIGN_CHANGE && o.HasBaseline() && !o.Take(now, true),
          "even same layout with foreign serial is not owned");
  }
  {
    Owner o(identity);
    first(o);
    check(o.BeginRestore(1, now), "begin restore before revocation");
    auto verify = prepare(o, hdr);
    o.Revoke();
    o.MethodReply(verify, true, now);
    check(o.State() == State::IDLE && o.HasBaseline(), "revocation preserves restoration obligation");
    check(o.BeginRestore(1, now), "restore retry permitted before possible send");
    auto apply = submit(o, hdr);
    o.OwnerLost();
    o.MethodReply(apply, true, now);
    check(o.State() == State::LOST && o.HasBaseline() && o.MayHaveUnverifiedMutation(),
          "owner loss preserves both baseline and possible mutation");
  }
  {
    Owner o(identity);
    check(o.Begin(1, {tv, fast.id, NativeColorMode::NATIVE_SDR}, now), "begin no-op");
    auto read = take(o, Kind::READ);
    o.SnapshotReply(read, baseline, now);
    check(o.State() == State::IDLE && o.Result() == Result::NO_CHANGE && !o.HasBaseline() &&
          !o.Take(now, true), "no-op never sends or creates ownership");
  }
  {
    Owner o(identity);
    auto wrapped = baseline;
    wrapped.serial = UINT32_MAX;
    auto newState = hdr;
    newState.serial = 0;
    check(o.Begin(1, request, now), "begin opaque serial wrap");
    complete(o, submit(o, wrapped), newState);
    check(o.HasBaseline(), "serial wrap does not prevent verification");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin same-serial apply");
    auto sameSerial = hdr;
    sameSerial.serial = baseline.serial;
    complete(o, submit(o, baseline), sameSerial);
    check(o.HasBaseline(), "fresh exact observation need not change inventory serial");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin preapply foreign change");
    auto verify = prepare(o, baseline);
    o.MethodReply(verify, true, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    auto changed = baseline;
    changed.monitors[1].colorMode = 0;
    o.SnapshotReply(fresh, changed, now);
    check(o.State() == State::IDLE && o.Result() == Result::FOREIGN_CHANGE &&
          !o.Take(now, true) && !o.MayHaveUnverifiedMutation(),
          "same-serial foreign configuration blocks apply");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now, baseline), "bind admitted native snapshot");
    auto read = take(o, Kind::READ);
    auto external = baseline;
    external.monitors[1].colorMode = 0;
    o.SnapshotReply(read, external, now);
    check(o.State() == State::IDLE && o.Result() == Result::FOREIGN_CHANGE &&
          !o.Take(now, true) && !o.MayHaveUnverifiedMutation() && !o.CompletedSnapshot(),
          "same-serial change since shared admission prevents verify/apply");
    check(o.Begin(1, request, now, baseline), "retry exact admission");
    complete(o, submit(o, baseline), hdr);
    check(o.CompletedSnapshot() == hdr, "correlated post-apply evidence retained");
    check(o.BeginRestore(1, now, hdr), "bind admitted restoration snapshot");
    check(!o.CompletedSnapshot(), "new request clears terminal evidence");
    complete(o, submit(o, hdr), restored);
    check(o.CompletedSnapshot() == restored && !o.HasBaseline(),
          "restoration evidence retained after releasing baseline");
  }
  {
    Owner o(identity);
    first(o);
    check(o.BeginRestore(1, now, hdr), "bind restoration admission");
    auto read = take(o, Kind::READ);
    auto foreign = hdr;
    foreign.logicalMonitors[1].x += 1;
    o.SnapshotReply(read, foreign, now);
    check(o.State() == State::FOREIGN_CHANGE && o.HasBaseline() &&
          !o.CompletedSnapshot() && !o.Take(now, true), "foreign restoration cannot overwrite");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now, baseline), "begin refreshed catalogue observation");
    auto changed = hdr;
    // Capabilities can be regenerated independently of the applied configuration.
    changed.monitors[0].modes[0].preferred = false;
    changed.monitors[0].modes[1].preferred = true;
    changed.monitors[0].modes[1].preferredScale = 2.0;
    changed.monitors[0].modes[1].supportedScales = {2.0, 1.0};
    changed.monitors[0].modes.erase(changed.monitors[0].modes.begin() + 2);
    std::reverse(changed.monitors[0].modes.begin(), changed.monitors[0].modes.end());
    std::reverse(changed.monitors.begin(), changed.monitors.end());
    complete(o, submit(o, baseline), changed);
    check(o.CompletedSnapshot() == changed && o.OwnsDisplaySession(1),
          "retain actual refreshed catalogue rather than predicted inventory");
    check(o.BeginRestore(1, now, changed), "restore from exact refreshed catalogue");
    complete(o, submit(o, changed), restored);
    check(!o.HasBaseline(), "exact original configuration restored despite catalogue refresh");
  }
  for (int scenario = 0; scenario < 9; ++scenario)
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin strict configuration control");
    auto apply = submit(o, baseline);
    o.MethodReply(apply, true, now);
    auto observe = take(o, Kind::OBSERVE, false);
    auto actual = hdr;
    switch (scenario)
    {
      case 0: actual.monitors[1].rgbRange = 2; break;
      case 1: actual.monitors[1].underscanning = false; break;
      case 2: actual.monitors[1].modes[0].refreshHz = 143.0; break;
      case 3: actual.monitors[1].identity.serial = "other"; break;
      case 4: actual.monitors[0].modes.erase(actual.monitors[0].modes.begin()); break;
      case 5: actual.monitors[0].modes[0].supportedScales = {2.0}; break;
      case 6: actual.monitors[0].supportedColorModes = std::vector<std::uint32_t>{0, 1}; break;
      case 7: actual.monitors[0].modes[1].supportedScales = {2.0}; break;
      case 8: actual.globalScaleRequired = true; break;
    }
    o.SnapshotReply(observe, actual, now);
    check(o.State() == State::UNCERTAIN && o.MayHaveUnverifiedMutation() &&
          !o.HasBaseline() && !o.CompletedSnapshot() && o.Failure() &&
          !o.Failure()->detail.empty() && !o.BeginRestore(1, now),
          "configuration drift or non-restorable baseline remains quarantined with detail");
  }
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin preapply inventory change control");
    auto verify = prepare(o, baseline);
    o.MethodReply(verify, true, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    auto changed = baseline;
    changed.monitors[0].modes[1].preferred = true;
    o.SnapshotReply(fresh, changed, now);
    check(o.Result() == Result::FOREIGN_CHANGE && !o.MayHaveUnverifiedMutation() &&
          !o.Take(now, true) && o.Failure() &&
          o.Failure()->detail == "HDMI-1.mode[film].preferred",
          "preapply catalogue drift never authorizes possible send");
  }
  {
    Owner o(identity);
    first(o);
    check(o.BeginRestore(1, now), "begin later catalogue change control");
    auto read = take(o, Kind::READ);
    auto changed = hdr;
    changed.monitors[0].modes[1].preferred = true;
    o.SnapshotReply(read, changed, now);
    check(o.State() == State::FOREIGN_CHANGE && o.HasBaseline() && !o.Take(now, true),
          "later inventory change cannot silently rebase restoration");
  }
  {
    Owner o(identity);
    auto readState = baseline;
    readState.monitors[0].modes[0].preferredScale = 1.5;
    check(o.Begin(1, request, now, baseline), "admit exact snapshot before scale recommendation update");
    auto verify = prepare(o, readState);
    o.MethodReply(verify, true, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    auto preapply = readState;
    preapply.monitors[0].modes[0].preferredScale = 2.0;
    o.SnapshotReply(fresh, preapply, now);
    auto apply = take(o, Kind::APPLY_TEMPORARY);
    complete(o, apply, hdr);
    check(o.HasBaseline(), "preferred scale change does not revoke verified ownership");
    auto later = hdr;
    later.monitors[0].modes[0].preferredScale = 1.5;
    check(o.BeginRestore(1, now, hdr), "restore after preferred scale recommendation changed");
    complete(o, submit(o, later), restored);
    check(!o.HasBaseline(), "restore exact active configuration despite scale recommendation change");
  }
  for (int scenario = 0; scenario < 6; ++scenario)
  {
    Owner o(identity);
    check(o.Begin(1, request, now), "begin preferred-scale negative control");
    auto verify = prepare(o, baseline);
    o.MethodReply(verify, true, now);
    auto fresh = take(o, Kind::PREAPPLY_READ);
    auto changed = baseline;
    changed.monitors[0].modes[0].preferredScale = 2.0;
    switch (scenario)
    {
      case 0: ++changed.serial; break;
      case 1: changed.logicalMonitors[0].scale = 2.0; break;
      case 2: changed.monitors[0].modes[1].supportedScales = {2.0}; break;
      case 3: changed.monitors[1].colorMode = 0; break;
      case 4: changed.monitors[0].modes[0].preferredScale = 0.0; break;
      case 5: changed.monitors[1].identity.serial = "other"; break;
    }
    o.SnapshotReply(fresh, changed, now);
    check(o.Result() == Result::FOREIGN_CHANGE && !o.MayHaveUnverifiedMutation() &&
          !o.Take(now, true), "preferred scale exception cannot conceal unrelated changes");
  }
  std::cout << "PASS: " << count << " native transaction owner checks\n";
}

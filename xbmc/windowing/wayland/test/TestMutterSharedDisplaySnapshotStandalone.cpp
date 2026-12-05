/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../MutterSharedDisplaySnapshot.h"
#include "../MutterPlaybackRouting.h"

#include <cstdlib>
#include <iostream>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::WAYLAND::MUTTER;

int main()
{
  unsigned checks{};
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " << #x << '\n'; return EXIT_FAILURE; } } while (false)
  const PeerCredentials peer{123, 1000};
  MutterAssociationGate gate(1, 2, peer, false);
  CHECK(gate.Qualify({1, 2, ":1.42", ":1.42", peer}));
  const auto owner = *gate.Current();
  const WaylandOutputEvidence output{2, 3, 4, "HDMI-1"};
  const MonitorIdentity tv{"HDMI-1", "TCL", "C845", "123"};
  const MonitorIdentity avr{"HDMI-2", "DEN", "AVR", "456"};
  const Mode fast{"fast", 3840, 2160, 144.0, 1.0, {1.0}, true, true, false, false};
  const Mode film{"film", 3840, 2160, 23.976, 1.0, {1.0}, false, false, false, false};
  auto near = film;
  near.id = "near";
  near.refreshHz = 23.9761;
  auto vrr = film;
  vrr.id = "vrr";
  vrr.variableRefresh = true;
  auto raster = film;
  raster.id = "hd";
  raster.width = 1920;
  raster.height = 1080;
  Snapshot baseline{7,
      {{tv, {fast, film, near, vrr, raster}, false, false, 2, std::vector<std::uint32_t>{0, 1, 2}, 2},
       {avr, {fast}, false, false, 1, std::vector<std::uint32_t>{0, 1}, 2}},
      {{0, 0, 1.0, 0, true, {tv}}, {3840, 0, 1.0, 0, false, {avr}}}, 1, true, false};
  const auto now = std::chrono::steady_clock::time_point{std::chrono::seconds{200}};
  MutterSharedDisplaySnapshot publisher;
  CHECK(publisher.Publish(gate, owner, output, 10, baseline, now, true));
  CHECK(publisher.Current() && publisher.Native() == baseline);
  const auto firstPublication = publisher.Current();
  const auto first = *firstPublication;
  CHECK(publisher.Current() == firstPublication);
  CHECK(first.HasQualifiedCurrentMode() && first.CanRequestMode());
  CHECK(first.inventory.modes.size() == 3);
  CHECK(first.inventory.modes[1].mode.refreshMilliHz == 23976);
  CHECK(first.inventory.modes[2].mode.refreshMilliHz == 23976);
  CHECK(first.inventory.modes[1].nativeModeIdentity != first.inventory.modes[2].nativeModeIdentity);
  const auto& colour = first.currentObservation->colour;
  CHECK(colour.HasCompleteWitness() && !colour.wcgEnabled && !colour.wcgSupported);
  CHECK(colour.nativeMode->identity.value == "2" && !*colour.hdrEnabled);
  CHECK(colour.preferredNativeSdr == colour.nativeMode);
  PhysicalDisplayModeIntent intent{{7, 12}, DisplayModeRequestOrigin::PLAYBACK_POLICY,
      DisplayModeRequestPurpose::PLAYBACK_ADAPTATION, PlaybackSessionIdentity{9},
      first.inventory.association, first.inventory.modes[1], now + std::chrono::seconds{5},
      PlaybackContentRevision{4}, DisplayAdaptationPolicyRevision{6}, {}, std::nullopt};
  const auto requirement = BuildPlaybackConfigurationRequirement(
      PhysicalDisplayRestorationScope::MODE_AND_COLOUR, *first.currentObservation, true, true);
  CHECK(requirement);
  intent.configuration = *requirement;
  CHECK(!publisher.Project(intent, now, gate, true)); // item identity is not a display session
  intent.displaySession = PlaybackSessionIdentity{99};
  const auto admission = publisher.Project(intent, now, gate, true);
  CHECK(admission && admission->observed == baseline);
  CHECK(admission->displaySession.value == 99 && intent.session->value == 9);
  auto nextItem = intent;
  nextItem.session = PlaybackSessionIdentity{10};
  auto nextAdmission = publisher.Project(nextItem, now, gate, true);
  CHECK(nextAdmission && nextAdmission->displaySession == admission->displaySession);
  auto invalidSession = intent;
  invalidSession.displaySession = PlaybackSessionIdentity{};
  CHECK(!publisher.Project(invalidSession, now, gate, true));
  CHECK(admission->request.target == tv && admission->request.modeId == film.id &&
        admission->request.color == NativeColorMode::BT2100_HDR);
  CHECK(!publisher.Project(intent, now, gate, false));
  auto forged = intent;
  forged.target.nativeModeIdentity.backend = "other";
  CHECK(!publisher.Project(forged, now, gate, true));
  CHECK(!publisher.Project(intent, now + std::chrono::seconds{6}, gate, true));

  auto hdr = baseline;
  hdr.monitors[0].modes[0].current = false;
  hdr.monitors[0].modes[1].current = true;
  hdr.monitors[0].colorMode = 1;
  CHECK(publisher.Publish(gate, owner, output, 10, hdr, now + std::chrono::seconds{1}, true,
                          NativeColorMode::NATIVE_SDR));
  const auto secondPublication = publisher.Current();
  const auto second = *secondPublication;
  CHECK(secondPublication != firstPublication);
  CHECK(firstPublication->currentObservation == first.currentObservation);
  CHECK(second.inventory.catalogue == first.inventory.catalogue);
  CHECK(second.currentObservation->identity != first.currentObservation->identity);
  CHECK(second.currentObservation->colour.nativeMode->identity.value == "1");
  CHECK(second.currentObservation->colour.preferredNativeSdr->identity.value == "2");
  CHECK(!publisher.Project(intent, now + std::chrono::seconds{1}, gate, true));

  // Exercise the actual value ingress used by CWinSystemWayland. Neither
  // shared success nor release may be fabricated by a D-Bus method reply.
  using Route = MutterPlaybackRouting;
  Route route;
  CHECK(!route.PollNeeded());
  {
    Route readOnly;
    readOnly.observing.store(true);
    readOnly.observationPending = true;
    readOnly.observedOutputHdr = true;
    CHECK(!readOnly.requested.load() && readOnly.PollNeeded());
    CHECK(!readOnly.Status().transactionOutstanding);
    CHECK(!readOnly.BlocksRuntimeActivation());
    CHECK(!readOnly.selected && !readOnly.permitted && !readOnly.snapshot);
    CHECK(readOnly.Publish(intent, now) == Route::Publication::UNSUPPORTED);
    readOnly.InvalidateObservation();
    CHECK(!readOnly.observedOutputHdr);
    readOnly.observedOutputHdr = false;
    readOnly.Reset();
    CHECK(!readOnly.observing.load() && !readOnly.PollNeeded() &&
          !readOnly.observedOutputHdr);
  }
  route.observationPending = true;
  CHECK(!route.selected && route.PollNeeded() && !route.Outstanding());
  route.observationPending = false;
  CHECK(!route.PollNeeded());
  CHECK(route.Publish(intent, now) == Route::Publication::UNSUPPORTED);
  route.selected = route.permitted = true;
  route.snapshot = firstPublication;
  const auto revision = intent.policyRevision;
  route.Authorize({*intent.session, *intent.contentRevision, false, false,
                   intent.nativeColourRequirement});
  CHECK(route.Status().State() == PhysicalDisplayAdaptationBackendState::READY);
  CHECK(route.Publish(intent, now) == Route::Publication::ACCEPTED);
  CHECK(route.Outstanding() && route.PollNeeded());
  CHECK(route.Status().transactionOutstanding);
  CHECK(!route.BlocksRuntimeActivation()); // pending native request cannot block its predecessor
  CHECK(route.DeferNativePreparation(true, now, revision));
  CHECK(!route.DeferNativePreparation(false, now, revision));
  CHECK(!route.DeferNativePreparation(true, now + std::chrono::seconds{6}, revision));
  CHECK(!route.DeferNativePreparation(true, now, DisplayAdaptationPolicyRevision{7}));
  CHECK(route.Outcome(intent.identity)->outcome == Route::Kind::PENDING_ADMISSION);
  CHECK(!route.Consume(intent.identity));
  CHECK(route.Authorized(now, revision));
  CHECK(!route.Authorized(now, DisplayAdaptationPolicyRevision{7}));
  route.Authorize({*intent.session, PlaybackContentRevision{3}, false, true, std::nullopt});
  CHECK(route.Authorized(now, revision)); // stale revision cannot revoke current work
  CHECK(route.Withdraw(intent.identity) == Route::Withdrawal::WITHDRAWN_BEFORE_PREPARATION);
  CHECK(!route.Outstanding());
  CHECK(route.Consume(intent.identity)->outcome == Route::Kind::SUPERSEDED_BEFORE_SUBMISSION);
  CHECK(route.Publish(intent, now) == Route::Publication::REJECTED); // no replay

  auto routed = intent;
  ++routed.identity.sequence;
  CHECK(route.Publish(routed, now) == Route::Publication::ACCEPTED);
  CHECK(route.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.busLifetime));
  CHECK(route.Outcome(routed.identity)->configurationBaseline->observation ==
        *first.currentObservation);
  CHECK(route.Outcome(routed.identity)->outcome == Route::Kind::PREPARED);
  CHECK(route.BlocksRuntimeActivation());
  CHECK(!route.DeferNativePreparation(true, now, revision)); // progress admitted work
  CHECK(route.Withdraw(routed.identity) == Route::Withdrawal::PREPARATION_CANCELLATION_REQUESTED);
  CHECK(!route.Authorized(now, revision));
  route.FinishBeforeSubmission(Route::Kind::SUPERSEDED_BEFORE_SUBMISSION);
  CHECK(route.Consume(routed.identity)->nativeConfiguration == Route::Release::RELEASED);

  ++routed.identity.sequence;
  CHECK(route.Publish(routed, now) == Route::Publication::ACCEPTED);
  CHECK(route.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.busLifetime));
  route.Submitted();
  CHECK(route.BlocksRuntimeActivation());
  CHECK(route.Withdraw(routed.identity) == Route::Withdrawal::ALREADY_SUBMITTED);
  CHECK(!route.Verified(*first.currentObservation));
  CHECK(!route.Consume(routed.identity));
  CHECK(route.Verified(*second.currentObservation));
  CHECK(route.Outcome(routed.identity)->IsPhysicallyVerified());
  CHECK(!route.BlocksRuntimeActivation()); // terminal native proof releases ordering gate
  CHECK(route.Consume(routed.identity)->nativeConfiguration == Route::Release::RELEASED);
  CHECK(!route.Outcome(routed.identity));

  ++routed.identity.sequence;
  CHECK(route.Publish(routed, now) == Route::Publication::ACCEPTED);
  CHECK(route.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.busLifetime));
  route.Submitted();
  route.Unresolved();
  CHECK(route.Outstanding() && !route.PollNeeded());
  CHECK(!route.BlocksRuntimeActivation()); // retain native ownership, not a permanent render embargo
  route.observationPending = true;
  CHECK(!route.PollNeeded()); // unresolved mutation remains explicitly fail-closed
  CHECK(!route.Consume(routed.identity));
  CHECK(route.Outcome(routed.identity)->outcome == Route::Kind::UNRESOLVED_AFTER_SUBMISSION);
  CHECK(route.Withdraw(routed.identity) == Route::Withdrawal::ALREADY_SUBMITTED);
  CHECK(route.Publish(intent, now) == Route::Publication::TEMPORARILY_UNAVAILABLE);

  // Resolved server denial is a terminal failure, never a verified mutation.
  // The fresh observation is independently published with a new generation.
  {
    Route denied;
    denied.selected = denied.permitted = true;
    denied.snapshot = firstPublication;
    CHECK(denied.Publish(intent, now) == Route::Publication::ACCEPTED);
    CHECK(denied.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.busLifetime));
    const auto deniedAt = now + std::chrono::milliseconds{100};
    CHECK(!denied.ResolveDenied(deniedAt, std::nullopt));
    denied.Submitted();
    CHECK(!denied.ResolveDenied(deniedAt, first.currentObservation)); // stale
    auto unchanged = *first.currentObservation;
    unchanged.identity.generation += 10;
    unchanged.observedAt = now + std::chrono::seconds{1};
    CHECK(denied.ResolveDenied(deniedAt, unchanged));
    const auto outcome = denied.Consume(intent.identity);
    CHECK(outcome && outcome->outcome == Route::Kind::FAILED_AFTER_SUBMISSION_RESOLVED &&
          !outcome->IsPhysicallyVerified() &&
          AssessTerminalColourConfigurationEffect(*outcome, intent) ==
              PhysicalDisplayConfigurationEffect::BASELINE_UNCHANGED);
  }
  {
    Route denied;
    denied.selected = denied.permitted = true;
    denied.snapshot = firstPublication;
    CHECK(denied.Publish(intent, now) == Route::Publication::ACCEPTED);
    CHECK(denied.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.busLifetime));
    denied.Submitted();
    CHECK(denied.ResolveDenied(now + std::chrono::milliseconds{100}, std::nullopt));
    const auto outcome = denied.Consume(intent.identity);
    CHECK(outcome && AssessTerminalColourConfigurationEffect(*outcome, intent) ==
                        PhysicalDisplayConfigurationEffect::UNKNOWN);
  }

  {
    // Model a native transaction with a brief wl_surface output leave/re-enter.
    // The shared intent must still be verified against its original association.
    WaylandOutputAssociationTracker tracker(owner.waylandLifetime);
    tracker.SetSurface(10);
    tracker.Observe(output.globalName, output.connector);
    MutterSharedDisplaySnapshot joined;
    CHECK(joined.Publish(gate, owner, *tracker.Current(), 10, baseline, now, true));
    const auto original = *joined.Current();
    auto request = intent;
    request.output = original.inventory.association;
    request.target = original.inventory.modes[1];
    Route busy;
    busy.selected = busy.permitted = true;
    busy.snapshot = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(original);
    busy.Authorize({*request.session, *request.contentRevision, false, false,
                    request.nativeColourRequirement});
    CHECK(CanQualifyProspectiveNativeColour(busy.Status(), original));
    CHECK(busy.Publish(request, now) == Route::Publication::ACCEPTED);
    CHECK(busy.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.waylandLifetime));
    busy.permitted = false;
    CHECK(!busy.Status().colourRequestsPermitted);
    CHECK(CanQualifyProspectiveNativeColour(busy.Status(), original));
    CHECK(busy.Authorized(now, revision));
    CHECK(!IsPlaybackDisplayConfigurationQualified(request, original, busy.Status(), now,
                                                     std::chrono::seconds{5}));
    auto noColour = original;
    noColour.capabilities.nativeColourModeObservation = false;
    CHECK(!CanQualifyProspectiveNativeColour(busy.Status(), noColour));
    CHECK(!CanQualifyProspectiveNativeColour({}, original));
    busy.Submitted();
    tracker.Suspend();
    busy.InvalidateObservation();
    CHECK(!tracker.Current() && !busy.snapshot && busy.PollNeeded());
    tracker.Observe(output.globalName, output.connector);
    CHECK(joined.Publish(gate, owner, *tracker.Current(), 10, hdr,
                         now + std::chrono::seconds{1}, false));
    CHECK(busy.Verified(*joined.Current()->currentObservation));
    CHECK(busy.Consume(request.identity)->IsPhysicallyVerified());
  }
  {
    // Terminal acknowledgement without independent attribution must not be
    // confused with a possible-send failure, or leave the next session blocked.
    Route terminal;
    terminal.selected = terminal.permitted = true;
    terminal.snapshot = firstPublication;
    CHECK(terminal.Publish(intent, now) == Route::Publication::ACCEPTED);
    CHECK(terminal.Prepare({"mutter-display-config", owner.uniqueBusOwner}, owner.waylandLifetime));
    MutterDisplayConfigTransactionOwner native(owner);
    CHECK(native.Begin(admission->displaySession.value, admission->request, now, baseline));
    auto read = native.Take(now, true);
    CHECK(read && read->kind == NativeCommandKind::READ);
    native.SnapshotReply(*read, baseline, now);
    auto verify = native.Take(now, true);
    CHECK(verify && verify->kind == NativeCommandKind::VERIFY);
    native.MethodReply(*verify, true, now);
    auto preapply = native.Take(now, true);
    CHECK(preapply && preapply->kind == NativeCommandKind::PREAPPLY_READ);
    native.SnapshotReply(*preapply, baseline, now);
    auto apply = native.Take(now, true);
    CHECK(apply && apply->kind == NativeCommandKind::APPLY_TEMPORARY);
    terminal.Submitted();
    CHECK(!terminal.ResolveAcknowledgedUnverified(native));
    CHECK(terminal.Outstanding() && !native.ReleaseBaseline(99));
    native.MethodReply(*apply, true, now);
    auto observe = native.Take(now, false);
    CHECK(observe && observe->kind == NativeCommandKind::OBSERVE);
    native.SnapshotReply(*observe, hdr, now + std::chrono::milliseconds{1});
    CHECK(native.VerifiedForSession(99) && !native.VerifiedForSession(100));
    CHECK(terminal.ResolveAcknowledgedUnverified(native));
    const auto outcome = terminal.Consume(intent.identity);
    CHECK(outcome && !outcome->IsPhysicallyVerified() && !terminal.Outstanding());
    CHECK(AssessTerminalColourConfigurationEffect(*outcome, intent) ==
          PhysicalDisplayConfigurationEffect::UNKNOWN);
    CHECK(native.OwnsDisplaySession(99) && !native.ReleaseBaseline(100));
    CHECK(native.ReleaseBaseline(99) && !native.HasBaseline());
    auto manual = baseline;
    manual.serial++;
    manual.monitors[0].colorMode = 0;
    CHECK(native.Begin(100, admission->request, now, manual));
  }

  MutterDisplayConfigTransactionOwner nativeOwner(owner);
  CHECK(nativeOwner.Begin(admission->displaySession.value, admission->request, now, baseline));
  auto read = nativeOwner.Take(now, true);
  CHECK(read && read->kind == NativeCommandKind::READ);
  nativeOwner.SnapshotReply(*read, baseline, now);
  auto verify = nativeOwner.Take(now, true);
  CHECK(verify && verify->kind == NativeCommandKind::VERIFY);
  nativeOwner.MethodReply(*verify, true, now);
  auto preapply = nativeOwner.Take(now, true);
  CHECK(preapply && preapply->kind == NativeCommandKind::PREAPPLY_READ);
  nativeOwner.SnapshotReply(*preapply, baseline, now);
  auto apply = nativeOwner.Take(now, true);
  CHECK(apply && apply->kind == NativeCommandKind::APPLY_TEMPORARY);
  nativeOwner.MethodReply(*apply, true, now);
  auto observe = nativeOwner.Take(now, false);
  CHECK(observe && observe->kind == NativeCommandKind::OBSERVE);
  nativeOwner.SnapshotReply(*observe, hdr, now);
  CHECK(nativeOwner.OwnsDisplaySession(99) && !nativeOwner.OwnsDisplaySession(9));
  auto restoreIntent = intent;
  restoreIntent.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
  restoreIntent.purpose = DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
  restoreIntent.session = restoreIntent.displaySession;
  restoreIntent.contentRevision.reset();
  restoreIntent.target = second.inventory.modes[0];
  auto restoreRequirement = BuildPlaybackConfigurationRequirement(
      PhysicalDisplayRestorationScope::MODE_AND_COLOUR, *second.currentObservation, true, false);
  CHECK(restoreRequirement);
  restoreIntent.configuration = *restoreRequirement;
  CHECK(!publisher.Project(restoreIntent, now, gate, true));
  auto foreignOwner = owner;
  ++foreignOwner.busLifetime;
  MutterDisplayConfigTransactionOwner foreign(foreignOwner);
  CHECK(!publisher.Project(restoreIntent, now, gate, true, &foreign));
  auto restoreAdmission = publisher.Project(restoreIntent, now, gate, true, &nativeOwner);
  CHECK(restoreAdmission && restoreAdmission->displaySession.value == 99);
  CHECK(restoreAdmission->request.color == NativeColorMode::NATIVE_SDR);
  auto wrongSession = restoreIntent;
  wrongSession.session = wrongSession.displaySession = PlaybackSessionIdentity{100};
  CHECK(!publisher.Project(wrongSession, now, gate, true, &nativeOwner));
  auto wrongMode = restoreIntent;
  wrongMode.target = second.inventory.modes[2];
  CHECK(!publisher.Project(wrongMode, now, gate, true, &nativeOwner));
  auto wrongColour = restoreIntent;
  wrongColour.configuration.nativeColourMode = NativePhysicalDisplayColourMode{{"mutter-colour-mode", "0"}, false};
  CHECK(!publisher.Project(wrongColour, now, gate, true, &nativeOwner));
  CHECK(nativeOwner.BeginRestore(restoreAdmission->displaySession.value, now, hdr));
  auto changed = hdr;
  changed.monitors[0].modes[2].refreshHz = 23.9762;
  CHECK(publisher.Publish(gate, owner, output, 10, changed, now + std::chrono::seconds{2}, true));
  CHECK(publisher.Current()->inventory.catalogue != second.inventory.catalogue);
  CHECK(publisher.Current()->currentObservation->colour.preferredNativeSdr &&
        publisher.Current()->currentObservation->colour.preferredNativeSdr->identity.value == "0");
  auto fromHdr = BuildPlaybackConfigurationRequirement(
      PhysicalDisplayRestorationScope::MODE_AND_COLOUR,
      *publisher.Current()->currentObservation, true, false);
  CHECK(fromHdr && fromHdr->hdr == std::optional{false} && fromHdr->nativeColourMode &&
        fromHdr->nativeColourMode->identity.value == "0");
  CHECK(!publisher.Project(intent, now + std::chrono::seconds{2}, gate, true));
  CHECK(publisher.Publish(gate, owner, output, 10, changed, now + std::chrono::seconds{3}, false));
  CHECK(!publisher.Current()->CanRequestMode() && publisher.Current()->HasQualifiedCurrentMode());
  const auto oldAuthority = publisher.Current()->inventory.association.output;
  auto replacement = changed;
  replacement.monitors[0].identity.serial = "replacement";
  replacement.logicalMonitors[0].monitors[0] = replacement.monitors[0].identity;
  CHECK(publisher.Publish(gate, owner, output, 10, replacement, now + std::chrono::seconds{4}, true));
  CHECK(!oldAuthority.IsSamePhysicalOutput(publisher.Current()->inventory.association.output));
  publisher.Invalidate();
  CHECK(!publisher.Current() && !publisher.Native());
  CHECK(publisher.Publish(gate, owner, output, 10, baseline, now + std::chrono::seconds{5}, true));
  gate.OwnerChanged();
  CHECK(!publisher.Project(intent, now, gate, true));
  CHECK(!publisher.Publish(gate, owner, output, 10, baseline, now + std::chrono::seconds{6}, true));
  CHECK(!publisher.Current() && !publisher.Native());
  std::cout << "PASS: " << checks << " shared Mutter snapshot and admission checks\n";
}

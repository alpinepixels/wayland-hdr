/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../../DisplayAdaptation.h"
#include "../../ProspectiveNativeColourQualificationCache.h"

#include <cstdlib>
#include <iostream>

using namespace KODI::WINDOWING;
namespace
{
constexpr auto now = std::chrono::steady_clock::time_point{std::chrono::seconds{200}};
constexpr auto scope = PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
using Decision = PhysicalDisplayConfigurationDecision;
using Effect = PhysicalDisplayConfigurationEffect;
using Comparison = PhysicalDisplayConfigurationComparison;
const NativePhysicalDisplayColourMode sdr{{"test-native-colour", "0"}, false};
const NativePhysicalDisplayColourMode pq{{"test-native-colour", "1"}, true};
const NativePhysicalDisplayColourMode nativeSdr{{"test-native-colour", "2"}, false};
int checks{};
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while (false)

QualifiedPhysicalDisplaySnapshot MakeSnapshot()
{
  PhysicalDisplayOutputAuthority output;
  output.description.backendId = "test-display";
  output.description.displayName = "Test display";
  output.backendOutputIdentity = {"test-backend", "output"};
  output.outputLifetime = 2;
  const PhysicalOutputSurfaceAssociation association{output, {"test-backend", "surface"}, 5};
  const PhysicalModeCatalogueIdentity catalogue{association, {"test-backend", "catalogue"}, 8};
  const QualifiedPhysicalDisplayMode first{{{3840, 2160}, 144000, false, false},
      {"test-mode", "144"}, association, catalogue};
  const QualifiedPhysicalDisplayMode second{{{3840, 2160}, 23976, false, false},
      {"test-mode", "24"}, association, catalogue};
  QualifiedPhysicalDisplaySnapshot snapshot;
  snapshot.inventory = {association, catalogue, DisplayQualificationState::CURRENT, {first, second}};
  snapshot.currentObservation = PhysicalDisplayModeObservation{
      association, {{"test-backend", "observer"}, 21}, first.mode, first.nativeModeIdentity,
      now - std::chrono::seconds{1}, DisplayQualificationState::CURRENT};
  auto& colour = snapshot.currentObservation->colour;
  colour.hdrSupported = true;
  colour.hdrEnabled = false;
  colour.nativeMode = nativeSdr;
  colour.nativeModes = {sdr, pq, nativeSdr};
  colour.preferredNativeSdr = nativeSdr;
  auto& caps = snapshot.capabilities;
  caps.qualifiedOutputAssociation = caps.qualifiedModeInventory = caps.nativeModeSubmission =
      caps.physicalModeObservation = caps.physicalModeVerification = true;
  caps.physicalHdrObservation = caps.physicalHdrVerification = true;
  caps.nativeColourModeSubmission = caps.nativeColourModeObservation =
      caps.nativeColourModeVerification = true;
  return snapshot;
}

PhysicalDisplayModeIntent Intent(const QualifiedPhysicalDisplaySnapshot& snapshot, bool combined)
{
  PhysicalDisplayModeIntent result{{7, 12}, DisplayModeRequestOrigin::PLAYBACK_POLICY,
      DisplayModeRequestPurpose::PLAYBACK_ADAPTATION, PlaybackSessionIdentity{9},
      snapshot.inventory.association, snapshot.inventory.modes[combined ? 1 : 0],
      now + std::chrono::seconds{5}, PlaybackContentRevision{4}, DisplayAdaptationPolicyRevision{6},
      {}, std::nullopt};
  const auto requirement = BuildPlaybackConfigurationRequirement(scope, *snapshot.currentObservation,
                                                                combined, true);
  CHECK(requirement);
  result.configuration = *requirement;
  return result;
}
} // namespace

int main()
{
  auto snapshot = MakeSnapshot();
  // Repeated evaluation on the same immutable publication must preserve the
  // original predicate, and a new publication must be requalified independently.
  {
    ProspectiveNativeColourQualificationCache cache;
    PhysicalDisplayAdaptationBackendStatus backend{true, true, true, true, true, false, true};
    auto published = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(snapshot);
    CHECK(CanQualifyProspectiveNativeColour(backend, *published));
    CHECK(cache.Qualifies(backend, published));
    for (int i = 0; i < 100; ++i)
      CHECK(cache.Qualifies(backend, published));

    // Busy / disabled mutation slots must not revoke read-only prospective evidence.
    backend.transactionOutstanding = true;
    backend.colourRequestsPermitted = false;
    CHECK(cache.Qualifies(backend, published));
    backend.supported = false;
    CHECK(!cache.Qualifies(backend, published));
    backend.supported = true;
    CHECK(cache.Qualifies(backend, published));

    auto invalid = snapshot;
    invalid.inventory.modes.push_back(invalid.inventory.modes.front());
    // The catalogue and observation identities are unchanged but the object is not.
    auto duplicate = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(invalid);
    CHECK(!CanQualifyProspectiveNativeColour(backend, *duplicate));
    CHECK(!cache.Qualifies(backend, duplicate));
    CHECK(!cache.Qualifies(backend, duplicate));
    CHECK(cache.Qualifies(backend, published));

    invalid = snapshot;
    invalid.currentObservation->state = DisplayQualificationState::STALE;
    CHECK(!cache.Qualifies(backend,
                          std::make_shared<const QualifiedPhysicalDisplaySnapshot>(invalid)));
    invalid = snapshot;
    invalid.capabilities.nativeColourModeObservation = false;
    CHECK(!cache.Qualifies(backend,
                          std::make_shared<const QualifiedPhysicalDisplaySnapshot>(invalid)));
    invalid = snapshot;
    invalid.currentObservation.reset();
    CHECK(!cache.Qualifies(backend,
                          std::make_shared<const QualifiedPhysicalDisplaySnapshot>(invalid)));
    CHECK(!cache.Qualifies(backend, {}));
    CHECK(cache.Qualifies(backend, published));

    // Both the exact original publication and a replacement with changed identity
    // are accepted when independently qualified.
    auto changed = snapshot;
    ++changed.currentObservation->identity.generation;
    auto replacement = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(changed);
    CHECK(cache.Qualifies(backend, replacement));
    CHECK(cache.Qualifies(backend, published));
    CHECK(!cache.Qualifies({}, published));
    CHECK(cache.Qualifies(backend, published));
  }
  const auto baseline = *snapshot.currentObservation;
  CHECK(snapshot.HasQualifiedCurrentMode());
  CHECK(HasPhysicalConfigurationEvidence(baseline, scope));
  CHECK(!baseline.colour.wcgEnabled && !baseline.colour.wcgSupported);
  auto intent = Intent(snapshot, true);
  CHECK(intent.IsConfigurationValid());
  CHECK(!intent.IsValid());
  CHECK(intent.configuration.nativeColourMode == pq);
  CHECK(intent.configuration.requireNativeColourWitness);
  CHECK(!intent.configuration.wcg);
  auto assessment = AssessPhysicalDisplayConfiguration(intent, snapshot, now);
  CHECK(assessment.decision == Decision::CHANGE_REQUIRED);
  CHECK(assessment.changeMode && assessment.changeHdr && assessment.changeNativeColourMode);
  CHECK(!assessment.changeWcg);
  CHECK(IsPhysicalDisplayConfigurationChangeQualified(intent, snapshot, now));
  auto hdrOnly = Intent(snapshot, false);
  CHECK(IsPhysicalDisplayConfigurationChangeQualified(hdrOnly, snapshot, now));
  CHECK(!AssessPhysicalDisplayConfiguration(hdrOnly, snapshot, now).changeMode);
  auto bad = intent;
  bad.configuration.requireNativeColourWitness = false;
  CHECK(!bad.IsConfigurationValid());
  bad = intent;
  bad.configuration.nativeColourMode.reset();
  CHECK(!bad.IsConfigurationValid());
  bad = intent;
  bad.configuration.wcg = true;
  CHECK(!bad.IsConfigurationValid());
  bad = intent;
  bad.configuration.hdr = false;
  CHECK(!bad.IsConfigurationValid());
  bad = intent;
  bad.configuration.nativeColourMode = NativePhysicalDisplayColourMode{{"foreign", "1"}, true};
  CHECK(AssessPhysicalDisplayConfiguration(bad, snapshot, now).decision == Decision::UNSUPPORTED);
  auto absent = snapshot;
  absent.capabilities.nativeColourModeVerification = false;
  CHECK(!IsPhysicalDisplayConfigurationChangeQualified(intent, absent, now));
  absent = snapshot;
  absent.currentObservation->colour.nativeMode.reset();
  CHECK(!HasPhysicalConfigurationEvidence(*absent.currentObservation, scope));
  absent = snapshot;
  absent.currentObservation->colour.wcgEnabled = true;
  CHECK(!HasPhysicalConfigurationEvidence(*absent.currentObservation, scope));
  absent = snapshot;
  absent.currentObservation->colour.nativeModes.push_back(pq);
  CHECK(!HasPhysicalConfigurationEvidence(*absent.currentObservation, scope));
  absent = snapshot;
  absent.currentObservation->colour.hdrEnabled = true;
  CHECK(!HasPhysicalConfigurationEvidence(*absent.currentObservation, scope));
  absent = snapshot;
  absent.currentObservation->colour.nativeModes.push_back({{"test-native-colour", "3"}, true});
  CHECK(!BuildPlaybackConfigurationRequirement(scope, *absent.currentObservation, true, true));
  auto observed = baseline;
  ++observed.identity.generation;
  CHECK(AssessPhysicalConfigurationEffect(intent, baseline, observed) == Effect::BASELINE_UNCHANGED);
  observed.currentMode = intent.target.mode;
  observed.currentNativeModeIdentity = intent.target.nativeModeIdentity;
  CHECK(AssessPhysicalConfigurationEffect(intent, baseline, observed) == Effect::DIVERGED);
  observed.colour.hdrEnabled = true;
  observed.colour.nativeMode = pq;
  CHECK(AssessPhysicalConfigurationEffect(intent, baseline, observed) == Effect::TARGET_SATISFIED);
  auto sameSerialReplay = observed;
  sameSerialReplay.identity.generation = baseline.identity.generation;
  CHECK(AssessPhysicalConfigurationEffect(intent, baseline, sameSerialReplay) == Effect::UNKNOWN);
  auto differentSdr = baseline;
  differentSdr.colour.nativeMode = sdr;
  CHECK(ComparePhysicalDisplayConfiguration(differentSdr, baseline, scope) == Comparison::MISMATCH);
  auto wrongModel = observed;
  wrongModel.colour = {true, true, true, true};
  CHECK(AssessPhysicalConfigurationEffect(intent, baseline, wrongModel) == Effect::UNKNOWN);
  CHECK(ComparePhysicalDisplayConfiguration(wrongModel, observed, scope) == Comparison::UNKNOWN);
  auto back = BuildPlaybackConfigurationRequirement(scope, observed, false, false);
  CHECK(back && back->nativeColourMode == nativeSdr);
  auto noPreference = observed;
  noPreference.colour.preferredNativeSdr.reset();
  CHECK(!BuildPlaybackConfigurationRequirement(scope, noPreference, false, false));
  const auto refreshDespiteColour = BuildPlaybackConfigurationRequirement(scope, noPreference, true, false);
  CHECK(refreshDespiteColour && !refreshDespiteColour->hdr && !refreshDespiteColour->nativeColourMode &&
        refreshDespiteColour->requireNativeColourWitness && refreshDespiteColour->requireColourWitness &&
        refreshDespiteColour->mode == PhysicalDisplayModeRequirement::SELECT);
  auto modeOnly = BuildPlaybackConfigurationRequirement(scope, baseline, true, std::nullopt);
  CHECK(modeOnly && modeOnly->requireNativeColourWitness && !modeOnly->nativeColourMode);
  auto preserve = intent;
  preserve.configuration = *modeOnly;
  CHECK(IsPhysicalDisplayConfigurationChangeQualified(preserve, snapshot, now));
  CHECK(AssessPhysicalConfigurationEffect(preserve, baseline, observed) == Effect::DIVERGED);
  auto retained = observed;
  retained.colour = baseline.colour;
  CHECK(AssessPhysicalConfigurationEffect(preserve, baseline, retained) == Effect::TARGET_SATISFIED);
  const PhysicalDisplayTransactionIdentity transaction{{"test-backend", "owner"}, 3, 14, intent.identity};
  const PhysicalDisplayTransactionConfigurationBaseline transactionBaseline{transaction, baseline};
  CHECK(transactionBaseline.IsValidFor(transaction));
  const KodiVerifiedPhysicalDisplayMode owner{{9}, intent.target, transaction, observed, scope};
  CHECK(owner.IsValid());
  auto current = snapshot;
  current.currentObservation = observed;
  auto restoration = AssessPlaybackDisplayRestoration(baseline, owner, current, true, false, scope);
  CHECK(restoration.disposition == PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED);
  CHECK(restoration.target && restoration.target->nativeModeIdentity == *baseline.currentNativeModeIdentity);
  CHECK(restoration.configuration.nativeColourMode == nativeSdr);
  CHECK(restoration.configuration.requireNativeColourWitness);
  CHECK(!restoration.configuration.wcg);
  // Even when HDR booleans match, a different native SDR mode must not certify restoration.
  auto external = current;
  external.currentObservation->colour.nativeMode = sdr;
  external.currentObservation->colour.hdrEnabled = false;
  ++external.currentObservation->identity.generation;
  CHECK(AssessPlaybackDisplayRestoration(baseline, owner, external, true, false, scope).disposition ==
        PlaybackDisplayRestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED);
  // The pre-existing independent HDR/WCG contract retains its former behaviour.
  auto kwin = snapshot;
  kwin.currentObservation->colour = {true, false, true, false};
  kwin.capabilities.nativeHdrSubmission = true;
  kwin.capabilities.physicalWcgObservation = kwin.capabilities.physicalWcgVerification = true;
  CHECK(HasPhysicalConfigurationEvidence(*kwin.currentObservation, scope));
  auto independent = BuildPlaybackConfigurationRequirement(scope, *kwin.currentObservation, false, true);
  CHECK(independent && !independent->requireNativeColourWitness && !independent->nativeColourMode);
  auto existing = hdrOnly;
  existing.configuration = *independent;
  CHECK(IsPhysicalDisplayConfigurationChangeQualified(existing, kwin, now));
  CHECK(!IsPhysicalDisplayConfigurationChangeQualified(hdrOnly, kwin, now));
  CHECK(!IsPhysicalDisplayConfigurationChangeQualified(existing, snapshot, now));
  kwin.currentObservation->colour.wcgEnabled.reset();
  CHECK(!HasPhysicalConfigurationEvidence(*kwin.currentObservation, scope));
  std::cout << "PASS: " << checks << " shared native colour contract checks\n";
}

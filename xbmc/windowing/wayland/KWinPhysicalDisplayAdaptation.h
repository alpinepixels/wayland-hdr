/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "KWinManualModeRequest.h"
#include "KWinOutputRequestPolicy.h"
#include "KWinOutputTransactionReconciler.h"
#include "windowing/DisplayAdaptation.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace KODI::WINDOWING::WAYLAND
{

using KODI::WINDOWING::BackendScopedDisplayIdentity;
using KODI::WINDOWING::DisplayModeRequestIdentity;
using KODI::WINDOWING::DisplayModeRequestOrigin;
using KODI::WINDOWING::DisplayModeRequestPurpose;
using KODI::WINDOWING::DisplayQualificationState;
using KODI::WINDOWING::NativeConfigurationReleaseState;
using KODI::WINDOWING::PhysicalDisplayBackendCapabilities;
using KODI::WINDOWING::PhysicalDisplayMode;
using KODI::WINDOWING::PhysicalDisplayModeIntent;
using KODI::WINDOWING::PhysicalDisplayModeObservation;
using KODI::WINDOWING::PhysicalDisplayOutputAuthority;
using KODI::WINDOWING::PhysicalDisplayTransactionIdentity;
using KODI::WINDOWING::PhysicalDisplayTransactionOutcome;
using KODI::WINDOWING::PhysicalDisplayTransactionOutcomeKind;
using KODI::WINDOWING::PhysicalModeCatalogueIdentity;
using KODI::WINDOWING::PhysicalOutputSurfaceAssociation;
using KODI::WINDOWING::QualifiedPhysicalDisplayMode;
using KODI::WINDOWING::QualifiedPhysicalDisplaySnapshot;
using KODI::WINDOWING::QualifiedPhysicalModeInventory;

inline constexpr auto KWIN_MAX_PHYSICAL_OBSERVATION_AGE = std::chrono::hours{24};

//! Experimental manual ingress is independent of normal playback policy.
[[nodiscard]] inline bool KWinPhysicalModeRequestPermissionEnabled(
    DisplayModeRequestOrigin origin, bool manualPermission)
{
  return origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL && manualPermission;
}

//! Normal playback requires native execution capability, not an experimental token.
[[nodiscard]] inline bool KWinPlaybackModeRequestPermissionEnabled(bool nativeExecutionAvailable)
{
  return nativeExecutionAvailable;
}

//! Automatic colour requests additionally require native colour protocol support.
[[nodiscard]] inline bool KWinPlaybackColourRequestPermissionEnabled(bool playbackPermission,
                                                                     bool protocolSupported)
{
  return playbackPermission && protocolSupported;
}

//! Stable mapping from the completed KWin value snapshot into the shared contract.
//! Connector names and Kodi resolution indices are descriptive only and never identities.
[[nodiscard]] inline BackendScopedDisplayIdentity KWinNativeModeContractIdentity(
    std::uint64_t deviceLifetime, std::uint64_t nativeModeIdentity)
{
  if (deviceLifetime == 0 || nativeModeIdentity == 0)
    return {};
  return {"kwin-native-mode:" + std::to_string(deviceLifetime), std::to_string(nativeModeIdentity)};
}

[[nodiscard]] inline std::optional<QualifiedPhysicalDisplaySnapshot>
BuildKWinPhysicalDisplaySnapshot(const KWinQualifiedPhysicalModeCatalogue& catalogue,
                                 const KWinSelectedOutputObservation& observation,
                                 PhysicalDisplayBackendCapabilities capabilities,
                                 std::uint64_t adapterLifetime)
{
  if (adapterLifetime == 0 || !observation.device || catalogue.catalogueGeneration == 0 ||
      catalogue.presentationSurfaceGeneration == 0 || catalogue.waylandOutputGlobal == 0 ||
      catalogue.deviceLifetime == 0 || catalogue.uuid.empty() || catalogue.edidDigest.empty() ||
      (observation.status != KWinOutputObservationStatus::CURRENT &&
       observation.status != KWinOutputObservationStatus::MODE_MISMATCH) ||
      observation.selectedOutputGeneration != catalogue.selectedOutputGeneration ||
      observation.publicationGeneration != catalogue.resolverPublicationGeneration ||
      observation.presentationSurfaceGeneration != catalogue.presentationSurfaceGeneration ||
      observation.waylandOutputGlobal != catalogue.waylandOutputGlobal ||
      observation.device->deviceLifetime != catalogue.deviceLifetime ||
      observation.device->completedGeneration != catalogue.deviceCompletedGeneration ||
      observation.device->currentModeIdentity != catalogue.currentModeIdentity ||
      observation.device->uuid != catalogue.uuid ||
      observation.device->edidDigest != catalogue.edidDigest || !observation.device->complete ||
      !observation.device->modeCatalogueComplete)
    return std::nullopt;

  const auto& device = *observation.device;
  PhysicalDisplayOutputAuthority output;
  output.description.backendId = std::to_string(catalogue.waylandOutputGlobal);
  output.description.displayName = catalogue.connectorName;
  output.stablePhysicalIdentity = BackendScopedDisplayIdentity{
      "kwin-physical-display", catalogue.uuid + ":" + catalogue.edidDigest};
  output.backendOutputIdentity = {"kwin-wayland-output",
                                  std::to_string(catalogue.waylandOutputGlobal)};
  output.outputLifetime = catalogue.deviceLifetime;
  const PhysicalOutputSurfaceAssociation association{
      output,
      BackendScopedDisplayIdentity{"wayland-presentation-surface",
                                   std::to_string(catalogue.presentationSurfaceGeneration)},
      catalogue.selectedOutputGeneration};
  if (!association.IsValid())
    return std::nullopt;

  const PhysicalModeCatalogueIdentity catalogueIdentity{
      association,
      BackendScopedDisplayIdentity{"kwin-mode-catalogue",
                                   catalogue.uuid + ":" + catalogue.edidDigest + ":" +
                                       std::to_string(catalogue.deviceLifetime)},
      catalogue.catalogueGeneration};

  QualifiedPhysicalModeInventory inventory;
  inventory.association = association;
  inventory.catalogue = catalogueIdentity;
  inventory.state = DisplayQualificationState::CURRENT;
  inventory.modes.reserve(catalogue.modes.size());
  for (const auto& mode : catalogue.modes)
  {
    auto nativeIdentity =
        KWinNativeModeContractIdentity(catalogue.deviceLifetime, mode.nativeModeIdentity);
    QualifiedPhysicalDisplayMode qualified{
        // The native catalogue's current bit is not a physical observation. Current-mode
        // authority is published separately below from the completed output-device snapshot.
        PhysicalDisplayMode{{mode.width, mode.height}, mode.refreshMilliHz, false, false},
        std::move(nativeIdentity), association, catalogueIdentity};
    if (!qualified.IsValid())
      return std::nullopt;
    inventory.modes.emplace_back(std::move(qualified));
  }
  if (!inventory.IsCurrent() || inventory.modes.empty())
    return std::nullopt;

  QualifiedPhysicalDisplaySnapshot snapshot;
  snapshot.inventory = std::move(inventory);
  snapshot.capabilities = capabilities;

  // MODE_MISMATCH retains a complete physical observation for diagnosis and inventory
  // projection, but it is not executable authority for a request against this association.
  if (device.width > 0 && device.height > 0 && device.refreshMilliHz > 0 &&
      device.currentModeIdentity != 0 && observation.publicationGeneration != 0 &&
      device.completedAt != std::chrono::steady_clock::time_point{})
  {
    const bool current = observation.status == KWinOutputObservationStatus::CURRENT;
    snapshot.currentObservation = PhysicalDisplayModeObservation{
        association,
        PhysicalDisplayObservationIdentity{
            BackendScopedDisplayIdentity{"kwin-observation-resolver",
                                         std::to_string(adapterLifetime)},
            observation.publicationGeneration},
        PhysicalDisplayMode{{device.width, device.height}, device.refreshMilliHz, true, false},
        KWinNativeModeContractIdentity(device.deviceLifetime, device.currentModeIdentity),
        device.completedAt,
        current ? DisplayQualificationState::CURRENT : DisplayQualificationState::STALE,
        {device.hdrSupported, device.hdrEnabled, device.wcgSupported, device.wcgEnabled}};
  }

  if (!snapshot.IsStructurallyValid())
    return std::nullopt;
  return snapshot;
}

//! Project one completed KWin `done` batch into the shared current-mode contract. The caller
//! must first match the exact device lifetime, UUID and EDID against the transaction's request.
[[nodiscard]] inline std::optional<PhysicalDisplayModeObservation>
BuildKWinCompletedPhysicalObservation(const PhysicalOutputSurfaceAssociation& association,
                                      const KWinOutputDeviceEvidence& device)
{
  if (!association.IsValid() || !device.complete || device.completedGeneration == 0 ||
      device.deviceLifetime != association.output.outputLifetime || device.uuid.empty() ||
      device.edidDigest.empty() || device.width <= 0 || device.height <= 0 ||
      device.refreshMilliHz <= 0 || device.currentModeIdentity == 0 ||
      device.completedAt == std::chrono::steady_clock::time_point{} ||
      !association.output.stablePhysicalIdentity ||
      association.output.stablePhysicalIdentity->backend != "kwin-physical-display" ||
      association.output.stablePhysicalIdentity->value != device.uuid + ":" + device.edidDigest)
    return std::nullopt;

  PhysicalDisplayModeObservation observation;
  observation.association = association;
  observation.identity = {BackendScopedDisplayIdentity{"kwin-output-device-done",
                                                       std::to_string(device.deviceLifetime)},
                          device.completedGeneration};
  observation.currentMode =
      PhysicalDisplayMode{{device.width, device.height}, device.refreshMilliHz, true, false};
  observation.currentNativeModeIdentity =
      KWinNativeModeContractIdentity(device.deviceLifetime, device.currentModeIdentity);
  observation.observedAt = device.completedAt;
  observation.colour = {device.hdrSupported, device.hdrEnabled, device.wcgSupported,
                        device.wcgEnabled};
  observation.state = DisplayQualificationState::CURRENT;
  return observation.IsStructurallyValid() ? std::optional{std::move(observation)} : std::nullopt;
}

//! Project an immutable native transaction observation. This does not grant verification.
[[nodiscard]] inline std::optional<PhysicalDisplayModeObservation>
BuildKWinTransactionPhysicalObservation(const PhysicalOutputSurfaceAssociation& association,
                                     const KWinTransactionOutput& verified)
{
  if (!association.IsValid() || verified.identity.uuid.empty() ||
      verified.identity.edidDigest.empty() || verified.identity.deviceLifetime == 0 ||
      verified.deviceGeneration == 0 || verified.publicationGeneration == 0 ||
      verified.currentModeIdentity == 0 || verified.width <= 0 || verified.height <= 0 ||
      verified.refreshMilliHz <= 0 ||
      verified.observedAt == std::chrono::steady_clock::time_point{} ||
      association.output.outputLifetime != verified.identity.deviceLifetime ||
      !association.output.stablePhysicalIdentity ||
      association.output.stablePhysicalIdentity->backend != "kwin-physical-display" ||
      association.output.stablePhysicalIdentity->value !=
          verified.identity.uuid + ":" + verified.identity.edidDigest)
    return std::nullopt;

  PhysicalDisplayModeObservation observation;
  observation.association = association;
  observation.identity = {
      BackendScopedDisplayIdentity{"kwin-output-device-done",
                                   std::to_string(verified.identity.deviceLifetime)},
      verified.deviceGeneration};
  observation.currentMode = PhysicalDisplayMode{
      {verified.width, verified.height}, verified.refreshMilliHz, true, false};
  observation.currentNativeModeIdentity = KWinNativeModeContractIdentity(
      verified.identity.deviceLifetime, verified.currentModeIdentity);
  observation.observedAt = verified.observedAt;
  observation.colour = {verified.hdrSupported, verified.hdr, verified.wcgSupported,
                        verified.wcgEnabled};
  observation.state = DisplayQualificationState::CURRENT;
  return observation.IsStructurallyValid() ? std::optional{std::move(observation)} : std::nullopt;
}

//! Materialise the exact observation retained by the reconciler after it proved VERIFIED.
[[nodiscard]] inline std::optional<PhysicalDisplayModeObservation>
BuildKWinVerifiedPhysicalObservation(const PhysicalOutputSurfaceAssociation& association,
                                     const KWinTransactionOutput& verified)
{
  return BuildKWinTransactionPhysicalObservation(association, verified);
}

//! Bind the immutable preparation observation to the exact shared transaction and intent.
//! Do not use the resolver's publication generation or the session's desktop baseline.
[[nodiscard]] inline std::optional<KODI::WINDOWING::PhysicalDisplayTransactionConfigurationBaseline>
BuildKWinConfigurationBaseline(const PhysicalDisplayTransactionIdentity& transaction,
                               const PhysicalDisplayModeIntent& intent,
                               const KWinTransactionOutput& baseline)
{
  if (!intent.IsConfigurationValid() || intent.configuration.IsLegacyModeOnly() ||
      transaction.request != intent.identity ||
      transaction.owner != BackendScopedDisplayIdentity{"kwin-native-configuration-owner",
                                                        "singleton"} ||
      baseline.deviceGeneration != baseline.publicationGeneration ||
      baseline.presentationSurfaceGeneration == 0 || baseline.waylandOutputGlobal == 0 ||
      baseline.catalogueGeneration != intent.target.catalogue.generation ||
      intent.output.presentationSurfaceIdentity !=
          BackendScopedDisplayIdentity{"wayland-presentation-surface",
                                       std::to_string(baseline.presentationSurfaceGeneration)} ||
      intent.output.output.backendOutputIdentity !=
          BackendScopedDisplayIdentity{"kwin-wayland-output",
                                       std::to_string(baseline.waylandOutputGlobal)})
    return std::nullopt;
  auto observation = BuildKWinTransactionPhysicalObservation(intent.output, baseline);
  if (!observation)
    return std::nullopt;
  if (intent.configuration.mode == KODI::WINDOWING::PhysicalDisplayModeRequirement::RETAIN &&
      (observation->currentNativeModeIdentity != intent.target.nativeModeIdentity ||
       !observation->currentMode->Equivalent(intent.target.mode)))
    return std::nullopt;
  KODI::WINDOWING::PhysicalDisplayTransactionConfigurationBaseline result{
      transaction, std::move(*observation)};
  return result.IsValidFor(transaction) ? std::optional{std::move(result)} : std::nullopt;
}

//! Project the native terminal record without discarding a failed physical witness or
//! rebinding it to a different transaction. Shared validation is required before release.
[[nodiscard]] inline std::optional<KODI::WINDOWING::PhysicalDisplayResolutionEvidence>
BuildKWinColourTerminalResolutionEvidence(
    const PhysicalDisplayTransactionIdentity& transaction,
    const PhysicalDisplayModeIntent& intent,
    const KWinTransactionOutput& baseline,
    const KWinColourTerminalResolution& terminal)
{
  using namespace KODI::WINDOWING;
  if (terminal.token != transaction.sequence)
    return std::nullopt;
  const auto bound = BuildKWinConfigurationBaseline(transaction, intent, baseline);
  if (!bound)
    return std::nullopt;
  std::optional<PhysicalDisplayModeObservation> physical;
  if (terminal.observation)
  {
    physical = BuildKWinTransactionPhysicalObservation(intent.output, *terminal.observation);
    if (!physical)
      return std::nullopt;
  }
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.origin = intent.origin;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.transaction = transaction;
  outcome.configurationBaseline = bound;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      terminal.applied ? PhysicalDisplayResolutionEvidenceKind::COLOUR_ACKNOWLEDGED_UNVERIFIED
                       : PhysicalDisplayResolutionEvidenceKind::COLOUR_FAILED_CALLBACK_RECONCILED,
      transaction, physical, terminal.callbackAt};
  return AssessTerminalColourConfigurationEffect(outcome, intent) ? outcome.resolutionEvidence
                                                                  : std::nullopt;
}

[[nodiscard]] inline KODI::WINDOWING::PhysicalDisplayConfigurationRequirement
KWinManualConfiguration(const KWinManualModeRequest& request)
{
  using Mode = KODI::WINDOWING::PhysicalDisplayModeRequirement;
  return {request.retainMode ? Mode::RETAIN : Mode::SELECT, request.hdr, request.wcg};
}

//! Legacy mode-only requests retain their established contract. Nonlegacy playback requires
//! its own explicit colour permission; manual qualification does not supply that permission.
[[nodiscard]] inline bool IsKWinNativeIntentAdmissible(const PhysicalDisplayModeIntent& intent,
                                                       bool playbackColourPermitted = false)
{
  if (intent.configuration.requireNativeColourWitness || intent.configuration.nativeColourMode)
    return false; // This adapter only implements independent HDR/WCG properties.
  return intent.IsValid() ||
         (intent.IsConfigurationValid() && !intent.configuration.IsLegacyModeOnly() &&
          (intent.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
           playbackColourPermitted));
}

[[nodiscard]] inline bool IsKWinNativeIntentQualified(
    const PhysicalDisplayModeIntent& intent, const QualifiedPhysicalDisplaySnapshot& snapshot,
    std::chrono::steady_clock::time_point now, bool playbackColourPermitted = false)
{
  if (intent.configuration.IsLegacyModeOnly())
    return intent.IsQualifiedBy(snapshot, now, KWIN_MAX_PHYSICAL_OBSERVATION_AGE);
  return IsKWinNativeIntentAdmissible(intent, playbackColourPermitted) &&
         KODI::WINDOWING::IsPhysicalDisplayConfigurationChangeQualified(intent, snapshot, now);
}

[[nodiscard]] inline std::optional<PhysicalDisplayModeIntent> BuildManualPhysicalModeIntent(
    const KWinManualModeRequest& request,
    DisplayModeRequestIdentity identity,
    std::chrono::steady_clock::time_point deadline,
    const KWinQualifiedPhysicalModeCatalogue& catalogue,
    const KWinSelectedOutputObservation& observation,
    const QualifiedPhysicalDisplaySnapshot& snapshot)
{
  if (!identity.IsValid() || identity.sequence != request.requestSequence ||
      request.presentationSurfaceGeneration != catalogue.presentationSurfaceGeneration ||
      request.waylandOutputGlobal != catalogue.waylandOutputGlobal ||
      request.catalogueGeneration != catalogue.catalogueGeneration ||
      request.uuid != catalogue.uuid || request.edidDigest != catalogue.edidDigest ||
      request.deviceLifetime != catalogue.deviceLifetime ||
      observation.status != KWinOutputObservationStatus::CURRENT || !observation.device)
    return std::nullopt;

  const auto target =
      std::find_if(snapshot.inventory.modes.begin(), snapshot.inventory.modes.end(),
                   [&](const auto& mode)
                   {
                     return mode.nativeModeIdentity ==
                                KWinNativeModeContractIdentity(request.deviceLifetime,
                                                               request.nativeModeIdentity) &&
                            mode.mode.pixelExtent.Width() == request.width &&
                            mode.mode.pixelExtent.Height() == request.height &&
                            mode.mode.refreshMilliHz == request.refreshMilliHz;
                   });
  if (target == snapshot.inventory.modes.end())
    return std::nullopt;

  PhysicalDisplayModeIntent intent;
  intent.identity = identity;
  intent.origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  intent.purpose = DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE;
  intent.output = snapshot.inventory.association;
  intent.target = *target;
  intent.admissionDeadline = deadline;
  intent.configuration = KWinManualConfiguration(request);
  if (!IsKWinNativeIntentQualified(intent, snapshot, std::chrono::steady_clock::now()))
    return std::nullopt;
  return intent;
}

[[nodiscard]] inline std::optional<KWinManualModeRequest> ProjectKWinIntentToNativeRequest(
    const PhysicalDisplayModeIntent& intent,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const KWinQualifiedPhysicalModeCatalogue& catalogue,
    const KWinSelectedOutputObservation& observation,
    bool playbackColourPermitted = false)
{
  if (!IsKWinNativeIntentQualified(intent, snapshot, std::chrono::steady_clock::now(),
                                  playbackColourPermitted) ||
      observation.status != KWinOutputObservationStatus::CURRENT || !observation.device ||
      intent.identity.sequence == 0)
    return std::nullopt;

  const auto nativeMode = std::find_if(
      catalogue.modes.begin(), catalogue.modes.end(),
      [&](const auto& mode)
      {
        return KWinNativeModeContractIdentity(catalogue.deviceLifetime, mode.nativeModeIdentity) ==
                   intent.target.nativeModeIdentity &&
               mode.width == intent.target.mode.pixelExtent.Width() &&
               mode.height == intent.target.mode.pixelExtent.Height() &&
               mode.refreshMilliHz == intent.target.mode.refreshMilliHz;
      });
  if (nativeMode == catalogue.modes.end())
    return std::nullopt;

  return KWinManualModeRequest{intent.identity.sequence,
                               catalogue.presentationSurfaceGeneration,
                               catalogue.waylandOutputGlobal,
                               catalogue.catalogueGeneration,
                               catalogue.uuid,
                               catalogue.edidDigest,
                               catalogue.deviceLifetime,
                               nativeMode->nativeModeIdentity,
                               nativeMode->width,
                               nativeMode->height,
                               nativeMode->refreshMilliHz,
                               intent.configuration.mode == KODI::WINDOWING::PhysicalDisplayModeRequirement::RETAIN,
                               intent.configuration.hdr, intent.configuration.wcg};
}

//! Bind the requested configuration to the same completed native observation and catalogue
//! that produced the shared snapshot. This is a value projection, not mailbox or native
//! execution permission. The existing legacy ingress remains independently gated.
[[nodiscard]] inline std::optional<KWinOutputRequest> BuildKWinOutputConfigurationRequest(
    const PhysicalDisplayModeIntent& intent,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const KWinQualifiedPhysicalModeCatalogue& catalogue,
    const KWinSelectedOutputObservation& observation,
    std::uint64_t adapterLifetime,
    std::chrono::steady_clock::time_point now)
{
  const auto exact = BuildKWinPhysicalDisplaySnapshot(catalogue, observation,
                                                     snapshot.capabilities, adapterLifetime);
  if (!exact || !exact->HasQualifiedCurrentMode() ||
      exact->inventory.catalogue != snapshot.inventory.catalogue ||
      exact->inventory.modes != snapshot.inventory.modes ||
      exact->currentObservation != snapshot.currentObservation)
    return std::nullopt;

  const bool legacy = intent.configuration.IsLegacyModeOnly();
  if (legacy)
  {
    if (!intent.IsQualifiedBy(snapshot, now, KWIN_MAX_PHYSICAL_OBSERVATION_AGE))
      return std::nullopt;
  }
  else
  {
    using Decision = KODI::WINDOWING::PhysicalDisplayConfigurationDecision;
    const auto assessment = KODI::WINDOWING::AssessPhysicalDisplayConfiguration(intent, snapshot,
                                                                                now);
    if (assessment.decision != Decision::CHANGE_REQUIRED &&
        assessment.decision != Decision::NO_CHANGE)
      return std::nullopt;
    // Even a colour-aware mode-only mutation must verify both preserved colour values.
    if (!snapshot.capabilities.physicalHdrObservation ||
        !snapshot.capabilities.physicalWcgObservation ||
        !snapshot.capabilities.physicalHdrVerification ||
        !snapshot.capabilities.physicalWcgVerification ||
        !exact->currentObservation->colour.hdrEnabled ||
        !exact->currentObservation->colour.wcgEnabled)
      return std::nullopt;
  }

  const auto nativeMode = std::find_if(catalogue.modes.begin(), catalogue.modes.end(),
                                      [&](const auto& mode)
  {
    return KWinNativeModeContractIdentity(catalogue.deviceLifetime, mode.nativeModeIdentity) ==
               intent.target.nativeModeIdentity &&
           mode.width == intent.target.mode.pixelExtent.Width() &&
           mode.height == intent.target.mode.pixelExtent.Height() &&
           mode.refreshMilliHz == intent.target.mode.refreshMilliHz;
  });
  if (nativeMode == catalogue.modes.end())
    return std::nullopt;

  const auto& device = *observation.device;
  KWinOutputRequest request;
  request.expectedUuid = device.uuid;
  request.expectedEdidDigest = device.edidDigest;
  request.expectedDeviceLifetime = device.deviceLifetime;
  request.expectedSelectedGeneration = observation.selectedOutputGeneration;
  request.expectedDeviceGeneration = device.completedGeneration;
  request.expectedPublicationGeneration = observation.publicationGeneration;
  request.expectedCatalogueGeneration = catalogue.catalogueGeneration;
  request.expectedPresentationSurfaceGeneration = catalogue.presentationSurfaceGeneration;
  request.expectedWaylandOutputGlobal = catalogue.waylandOutputGlobal;
  request.changeMode =
      intent.configuration.mode == KODI::WINDOWING::PhysicalDisplayModeRequirement::SELECT;
  request.targetMode = {nativeMode->width, nativeMode->height, nativeMode->refreshMilliHz,
                        nativeMode->nativeModeIdentity};
  request.changeHdr = intent.configuration.hdr.has_value();
  request.targetHdr = intent.configuration.hdr.value_or(device.hdrEnabled);
  request.targetWcg = intent.configuration.wcg;
  request.requireColourWitness = !legacy;
  return request;
}

//! The admitted policy proposal (not the requested mutations) is the sole source of native
//! transaction properties. In particular, a satisfied mode or colour property is not marshalled.
[[nodiscard]] inline std::optional<KWinTransactionIntent> BuildKWinConfigurationTransactionIntent(
    const KWinOutputRequestResult& proposal)
{
  if (proposal.decision != KWinOutputRequestDecision::PROPOSED ||
      (!proposal.changeMode && !proposal.changeHdr && !proposal.targetWcg) ||
      proposal.mode.nativeModeIdentity == 0 || proposal.mode.width <= 0 ||
      proposal.mode.height <= 0 || proposal.mode.refreshMilliHz <= 0)
    return std::nullopt;
  KWinTransactionIntent intent;
  intent.changeMode = proposal.changeMode;
  intent.changeHdr = proposal.changeHdr;
  intent.width = proposal.mode.width;
  intent.height = proposal.mode.height;
  intent.refreshMilliHz = proposal.mode.refreshMilliHz;
  intent.hdr = proposal.hdrEnabled;
  intent.targetNativeModeIdentity = proposal.mode.nativeModeIdentity;
  intent.targetWcg = proposal.targetWcg;
  intent.requireColourWitness = proposal.requireColourWitness;
  return intent;
}

//! Compare every desired property for supersession without treating new request identities
//! alone as a configuration change. The old native obligation is still reconciled independently.
[[nodiscard]] inline bool SameKWinDesiredConfiguration(const PhysicalDisplayModeIntent& lhs,
                                                       const PhysicalDisplayModeIntent& rhs)
{
  return lhs.output == rhs.output && lhs.target.SameMode(rhs.target) &&
         lhs.configuration.mode == rhs.configuration.mode &&
         lhs.configuration.hdr == rhs.configuration.hdr &&
         lhs.configuration.wcg == rhs.configuration.wcg &&
         lhs.configuration.requireColourWitness == rhs.configuration.requireColourWitness;
}

struct KWinDisplayAdaptationAvailability
{
  PhysicalDisplayBackendCapabilities capabilities;
  bool physicalOutputAvailable{};
  bool currentModeExecutable{};
  bool manualRequestPermitted{};
  bool internalRequestPermitted{};
  bool nativeTransactionOutstanding{};
  bool manualColourRequestPermitted{};
  bool internalColourRequestPermitted{};

  [[nodiscard]] bool CanAdmitManualRequest() const noexcept
  {
    return manualRequestPermitted && physicalOutputAvailable && currentModeExecutable &&
           capabilities.CanRequestAndVerifyModes() && !nativeTransactionOutstanding;
  }

  [[nodiscard]] bool CanAdmitInternalRequest() const noexcept
  {
    return internalRequestPermitted && physicalOutputAvailable && currentModeExecutable &&
           capabilities.CanRequestAndVerifyModes() && !nativeTransactionOutstanding;
  }
};

struct KWinPendingPhysicalModeRequest
{
  DisplayModeRequestIdentity identity;
  std::chrono::steady_clock::time_point deadline{};
  std::optional<KWinManualModeRequest> manualIngress;
  std::optional<PhysicalDisplayModeIntent> intent;
  DisplayModeRequestOrigin origin{DisplayModeRequestOrigin::PLAYBACK_POLICY};
  bool withdrawn{};
  bool submissionClaimed{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (!identity.IsValid() || deadline == std::chrono::steady_clock::time_point{} ||
        (!manualIngress && !intent))
      return false;
    if (manualIngress &&
        (origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
         identity.sequence != manualIngress->requestSequence || manualIngress->requestSequence == 0))
      return false;
    // Structural validity is not permission. The mailbox and final submission enforce the gate.
    if (intent && (!IsKWinNativeIntentAdmissible(*intent, true) || intent->identity != identity ||
                   intent->origin != origin))
      return false;
    return !manualIngress || !intent || origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  }
};

enum class KWinIntentPublishResult
{
  ACCEPTED,
  SUPERSEDED_PENDING,
  LOWER_PRIORITY,
  DISABLED,
  INVALID,
  RESULT_CAPACITY,
  DUPLICATE_IDENTITY,
  IDENTITY_ORIGIN_COLLISION,
  NON_MONOTONIC_IDENTITY,
  ISSUER_CAPACITY
};

enum class KWinPendingSubmissionResult
{
  CLAIMED,
  EXPIRED,
  SUPERSEDED,
  BUSY
};

//! One bounded request mailbox and result table. It publishes values only; the
//! application-owner MessagePump remains the sole native transaction executor.
class CKWinPhysicalDisplayAdaptation
{
public:
  static constexpr std::size_t MAX_RETAINED_OUTCOMES = 32;
  static constexpr std::size_t MAX_TRACKED_ISSUERS = 64;

  void PublishSnapshot(QualifiedPhysicalDisplaySnapshot snapshot,
                       KWinDisplayAdaptationAvailability availability)
  {
    std::lock_guard lock{m_mutex};
    m_observationKey.reset();
    m_snapshot = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(std::move(snapshot));
    m_currentModeQualified = m_snapshot && m_snapshot->HasQualifiedCurrentMode();
    m_availability = availability;
  }

  void PublishSnapshot(std::optional<QualifiedPhysicalDisplaySnapshot> snapshot,
                       KWinDisplayAdaptationAvailability availability)
  {
    std::lock_guard lock{m_mutex};
    m_observationKey.reset();
    m_snapshot = snapshot ? std::make_shared<const QualifiedPhysicalDisplaySnapshot>(
                                std::move(*snapshot))
                          : nullptr;
    m_currentModeQualified = m_snapshot && m_snapshot->HasQualifiedCurrentMode();
    m_availability = availability;
  }

  // Only the native observation owner calls this, using its paired resolver and
  // catalogue publisher. Their non-wrapping generations identify qualified facts.
  // Availability and transaction ownership are refreshed even when the facts are retained.
  [[nodiscard]] bool PublishObservedSnapshot(
      const CKWinPhysicalModeCataloguePublisher& publisher,
      const CKWinOutputObservationResolver& resolver,
      KWinDisplayAdaptationAvailability availability,
      std::uint64_t adapterLifetime)
  {
    std::lock_guard lock{m_mutex};
    const auto& catalogue = publisher.Get();
    const auto& observation = resolver.Get();
    std::optional<ObservationKey> key;
    if (catalogue && observation.device && adapterLifetime != 0)
      key = ObservationKey{adapterLifetime, catalogue->catalogueGeneration,
                           observation.publicationGeneration, availability.capabilities};
    const bool changed = key != m_observationKey || (!key && static_cast<bool>(m_snapshot));
    if (changed)
    {
      auto snapshot = key ? BuildKWinPhysicalDisplaySnapshot(*catalogue, observation,
                                                             availability.capabilities,
                                                             adapterLifetime)
                          : std::nullopt;
      m_snapshot = snapshot ? std::make_shared<const QualifiedPhysicalDisplaySnapshot>(
                                  std::move(*snapshot))
                            : nullptr;
      m_currentModeQualified = m_snapshot && m_snapshot->HasQualifiedCurrentMode();
      m_observationKey = key;
    }
    availability.physicalOutputAvailable = static_cast<bool>(m_snapshot);
    availability.currentModeExecutable = m_snapshot && m_currentModeQualified &&
        availability.capabilities.CanRequestAndVerifyModes() && !m_snapshot->inventory.modes.empty();
    m_availability = availability;
    return changed;
  }

  [[nodiscard]] std::optional<bool> ObservedHdrEnabled() const
  {
    std::lock_guard lock{m_mutex};
    if (m_snapshot && m_snapshot->currentObservation)
      return m_snapshot->currentObservation->colour.hdrEnabled;
    return std::nullopt;
  }

  [[nodiscard]] KODI::WINDOWING::PhysicalDisplayAdaptationBackendStatus BackendStatus(
      bool supported) const
  {
    std::lock_guard lock{m_mutex};
    return {supported, m_availability.physicalOutputAvailable, m_currentModeQualified,
            m_availability.capabilities.CanRequestAndVerifyModes(),
            m_availability.internalRequestPermitted, m_availability.nativeTransactionOutstanding,
            m_availability.internalColourRequestPermitted};
  }

  [[nodiscard]] std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> Snapshot() const
  {
    std::lock_guard lock{m_mutex};
    return m_snapshot;
  }

  [[nodiscard]] KWinDisplayAdaptationAvailability Availability() const
  {
    std::lock_guard lock{m_mutex};
    return m_availability;
  }

  void PublishPlaybackAuthorization(
      KODI::WINDOWING::PlaybackDisplayModeAuthorization authorization)
  {
    if (!authorization.IsValid())
      return;
    std::lock_guard lock{m_mutex};
    if (m_playbackAuthorization)
    {
      const auto& current = *m_playbackAuthorization;
      if (authorization.session.value < current.session.value ||
          (authorization.session == current.session &&
           (authorization.contentRevision.value < current.contentRevision.value ||
            (current.stopped && !authorization.stopped))))
        return;
      if (authorization.session == current.session &&
          authorization.contentRevision == current.contentRevision && current.IsRevoked())
      {
        authorization.itemBoundary = authorization.itemBoundary || current.itemBoundary;
        authorization.stopped = authorization.stopped || current.stopped;
      }
    }
    m_playbackAuthorization = authorization;
    if (m_preparingRequest &&
        m_preparingRequest->origin == DisplayModeRequestOrigin::PLAYBACK_POLICY &&
        !m_preparingRequest->submissionClaimed && m_preparingRequest->intent &&
        (m_preparingRequest->intent->session != std::optional{authorization.session} ||
         m_preparingRequest->intent->contentRevision !=
             std::optional{authorization.contentRevision} ||
         (!m_preparingRequest->intent->configuration.IsLegacyModeOnly() &&
          m_preparingRequest->intent->nativeColourRequirement != authorization.nativeColourRequirement) ||
         authorization.IsRevoked()))
      m_preparingRequest->withdrawn = true;
  }

  void PublishPlaybackPolicyRevision(
      std::optional<KODI::WINDOWING::DisplayAdaptationPolicyRevision> revision)
  {
    std::lock_guard lock{m_mutex};
    m_playbackPolicyRevision = revision;
  }

  [[nodiscard]] KWinIntentPublishResult PublishManual(
      KWinManualModeRequest request,
      DisplayModeRequestIdentity identity,
      std::chrono::steady_clock::time_point deadline)
  {
    KWinPendingPhysicalModeRequest next{identity, deadline, std::move(request), std::nullopt,
                                        DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL};
    return Publish(std::move(next), true);
  }

  [[nodiscard]] KWinIntentPublishResult PublishIntent(PhysicalDisplayModeIntent intent)
  {
    if (!IsKWinNativeIntentAdmissible(intent, true) ||
        intent.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL)
      return KWinIntentPublishResult::INVALID;

    std::lock_guard lock{m_mutex};
    if (!m_availability.internalRequestPermitted ||
        (!intent.configuration.IsLegacyModeOnly() &&
         !m_availability.internalColourRequestPermitted))
      return KWinIntentPublishResult::DISABLED;
    const auto origin = intent.origin;
    KWinPendingPhysicalModeRequest next{intent.identity, intent.admissionDeadline, std::nullopt,
                                        std::move(intent), origin};
    return PublishLocked(std::move(next), false);
  }

  [[nodiscard]] std::optional<KWinPendingPhysicalModeRequest> Pending() const
  {
    std::lock_guard lock{m_mutex};
    return m_pending;
  }

  [[nodiscard]] bool SetPendingIntent(const DisplayModeRequestIdentity& identity,
                                      PhysicalDisplayModeIntent intent)
  {
    std::lock_guard lock{m_mutex};
    if (!m_pending || m_pending->identity != identity || !m_pending->manualIngress ||
        !IsKWinNativeIntentAdmissible(intent) || intent.identity != identity ||
        intent.origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
        intent.purpose != DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE ||
        intent.admissionDeadline != m_pending->deadline)
      return false;
    const auto& request = *m_pending->manualIngress;
    const auto configuration = KWinManualConfiguration(request);
    if (intent.configuration.mode != configuration.mode ||
        intent.configuration.hdr != configuration.hdr ||
        intent.configuration.wcg != configuration.wcg)
      return false;
    if (intent.output.output.outputLifetime != request.deviceLifetime ||
        intent.output.output.stablePhysicalIdentity !=
            std::optional{BackendScopedDisplayIdentity{"kwin-physical-display",
                                                       request.uuid + ":" + request.edidDigest}} ||
        intent.output.output.backendOutputIdentity !=
            BackendScopedDisplayIdentity{"kwin-wayland-output",
                                         std::to_string(request.waylandOutputGlobal)} ||
        intent.output.presentationSurfaceIdentity !=
            BackendScopedDisplayIdentity{"wayland-presentation-surface",
                                         std::to_string(request.presentationSurfaceGeneration)} ||
        intent.target.nativeModeIdentity !=
            KWinNativeModeContractIdentity(request.deviceLifetime, request.nativeModeIdentity) ||
        intent.target.mode.pixelExtent.Width() != request.width ||
        intent.target.mode.pixelExtent.Height() != request.height ||
        intent.target.mode.refreshMilliHz != request.refreshMilliHz)
      return false;
    m_pending->intent = std::move(intent);
    return true;
  }

  [[nodiscard]] bool ClearPending(const DisplayModeRequestIdentity& identity)
  {
    std::lock_guard lock{m_mutex};
    if (!m_pending || m_pending->identity != identity)
      return false;
    m_pending.reset();
    return true;
  }

  //! Exact playback invalidation. A request already claimed for owner-thread native preparation
  //! is marked so the existing final pre-submit linearization point rejects it.
  [[nodiscard]] KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult WithdrawIntent(
      const DisplayModeRequestIdentity& identity)
  {
    std::lock_guard lock{m_mutex};
    if (m_pending && m_pending->identity == identity &&
        m_pending->origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL)
    {
      m_pending.reset();
      if (const auto found = FindOutcome(identity))
      {
        auto& outcome = m_outcomes[*found]->outcome;
        if (outcome.outcome == PhysicalDisplayTransactionOutcomeKind::PENDING_ADMISSION)
        {
          outcome.outcome = PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
          m_outcomes[*found]->terminal = true;
        }
      }
      return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::WITHDRAWN_BEFORE_PREPARATION;
    }
    if (m_preparingRequest && m_preparingRequest->identity == identity &&
        m_preparingRequest->origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL)
    {
      if (m_preparingRequest->submissionClaimed)
        return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::ALREADY_SUBMITTED;
      m_preparingRequest->withdrawn = true;
      return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::PREPARATION_CANCELLATION_REQUESTED;
    }
    if (const auto found = FindOutcome(identity))
    {
      const auto& outcome = m_outcomes[*found]->outcome;
      if (outcome.HasOutstandingNativeReconciliation() ||
          outcome.HasOutstandingNativeConfiguration())
        return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::ALREADY_SUBMITTED;
      if (m_outcomes[*found]->terminal)
        return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::ALREADY_TERMINAL;
    }
    return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::NOT_FOUND;
  }

  //! Temporarily remove one request from the replaceable mailbox while the owner thread creates
  //! and qualifies its native configuration. New publication may occupy the mailbox; the exact
  //! staged request is then cancelled before apply() at CommitNativeSubmission().
  [[nodiscard]] KWinPendingSubmissionResult BeginNativePreparation(
      const DisplayModeRequestIdentity& identity, std::chrono::steady_clock::time_point now)
  {
    std::lock_guard lock{m_mutex};
    if (m_preparingRequest)
      return KWinPendingSubmissionResult::BUSY;
    if (!m_pending || m_pending->identity != identity)
      return KWinPendingSubmissionResult::SUPERSEDED;
    if (now >= m_pending->deadline)
      return KWinPendingSubmissionResult::EXPIRED;
    m_preparingRequest = std::move(m_pending);
    m_pending.reset();
    return KWinPendingSubmissionResult::CLAIMED;
  }

  //! Final linearization point immediately before the native mode/apply call. Any newer request
  //! that arrived while configuration creation or validation ran causes safe pre-submit retire.
  [[nodiscard]] KWinPendingSubmissionResult CommitNativeSubmission(
      const DisplayModeRequestIdentity& identity, std::chrono::steady_clock::time_point now)
  {
    std::lock_guard lock{m_mutex};
    if (!m_preparingRequest || m_preparingRequest->identity != identity)
      return KWinPendingSubmissionResult::SUPERSEDED;
    if (m_preparingRequest->withdrawn)
      return KWinPendingSubmissionResult::SUPERSEDED;
    if (m_preparingRequest->manualIngress &&
        m_preparingRequest->manualIngress->HasColourConfiguration() &&
        (!m_availability.manualRequestPermitted || !m_availability.manualColourRequestPermitted))
      return KWinPendingSubmissionResult::SUPERSEDED;
    if (m_preparingRequest->origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL &&
        m_preparingRequest->intent &&
        !m_preparingRequest->intent->configuration.IsLegacyModeOnly() &&
        (!m_availability.internalRequestPermitted ||
         !m_availability.internalColourRequestPermitted))
      return KWinPendingSubmissionResult::SUPERSEDED;
    if (m_preparingRequest->origin == DisplayModeRequestOrigin::PLAYBACK_POLICY)
    {
      const auto& intent = m_preparingRequest->intent;
      if (!intent || !m_playbackAuthorization || m_playbackAuthorization->IsRevoked() ||
          intent->session != std::optional{m_playbackAuthorization->session} ||
          intent->contentRevision != std::optional{m_playbackAuthorization->contentRevision} ||
          (!intent->configuration.IsLegacyModeOnly() &&
           intent->nativeColourRequirement != m_playbackAuthorization->nativeColourRequirement) ||
          !m_playbackPolicyRevision || intent->policyRevision != m_playbackPolicyRevision)
        return KWinPendingSubmissionResult::SUPERSEDED;
    }
    if (now >= m_preparingRequest->deadline)
      return KWinPendingSubmissionResult::EXPIRED;
    if (m_pending)
      return KWinPendingSubmissionResult::SUPERSEDED;
    // This is the linearization point immediately before native configuration submission. A later
    // revocation cannot withdraw a transaction that has crossed this exact boundary.
    m_preparingRequest->submissionClaimed = true;
    return KWinPendingSubmissionResult::CLAIMED;
  }

  [[nodiscard]] PhysicalDisplayTransactionOutcomeKind ClassifyUnsubmitted(
      const DisplayModeRequestIdentity& identity,
      std::chrono::steady_clock::time_point now,
      PhysicalDisplayTransactionOutcomeKind otherwise) const
  {
    std::lock_guard lock{m_mutex};
    if (m_preparingRequest && m_preparingRequest->identity == identity)
    {
      if (m_preparingRequest->withdrawn)
        return PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
      if (now >= m_preparingRequest->deadline)
        return PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION;
      return m_pending ? PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION
                       : otherwise;
    }
    if (m_pending && m_pending->identity == identity)
      return now >= m_pending->deadline
                 ? PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION
                 : otherwise;
    return PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
  }

  [[nodiscard]] bool FinishNativeSubmission(const DisplayModeRequestIdentity& identity)
  {
    std::lock_guard lock{m_mutex};
    if (!m_preparingRequest || m_preparingRequest->identity != identity)
      return false;
    m_preparingRequest.reset();
    return true;
  }

  [[nodiscard]] bool PublishOutcome(PhysicalDisplayTransactionOutcome outcome)
  {
    if (!outcome.IsValid())
      return false;
    std::lock_guard lock{m_mutex};
    const auto found = FindOutcome(outcome.request);
    if (found)
    {
      const auto& previous = m_outcomes[*found]->outcome;
      if (previous.origin != outcome.origin || !CanAdvance(previous, outcome))
        return false;
      m_outcomes[*found]->outcome = std::move(outcome);
      m_outcomes[*found]->terminal = IsConsumable(m_outcomes[*found]->outcome);
      return true;
    }
    const auto free = std::find_if(m_outcomes.begin(), m_outcomes.end(),
                                   [](const auto& entry) { return !entry.has_value(); });
    if (free == m_outcomes.end())
      return false;
    if (m_nextOutcomeOrdinal == std::numeric_limits<std::uint64_t>::max())
      return false;
    free->emplace(OutcomeEntry{outcome.request, std::move(outcome), false,
                               ++m_nextOutcomeOrdinal});
    (*free)->terminal = IsConsumable((*free)->outcome);
    return true;
  }

  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome> Outcome(
      const DisplayModeRequestIdentity& identity) const
  {
    std::lock_guard lock{m_mutex};
    const auto found = FindOutcome(identity);
    return found ? std::optional{m_outcomes[*found]->outcome} : std::nullopt;
  }

  [[nodiscard]] std::optional<DisplayModeRequestOrigin> RequestOrigin(
      const DisplayModeRequestIdentity& identity) const
  {
    std::lock_guard lock{m_mutex};
    if (const auto found = FindOutcome(identity))
      return m_outcomes[*found]->outcome.origin;
    if (m_pending && m_pending->identity == identity)
      return m_pending->origin;
    if (m_preparingRequest && m_preparingRequest->identity == identity)
      return m_preparingRequest->origin;
    return std::nullopt;
  }

  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome> ConsumeTerminalOutcome(
      const DisplayModeRequestIdentity& identity)
  {
    std::lock_guard lock{m_mutex};
    const auto found = FindOutcome(identity);
    if (!found || !m_outcomes[*found]->terminal ||
        !m_outcomes[*found]->outcome.CanStartAnotherNativeTransaction())
      return std::nullopt;
    auto outcome = std::move(m_outcomes[*found]->outcome);
    m_outcomes[*found].reset();
    return outcome;
  }

private:
  struct OutcomeEntry
  {
    DisplayModeRequestIdentity identity;
    PhysicalDisplayTransactionOutcome outcome;
    bool terminal{};
    std::uint64_t ordinal{};
  };

  struct IssuerHistory
  {
    std::uint64_t issuerLifetime{};
    std::uint64_t highestSequence{};
    DisplayModeRequestOrigin origin{DisplayModeRequestOrigin::PLAYBACK_POLICY};
  };

  static bool IsTerminal(PhysicalDisplayTransactionOutcomeKind kind)
  {
    using O = PhysicalDisplayTransactionOutcomeKind;
    return kind == O::PHYSICALLY_VERIFIED || kind == O::REJECTED ||
           kind == O::EXPIRED_BEFORE_SUBMISSION || kind == O::SUPERSEDED_BEFORE_SUBMISSION ||
           kind == O::FAILED_BEFORE_SUBMISSION || kind == O::FAILED_AFTER_SUBMISSION_RESOLVED ||
           kind == O::CANCELLED_AFTER_SUBMISSION_RESOLVED;
  }

  static bool IsConsumable(const PhysicalDisplayTransactionOutcome& outcome)
  {
    return IsTerminal(outcome.outcome) && outcome.CanStartAnotherNativeTransaction();
  }

  static bool CanAdvance(const PhysicalDisplayTransactionOutcome& previous,
                         const PhysicalDisplayTransactionOutcome& next)
  {
    using O = PhysicalDisplayTransactionOutcomeKind;
    if (previous.request != next.request || previous.origin != next.origin ||
        (previous.transaction &&
         (previous.transaction != next.transaction ||
          previous.configurationBaseline != next.configurationBaseline)))
      return false;
    const auto from = previous.outcome;
    const auto to = next.outcome;
    if (from == O::PENDING_ADMISSION)
      return true;
    if (from == to)
    {
      if (!previous.transaction && next.transaction &&
          previous.nativeConfiguration == NativeConfigurationReleaseState::NOT_CREATED &&
          next.nativeConfiguration == NativeConfigurationReleaseState::RELEASED &&
          (to == O::REJECTED || to == O::EXPIRED_BEFORE_SUBMISSION ||
           to == O::SUPERSEDED_BEFORE_SUBMISSION || to == O::FAILED_BEFORE_SUBMISSION))
        return true;
      // Release cannot rewrite the physical result for a configuration-bearing transaction.
      if (previous.configurationBaseline &&
          (previous.verifiedPhysicalState != next.verifiedPhysicalState ||
           previous.resolutionEvidence != next.resolutionEvidence))
        return false;
      // Terminal resolution may first be observed while native resources remain owned and
      // later be republished after the real backend release completes.
      return previous.nativeConfiguration == NativeConfigurationReleaseState::OWNED &&
             next.nativeConfiguration == NativeConfigurationReleaseState::RELEASED &&
             (to == O::PHYSICALLY_VERIFIED || to == O::FAILED_AFTER_SUBMISSION_RESOLVED ||
              to == O::CANCELLED_AFTER_SUBMISSION_RESOLVED);
    }
    switch (from)
    {
      case O::PREPARED:
        return to == O::SUBMITTED || to == O::UNRESOLVED_AFTER_SUBMISSION || to == O::REJECTED ||
               to == O::EXPIRED_BEFORE_SUBMISSION || to == O::SUPERSEDED_BEFORE_SUBMISSION ||
               to == O::FAILED_BEFORE_SUBMISSION;
      case O::SUBMITTED:
        return to == O::ACKNOWLEDGED || to == O::PHYSICALLY_VERIFIED ||
               to == O::FAILED_AFTER_SUBMISSION_RESOLVED ||
               to == O::CANCELLED_AFTER_SUBMISSION_RESOLVED || to == O::UNRESOLVED_AFTER_SUBMISSION;
      case O::ACKNOWLEDGED:
      case O::UNRESOLVED_AFTER_SUBMISSION:
        return to == O::ACKNOWLEDGED || to == O::PHYSICALLY_VERIFIED ||
               to == O::FAILED_AFTER_SUBMISSION_RESOLVED ||
               to == O::CANCELLED_AFTER_SUBMISSION_RESOLVED || to == O::UNRESOLVED_AFTER_SUBMISSION;
      default:
        return false;
    }
  }

  [[nodiscard]] std::optional<std::size_t> FindOutcome(
      const DisplayModeRequestIdentity& identity) const
  {
    for (std::size_t i = 0; i < m_outcomes.size(); ++i)
    {
      if (m_outcomes[i] && m_outcomes[i]->identity == identity)
        return i;
    }
    return std::nullopt;
  }

  [[nodiscard]] KWinIntentPublishResult Publish(KWinPendingPhysicalModeRequest next, bool manual)
  {
    std::lock_guard lock{m_mutex};
    if (manual && (!m_availability.manualRequestPermitted ||
                   (next.manualIngress && next.manualIngress->HasColourConfiguration() &&
                    !m_availability.manualColourRequestPermitted)))
      return KWinIntentPublishResult::DISABLED;
    return PublishLocked(std::move(next), manual);
  }

  [[nodiscard]] KWinIntentPublishResult PublishLocked(KWinPendingPhysicalModeRequest next,
                                                      bool manual)
  {
    if (!next.IsValid() ||
        (manual != (next.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL)))
      return KWinIntentPublishResult::INVALID;
    const auto issuer = std::find_if(m_issuerHistory.begin(), m_issuerHistory.end(),
                                     [&](const auto& item)
                                     { return item.issuerLifetime == next.identity.issuerLifetime; });
    if (issuer != m_issuerHistory.end())
    {
      if (issuer->origin != next.origin)
        return KWinIntentPublishResult::IDENTITY_ORIGIN_COLLISION;
      if (next.identity.sequence <= issuer->highestSequence)
        return KWinIntentPublishResult::NON_MONOTONIC_IDENTITY;
    }
    else if (std::none_of(m_issuerHistory.begin(), m_issuerHistory.end(),
                          [](const auto& item) { return item.issuerLifetime == 0; }))
      return KWinIntentPublishResult::ISSUER_CAPACITY;
    if (FindOutcome(next.identity))
      return KWinIntentPublishResult::DUPLICATE_IDENTITY;
    if (m_nextOutcomeOrdinal == std::numeric_limits<std::uint64_t>::max())
      return KWinIntentPublishResult::RESULT_CAPACITY;
    if (m_pending && m_pending->origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL && !manual)
      return KWinIntentPublishResult::LOWER_PRIORITY;
    if (m_preparingRequest &&
        m_preparingRequest->origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL && !manual)
      return KWinIntentPublishResult::LOWER_PRIORITY;
    auto free = std::find_if(m_outcomes.begin(), m_outcomes.end(),
                             [](const auto& entry) { return !entry.has_value(); });
    if (free == m_outcomes.end())
    {
      auto oldestRetirable = m_outcomes.end();
      for (auto entry = m_outcomes.begin(); entry != m_outcomes.end(); ++entry)
      {
        if (!*entry || (*entry)->outcome.origin != DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
            !(*entry)->terminal || !IsConsumable((*entry)->outcome))
          continue;
        if (oldestRetirable == m_outcomes.end() ||
            (*entry)->ordinal < (*oldestRetirable)->ordinal)
          oldestRetirable = entry;
      }
      if (oldestRetirable != m_outcomes.end())
      {
        oldestRetirable->reset();
        free = oldestRetirable;
      }
    }
    if (free == m_outcomes.end())
      return KWinIntentPublishResult::RESULT_CAPACITY;

    bool supersededPending = false;
    if (m_pending)
    {
      const bool pendingManual =
          m_pending->origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
      if (pendingManual && !manual)
        return KWinIntentPublishResult::LOWER_PRIORITY;
      if (!pendingManual && !manual)
      {
        const auto oldIdentity = m_pending->identity;
        const auto oldIndex = FindOutcome(oldIdentity);
        if (oldIndex)
        {
          auto& entry = *m_outcomes[*oldIndex];
          entry.outcome.outcome =
              PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
          entry.outcome.transaction.reset();
          entry.outcome.verifiedPhysicalState.reset();
          entry.outcome.resolutionEvidence.reset();
          entry.outcome.nativeConfiguration = NativeConfigurationReleaseState::NOT_CREATED;
          entry.terminal = true;
        }
      }
      else
      {
        const auto oldIdentity = m_pending->identity;
        const auto oldIndex = FindOutcome(oldIdentity);
        if (oldIndex)
        {
          auto& entry = *m_outcomes[*oldIndex];
          entry.outcome.outcome =
              PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION;
          entry.outcome.transaction.reset();
          entry.outcome.verifiedPhysicalState.reset();
          entry.outcome.resolutionEvidence.reset();
          entry.outcome.nativeConfiguration = NativeConfigurationReleaseState::NOT_CREATED;
          entry.terminal = true;
        }
      }
      supersededPending = true;
    }

    PhysicalDisplayTransactionOutcome pendingOutcome;
    pendingOutcome.request = next.identity;
    pendingOutcome.origin = next.origin;
    pendingOutcome.outcome = PhysicalDisplayTransactionOutcomeKind::PENDING_ADMISSION;
    if (issuer == m_issuerHistory.end())
    {
      auto emptyIssuer = std::find_if(m_issuerHistory.begin(), m_issuerHistory.end(),
                                      [](const auto& item) { return item.issuerLifetime == 0; });
      *emptyIssuer = IssuerHistory{next.identity.issuerLifetime, next.identity.sequence,
                                   next.origin};
    }
    else
      issuer->highestSequence = next.identity.sequence;
    free->emplace(OutcomeEntry{next.identity, std::move(pendingOutcome), false,
                               ++m_nextOutcomeOrdinal});
    m_pending = std::move(next);
    return supersededPending ? KWinIntentPublishResult::SUPERSEDED_PENDING
                             : KWinIntentPublishResult::ACCEPTED;
  }

  mutable std::mutex m_mutex;
  struct ObservationKey
  {
    std::uint64_t adapterLifetime{};
    std::uint64_t catalogueGeneration{};
    std::uint64_t observationGeneration{};
    PhysicalDisplayBackendCapabilities capabilities;
    bool operator==(const ObservationKey&) const = default;
  };
  std::optional<ObservationKey> m_observationKey;
  bool m_currentModeQualified{};
  std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> m_snapshot;
  KWinDisplayAdaptationAvailability m_availability;
  std::optional<KWinPendingPhysicalModeRequest> m_pending;
  std::optional<KWinPendingPhysicalModeRequest> m_preparingRequest;
  std::optional<KODI::WINDOWING::PlaybackDisplayModeAuthorization> m_playbackAuthorization;
  std::optional<KODI::WINDOWING::DisplayAdaptationPolicyRevision> m_playbackPolicyRevision;
  std::array<std::optional<OutcomeEntry>, MAX_RETAINED_OUTCOMES> m_outcomes{};
  std::array<IssuerHistory, MAX_TRACKED_ISSUERS> m_issuerHistory{};
  std::uint64_t m_nextOutcomeOrdinal{};
};

} // namespace KODI::WINDOWING::WAYLAND

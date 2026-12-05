/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "MutterDisplayConfigAssociation.h"
#include "windowing/DisplayAdaptation.h"

#include <memory>

namespace KODI::WINDOWING::WAYLAND::MUTTER
{
// Owner-thread value projection. The caller must supply a correlated completed
// GetCurrentState read, not a cached snapshot labelled with a new timestamp.
// This publisher neither dispatches D-Bus nor authorizes a physical mutation.
class MutterSharedDisplaySnapshot
{
public:
  using Time = std::chrono::steady_clock::time_point;

  [[nodiscard]] std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> Current() const
  {
    return m_shared;
  }
  [[nodiscard]] const std::optional<Snapshot>& Native() const { return m_native; }

  void Invalidate()
  {
    m_shared.reset();
    m_native.reset();
    m_associated.reset();
    m_catalogueModes.clear();
  }

  [[nodiscard]] bool Publish(const MutterAssociationGate& gate,
                             const NativeOwnerIdentity& owner,
                             const WaylandOutputEvidence& output,
                             std::uint64_t surfaceGeneration,
                             const Snapshot& state,
                             Time observedAt,
                             bool permitted,
                             std::optional<NativeColorMode> preferredSdr = std::nullopt)
  {
    const auto associated = AssociateMonitor(gate, owner, output, state);
    if (!associated || !surfaceGeneration || observedAt == Time{} ||
        (m_shared && observedAt < m_shared->currentObservation->observedAt))
      return Reject();
    const auto monitor = std::find_if(state.monitors.begin(), state.monitors.end(),
        [&](const Monitor& m) { return m.identity == associated->monitor; });
    const auto group = std::find_if(state.logicalMonitors.begin(), state.logicalMonitors.end(),
        [&](const LogicalMonitor& g) {
          return g.monitors.size() == 1 && g.monitors.front() == associated->monitor;
        });
    if (monitor == state.monitors.end() || group == state.logicalMonitors.end())
      return Reject();
    const auto current = std::find_if(monitor->modes.begin(), monitor->modes.end(),
        [](const Mode& m) { return m.current; });
    if (current == monitor->modes.end() || current->variableRefresh)
      return Reject();

    // Expose only modes this backend can submit without changing raster, scan
    // type, scale or refresh type. Preserve exact native IDs even if two modes
    // round to the same shared milli-Hz policy value.
    std::vector<Mode> catalogueModes;
    for (auto mode : monitor->modes)
    {
      if (mode.width != current->width || mode.height != current->height ||
          mode.interlaced != current->interlaced || mode.variableRefresh ||
          std::find(mode.supportedScales.begin(), mode.supportedScales.end(), group->scale) ==
              mode.supportedScales.end())
        continue;
      if (!MilliHz(mode.refreshHz))
        return Reject();
      mode.current = false;
      catalogueModes.push_back(std::move(mode));
    }
    if (catalogueModes.empty())
      return Reject();

    PhysicalDisplayColourObservation colour;
    if (!monitor->colorMode || !monitor->supportedColorModes)
      return Reject();
    colour.nativeMode = SharedColour(*monitor->colorMode);
    colour.hdrEnabled = colour.nativeMode->hdrEnabled;
    for (const auto mode : *monitor->supportedColorModes)
    {
      if (mode > 2)
        return Reject();
      colour.nativeModes.push_back(SharedColour(mode));
    }
    colour.hdrSupported = SupportsColor(*monitor, NativeColorMode::BT2100_HDR);
    if (!*colour.hdrEnabled)
      colour.preferredNativeSdr = colour.nativeMode;
    else if (preferredSdr)
    {
      if (static_cast<std::uint32_t>(*preferredSdr) > 2)
        return Reject();
      colour.preferredNativeSdr = SharedColour(static_cast<std::uint32_t>(*preferredSdr));
    }
    // If playback starts on an HDR desktop with no observed SDR preference,
    // Mutter's advertised DEFAULT_SDR is the explicit automatic-SDR policy
    // target. It is not the desktop baseline: restoration still uses the exact
    // originally observed native mode. Never guess native-gamut SDR.
    else if (SupportsColor(*monitor, NativeColorMode::DEFAULT_SDR))
      colour.preferredNativeSdr = SharedColour(
          static_cast<std::uint32_t>(NativeColorMode::DEFAULT_SDR));
    if (!colour.HasCompleteWitness())
      return Reject();

    const bool sameOutput = m_associated && m_associated->owner == owner &&
        m_associated->output.globalName == output.globalName &&
        m_associated->monitor == associated->monitor;
    const bool sameAssociation = sameOutput && m_associated->output == output &&
        m_surfaceGeneration == surfaceGeneration;
    const bool sameCatalogue = sameAssociation && m_catalogueModes == catalogueModes;
    if ((!sameOutput && !Advance(m_outputLifetime)) ||
        (!sameCatalogue && !Advance(m_catalogueGeneration)) ||
        !Advance(m_observationGeneration))
      return Reject();

    // No EDID digest is exposed by this interface. Do not claim a stable
    // physical identity across backend lifetimes on the strength of a label.
    const auto scope = std::to_string(owner.busLifetime) + ":" +
                       std::to_string(owner.waylandLifetime) + ":" + owner.uniqueBusOwner;
    PhysicalDisplayOutputAuthority authority;
    authority.description.backendId = std::to_string(output.globalName);
    authority.description.displayName = output.connector;
    authority.backendOutputIdentity = {"mutter-output:" + scope, std::to_string(output.globalName)};
    authority.outputLifetime = m_outputLifetime;
    const PhysicalOutputSurfaceAssociation association{
        authority, {"mutter-surface:" + scope, std::to_string(surfaceGeneration)},
        output.associationGeneration};
    const PhysicalModeCatalogueIdentity catalogue{
        association, {"mutter-catalogue:" + scope, std::to_string(m_outputLifetime)},
        m_catalogueGeneration};
    QualifiedPhysicalDisplaySnapshot shared;
    shared.inventory = {association, catalogue, DisplayQualificationState::CURRENT, {}};
    const auto nativeNamespace = "mutter-mode:" + scope + ":" + std::to_string(m_outputLifetime);
    for (const auto& mode : catalogueModes)
      shared.inventory.modes.push_back({{{mode.width, mode.height}, *MilliHz(mode.refreshHz),
                                         false, mode.preferred},
                                       {nativeNamespace, mode.id}, association, catalogue});
    shared.currentObservation = PhysicalDisplayModeObservation{
        association, {{"mutter-observation", scope}, m_observationGeneration},
        PhysicalDisplayMode{{current->width, current->height}, *MilliHz(current->refreshHz),
                            true, current->preferred},
        BackendScopedDisplayIdentity{nativeNamespace, current->id}, observedAt,
        DisplayQualificationState::CURRENT, std::move(colour)};
    auto& caps = shared.capabilities;
    caps.qualifiedOutputAssociation = caps.qualifiedModeInventory =
        caps.physicalModeObservation = caps.physicalModeVerification = true;
    caps.physicalHdrObservation = caps.physicalHdrVerification = true;
    caps.nativeColourModeObservation = caps.nativeColourModeVerification = true;
    caps.nativeModeSubmission = caps.nativeHdrSubmission = caps.nativeColourModeSubmission = permitted;
    if (!shared.HasQualifiedCurrentMode())
      return Reject();
    m_associated = associated;
    m_surfaceGeneration = surfaceGeneration;
    m_catalogueModes = std::move(catalogueModes);
    m_native = state;
    m_shared = std::make_shared<const QualifiedPhysicalDisplaySnapshot>(std::move(shared));
    return true;
  }

  struct Admission
  {
    NativeConfigurationChange request;
    Snapshot observed;
    PlaybackSessionIdentity displaySession;
  };

  // The owner must additionally revalidate playback/session/policy revisions
  // and discovery permission. The returned snapshot must be passed to Begin
  // (or BeginRestore) to prevent a native first read silently rebasing the intent.
  [[nodiscard]] std::optional<Admission> Project(const PhysicalDisplayModeIntent& intent,
                                                 Time now,
                                                 const MutterAssociationGate& gate,
                                                 bool permitted,
                                                 const MutterDisplayConfigTransactionOwner* owner = nullptr) const
  {
    if (!permitted || !gate.Current() || !m_shared || !m_native || !m_associated ||
        *gate.Current() != m_associated->owner ||
        (owner && owner->Identity() != *gate.Current()) ||
        !m_shared->capabilities.nativeModeSubmission ||
        !intent.displaySession || !intent.displaySession->IsValid() ||
        intent.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
        AssessPhysicalDisplayConfiguration(intent, *m_shared, now).decision !=
            PhysicalDisplayConfigurationDecision::CHANGE_REQUIRED)
      return std::nullopt;
    NativeConfigurationChange request{m_associated->monitor, std::nullopt, std::nullopt};
    if (intent.configuration.mode == PhysicalDisplayModeRequirement::SELECT)
      request.modeId = intent.target.nativeModeIdentity.value;
    if (intent.configuration.nativeColourMode)
    {
      bool found = false;
      for (std::uint32_t value = 0; value <= 2; ++value)
        if (*intent.configuration.nativeColourMode == SharedColour(value))
        {
          request.color = static_cast<NativeColorMode>(value);
          found = true;
          break;
        }
      if (!found)
        return std::nullopt;
    }
    const auto prepared = PrepareNativeConfiguration(*m_native, request);
    if (!prepared)
      return std::nullopt;
    // Native BeginRestore computes the whole baseline independently. Never
    // let it apply a configuration different from the shared restoration intent.
    if (intent.purpose == DisplayModeRequestPurpose::PLAYBACK_RESTORATION)
    {
      if (!owner || owner->State() != NativeTransactionState::IDLE ||
          !owner->OwnsDisplaySession(intent.displaySession->value))
        return std::nullopt;
      const auto restore = PrepareNativeRestoration(*m_native, *owner->Applied());
      if (!restore || !SameConfiguration(restore->desired, prepared->desired) ||
          !SameModeIdentity(restore->desiredMode, prepared->desiredMode))
        return std::nullopt;
    }
    else if (owner && (owner->State() != NativeTransactionState::IDLE ||
             (owner->HasBaseline() && !owner->OwnsDisplaySession(intent.displaySession->value))))
      return std::nullopt;
    return Admission{std::move(request), *m_native, *intent.displaySession};
  }

private:
  static NativePhysicalDisplayColourMode SharedColour(std::uint32_t mode)
  {
    return {{"mutter-colour-mode", std::to_string(mode)}, mode == 1};
  }
  static std::optional<std::int32_t> MilliHz(double hz)
  {
    if (!PositiveFinite(hz) || hz * 1000.0 > std::numeric_limits<std::int32_t>::max())
      return std::nullopt;
    const auto rounded = std::llround(hz * 1000.0);
    return rounded > 0 ? std::optional{static_cast<std::int32_t>(rounded)} : std::nullopt;
  }
  static bool Advance(std::uint64_t& generation)
  {
    if (generation == std::numeric_limits<std::uint64_t>::max())
      return false;
    ++generation;
    return true;
  }
  bool Reject()
  {
    Invalidate();
    return false;
  }

  std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> m_shared;
  std::optional<Snapshot> m_native;
  std::optional<QualifiedMonitorAssociation> m_associated;
  std::vector<Mode> m_catalogueModes;
  std::uint64_t m_surfaceGeneration{};
  std::uint64_t m_outputLifetime{};
  std::uint64_t m_catalogueGeneration{};
  std::uint64_t m_observationGeneration{};
};
} // namespace KODI::WINDOWING::WAYLAND::MUTTER

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayOutput.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI::WINDOWING
{

//! Opaque identity whose value is meaningful only in the named backend namespace.
//! Shared policy must not parse native protocol handles or connector names.
struct BackendScopedDisplayIdentity
{
  std::string backend;
  std::string value;

  [[nodiscard]] bool IsValid() const noexcept { return !backend.empty() && !value.empty(); }
  bool operator==(const BackendScopedDisplayIdentity&) const = default;
};

//! Physical output identity plus the lifetime of the backend's output object.
//! Descriptive strings are carried for presentation only and do not grant authority.
struct PhysicalDisplayOutputAuthority
{
  DisplayOutputIdentity description;
  std::optional<BackendScopedDisplayIdentity> stablePhysicalIdentity;
  BackendScopedDisplayIdentity backendOutputIdentity;
  std::uint64_t outputLifetime{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return backendOutputIdentity.IsValid() && outputLifetime != 0 &&
           (!stablePhysicalIdentity || stablePhysicalIdentity->IsValid());
  }

  [[nodiscard]] bool IsSamePhysicalOutput(
      const PhysicalDisplayOutputAuthority& other) const noexcept
  {
    return stablePhysicalIdentity == other.stablePhysicalIdentity &&
           backendOutputIdentity == other.backendOutputIdentity &&
           outputLifetime == other.outputLifetime;
  }

  //! Stable physical identity can survive a backend output-object or surface rebind.
  //! Without stable IDs, require the exact backend output object lifetime.
  [[nodiscard]] bool IsSamePhysicalDisplay(
      const PhysicalDisplayOutputAuthority& other) const noexcept
  {
    if (stablePhysicalIdentity || other.stablePhysicalIdentity)
      return stablePhysicalIdentity && other.stablePhysicalIdentity &&
             stablePhysicalIdentity == other.stablePhysicalIdentity;
    return backendOutputIdentity == other.backendOutputIdentity &&
           outputLifetime == other.outputLifetime;
  }

  bool operator==(const PhysicalDisplayOutputAuthority& other) const noexcept
  {
    // Friendly names and other descriptive fields may change without changing physical
    // authority. Backend identity, object lifetime, and an available stable ID do not.
    return IsSamePhysicalOutput(other);
  }
};

//! Exact association between a presentation surface and a physical output.
//! Association generation changes when that relationship is requalified.
struct PhysicalOutputSurfaceAssociation
{
  PhysicalDisplayOutputAuthority output;
  BackendScopedDisplayIdentity presentationSurfaceIdentity;
  std::uint64_t associationGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return output.IsValid() && presentationSurfaceIdentity.IsValid() && associationGeneration != 0;
  }

  bool operator==(const PhysicalOutputSurfaceAssociation&) const = default;
};

//! Inventory identity is separate from the observation of which mode is current.
struct PhysicalModeCatalogueIdentity
{
  PhysicalOutputSurfaceAssociation association;
  BackendScopedDisplayIdentity catalogueIdentity;
  std::uint64_t generation{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return association.IsValid() && catalogueIdentity.IsValid() && generation != 0;
  }

  bool operator==(const PhysicalModeCatalogueIdentity&) const = default;
};

//! A physical mode qualified by the exact output association and catalogue that supplied it.
//! `PhysicalDisplayMode` keeps exact milli-Hz; its current/preferred observation flags are not
//! part of mode identity.
struct QualifiedPhysicalDisplayMode
{
  PhysicalDisplayMode mode;
  BackendScopedDisplayIdentity nativeModeIdentity;
  PhysicalOutputSurfaceAssociation association;
  PhysicalModeCatalogueIdentity catalogue;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return mode.pixelExtent.Width() > 0 && mode.pixelExtent.Height() > 0 &&
           mode.refreshMilliHz > 0 && nativeModeIdentity.IsValid() && association.IsValid() &&
           catalogue.IsValid() && catalogue.association == association;
  }

  [[nodiscard]] bool SameMode(const QualifiedPhysicalDisplayMode& other) const noexcept
  {
    return mode.Equivalent(other.mode) && nativeModeIdentity == other.nativeModeIdentity &&
           association == other.association && catalogue == other.catalogue;
  }

  bool operator==(const QualifiedPhysicalDisplayMode& other) const noexcept
  {
    return SameMode(other);
  }
};

enum class DisplayQualificationState
{
  UNKNOWN,
  CURRENT,
  STALE,
  UNAVAILABLE,
  INVALID,
};

//! Qualified mode inventory. It remains independently identifiable when current mode changes.
struct QualifiedPhysicalModeInventory
{
  PhysicalOutputSurfaceAssociation association;
  PhysicalModeCatalogueIdentity catalogue;
  DisplayQualificationState state{DisplayQualificationState::UNKNOWN};
  std::vector<QualifiedPhysicalDisplayMode> modes;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!association.IsValid() || !catalogue.IsValid() || catalogue.association != association ||
        state == DisplayQualificationState::INVALID)
      return false;

    for (std::size_t i = 0; i < modes.size(); ++i)
    {
      if (!modes[i].IsValid() || modes[i].association != association ||
          modes[i].catalogue != catalogue)
        return false;
      for (std::size_t j = i + 1; j < modes.size(); ++j)
      {
        if (modes[i].nativeModeIdentity == modes[j].nativeModeIdentity)
          return false;
      }
    }
    return true;
  }

  [[nodiscard]] bool IsCurrent() const
  {
    return state == DisplayQualificationState::CURRENT && IsStructurallyValid();
  }

  [[nodiscard]] bool Contains(const QualifiedPhysicalDisplayMode& mode) const
  {
    if (!IsCurrent() || !mode.IsValid() || mode.association != association ||
        mode.catalogue != catalogue)
      return false;
    for (const auto& available : modes)
    {
      if (available.SameMode(mode))
        return true;
    }
    return false;
  }
};

//! One legacy whitelist value expresses numerical policy eligibility, not native-mode
//! equivalence. Keep every exact catalogue identity underneath that compatibility value.
struct PhysicalModeWhitelistGroup
{
  CSizeInt pixelExtent;
  std::int32_t refreshMilliHz{};
  std::vector<QualifiedPhysicalDisplayMode> nativeCandidates;

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (pixelExtent.Width() <= 0 || pixelExtent.Height() <= 0 || refreshMilliHz <= 0 ||
        nativeCandidates.empty())
      return false;
    for (std::size_t i = 0; i < nativeCandidates.size(); ++i)
    {
      const auto& candidate = nativeCandidates[i];
      if (!candidate.IsValid() || candidate.mode.pixelExtent != pixelExtent ||
          candidate.mode.refreshMilliHz != refreshMilliHz)
        return false;
      for (std::size_t j = i + 1; j < nativeCandidates.size(); ++j)
      {
        if (candidate.nativeModeIdentity == nativeCandidates[j].nativeModeIdentity)
          return false;
      }
    }
    return true;
  }

  [[nodiscard]] bool HasAmbiguousNativeIdentities() const noexcept
  {
    return nativeCandidates.size() > 1;
  }

  [[nodiscard]] bool MatchesNumericalMode(const PhysicalDisplayMode& mode) const noexcept
  {
    return mode.pixelExtent == pixelExtent && mode.refreshMilliHz == refreshMilliHz;
  }

  bool HasSameNumericalKey(const PhysicalModeWhitelistGroup& other) const noexcept
  {
    return pixelExtent == other.pixelExtent && refreshMilliHz == other.refreshMilliHz;
  }
};

struct PhysicalDisplayObservationIdentity
{
  BackendScopedDisplayIdentity publisher;
  std::uint64_t generation{};

  [[nodiscard]] bool IsValid() const noexcept { return publisher.IsValid() && generation != 0; }

  bool operator==(const PhysicalDisplayObservationIdentity&) const = default;
};

//! One observation of current physical state; it is not the supported-mode inventory.
struct PhysicalDisplayModeObservation
{
  PhysicalOutputSurfaceAssociation association;
  PhysicalDisplayObservationIdentity identity;
  std::optional<PhysicalDisplayMode> currentMode;
  std::optional<BackendScopedDisplayIdentity> currentNativeModeIdentity;
  std::chrono::steady_clock::time_point observedAt{};
  DisplayQualificationState state{DisplayQualificationState::UNKNOWN};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if (!association.IsValid() || !identity.IsValid() ||
        observedAt == std::chrono::steady_clock::time_point{} ||
        state == DisplayQualificationState::INVALID)
      return false;
    if (currentMode && (currentMode->pixelExtent.Width() <= 0 ||
                        currentMode->pixelExtent.Height() <= 0 || currentMode->refreshMilliHz <= 0))
      return false;
    return !currentNativeModeIdentity || (currentMode && currentNativeModeIdentity->IsValid());
  }

  [[nodiscard]] bool IsFresh(std::chrono::steady_clock::time_point now,
                             std::chrono::steady_clock::duration maximumAge) const noexcept
  {
    return state == DisplayQualificationState::CURRENT && IsStructurallyValid() &&
           maximumAge > std::chrono::steady_clock::duration::zero() && now >= observedAt &&
           now - observedAt <= maximumAge;
  }

  bool operator==(const PhysicalDisplayModeObservation&) const = default;
};

//! Capabilities are facts reported by a backend adapter, not inferred from a renderer.
struct PhysicalDisplayBackendCapabilities
{
  bool qualifiedOutputAssociation{};
  bool qualifiedModeInventory{};
  bool nativeModeSubmission{};
  bool physicalModeObservation{};
  bool physicalModeVerification{};

  [[nodiscard]] bool CanObserveModes() const noexcept
  {
    return qualifiedOutputAssociation && qualifiedModeInventory && physicalModeObservation;
  }

  [[nodiscard]] bool CanRequestAndVerifyModes() const noexcept
  {
    return CanObserveModes() && nativeModeSubmission && physicalModeVerification;
  }

  bool operator==(const PhysicalDisplayBackendCapabilities&) const = default;
};

//! Full observed state keeps inventory freshness and current-mode freshness independent.
struct QualifiedPhysicalDisplaySnapshot
{
  QualifiedPhysicalModeInventory inventory;
  std::optional<PhysicalDisplayModeObservation> currentObservation;
  PhysicalDisplayBackendCapabilities capabilities;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!inventory.IsStructurallyValid())
      return false;
    return !currentObservation || (currentObservation->IsStructurallyValid() &&
                                   currentObservation->association == inventory.association);
  }

  [[nodiscard]] bool HasFreshCurrentMode(
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::duration maximumAge) const noexcept
  {
    if (!IsStructurallyValid() || !inventory.IsCurrent() || !currentObservation ||
        !currentObservation->currentMode || !currentObservation->currentNativeModeIdentity ||
        !currentObservation->IsFresh(now, maximumAge) ||
        currentObservation->association != inventory.association)
      return false;

    return std::any_of(inventory.modes.begin(), inventory.modes.end(),
                       [&](const auto& mode)
                       {
                         return mode.nativeModeIdentity ==
                                    *currentObservation->currentNativeModeIdentity &&
                                mode.mode.Equivalent(*currentObservation->currentMode);
                       });
  }

  [[nodiscard]] bool CanRequestMode(std::chrono::steady_clock::time_point now,
                                    std::chrono::steady_clock::duration maximumAge) const noexcept
  {
    return capabilities.CanRequestAndVerifyModes() && HasFreshCurrentMode(now, maximumAge) &&
           !inventory.modes.empty();
  }
};

struct PlaybackSessionIdentity
{
  std::uint64_t value{};
  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  bool operator==(const PlaybackSessionIdentity&) const = default;
};

struct PlaybackContentRevision
{
  std::uint64_t value{};
  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  bool operator==(const PlaybackContentRevision&) const = default;
};

struct DisplayAdaptationPolicyRevision
{
  std::uint64_t value{};
  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  bool operator==(const DisplayAdaptationPolicyRevision&) const = default;
};

//! Exact positive rational. Equality does not round fractional rates to floats.
struct ExactPositiveRational
{
  std::uint64_t numerator{};
  std::uint64_t denominator{};

  [[nodiscard]] bool IsValid() const noexcept { return numerator != 0 && denominator != 0; }

  [[nodiscard]] bool Equivalent(const ExactPositiveRational& other) const noexcept
  {
    if (!IsValid() || !other.IsValid())
      return false;
    const auto leftDivisor = std::gcd(numerator, denominator);
    const auto rightDivisor = std::gcd(other.numerator, other.denominator);
    return numerator / leftDivisor == other.numerator / rightDivisor &&
           denominator / leftDivisor == other.denominator / rightDivisor;
  }

  bool operator==(const ExactPositiveRational& other) const noexcept { return Equivalent(other); }
};

struct VideoContentDimensions
{
  std::int32_t width{};
  std::int32_t height{};
  [[nodiscard]] bool IsValid() const noexcept { return width > 0 && height > 0; }
  bool operator==(const VideoContentDimensions&) const = default;
};

enum class VideoScanType
{
  PROGRESSIVE,
  INTERLACED,
};

enum class PlaybackEvidenceProvenance
{
  UNKNOWN,
  DEMUXER_HINT,
  CONFIGURED_STREAM,
  DECODER_OUTPUT,
  FIELD_REALIZATION,
  PRESENTATION_OBSERVATION,
};

enum class PlaybackEvidenceQualification
{
  UNKNOWN,
  PROVISIONAL,
  QUALIFIED,
};

//! A present fact always carries its origin and qualification; absence remains explicit.
template<typename T>
struct PlaybackEvidenceFact
{
  std::optional<T> value;
  PlaybackEvidenceProvenance provenance{PlaybackEvidenceProvenance::UNKNOWN};
  PlaybackEvidenceQualification qualification{PlaybackEvidenceQualification::UNKNOWN};

  [[nodiscard]] bool IsWellFormed() const noexcept
  {
    if (!value)
      return provenance == PlaybackEvidenceProvenance::UNKNOWN &&
             qualification == PlaybackEvidenceQualification::UNKNOWN;
    const bool knownProvenance = provenance == PlaybackEvidenceProvenance::DEMUXER_HINT ||
                                 provenance == PlaybackEvidenceProvenance::CONFIGURED_STREAM ||
                                 provenance == PlaybackEvidenceProvenance::DECODER_OUTPUT ||
                                 provenance == PlaybackEvidenceProvenance::FIELD_REALIZATION ||
                                 provenance == PlaybackEvidenceProvenance::PRESENTATION_OBSERVATION;
    const bool knownQualification = qualification == PlaybackEvidenceQualification::PROVISIONAL ||
                                    qualification == PlaybackEvidenceQualification::QUALIFIED;
    const bool demuxerQualificationIsProvisional =
        provenance != PlaybackEvidenceProvenance::DEMUXER_HINT ||
        qualification == PlaybackEvidenceQualification::PROVISIONAL;
    return knownProvenance && knownQualification && demuxerQualificationIsProvisional;
  }

  [[nodiscard]] bool IsQualified() const noexcept
  {
    return value.has_value() && IsWellFormed() &&
           qualification == PlaybackEvidenceQualification::QUALIFIED;
  }

  [[nodiscard]] bool IsProvisional() const noexcept
  {
    return value.has_value() && IsWellFormed() &&
           qualification == PlaybackEvidenceQualification::PROVISIONAL;
  }
};

//! Evidence fields are independently qualified: demuxer rate is not assumed to be output cadence.
struct PlaybackVideoContentEvidence
{
  PlaybackSessionIdentity session;
  PlaybackContentRevision contentRevision;
  PlaybackEvidenceFact<VideoContentDimensions> dimensions;
  PlaybackEvidenceFact<ExactPositiveRational> frameRate;
  PlaybackEvidenceFact<ExactPositiveRational> frameDurationNanoseconds;
  PlaybackEvidenceFact<VideoScanType> scanType;
  PlaybackEvidenceFact<ExactPositiveRational> effectivePresentationCadence;

  [[nodiscard]] bool IsValid() const noexcept
  {
    const auto factValid = [](const auto& fact, const auto& valueValid)
    { return fact.IsWellFormed() && (!fact.value || valueValid(*fact.value)); };
    return session.IsValid() && contentRevision.IsValid() &&
           factValid(dimensions, [](const auto& value) { return value.IsValid(); }) &&
           factValid(frameRate, [](const auto& value) { return value.IsValid(); }) &&
           factValid(frameDurationNanoseconds, [](const auto& value) { return value.IsValid(); }) &&
           factValid(scanType,
                     [](const auto value)
                     {
                       return value == VideoScanType::PROGRESSIVE ||
                              value == VideoScanType::INTERLACED;
                     }) &&
           factValid(effectivePresentationCadence,
                     [](const auto& value) { return value.IsValid(); });
  }
};

enum class DisplayRefreshAdjustmentMode
{
  OFF,
  ALWAYS,
  ON_START,
  ON_START_STOP,
};

enum class VideoModeWhitelistEligibility
{
  NOT_CONFIGURED,
  NOT_EVALUATED,
  ELIGIBLE,
  INELIGIBLE,
};

//! Values mirror AdvancedSettings::RefreshOverride; these ranges are policy inputs, not mode IDs.
struct AdvancedDisplayRefreshOverride
{
  float frameRateMinimum{};
  float frameRateMaximum{};
  float refreshRateMinimumHz{};
  float refreshRateMaximumHz{};
  bool fallback{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return std::isfinite(frameRateMinimum) && std::isfinite(frameRateMaximum) &&
           std::isfinite(refreshRateMinimumHz) && std::isfinite(refreshRateMaximumHz) &&
           frameRateMinimum >= 0.0f && frameRateMinimum <= frameRateMaximum &&
           refreshRateMinimumHz >= 0.0f && refreshRateMinimumHz <= refreshRateMaximumHz;
  }

  bool operator==(const AdvancedDisplayRefreshOverride&) const = default;
};

//! Policy value snapshot; this type does not select a mode or mutate a display.
struct DisplayAdaptationPolicy
{
  DisplayAdaptationPolicyRevision revision;
  DisplayRefreshAdjustmentMode refreshAdjustment{DisplayRefreshAdjustmentMode::OFF};
  VideoModeWhitelistEligibility whitelistEligibility{VideoModeWhitelistEligibility::NOT_EVALUATED};
  //! Numerical whitelist keys and their exact native candidates. A group is a settings
  //! compatibility mapping only; it does not assert that distinct native identities are
  //! physically equivalent.
  std::vector<PhysicalModeWhitelistGroup> explicitWhitelistModeGroups;
  //! Unique persisted whitelist values that could not be resolved in the current catalogue.
  //! The original settings remain untouched; selection never treats these as eligible.
  std::size_t unresolvedWhitelistEntryCount{};
  bool doubleRefreshRatePreferred{};
  bool allowThreeToTwoPulldown{};
  std::vector<AdvancedDisplayRefreshOverride> advancedOverrides;

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (!revision.IsValid())
      return false;
    switch (refreshAdjustment)
    {
      case DisplayRefreshAdjustmentMode::OFF:
      case DisplayRefreshAdjustmentMode::ALWAYS:
      case DisplayRefreshAdjustmentMode::ON_START:
      case DisplayRefreshAdjustmentMode::ON_START_STOP:
        break;
      default:
        return false;
    }
    switch (whitelistEligibility)
    {
      case VideoModeWhitelistEligibility::NOT_CONFIGURED:
      case VideoModeWhitelistEligibility::NOT_EVALUATED:
      case VideoModeWhitelistEligibility::ELIGIBLE:
      case VideoModeWhitelistEligibility::INELIGIBLE:
        break;
      default:
        return false;
    }
    for (const auto& overrideValue : advancedOverrides)
    {
      if (!overrideValue.IsValid())
        return false;
    }
    if (whitelistEligibility == VideoModeWhitelistEligibility::NOT_CONFIGURED &&
        (!explicitWhitelistModeGroups.empty() || unresolvedWhitelistEntryCount != 0))
      return false;
    if (whitelistEligibility == VideoModeWhitelistEligibility::NOT_EVALUATED &&
        (!explicitWhitelistModeGroups.empty() || unresolvedWhitelistEntryCount == 0))
      return false;
    if (whitelistEligibility == VideoModeWhitelistEligibility::ELIGIBLE &&
        explicitWhitelistModeGroups.empty())
      return false;
    if (whitelistEligibility == VideoModeWhitelistEligibility::INELIGIBLE &&
        (!explicitWhitelistModeGroups.empty() || unresolvedWhitelistEntryCount == 0))
      return false;
    for (std::size_t i = 0; i < explicitWhitelistModeGroups.size(); ++i)
    {
      if (!explicitWhitelistModeGroups[i].IsValid())
        return false;
      for (std::size_t j = i + 1; j < explicitWhitelistModeGroups.size(); ++j)
      {
        if (explicitWhitelistModeGroups[i].HasSameNumericalKey(explicitWhitelistModeGroups[j]))
          return false;
      }
    }
    return true;
  }
};

enum class DisplayModeSelectionAction
{
  NONE,
  DEFER,
  RETAIN_CURRENT,
  SELECT_ALTERNATIVE,
};

enum class DisplayModeSelectionReason
{
  ADAPTATION_DISABLED,
  INVALID_POLICY,
  INVALID_CONTENT_EVIDENCE,
  INSUFFICIENT_QUALIFIED_CONTENT_EVIDENCE,
  INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY,
  AMBIGUOUS_WHITELIST_NATIVE_MODE_IDENTITY,
  CURRENT_MODE_ALREADY_SUITABLE,
  QUALIFIED_ALTERNATIVE_MODE_SELECTED,
  NO_PERMITTED_COMPATIBLE_MODE,
  EXPLICIT_OVERRIDE_APPLIED,
  EXPLICIT_OVERRIDE_UNAVAILABLE,
};

//! Pure selection result. It carries the exact catalogue/output authority needed by a later
//! controller; it is not a native request and does not grant mutation permission.
struct PhysicalDisplayModeSelectionDecision
{
  DisplayModeSelectionAction action{DisplayModeSelectionAction::DEFER};
  DisplayModeSelectionReason reason{
      DisplayModeSelectionReason::INSUFFICIENT_QUALIFIED_CONTENT_EVIDENCE};
  std::optional<QualifiedPhysicalDisplayMode> selectedMode;
  std::optional<std::uint64_t> cadenceMultiple;
  bool usedThreeToTwoPulldown{};
  std::optional<PlaybackSessionIdentity> session;
  std::optional<PlaybackContentRevision> contentRevision;
  std::optional<DisplayAdaptationPolicyRevision> policyRevision;
  std::optional<PhysicalOutputSurfaceAssociation> output;
  std::optional<PhysicalModeCatalogueIdentity> catalogue;

  [[nodiscard]] bool IsValid() const noexcept
  {
    switch (action)
    {
      case DisplayModeSelectionAction::NONE:
      case DisplayModeSelectionAction::DEFER:
        return !selectedMode && !cadenceMultiple && !usedThreeToTwoPulldown;
      case DisplayModeSelectionAction::RETAIN_CURRENT:
      case DisplayModeSelectionAction::SELECT_ALTERNATIVE:
        if (!selectedMode || !selectedMode->IsValid() || !output || !catalogue ||
            selectedMode->association != *output || selectedMode->catalogue != *catalogue ||
            !session || !session->IsValid() || !contentRevision || !contentRevision->IsValid() ||
            !policyRevision || !policyRevision->IsValid())
          return false;
        if (usedThreeToTwoPulldown)
          return !cadenceMultiple;
        if (reason == DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE ||
            reason == DisplayModeSelectionReason::EXPLICIT_OVERRIDE_UNAVAILABLE ||
            reason == DisplayModeSelectionReason::EXPLICIT_OVERRIDE_APPLIED)
          return !cadenceMultiple;
        return cadenceMultiple && *cadenceMultiple > 0;
    }
    return false;
  }
};

struct DisplayModeRequestIdentity
{
  //! Issuer lifetime scopes sequence so restart cannot reuse a live request identity.
  std::uint64_t issuerLifetime{};
  std::uint64_t sequence{};

  [[nodiscard]] bool IsValid() const noexcept { return issuerLifetime != 0 && sequence != 0; }
  bool operator==(const DisplayModeRequestIdentity&) const = default;
};

enum class DisplayModeRequestOrigin
{
  PLAYBACK_POLICY,
  PLAYBACK_SESSION_RESTORATION,
  EXPERIMENTAL_MANUAL,
};

enum class DisplayModeRequestPurpose
{
  PLAYBACK_ADAPTATION,
  PLAYBACK_RESTORATION,
  EXPERIMENTAL_MODE_CHANGE,
};

//! Desired mode only. It does not prove native submission, acknowledgement, or mutation.
struct PhysicalDisplayModeIntent
{
  DisplayModeRequestIdentity identity;
  DisplayModeRequestOrigin origin{DisplayModeRequestOrigin::PLAYBACK_POLICY};
  DisplayModeRequestPurpose purpose{DisplayModeRequestPurpose::PLAYBACK_ADAPTATION};
  std::optional<PlaybackSessionIdentity> session;
  PhysicalOutputSurfaceAssociation output;
  QualifiedPhysicalDisplayMode target;
  std::chrono::steady_clock::time_point admissionDeadline{};
  std::optional<PlaybackContentRevision> contentRevision;
  std::optional<DisplayAdaptationPolicyRevision> policyRevision;

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (!identity.IsValid() || !output.IsValid() || !target.IsValid() ||
        target.association != output ||
        admissionDeadline == std::chrono::steady_clock::time_point{})
      return false;

    switch (purpose)
    {
      case DisplayModeRequestPurpose::PLAYBACK_ADAPTATION:
        return origin == DisplayModeRequestOrigin::PLAYBACK_POLICY && session &&
               session->IsValid() && contentRevision && contentRevision->IsValid() &&
               policyRevision && policyRevision->IsValid();
      case DisplayModeRequestPurpose::PLAYBACK_RESTORATION:
        return origin == DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION && session &&
               session->IsValid() && policyRevision && policyRevision->IsValid() &&
               !contentRevision;
      case DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE:
        return origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL && !session &&
               !contentRevision && !policyRevision;
    }
    return false;
  }

  [[nodiscard]] bool IsQualifiedBy(
      const QualifiedPhysicalDisplaySnapshot& snapshot,
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::duration maximumObservationAge) const noexcept
  {
    return IsValid() && !IsExpired(now) && snapshot.CanRequestMode(now, maximumObservationAge) &&
           output == snapshot.inventory.association && snapshot.inventory.Contains(target);
  }

  [[nodiscard]] bool IsExpired(std::chrono::steady_clock::time_point now) const noexcept
  {
    return IsValid() && now >= admissionDeadline;
  }
};

struct PhysicalDisplayTransactionIdentity
{
  BackendScopedDisplayIdentity owner;
  std::uint64_t ownerLifetime{};
  std::uint64_t sequence{};
  DisplayModeRequestIdentity request;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return owner.IsValid() && ownerLifetime != 0 && sequence != 0 && request.IsValid();
  }

  bool operator==(const PhysicalDisplayTransactionIdentity&) const = default;
};

enum class PhysicalDisplayTransactionOutcomeKind
{
  NOT_ADMITTED,
  PENDING_ADMISSION,
  PREPARED,
  SUBMITTED,
  ACKNOWLEDGED,
  PHYSICALLY_VERIFIED,
  REJECTED,
  EXPIRED_BEFORE_SUBMISSION,
  SUPERSEDED_BEFORE_SUBMISSION,
  FAILED_BEFORE_SUBMISSION,
  FAILED_AFTER_SUBMISSION_RESOLVED,
  CANCELLED_AFTER_SUBMISSION_RESOLVED,
  UNRESOLVED_AFTER_SUBMISSION,
};

enum class PhysicalDisplayResolutionEvidenceKind
{
  NATIVE_FAILURE_CALLBACK,
  POST_ACKNOWLEDGEMENT_PHYSICAL_MISMATCH,
  OUTPUT_AUTHORITY_REPLACED,
};

//! Backend-owned witness for a conclusive post-submission failure or authority cancellation.
//! Timeout and local supersession are not resolution evidence.
struct PhysicalDisplayResolutionEvidence
{
  PhysicalDisplayResolutionEvidenceKind kind{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK};
  PhysicalDisplayTransactionIdentity transaction;
  std::optional<PhysicalDisplayModeObservation> physicalObservation;

  [[nodiscard]] bool IsValidFor(
      const PhysicalDisplayTransactionIdentity& expectedTransaction) const noexcept
  {
    if (!transaction.IsValid() || transaction != expectedTransaction)
      return false;

    switch (kind)
    {
      case PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK:
        return !physicalObservation;
      case PhysicalDisplayResolutionEvidenceKind::POST_ACKNOWLEDGEMENT_PHYSICAL_MISMATCH:
      case PhysicalDisplayResolutionEvidenceKind::OUTPUT_AUTHORITY_REPLACED:
        return physicalObservation && physicalObservation->IsStructurallyValid() &&
               physicalObservation->state == DisplayQualificationState::CURRENT &&
               physicalObservation->currentMode && physicalObservation->currentNativeModeIdentity;
    }
    return false;
  }
};

enum class NativeConfigurationReleaseState
{
  NOT_CREATED,
  OWNED,
  // Published only after the backend owner's real release succeeds and its callback/proxy
  // dispatch is quiescent. Physical verification alone does not imply this state.
  RELEASED,
};

//! Typed observation of a request's progress. Submitted/uncertain outcomes keep reconciliation
//! ownership; only exact physical verification proves the requested physical result.
struct PhysicalDisplayTransactionOutcome
{
  DisplayModeRequestIdentity request;
  //! Immutable origin of this request, retained through native reconciliation.
  DisplayModeRequestOrigin origin{DisplayModeRequestOrigin::PLAYBACK_POLICY};
  PhysicalDisplayTransactionOutcomeKind outcome{
      PhysicalDisplayTransactionOutcomeKind::NOT_ADMITTED};
  std::optional<PhysicalDisplayTransactionIdentity> transaction;
  std::optional<PhysicalDisplayModeObservation> verifiedPhysicalState;
  std::optional<PhysicalDisplayResolutionEvidence> resolutionEvidence;
  NativeConfigurationReleaseState nativeConfiguration{NativeConfigurationReleaseState::NOT_CREATED};

  [[nodiscard]] bool IsValid() const noexcept
  {
    if (!request.IsValid())
      return false;

    switch (origin)
    {
      case DisplayModeRequestOrigin::PLAYBACK_POLICY:
      case DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION:
      case DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL:
        break;
      default:
        return false;
    }

    switch (outcome)
    {
      case PhysicalDisplayTransactionOutcomeKind::NOT_ADMITTED:
      case PhysicalDisplayTransactionOutcomeKind::PENDING_ADMISSION:
      case PhysicalDisplayTransactionOutcomeKind::PREPARED:
      case PhysicalDisplayTransactionOutcomeKind::SUBMITTED:
      case PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED:
      case PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED:
      case PhysicalDisplayTransactionOutcomeKind::REJECTED:
      case PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION:
      case PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION:
      case PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION:
      case PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED:
      case PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED:
      case PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION:
        break;
      default:
        return false;
    }

    const bool submitted =
        outcome == PhysicalDisplayTransactionOutcomeKind::SUBMITTED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
    const bool prepared = outcome == PhysicalDisplayTransactionOutcomeKind::PREPARED;
    const bool resolvedPreSubmission =
        outcome == PhysicalDisplayTransactionOutcomeKind::REJECTED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION ||
        outcome == PhysicalDisplayTransactionOutcomeKind::SUPERSEDED_BEFORE_SUBMISSION ||
        outcome == PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
    if (submitted || prepared)
    {
      if (!transaction || !transaction->IsValid() || transaction->request != request)
        return false;
    }
    else if (transaction &&
             (!resolvedPreSubmission || !transaction->IsValid() || transaction->request != request))
      return false;

    if (nativeConfiguration != NativeConfigurationReleaseState::NOT_CREATED && !transaction)
      return false;
    if (transaction && nativeConfiguration == NativeConfigurationReleaseState::NOT_CREATED)
      return false;

    switch (nativeConfiguration)
    {
      case NativeConfigurationReleaseState::NOT_CREATED:
      case NativeConfigurationReleaseState::OWNED:
      case NativeConfigurationReleaseState::RELEASED:
        break;
      default:
        return false;
    }

    if (prepared && nativeConfiguration != NativeConfigurationReleaseState::OWNED)
      return false;

    if (resolvedPreSubmission)
    {
      if (transaction)
      {
        if (nativeConfiguration != NativeConfigurationReleaseState::RELEASED)
          return false;
      }
      else if (nativeConfiguration != NativeConfigurationReleaseState::NOT_CREATED)
        return false;
    }

    const bool unresolvedSubmission =
        outcome == PhysicalDisplayTransactionOutcomeKind::SUBMITTED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
    if (unresolvedSubmission && nativeConfiguration != NativeConfigurationReleaseState::OWNED)
      return false;

    const bool resolvedAfterSubmission =
        outcome == PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED ||
        outcome == PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED;
    if (resolvedAfterSubmission &&
        nativeConfiguration == NativeConfigurationReleaseState::NOT_CREATED)
      return false;

    const bool needsResolutionEvidence = resolvedAfterSubmission;
    if (needsResolutionEvidence)
    {
      if (!transaction || !resolutionEvidence || !resolutionEvidence->IsValidFor(*transaction))
        return false;
      if (outcome == PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED &&
          resolutionEvidence->kind ==
              PhysicalDisplayResolutionEvidenceKind::OUTPUT_AUTHORITY_REPLACED)
        return false;
      if (outcome == PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED &&
          resolutionEvidence->kind !=
              PhysicalDisplayResolutionEvidenceKind::OUTPUT_AUTHORITY_REPLACED)
        return false;
    }
    else if (resolutionEvidence)
      return false;

    const bool verified = outcome == PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
    if (verified)
    {
      if (!verifiedPhysicalState || !verifiedPhysicalState->IsStructurallyValid() ||
          verifiedPhysicalState->state != DisplayQualificationState::CURRENT ||
          !verifiedPhysicalState->currentMode || !verifiedPhysicalState->currentNativeModeIdentity)
        return false;
    }
    else if (verifiedPhysicalState)
      return false;

    return true;
  }

  [[nodiscard]] bool MatchesIntent(const PhysicalDisplayModeIntent& intent) const noexcept
  {
    if (!IsValid() || !intent.IsValid() || request != intent.identity || origin != intent.origin)
      return false;
    if (outcome == PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED)
      return verifiedPhysicalState && verifiedPhysicalState->association == intent.output &&
             verifiedPhysicalState->currentMode->Equivalent(intent.target.mode) &&
             verifiedPhysicalState->currentNativeModeIdentity ==
                 std::optional{intent.target.nativeModeIdentity};

    if (!resolutionEvidence)
      return true;

    if (resolutionEvidence->kind ==
        PhysicalDisplayResolutionEvidenceKind::POST_ACKNOWLEDGEMENT_PHYSICAL_MISMATCH)
    {
      const auto& observed = *resolutionEvidence->physicalObservation;
      const bool targetMatches =
          observed.association == intent.output &&
          observed.currentMode->Equivalent(intent.target.mode) &&
          observed.currentNativeModeIdentity == std::optional{intent.target.nativeModeIdentity};
      return observed.association == intent.output && !targetMatches;
    }

    if (resolutionEvidence->kind ==
        PhysicalDisplayResolutionEvidenceKind::OUTPUT_AUTHORITY_REPLACED)
      return !resolutionEvidence->physicalObservation->association.output.IsSamePhysicalOutput(
          intent.output.output);

    return true;
  }

  [[nodiscard]] bool IsPhysicallyVerified() const noexcept
  {
    return outcome == PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED && IsValid();
  }

  [[nodiscard]] bool HasOutstandingNativeReconciliation() const noexcept
  {
    return outcome == PhysicalDisplayTransactionOutcomeKind::SUBMITTED ||
           outcome == PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED ||
           outcome == PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  }

  [[nodiscard]] bool HasOutstandingNativeConfiguration() const noexcept
  {
    return nativeConfiguration == NativeConfigurationReleaseState::OWNED;
  }

  //! A terminal physical outcome alone does not release the backend's configuration owner.
  [[nodiscard]] bool CanStartAnotherNativeTransaction() const noexcept
  {
    return IsValid() && !HasOutstandingNativeReconciliation() &&
           !HasOutstandingNativeConfiguration();
  }
};

struct PlaybackSessionRequestIdentity
{
  PlaybackSessionIdentity session;
  DisplayModeRequestIdentity request;

  [[nodiscard]] bool IsValid() const noexcept { return session.IsValid() && request.IsValid(); }
  bool operator==(const PlaybackSessionRequestIdentity&) const = default;
};

struct PlaybackSessionTransactionIdentity
{
  PlaybackSessionIdentity session;
  PhysicalDisplayTransactionIdentity transaction;

  [[nodiscard]] bool IsValid() const noexcept { return session.IsValid() && transaction.IsValid(); }
};

struct KodiVerifiedPhysicalDisplayMode
{
  PlaybackSessionIdentity session;
  QualifiedPhysicalDisplayMode mode;
  PhysicalDisplayTransactionIdentity transaction;
  PhysicalDisplayModeObservation observation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return session.IsValid() && mode.IsValid() && transaction.IsValid() &&
           observation.IsStructurallyValid() &&
           observation.state == DisplayQualificationState::CURRENT && observation.currentMode &&
           observation.currentMode->Equivalent(mode.mode) &&
           observation.association == mode.association &&
           observation.currentNativeModeIdentity == std::optional{mode.nativeModeIdentity};
  }
};

struct PlaybackDisplaySessionProgress
{
  PlaybackContentRevision contentRevision;
  std::optional<KodiVerifiedPhysicalDisplayMode> lastKodiVerifiedMode;
  std::optional<PlaybackSessionRequestIdentity> pendingRequest;
  std::optional<PlaybackSessionTransactionIdentity> submittedTransaction;
  bool restorationObligation{};

  [[nodiscard]] bool IsValidFor(PlaybackSessionIdentity session) const noexcept
  {
    return contentRevision.IsValid() &&
           (!lastKodiVerifiedMode ||
            (lastKodiVerifiedMode->IsValid() && lastKodiVerifiedMode->session == session)) &&
           (!pendingRequest || (pendingRequest->IsValid() && pendingRequest->session == session)) &&
           (!submittedTransaction ||
            (submittedTransaction->IsValid() && submittedTransaction->session == session));
  }
};

//! Immutable-by-interface session snapshot. WithProgress changes only progress fields and
//! always retains the originally observed physical output and mode for restoration semantics.
class PlaybackDisplaySessionContract
{
public:
  [[nodiscard]] static std::optional<PlaybackDisplaySessionContract> Begin(
      PlaybackSessionIdentity session,
      PhysicalDisplayModeObservation originalPhysicalState,
      PlaybackContentRevision contentRevision,
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::duration maximumObservationAge)
  {
    if (!session.IsValid() || !contentRevision.IsValid() || !originalPhysicalState.currentMode ||
        !originalPhysicalState.currentNativeModeIdentity ||
        !originalPhysicalState.IsFresh(now, maximumObservationAge))
      return std::nullopt;

    PlaybackDisplaySessionProgress initial;
    initial.contentRevision = contentRevision;
    return PlaybackDisplaySessionContract{session, std::move(originalPhysicalState),
                                          std::move(initial)};
  }

  [[nodiscard]] PlaybackSessionIdentity Session() const noexcept { return m_session; }
  [[nodiscard]] const PhysicalDisplayModeObservation& OriginalPhysicalState() const noexcept
  {
    return m_originalPhysicalState;
  }
  [[nodiscard]] const PlaybackDisplaySessionProgress& Progress() const noexcept
  {
    return m_progress;
  }

  [[nodiscard]] std::optional<PlaybackDisplaySessionContract> WithProgress(
      PlaybackDisplaySessionProgress progress) const
  {
    if (!progress.IsValidFor(m_session))
      return std::nullopt;
    if (progress.lastKodiVerifiedMode &&
        !progress.lastKodiVerifiedMode->mode.association.output.IsSamePhysicalDisplay(
            m_originalPhysicalState.association.output))
      return std::nullopt;
    return PlaybackDisplaySessionContract{m_session, m_originalPhysicalState, std::move(progress)};
  }

private:
  PlaybackDisplaySessionContract(PlaybackSessionIdentity session,
                                 PhysicalDisplayModeObservation originalPhysicalState,
                                 PlaybackDisplaySessionProgress progress)
    : m_session(session),
      m_originalPhysicalState(std::move(originalPhysicalState)),
      m_progress(std::move(progress))
  {
  }

  PlaybackSessionIdentity m_session;
  PhysicalDisplayModeObservation m_originalPhysicalState;
  PlaybackDisplaySessionProgress m_progress;
};

} // namespace KODI::WINDOWING

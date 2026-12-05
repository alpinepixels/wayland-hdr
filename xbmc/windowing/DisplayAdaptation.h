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
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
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

//! Exact enumerated native colour mode. The backend supplies its identity and HDR semantics;
//! the shared policy does not interpret native enumeration values or infer WCG support.
struct NativePhysicalDisplayColourMode
{
  BackendScopedDisplayIdentity identity;
  bool hdrEnabled{};
  bool operator==(const NativePhysicalDisplayColourMode&) const = default;
};

//! Native colour facts from the same completed observation as the physical mode. An absent
//! value is unknown, not disabled or unsupported. These facts grant no presentation authority.
struct PhysicalDisplayColourObservation
{
  std::optional<bool> hdrSupported;
  std::optional<bool> hdrEnabled;
  std::optional<bool> wcgSupported;
  std::optional<bool> wcgEnabled;

  // Enumerated and independent-property colour witnesses are distinct contracts.
  std::optional<NativePhysicalDisplayColourMode> nativeMode{};
  std::vector<NativePhysicalDisplayColourMode> nativeModes{};
  std::optional<NativePhysicalDisplayColourMode> preferredNativeSdr{};

  [[nodiscard]] bool UsesNativeModes() const noexcept
  {
    return nativeMode.has_value() || !nativeModes.empty() || preferredNativeSdr.has_value();
  }

  [[nodiscard]] bool SupportsNativeMode(const NativePhysicalDisplayColourMode& mode) const noexcept
  {
    return std::find(nativeModes.begin(), nativeModes.end(), mode) != nativeModes.end();
  }

  [[nodiscard]] bool HasCompleteWitness() const noexcept
  {
    if (!UsesNativeModes())
      return hdrEnabled.has_value() && wcgEnabled.has_value();
    if (!nativeMode || !nativeMode->identity.IsValid() ||
        hdrEnabled != std::optional{nativeMode->hdrEnabled} || wcgEnabled || wcgSupported ||
        !SupportsNativeMode(*nativeMode))
      return false;
    for (std::size_t i = 0; i < nativeModes.size(); ++i)
    {
      if (!nativeModes[i].identity.IsValid() ||
          nativeModes[i].identity.backend != nativeMode->identity.backend)
        return false;
      for (std::size_t j = i + 1; j < nativeModes.size(); ++j)
        if (nativeModes[i].identity == nativeModes[j].identity)
          return false;
    }
    const bool supportsHdr = std::any_of(nativeModes.begin(), nativeModes.end(),
                                         [](const auto& mode) { return mode.hdrEnabled; });
    if (hdrSupported != std::optional{supportsHdr})
      return false;
    if (preferredNativeSdr &&
        (preferredNativeSdr->hdrEnabled || !SupportsNativeMode(*preferredNativeSdr)))
      return false;
    return true;
  }

  [[nodiscard]] std::optional<NativePhysicalDisplayColourMode> ResolveNativeHdrTarget(
      bool hdr) const
  {
    if (!UsesNativeModes() || !HasCompleteWitness())
      return std::nullopt;
    if (nativeMode->hdrEnabled == hdr)
      return nativeMode;
    if (!hdr)
      return preferredNativeSdr;
    std::optional<NativePhysicalDisplayColourMode> result;
    for (const auto& mode : nativeModes)
    {
      if (!mode.hdrEnabled)
        continue;
      if (result)
        return std::nullopt; // Ambiguous native HDR target: no guessed choice.
      result = mode;
    }
    return result;
  }

  bool operator==(const PhysicalDisplayColourObservation&) const = default;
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
  PhysicalDisplayColourObservation colour{};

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
  bool nativeHdrSubmission{};
  bool physicalHdrObservation{};
  bool physicalHdrVerification{};
  bool nativeWcgSubmission{};
  bool physicalWcgObservation{};
  bool physicalWcgVerification{};
  bool nativeColourModeSubmission{};
  bool nativeColourModeObservation{};
  bool nativeColourModeVerification{};

  [[nodiscard]] bool CanObserveColour(const PhysicalDisplayColourObservation& colour) const noexcept
  {
    return physicalHdrObservation && (colour.UsesNativeModes() ? nativeColourModeObservation
                                                              : physicalWcgObservation);
  }

  [[nodiscard]] bool CanVerifyColour(const PhysicalDisplayColourObservation& colour) const noexcept
  {
    return physicalHdrVerification && (colour.UsesNativeModes() ? nativeColourModeVerification
                                                                : physicalWcgVerification);
  }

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

enum class PhysicalDisplayAdaptationBackendState
{
  UNSUPPORTED,
  TEMPORARILY_UNAVAILABLE,
  DISABLED,
  BUSY,
  READY,
};

//! Backend facts used only to route playback policy. They grant no mutation authority themselves.
struct PhysicalDisplayAdaptationBackendStatus
{
  bool supported{};
  bool physicalOutputAvailable{};
  bool currentModeQualified{};
  bool nativeExecutionAvailable{};
  bool newRequestsPermitted{};
  bool transactionOutstanding{};
  bool colourRequestsPermitted{};

  [[nodiscard]] PhysicalDisplayAdaptationBackendState State() const noexcept
  {
    if (!supported)
      return PhysicalDisplayAdaptationBackendState::UNSUPPORTED;
    if (!physicalOutputAvailable || !currentModeQualified || !nativeExecutionAvailable)
      return PhysicalDisplayAdaptationBackendState::TEMPORARILY_UNAVAILABLE;
    if (transactionOutstanding)
      return PhysicalDisplayAdaptationBackendState::BUSY;
    if (!newRequestsPermitted)
      return PhysicalDisplayAdaptationBackendState::DISABLED;
    return PhysicalDisplayAdaptationBackendState::READY;
  }

  bool operator==(const PhysicalDisplayAdaptationBackendStatus&) const = default;
};

//! Once a backend owns the native adaptation contract, temporary loss of its authority or an
//! explicit disabled gate must defer playback adaptation rather than reactivate legacy actuation.
[[nodiscard]] inline bool UsesNativePlaybackDisplayAdaptation(
    const PhysicalDisplayAdaptationBackendStatus& status) noexcept
{
  return status.supported;
}

//! Legacy playback mode changes are eligible only for fullscreen video on Kodi's fullscreen root.
[[nodiscard]] constexpr bool IsPlaybackDisplayAdaptationEligible(bool fullscreenVideo,
                                                                 bool fullscreenRoot) noexcept
{
  return fullscreenVideo && fullscreenRoot;
}

enum class PhysicalDisplayIntentPublicationResult
{
  ACCEPTED,
  ACCEPTED_AND_SUPERSEDED_PENDING,
  TEMPORARILY_UNAVAILABLE,
  DISABLED,
  REJECTED,
  UNSUPPORTED,
};

enum class PhysicalDisplayIntentWithdrawalResult
{
  WITHDRAWN_BEFORE_PREPARATION,
  PREPARATION_CANCELLATION_REQUESTED,
  ALREADY_SUBMITTED,
  ALREADY_TERMINAL,
  NOT_FOUND,
  UNSUPPORTED,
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
    if (!IsStructurallyValid() || inventory.state != DisplayQualificationState::CURRENT ||
        !currentObservation ||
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

  //! Current state remains qualified while its event-driven publisher, device lifetime, complete
  //! catalogue and output association remain current. This is intentionally distinct from the
  //! timestamp age used to require newer evidence for a transaction verification.
  [[nodiscard]] bool HasQualifiedCurrentMode() const noexcept
  {
    if (!IsStructurallyValid() || inventory.state != DisplayQualificationState::CURRENT ||
        !currentObservation ||
        currentObservation->state != DisplayQualificationState::CURRENT ||
        !currentObservation->currentMode || !currentObservation->currentNativeModeIdentity ||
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

  [[nodiscard]] bool CanRequestMode() const noexcept
  {
    return capabilities.CanRequestAndVerifyModes() && HasQualifiedCurrentMode() &&
           !inventory.modes.empty();
  }

  [[nodiscard]] bool CanRequestMode(std::chrono::steady_clock::time_point now,
                                    std::chrono::steady_clock::duration maximumAge) const noexcept
  {
    // Preserve the legacy signature for callers. Current-state validity is event-driven; age is
    // not a substitute for invalidation. A submitted transaction still requires newer observed
    // generations in its reconciliation path.
    static_cast<void>(now);
    static_cast<void>(maximumAge);
    return CanRequestMode();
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

//! Identity carried with the stream-change envelope, never inferred from the newest parent item.
struct PlaybackDisplayContentIdentity
{
  PlaybackSessionIdentity session;
  PlaybackContentRevision revision;
  [[nodiscard]] bool IsValid() const noexcept { return session.IsValid() && revision.IsValid(); }
  bool operator==(const PlaybackDisplayContentIdentity&) const = default;
};

enum class PlaybackNativeColourRequirement;

//! Latest worker-published playback context used only to revoke unsubmitted native intents.
//! This value does not grant display, selection, or native execution authority.
struct PlaybackDisplayModeAuthorization
{
  PlaybackSessionIdentity session;
  PlaybackContentRevision contentRevision;
  bool itemBoundary{};
  bool stopped{};
  std::optional<PlaybackNativeColourRequirement> nativeColourRequirement;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return session.IsValid() && contentRevision.IsValid();
  }

  [[nodiscard]] bool IsRevoked() const noexcept { return itemBoundary || stopped; }
  bool operator==(const PlaybackDisplayModeAuthorization&) const = default;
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

//! Preserve the exact numeric value configured in RenderManager without substituting a stream
//! hint. Normal playback rates fit comfortably in this exact binary rational representation.
[[nodiscard]] inline std::optional<ExactPositiveRational>
ExactPositiveRationalFromFloat(float value) noexcept
{
  if (!std::isfinite(value) || value <= 0.0f)
    return std::nullopt;

  const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
  if ((bits >> 31) != 0)
    return std::nullopt;
  const std::uint32_t exponentBits = (bits >> 23) & 0xff;
  const std::uint32_t fraction = bits & 0x7fffff;
  if (exponentBits == 0xff || (exponentBits == 0 && fraction == 0))
    return std::nullopt;

  std::uint64_t numerator = exponentBits == 0 ? fraction : (fraction | 0x800000);
  int exponent = (exponentBits == 0 ? -126 : static_cast<int>(exponentBits) - 127) - 23;
  if (exponent >= 0)
  {
    if (exponent >= 64 || numerator > (std::numeric_limits<std::uint64_t>::max() >> exponent))
      return std::nullopt;
    numerator <<= exponent;
    return ExactPositiveRational{numerator, 1};
  }

  std::uint64_t denominator = 1;
  int denominatorShift = -exponent;
  while (denominatorShift > 0 && (numerator & 1) == 0)
  {
    numerator >>= 1;
    --denominatorShift;
  }
  if (denominatorShift >= 64)
    return std::nullopt;
  denominator <<= denominatorShift;
  return ExactPositiveRational{numerator, denominator};
}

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
  RENDER_MANAGER_CONFIGURATION,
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
                                 provenance == PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION ||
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

  bool operator==(const PlaybackEvidenceFact&) const = default;
};

//! Prospective processed-output requirement; does not confer physical or presentation authority.
enum class PlaybackNativeColourRequirement
{
  PRESERVE,
  REQUIRE_SDR,
  REQUIRE_HDR,
  //! Evaluation completed, but no native colour mutation is qualified.
  NO_NATIVE_ROUTE,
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
  PlaybackEvidenceFact<PlaybackNativeColourRequirement> nativeColourRequirement;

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
                     [](const auto& value) { return value.IsValid(); }) &&
           factValid(nativeColourRequirement,
                     [](const auto value)
                     {
                       return value == PlaybackNativeColourRequirement::PRESERVE ||
                              value == PlaybackNativeColourRequirement::REQUIRE_SDR ||
                              value == PlaybackNativeColourRequirement::REQUIRE_HDR ||
                               value == PlaybackNativeColourRequirement::NO_NATIVE_ROUTE;
                     }) &&
           (!nativeColourRequirement.value ||
            (nativeColourRequirement.IsQualified() &&
             nativeColourRequirement.provenance ==
                 PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION));
  }

  bool operator==(const PlaybackVideoContentEvidence&) const = default;
};

//! Merge only the prospective fact from the current decoded content. Absence explicitly revokes it.
[[nodiscard]] inline bool MergePlaybackNativeColourEvidence(
    PlaybackVideoContentEvidence& destination, const PlaybackVideoContentEvidence& decoded)
{
  if (!destination.IsValid() || !decoded.IsValid() || destination.session != decoded.session ||
      destination.contentRevision != decoded.contentRevision)
    return false;
  destination.nativeColourRequirement = decoded.nativeColourRequirement;
  return true;
}

//! Build evidence from exact stream rate/scale values. A demuxer hint remains provisional;
//! effective cadence is qualified only after the current decoded presentation establishes scan.
[[nodiscard]] inline PlaybackVideoContentEvidence MakePlaybackVideoContentEvidence(
    PlaybackSessionIdentity session,
    PlaybackContentRevision contentRevision,
    std::int32_t width,
    std::int32_t height,
    std::int64_t fpsRate,
    std::int64_t fpsScale,
    bool variableFrameRate,
    bool stills,
    bool configuredStream,
    std::optional<VideoScanType> decodedSourceScan = std::nullopt,
    std::optional<VideoScanType> executionScan = std::nullopt,
    std::optional<ExactPositiveRational> configuredPresentationCadence = std::nullopt)
{
  PlaybackVideoContentEvidence evidence;
  evidence.session = session;
  evidence.contentRevision = contentRevision;
  const auto provenance = configuredStream ? PlaybackEvidenceProvenance::CONFIGURED_STREAM
                                           : PlaybackEvidenceProvenance::DEMUXER_HINT;
  const auto qualification = configuredStream ? PlaybackEvidenceQualification::QUALIFIED
                                              : PlaybackEvidenceQualification::PROVISIONAL;
  if (width > 0 && height > 0)
    evidence.dimensions = {{VideoContentDimensions{width, height}}, provenance, qualification};

  if (fpsRate > 0 && fpsScale > 0)
  {
    const auto rate = static_cast<std::uint64_t>(fpsRate);
    const auto scale = static_cast<std::uint64_t>(fpsScale);
    const auto rateDivisor = std::gcd(rate, scale);
    const ExactPositiveRational exactRate{rate / rateDivisor, scale / rateDivisor};
    evidence.frameRate = {{exactRate}, provenance, qualification};
    if (!variableFrameRate)
    {
      constexpr std::uint64_t NANOSECONDS_PER_SECOND = 1'000'000'000;
      const auto durationNumerator = NANOSECONDS_PER_SECOND * scale;
      const auto durationDivisor = std::gcd(durationNumerator, rate);
      evidence.frameDurationNanoseconds = {
          {ExactPositiveRational{durationNumerator / durationDivisor, rate / durationDivisor}},
          provenance,
          qualification};
    }

    // DVDStreamInfo's rate is source metadata, not output cadence. A configured RenderManager
    // rate is joined only with the exact decoded source and matching progressive execution scan.
    if (configuredStream && decodedSourceScan)
    {
      evidence.scanType = {{*decodedSourceScan},
                           PlaybackEvidenceProvenance::DECODER_OUTPUT,
                           PlaybackEvidenceQualification::QUALIFIED};
      if (*decodedSourceScan == VideoScanType::PROGRESSIVE && executionScan == decodedSourceScan &&
          !variableFrameRate && !stills && configuredPresentationCadence &&
          configuredPresentationCadence->IsValid())
        evidence.effectivePresentationCadence = {
            {*configuredPresentationCadence},
            PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
            PlaybackEvidenceQualification::QUALIFIED};
    }
    else if (!configuredStream && decodedSourceScan)
    {
      evidence.scanType = {{*decodedSourceScan},
                           PlaybackEvidenceProvenance::DEMUXER_HINT,
                           PlaybackEvidenceQualification::PROVISIONAL};
    }
  }

  return evidence;
}

enum class DisplayRefreshAdjustmentMode
{
  OFF,
  ALWAYS,
  ON_START,
  ON_START_STOP,
};

[[nodiscard]] constexpr bool IsInitialOnlyDisplayRefreshAdjustment(
    DisplayRefreshAdjustmentMode mode) noexcept
{
  return mode == DisplayRefreshAdjustmentMode::ON_START ||
         mode == DisplayRefreshAdjustmentMode::ON_START_STOP;
}

//! An accepted initial-only request outlives the one-time opportunity that created it. Exact
//! content identity and the accepted request are both required to retain it on later passes.
[[nodiscard]] constexpr bool IsInitialOnlyPlaybackRequestEligible(
    DisplayRefreshAdjustmentMode mode,
    bool initialOpportunityPending,
    PlaybackContentRevision initialRevision,
    PlaybackContentRevision currentRevision,
    bool acceptedRequestMatches) noexcept
{
  return !IsInitialOnlyDisplayRefreshAdjustment(mode) || acceptedRequestMatches ||
         (initialOpportunityPending && initialRevision.IsValid() &&
          initialRevision == currentRevision);
}

//! KWin playback adaptation owns the complete native request only when both its read-only output
//! catalogue and output-management protocol are available. Current authority and permission are
//! separate status fields and must not trigger legacy fallback.
[[nodiscard]] constexpr bool HasNativePhysicalDisplayAdaptationCapability(
    bool outputCatalogueProtocolAvailable, bool outputManagementProtocolAvailable) noexcept
{
  return outputCatalogueProtocolAvailable && outputManagementProtocolAvailable;
}

[[nodiscard]] constexpr bool RequiresPlaybackModeRestoration(
    DisplayRefreshAdjustmentMode mode) noexcept
{
  return mode == DisplayRefreshAdjustmentMode::ALWAYS ||
         mode == DisplayRefreshAdjustmentMode::ON_START_STOP;
}

[[nodiscard]] constexpr bool ShouldBeginPlaybackModeRestoration(bool playbackStopped,
                                                                bool queuedNextItem,
                                                                bool restorationObligation) noexcept
{
  return playbackStopped && !queuedNextItem && restorationObligation;
}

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
  bool automaticHdr{};
  bool automaticSdr{};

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
  AMBIGUOUS_NATIVE_MODE_IDENTITY,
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

enum class PhysicalDisplayModeRequirement
{
  SELECT,
  RETAIN,
};

//! The exact mode target remains a witness even when RETAIN is selected. Unspecified colour
//! properties must be preserved; false explicitly requests disabling the property.
struct PhysicalDisplayConfigurationRequirement
{
  PhysicalDisplayModeRequirement mode{PhysicalDisplayModeRequirement::SELECT};
  std::optional<bool> hdr;
  std::optional<bool> wcg;
  bool requireColourWitness{};
  std::optional<NativePhysicalDisplayColourMode> nativeColourMode{};
  bool requireNativeColourWitness{};

  [[nodiscard]] bool IsLegacyModeOnly() const noexcept
  {
    return mode == PhysicalDisplayModeRequirement::SELECT && !hdr && !wcg &&
           !requireColourWitness && !nativeColourMode && !requireNativeColourWitness;
  }
};

enum class PhysicalDisplayConfigurationDecision
{
  INVALID,
  DEFER,
  UNSUPPORTED,
  NO_CHANGE,
  CHANGE_REQUIRED,
};

//! A pure configuration assessment, not publication, submission or restoration authority.
struct PhysicalDisplayConfigurationAssessment
{
  PhysicalDisplayConfigurationDecision decision{PhysicalDisplayConfigurationDecision::INVALID};
  bool changeMode{};
  bool changeHdr{};
  bool changeWcg{};
  bool changeNativeColourMode{};
};

//! Desired configuration. It does not prove native submission, acknowledgement, or mutation.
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
  PhysicalDisplayConfigurationRequirement configuration{};
  std::optional<PlaybackNativeColourRequirement> nativeColourRequirement;
  // Native display ownership spans playback item boundaries. Keep the existing
  // session field for item authorization; this is the application display session.
  std::optional<PlaybackSessionIdentity> displaySession{};

  [[nodiscard]] bool IsConfigurationValid() const noexcept
  {
    if (configuration.mode != PhysicalDisplayModeRequirement::SELECT &&
        configuration.mode != PhysicalDisplayModeRequirement::RETAIN)
      return false;
    if (configuration.requireNativeColourWitness &&
        (!configuration.requireColourWitness || configuration.wcg ||
         (configuration.hdr.has_value() != configuration.nativeColourMode.has_value())))
      return false;
    if (configuration.nativeColourMode &&
        (!configuration.requireNativeColourWitness ||
         !configuration.nativeColourMode->identity.IsValid() ||
         configuration.hdr != std::optional{configuration.nativeColourMode->hdrEnabled}))
      return false;
    if (purpose == DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE &&
        configuration.mode == PhysicalDisplayModeRequirement::RETAIN &&
        !configuration.hdr && !configuration.wcg)
      return false;
    if (!identity.IsValid() || !output.IsValid() || !target.IsValid() ||
        target.association != output ||
        admissionDeadline == std::chrono::steady_clock::time_point{})
      return false;

    if (displaySession && (!displaySession->IsValid() ||
        purpose == DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE ||
        (purpose == DisplayModeRequestPurpose::PLAYBACK_RESTORATION &&
         displaySession != session)))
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

  //! Legacy playback ingress remains mode-only. The explicitly gated KWin manual
  //! qualification path uses the separate configuration contract, not this predicate.
  [[nodiscard]] bool IsValid() const noexcept
  {
    return configuration.IsLegacyModeOnly() && IsConfigurationValid();
  }

  [[nodiscard]] bool IsQualifiedBy(
      const QualifiedPhysicalDisplaySnapshot& snapshot,
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::duration maximumObservationAge) const noexcept
  {
    static_cast<void>(maximumObservationAge);
    return IsValid() && !IsExpired(now) && snapshot.CanRequestMode() &&
           output == snapshot.inventory.association && snapshot.inventory.Contains(target);
  }

  [[nodiscard]] bool IsExpired(std::chrono::steady_clock::time_point now) const noexcept
  {
    return IsConfigurationValid() && now >= admissionDeadline;
  }
};

//! Evaluate the requested properties against one current, exact physical observation. The
//! retained mode is still required as a preservation witness, but no mode submission capability
//! is required when it will not change. Playback revision revalidation, restoration baseline
//! capture, and native execution remain separate owner-side obligations.
[[nodiscard]] inline PhysicalDisplayConfigurationAssessment AssessPhysicalDisplayConfiguration(
    const PhysicalDisplayModeIntent& intent,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    std::chrono::steady_clock::time_point now)
{
  using Decision = PhysicalDisplayConfigurationDecision;
  if (!intent.IsConfigurationValid() || intent.IsExpired(now))
    return {Decision::INVALID};
  if (intent.output != snapshot.inventory.association ||
      intent.target.catalogue != snapshot.inventory.catalogue)
    return {Decision::INVALID};
  if (!snapshot.capabilities.CanObserveModes() || !snapshot.HasQualifiedCurrentMode())
    return {Decision::DEFER};
  if (!snapshot.inventory.Contains(intent.target))
    return {Decision::INVALID};

  const auto& observed = *snapshot.currentObservation;
  const auto& capabilities = snapshot.capabilities;
  const bool modeMatches = observed.currentMode->Equivalent(intent.target.mode) &&
                           observed.currentNativeModeIdentity == intent.target.nativeModeIdentity;
  if (intent.configuration.mode == PhysicalDisplayModeRequirement::RETAIN && !modeMatches)
    return {Decision::INVALID};
  const bool changeMode = !modeMatches;
  if (changeMode && !snapshot.CanRequestMode())
    return {Decision::DEFER};

  if (!intent.configuration.IsLegacyModeOnly() &&
      intent.configuration.requireNativeColourWitness != observed.colour.UsesNativeModes())
    return {Decision::UNSUPPORTED};
  if (observed.colour.UsesNativeModes())
  {
    if (!intent.configuration.IsLegacyModeOnly() &&
        (!observed.colour.HasCompleteWitness() || !capabilities.CanObserveColour(observed.colour) ||
         !capabilities.CanVerifyColour(observed.colour)))
      return {Decision::DEFER};
    const auto& target = intent.configuration.nativeColourMode;
    if (target && !observed.colour.SupportsNativeMode(*target))
      return {Decision::UNSUPPORTED};
    const bool changeNative = target && target != observed.colour.nativeMode;
    if (changeNative && (!capabilities.nativeColourModeSubmission ||
                         !capabilities.physicalModeVerification))
      return {Decision::DEFER};
    return {changeMode || changeNative ? Decision::CHANGE_REQUIRED : Decision::NO_CHANGE,
            changeMode, changeNative && target->hdrEnabled != *observed.colour.hdrEnabled,
            false, changeNative};
  }
  if (intent.configuration.nativeColourMode)
    return {Decision::UNSUPPORTED};

  const auto assessColour = [](std::optional<bool> target, std::optional<bool> supported,
                               std::optional<bool> enabled, bool canObserve, bool canSubmit,
                               bool canVerify)
  {
    if (!target)
      return Decision::NO_CHANGE;
    if (!canObserve || !enabled)
      return Decision::DEFER;
    if (*target == *enabled)
      return Decision::NO_CHANGE;
    if (!supported)
      return Decision::DEFER;
    if (!*supported)
      return Decision::UNSUPPORTED;
    if (!canSubmit || !canVerify)
      return Decision::DEFER;
    return Decision::CHANGE_REQUIRED;
  };

  const auto hdr = assessColour(intent.configuration.hdr, observed.colour.hdrSupported,
                                observed.colour.hdrEnabled, capabilities.physicalHdrObservation,
                                capabilities.nativeHdrSubmission, capabilities.physicalHdrVerification);
  const auto wcg = assessColour(intent.configuration.wcg, observed.colour.wcgSupported,
                                observed.colour.wcgEnabled, capabilities.physicalWcgObservation,
                                capabilities.nativeWcgSubmission, capabilities.physicalWcgVerification);
  if (hdr == Decision::UNSUPPORTED || wcg == Decision::UNSUPPORTED)
    return {Decision::UNSUPPORTED};
  if (hdr == Decision::DEFER || wcg == Decision::DEFER)
    return {Decision::DEFER};
  const bool changeHdr = hdr == Decision::CHANGE_REQUIRED;
  const bool changeWcg = wcg == Decision::CHANGE_REQUIRED;
  // Verify the retained native mode after a colour-only transaction as well.
  if ((changeHdr || changeWcg) && !capabilities.physicalModeVerification)
    return {Decision::DEFER};
  if (!changeMode && !changeHdr && !changeWcg)
    return {Decision::NO_CHANGE};
  return {Decision::CHANGE_REQUIRED, changeMode, changeHdr, changeWcg};
}

//! Shared change qualification for nonlegacy native configuration. The retained properties
//! are part of the physical witness even when only one property is requested to change.
[[nodiscard]] inline bool IsPhysicalDisplayConfigurationChangeQualified(
    const PhysicalDisplayModeIntent& intent,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    std::chrono::steady_clock::time_point now)
{
  if (intent.configuration.IsLegacyModeOnly())
    return false;
  const auto assessment = AssessPhysicalDisplayConfiguration(intent, snapshot, now);
  return assessment.decision == PhysicalDisplayConfigurationDecision::CHANGE_REQUIRED &&
         snapshot.capabilities.physicalModeVerification &&
         snapshot.currentObservation && snapshot.currentObservation->colour.HasCompleteWitness() &&
         snapshot.capabilities.CanObserveColour(snapshot.currentObservation->colour) &&
         snapshot.capabilities.CanVerifyColour(snapshot.currentObservation->colour);
}

//! Prospective playback evidence is read-only. In particular, consuming a native
//! write slot must not revoke the very content authorization for that write.
[[nodiscard]] inline bool CanQualifyProspectiveNativeColour(
    const PhysicalDisplayAdaptationBackendStatus& backend,
    const QualifiedPhysicalDisplaySnapshot& snapshot) noexcept
{
  return backend.supported && snapshot.HasQualifiedCurrentMode() &&
         snapshot.currentObservation->colour.HasCompleteWitness() &&
         snapshot.capabilities.CanObserveColour(snapshot.currentObservation->colour);
}

//! Application-side publication qualification. Native permission is an independent backend fact;
//! a supported manual colour path never grants playback permission.
[[nodiscard]] inline bool IsPlaybackDisplayConfigurationQualified(
    const PhysicalDisplayModeIntent& intent,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const PhysicalDisplayAdaptationBackendStatus& backend,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::duration maximumObservationAge)
{
  if (intent.origin != DisplayModeRequestOrigin::PLAYBACK_POLICY &&
      intent.origin != DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION)
    return false;
  if (intent.configuration.IsLegacyModeOnly())
    return intent.IsQualifiedBy(snapshot, now, maximumObservationAge);
  return backend.colourRequestsPermitted &&
         IsPhysicalDisplayConfigurationChangeQualified(intent, snapshot, now);
}

enum class PlaybackDisplayRestorationDisposition
{
  NOT_REQUIRED,
  RESTORATION_REQUIRED,
  WAITING_FOR_NATIVE_RESOLUTION,
  AUTHORITY_TEMPORARILY_UNAVAILABLE,
  OUTPUT_REMOVED,
  OUTPUT_IDENTITY_MISMATCH,
  ORIGINAL_MODE_UNAVAILABLE,
  EXTERNAL_OWNERSHIP_SUPERSEDED,
  ALREADY_AT_ORIGINAL_MODE,
  RESTORATION_REQUESTED,
  RESTORATION_VERIFIED_AND_RELEASED,
  COLOUR_EFFECT_UNATTRIBUTED,
  COLOUR_RESTORATION_FAILED,
};

enum class PlaybackDisplayShutdownProgress
{
  COMPLETE,
  WAITING_FOR_PLAYBACK_STOP,
  WAITING_FOR_NATIVE_RESOLUTION,
  WAITING_FOR_RESTORATION,
  TERMINAL_UNRESTORABLE,
};

struct PlaybackDisplayShutdownAssessment
{
  PlaybackDisplayShutdownProgress progress{PlaybackDisplayShutdownProgress::COMPLETE};
  PlaybackDisplayRestorationDisposition restorationDisposition{
      PlaybackDisplayRestorationDisposition::NOT_REQUIRED};
  bool restorationObligation{};
  bool requestOutstanding{};
  bool nativeConfigurationOwned{};
  bool operator==(const PlaybackDisplayShutdownAssessment&) const = default;
};

//! Shutdown may release window-system authority only after native work is resolved and any
//! required restoration has completed. This decision does not manufacture cancellation evidence.
[[nodiscard]] constexpr PlaybackDisplayShutdownProgress AssessPlaybackDisplayShutdownProgress(
    bool playbackSessionActive,
    bool nativeRequestOrConfigurationOutstanding,
    bool restorationObligation,
    PlaybackDisplayRestorationDisposition disposition) noexcept
{
  using Progress = PlaybackDisplayShutdownProgress;
  using Disposition = PlaybackDisplayRestorationDisposition;
  if (playbackSessionActive)
    return Progress::WAITING_FOR_PLAYBACK_STOP;
  if (nativeRequestOrConfigurationOutstanding)
    return Progress::WAITING_FOR_NATIVE_RESOLUTION;
  if (!restorationObligation || disposition == Disposition::RESTORATION_VERIFIED_AND_RELEASED ||
      disposition == Disposition::ALREADY_AT_ORIGINAL_MODE)
    return Progress::COMPLETE;

  switch (disposition)
  {
    case Disposition::OUTPUT_REMOVED:
    case Disposition::OUTPUT_IDENTITY_MISMATCH:
    case Disposition::ORIGINAL_MODE_UNAVAILABLE:
    case Disposition::EXTERNAL_OWNERSHIP_SUPERSEDED:
    case Disposition::COLOUR_EFFECT_UNATTRIBUTED:
    case Disposition::COLOUR_RESTORATION_FAILED:
      return Progress::TERMINAL_UNRESTORABLE;
    case Disposition::NOT_REQUIRED:
    case Disposition::RESTORATION_REQUIRED:
    case Disposition::WAITING_FOR_NATIVE_RESOLUTION:
    case Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE:
    case Disposition::RESTORATION_REQUESTED:
    case Disposition::RESTORATION_VERIFIED_AND_RELEASED:
    case Disposition::ALREADY_AT_ORIGINAL_MODE:
      return Progress::WAITING_FOR_RESTORATION;
  }
  return Progress::WAITING_FOR_RESTORATION;
}

struct PlaybackRestorationTargetQualification
{
  PlaybackDisplayRestorationDisposition disposition{
      PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE};
  std::optional<QualifiedPhysicalDisplayMode> target;
};

//! Rebind only the original exact native mode identity to a current catalogue on the same stable
//! physical display. Numerical equivalence alone never selects a restoration target.
[[nodiscard]] inline PlaybackRestorationTargetQualification QualifyPlaybackRestorationTarget(
    const PhysicalDisplayModeObservation& original,
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    bool requireModeSubmission = true)
{
  using Disposition = PlaybackDisplayRestorationDisposition;
  if (!original.IsStructurallyValid() || original.state != DisplayQualificationState::CURRENT ||
      !original.currentMode || !original.currentNativeModeIdentity ||
      !snapshot.IsStructurallyValid())
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  if (!original.association.output.IsSamePhysicalDisplay(snapshot.inventory.association.output))
    return {Disposition::OUTPUT_IDENTITY_MISMATCH, std::nullopt};

  if (!snapshot.HasQualifiedCurrentMode() || !snapshot.capabilities.CanObserveModes() ||
      (requireModeSubmission && !snapshot.CanRequestMode()))
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};
  // Only an exact retained mode can omit native mode submission capability.
  if (!requireModeSubmission &&
      (snapshot.currentObservation->currentNativeModeIdentity != original.currentNativeModeIdentity ||
       !snapshot.currentObservation->currentMode->Equivalent(*original.currentMode)))
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  const auto found =
      std::find_if(snapshot.inventory.modes.begin(), snapshot.inventory.modes.end(),
                   [&](const auto& mode)
                   {
                     return mode.nativeModeIdentity == *original.currentNativeModeIdentity &&
                            mode.mode.Equivalent(*original.currentMode);
                   });
  if (found == snapshot.inventory.modes.end())
    return {Disposition::ORIGINAL_MODE_UNAVAILABLE, std::nullopt};

  return {Disposition::RESTORATION_REQUIRED, *found};
}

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

//! Exact, immutable completed observation at native preparation. It becomes the submitted
//! baseline only when this transaction crosses the native submission boundary. Never use
//! the playback session's original desktop baseline in its place.
struct PhysicalDisplayTransactionConfigurationBaseline
{
  PhysicalDisplayTransactionIdentity transaction;
  PhysicalDisplayModeObservation observation;

  [[nodiscard]] bool IsValidFor(
      const PhysicalDisplayTransactionIdentity& expected) const noexcept
  {
    return transaction.IsValid() && transaction == expected &&
           observation.IsStructurallyValid() &&
           observation.state == DisplayQualificationState::CURRENT && observation.currentMode &&
           observation.currentNativeModeIdentity && observation.colour.HasCompleteWitness();
  }

  [[nodiscard]] bool IsNewerObservation(const PhysicalDisplayModeObservation& current) const noexcept
  {
    return current.association == observation.association &&
           current.identity.publisher == observation.identity.publisher &&
           current.identity.generation > observation.identity.generation &&
           current.observedAt >= observation.observedAt;
  }

  bool operator==(const PhysicalDisplayTransactionConfigurationBaseline&) const = default;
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
  COLOUR_FAILED_CALLBACK_RECONCILED,
  COLOUR_ACKNOWLEDGED_UNVERIFIED,
};

//! Backend-owned witness for a conclusive post-submission failure or authority cancellation.
//! Timeout and local supersession are not resolution evidence.
struct PhysicalDisplayResolutionEvidence
{
  PhysicalDisplayResolutionEvidenceKind kind{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK};
  PhysicalDisplayTransactionIdentity transaction;
  std::optional<PhysicalDisplayModeObservation> physicalObservation;
  std::chrono::steady_clock::time_point terminalCallbackAt{};

  bool operator==(const PhysicalDisplayResolutionEvidence&) const = default;

  [[nodiscard]] bool IsValidFor(
      const PhysicalDisplayTransactionIdentity& expectedTransaction) const noexcept
  {
    if (!transaction.IsValid() || transaction != expectedTransaction)
      return false;

    const bool colourTerminal =
        kind == PhysicalDisplayResolutionEvidenceKind::COLOUR_FAILED_CALLBACK_RECONCILED ||
        kind == PhysicalDisplayResolutionEvidenceKind::COLOUR_ACKNOWLEDGED_UNVERIFIED;
    if (colourTerminal != (terminalCallbackAt != std::chrono::steady_clock::time_point{}))
      return false;
    switch (kind)
    {
      case PhysicalDisplayResolutionEvidenceKind::COLOUR_FAILED_CALLBACK_RECONCILED:
      case PhysicalDisplayResolutionEvidenceKind::COLOUR_ACKNOWLEDGED_UNVERIFIED:
        return !physicalObservation ||
               (physicalObservation->IsStructurallyValid() &&
                physicalObservation->state == DisplayQualificationState::CURRENT &&
                physicalObservation->currentMode && physicalObservation->currentNativeModeIdentity &&
                physicalObservation->colour.HasCompleteWitness() &&
                physicalObservation->observedAt > terminalCallbackAt);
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
  std::optional<PhysicalDisplayTransactionConfigurationBaseline> configurationBaseline{};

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

    if (configurationBaseline &&
        (!transaction || !configurationBaseline->IsValidFor(*transaction)))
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
      const bool colourTerminal = resolutionEvidence->kind ==
                                      PhysicalDisplayResolutionEvidenceKind::COLOUR_FAILED_CALLBACK_RECONCILED ||
                                  resolutionEvidence->kind ==
                                      PhysicalDisplayResolutionEvidenceKind::COLOUR_ACKNOWLEDGED_UNVERIFIED;
      if (colourTerminal &&
          (!configurationBaseline ||
           resolutionEvidence->terminalCallbackAt < configurationBaseline->observation.observedAt ||
           (resolutionEvidence->physicalObservation &&
            !configurationBaseline->IsNewerObservation(*resolutionEvidence->physicalObservation))))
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
      if (configurationBaseline &&
          (!configurationBaseline->IsNewerObservation(*verifiedPhysicalState) ||
           !verifiedPhysicalState->colour.HasCompleteWitness()))
        return false;
    }
    else if (verifiedPhysicalState)
      return false;

    return true;
  }

  [[nodiscard]] bool MatchesIntent(const PhysicalDisplayModeIntent& intent) const noexcept
  {
    if (!IsValid() || configurationBaseline || !intent.IsValid() || request != intent.identity ||
        origin != intent.origin)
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

//! The session chooses its restoration scope before the first native mutation. Colour-aware
//! sessions must know the complete independent properties or exact native colour mode.
//! Legacy mode-only sessions deliberately retain R69 semantics.
enum class PhysicalDisplayRestorationScope
{
  MODE_ONLY,
  MODE_AND_COLOUR,
};

[[nodiscard]] inline bool HasPhysicalConfigurationEvidence(
    const PhysicalDisplayModeObservation& observation,
    PhysicalDisplayRestorationScope scope) noexcept
{
  if (!observation.IsStructurallyValid() || observation.state != DisplayQualificationState::CURRENT ||
      !observation.currentMode || !observation.currentNativeModeIdentity)
    return false;
  switch (scope)
  {
    case PhysicalDisplayRestorationScope::MODE_ONLY:
      return true;
    case PhysicalDisplayRestorationScope::MODE_AND_COLOUR:
      return observation.colour.HasCompleteWitness();
  }
  return false;
}

//! A colour-aware automatic request must not outrun the decoded content decision.
[[nodiscard]] inline bool HasPlaybackNativeColourDecisionForAdmission(
    PhysicalDisplayRestorationScope scope,
    const PlaybackVideoContentEvidence& evidence,
    const DisplayAdaptationPolicy& policy) noexcept
{
  return scope == PhysicalDisplayRestorationScope::MODE_ONLY ||
         (!policy.automaticHdr && !policy.automaticSdr) ||
         evidence.nativeColourRequirement.IsQualified();
}

//! The optional target is policy, not physical evidence. No automatic WCG policy is implied.
[[nodiscard]] inline std::optional<bool> ResolvePlaybackNativeHdrTarget(
    const PlaybackVideoContentEvidence& evidence, const DisplayAdaptationPolicy& policy)
{
  if (!evidence.IsValid() || !evidence.nativeColourRequirement.IsQualified())
    return std::nullopt;
  if (*evidence.nativeColourRequirement.value == PlaybackNativeColourRequirement::REQUIRE_HDR &&
      policy.automaticHdr)
    return true;
  if (*evidence.nativeColourRequirement.value == PlaybackNativeColourRequirement::REQUIRE_SDR &&
      policy.automaticSdr)
    return false;
  return std::nullopt;
}

//! Use the same witness scope for all native mutations in a display session.
[[nodiscard]] inline std::optional<PhysicalDisplayConfigurationRequirement>
BuildPlaybackConfigurationRequirement(PhysicalDisplayRestorationScope scope,
                                     const PhysicalDisplayModeObservation& current,
                                     bool changeMode,
                                     std::optional<bool> desiredHdr)
{
  if (!HasPhysicalConfigurationEvidence(current, scope))
    return std::nullopt;
  if (scope == PhysicalDisplayRestorationScope::MODE_ONLY)
    return changeMode && !desiredHdr ? std::optional{PhysicalDisplayConfigurationRequirement{}}
                                    : std::nullopt;
  if (!changeMode && (!desiredHdr || desiredHdr == current.colour.hdrEnabled))
    return std::nullopt;
  PhysicalDisplayConfigurationRequirement requirement;
  requirement.mode = changeMode ? PhysicalDisplayModeRequirement::SELECT
                                : PhysicalDisplayModeRequirement::RETAIN;
  // Preserve unrequested colours at native preparation; do not turn an observation into
  // a stale explicit target. The witness scope is independent of the requested mutations.
  if (desiredHdr && desiredHdr != current.colour.hdrEnabled)
  {
    if (current.colour.UsesNativeModes())
    {
      requirement.nativeColourMode = current.colour.ResolveNativeHdrTarget(*desiredHdr);
      if (!requirement.nativeColourMode && (!changeMode || *desiredHdr))
        return std::nullopt;
    }
    // A missing native colour target cannot cancel an independently qualified
    // refresh change. Retain the observed colour with the full native witness.
    if (!current.colour.UsesNativeModes() || requirement.nativeColourMode)
      requirement.hdr = desiredHdr;
  }
  requirement.requireColourWitness = true;
  requirement.requireNativeColourWitness = current.colour.UsesNativeModes();
  return requirement;
}

enum class PhysicalDisplayConfigurationComparison
{
  UNKNOWN,
  MATCH,
  MISMATCH,
};

//! Compare exact configuration values, not observation generations or support flags. Missing
//! evidence must neither certify restoration nor be interpreted as an external colour change.
[[nodiscard]] inline PhysicalDisplayConfigurationComparison ComparePhysicalDisplayConfiguration(
    const PhysicalDisplayModeObservation& current,
    const PhysicalDisplayModeObservation& reference,
    PhysicalDisplayRestorationScope scope) noexcept
{
  using Comparison = PhysicalDisplayConfigurationComparison;
  if (!HasPhysicalConfigurationEvidence(current, scope) ||
      !HasPhysicalConfigurationEvidence(reference, scope))
    return Comparison::UNKNOWN;
  if (scope == PhysicalDisplayRestorationScope::MODE_AND_COLOUR &&
      current.colour.UsesNativeModes() != reference.colour.UsesNativeModes())
    return Comparison::UNKNOWN;
  if (!current.association.output.IsSamePhysicalDisplay(reference.association.output) ||
      current.currentNativeModeIdentity != reference.currentNativeModeIdentity ||
      !current.currentMode->Equivalent(*reference.currentMode))
    return Comparison::MISMATCH;
  if (scope == PhysicalDisplayRestorationScope::MODE_AND_COLOUR)
  {
    if (current.colour.UsesNativeModes())
    {
      if (current.colour.nativeMode->identity.backend != reference.colour.nativeMode->identity.backend)
        return Comparison::UNKNOWN;
      if (current.colour.nativeMode != reference.colour.nativeMode)
        return Comparison::MISMATCH;
    }
    else if (current.colour.hdrEnabled != reference.colour.hdrEnabled ||
             current.colour.wcgEnabled != reference.colour.wcgEnabled)
      return Comparison::MISMATCH;
  }
  return Comparison::MATCH;
}

//! The observed effect is not an attribution of ownership. In particular, a divergent
//! configuration may be a partial application or an external change; it must not be promoted
//! into either a successful request or an unchanged-baseline failure by this comparison.
enum class PhysicalDisplayConfigurationEffect
{
  UNKNOWN,
  BASELINE_UNCHANGED,
  TARGET_SATISFIED,
  DIVERGED,
};

//! Compare the exact submitted native baseline and a newer completed observation from the
//! same publisher. The session's original desktop baseline is a different contract and must
//! not be substituted here. This is prospective validation, not native resolution authority.
[[nodiscard]] inline PhysicalDisplayConfigurationEffect AssessPhysicalConfigurationEffect(
    const PhysicalDisplayModeIntent& intent,
    const PhysicalDisplayModeObservation& submittedBaseline,
    const PhysicalDisplayModeObservation& observed) noexcept
{
  using Effect = PhysicalDisplayConfigurationEffect;
  using Comparison = PhysicalDisplayConfigurationComparison;
  constexpr auto scope = PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  if (!intent.IsConfigurationValid() || intent.configuration.IsLegacyModeOnly() ||
      !HasPhysicalConfigurationEvidence(submittedBaseline, scope) ||
      !HasPhysicalConfigurationEvidence(observed, scope) ||
      submittedBaseline.association != intent.output || observed.association != intent.output ||
      observed.identity.publisher != submittedBaseline.identity.publisher ||
      observed.identity.generation <= submittedBaseline.identity.generation ||
      observed.observedAt < submittedBaseline.observedAt)
    return Effect::UNKNOWN;

  if (intent.configuration.mode == PhysicalDisplayModeRequirement::RETAIN &&
      (submittedBaseline.currentNativeModeIdentity != intent.target.nativeModeIdentity ||
       !submittedBaseline.currentMode->Equivalent(intent.target.mode)))
    return Effect::UNKNOWN;

  if (intent.configuration.requireNativeColourWitness != submittedBaseline.colour.UsesNativeModes() ||
      submittedBaseline.colour.UsesNativeModes() != observed.colour.UsesNativeModes())
    return Effect::UNKNOWN;
  if (submittedBaseline.colour.UsesNativeModes())
  {
    if (intent.configuration.wcg ||
        (intent.configuration.hdr && !intent.configuration.nativeColourMode) ||
        submittedBaseline.colour.nativeMode->identity.backend !=
            observed.colour.nativeMode->identity.backend)
      return Effect::UNKNOWN;
    const auto& expected = intent.configuration.nativeColourMode ? intent.configuration.nativeColourMode
                                                                : submittedBaseline.colour.nativeMode;
    if (!submittedBaseline.colour.SupportsNativeMode(*expected))
      return Effect::UNKNOWN;
    if (observed.currentMode->Equivalent(intent.target.mode) &&
        observed.currentNativeModeIdentity == intent.target.nativeModeIdentity &&
        observed.colour.nativeMode == expected)
      return Effect::TARGET_SATISFIED;
    return ComparePhysicalDisplayConfiguration(observed, submittedBaseline, scope) == Comparison::MATCH
               ? Effect::BASELINE_UNCHANGED : Effect::DIVERGED;
  }
  if (intent.configuration.nativeColourMode)
    return Effect::UNKNOWN;

  const auto expectedHdr = intent.configuration.hdr ? intent.configuration.hdr
                                                    : submittedBaseline.colour.hdrEnabled;
  const auto expectedWcg = intent.configuration.wcg ? intent.configuration.wcg
                                                    : submittedBaseline.colour.wcgEnabled;
  if (observed.currentMode->Equivalent(intent.target.mode) &&
      observed.currentNativeModeIdentity == intent.target.nativeModeIdentity &&
      observed.colour.hdrEnabled == expectedHdr && observed.colour.wcgEnabled == expectedWcg)
    return Effect::TARGET_SATISFIED;
  if (ComparePhysicalDisplayConfiguration(observed, submittedBaseline, scope) == Comparison::MATCH)
    return Effect::BASELINE_UNCHANGED;
  return Effect::DIVERGED;
}

//! A physical success must prove every requested and preserved property against the exact
//! native baseline, not merely match the desired mode. Native release remains a separate gate.
//! Existing mode-only ingress/outcome matching is deliberately unchanged until C3 integration.
[[nodiscard]] inline bool MatchesVerifiedPhysicalConfigurationOutcome(
    const PhysicalDisplayTransactionOutcome& outcome,
    const PhysicalDisplayModeIntent& intent) noexcept
{
  if (intent.configuration.IsLegacyModeOnly())
    return outcome.IsPhysicallyVerified() && outcome.MatchesIntent(intent);
  return outcome.IsPhysicallyVerified() && outcome.request == intent.identity &&
         outcome.origin == intent.origin && outcome.configurationBaseline &&
         AssessPhysicalConfigurationEffect(intent, outcome.configurationBaseline->observation,
                                           *outcome.verifiedPhysicalState) ==
             PhysicalDisplayConfigurationEffect::TARGET_SATISFIED;
}

//! Only a token-bound terminal callback and its independently qualified observation (if
//! available) can resolve native colour failure. Unknown or divergent effect never grants
//! restoration ownership; it is an explicit terminal-unrestorable result for this session.
[[nodiscard]] inline std::optional<PhysicalDisplayConfigurationEffect>
AssessTerminalColourConfigurationEffect(const PhysicalDisplayTransactionOutcome& outcome,
                                        const PhysicalDisplayModeIntent& intent) noexcept
{
  using Kind = PhysicalDisplayResolutionEvidenceKind;
  using Effect = PhysicalDisplayConfigurationEffect;
  if (intent.configuration.IsLegacyModeOnly() || !intent.IsConfigurationValid() ||
      !outcome.IsValid() || outcome.request != intent.identity || outcome.origin != intent.origin ||
      outcome.outcome != PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED ||
      !outcome.configurationBaseline || !outcome.resolutionEvidence ||
      outcome.configurationBaseline->observation.association != intent.output)
    return std::nullopt;
  const auto& evidence = *outcome.resolutionEvidence;
  if (evidence.kind != Kind::COLOUR_FAILED_CALLBACK_RECONCILED &&
      evidence.kind != Kind::COLOUR_ACKNOWLEDGED_UNVERIFIED)
    return std::nullopt;
  if (!evidence.physicalObservation)
    return Effect::UNKNOWN;
  const auto effect = AssessPhysicalConfigurationEffect(
      intent, outcome.configurationBaseline->observation, *evidence.physicalObservation);
  if (effect == Effect::UNKNOWN ||
      (evidence.kind == Kind::COLOUR_ACKNOWLEDGED_UNVERIFIED && effect == Effect::TARGET_SATISFIED))
    return std::nullopt;
  return effect;
}

//! Playback may track a colour-bearing transaction before verification, but must not consume
//! an unqualified terminal failure as proof of its physical effect.
[[nodiscard]] inline bool MatchesPlaybackDisplayConfigurationOutcome(
    const PhysicalDisplayTransactionOutcome& outcome,
    const PhysicalDisplayModeIntent& intent) noexcept
{
  if (intent.configuration.IsLegacyModeOnly())
    return outcome.MatchesIntent(intent);
  if (!intent.IsConfigurationValid() || !outcome.IsValid() || outcome.request != intent.identity ||
      outcome.origin != intent.origin)
    return false;
  if (outcome.transaction)
  {
    if (!outcome.configurationBaseline ||
        outcome.configurationBaseline->observation.association != intent.output)
      return false;
    const auto& baseline = outcome.configurationBaseline->observation;
    if (intent.configuration.requireNativeColourWitness != baseline.colour.UsesNativeModes() ||
        (intent.configuration.nativeColourMode &&
         !baseline.colour.SupportsNativeMode(*intent.configuration.nativeColourMode)))
      return false;
    if (intent.configuration.mode == PhysicalDisplayModeRequirement::RETAIN &&
        (baseline.currentNativeModeIdentity != intent.target.nativeModeIdentity ||
         !baseline.currentMode->Equivalent(intent.target.mode)))
      return false;
  }
  using Outcome = PhysicalDisplayTransactionOutcomeKind;
  switch (outcome.outcome)
  {
    case Outcome::PHYSICALLY_VERIFIED:
      return MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent);
    case Outcome::FAILED_AFTER_SUBMISSION_RESOLVED:
      return AssessTerminalColourConfigurationEffect(outcome, intent).has_value();
    case Outcome::CANCELLED_AFTER_SUBMISSION_RESOLVED:
      return false;
    default:
      return true;
  }
}

struct KodiVerifiedPhysicalDisplayMode
{
  PlaybackSessionIdentity session;
  QualifiedPhysicalDisplayMode mode;
  PhysicalDisplayTransactionIdentity transaction;
  PhysicalDisplayModeObservation observation;
  PhysicalDisplayRestorationScope scope{PhysicalDisplayRestorationScope::MODE_ONLY};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return session.IsValid() && mode.IsValid() && transaction.IsValid() &&
           HasPhysicalConfigurationEvidence(observation, scope) &&
           observation.currentMode->Equivalent(mode.mode) &&
           observation.association == mode.association &&
           observation.currentNativeModeIdentity == std::optional{mode.nativeModeIdentity};
  }
};

//! Construct a restoration owner only from a verified outcome with the exact session scope.
//! A native ACK or a failed/partially satisfied configuration cannot produce this record.
[[nodiscard]] inline std::optional<KodiVerifiedPhysicalDisplayMode>
MakeKodiVerifiedPhysicalConfiguration(
    const PhysicalDisplayTransactionOutcome& outcome,
    const PhysicalDisplayModeIntent& intent,
    PlaybackSessionIdentity displaySession,
    PhysicalDisplayRestorationScope scope)
{
  const auto expectedScope = intent.configuration.IsLegacyModeOnly()
                                 ? PhysicalDisplayRestorationScope::MODE_ONLY
                                 : PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  if (intent.origin == DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL ||
      scope != expectedScope || !MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent))
    return std::nullopt;
  KodiVerifiedPhysicalDisplayMode record{displaySession, intent.target, *outcome.transaction,
                                        *outcome.verifiedPhysicalState, scope};
  if (!record.IsValid())
    return std::nullopt;
  return record;
}

//! A colour-aware owner must distinguish missing evidence from a proven external change.
[[nodiscard]] inline PhysicalDisplayConfigurationComparison CompareCurrentKodiVerifiedConfiguration(
    const PhysicalDisplayModeObservation& current,
    const KodiVerifiedPhysicalDisplayMode& verified) noexcept
{
  if (!verified.IsValid())
    return PhysicalDisplayConfigurationComparison::UNKNOWN;
  const auto comparison =
      ComparePhysicalDisplayConfiguration(current, verified.observation, verified.scope);
  // A stale replay or a contradictory payload for one observation identity cannot revoke a
  // colour-aware owner. A different publisher/lifetime is qualified by the caller's snapshot.
  if (verified.scope == PhysicalDisplayRestorationScope::MODE_AND_COLOUR &&
      current.association == verified.observation.association &&
      current.identity.publisher == verified.observation.identity.publisher &&
      (current.identity.generation < verified.observation.identity.generation ||
       (current.identity.generation == verified.observation.identity.generation &&
        comparison == PhysicalDisplayConfigurationComparison::MISMATCH)))
    return PhysicalDisplayConfigurationComparison::UNKNOWN;
  return comparison;
}

//! Compatibility predicate for existing R69 mode-only callers.
[[nodiscard]] inline bool IsCurrentKodiVerifiedPhysicalMode(
    const PhysicalDisplayModeObservation& current,
    const KodiVerifiedPhysicalDisplayMode& verified) noexcept
{
  return CompareCurrentKodiVerifiedConfiguration(current, verified) ==
         PhysicalDisplayConfigurationComparison::MATCH;
}

//! Result of deciding whether a stopped display session may restore its original configuration.
//! This is a value assessment only; execution remains with CApplicationPlayer and the native owner.
struct PlaybackDisplayRestorationAssessment
{
  PlaybackDisplayRestorationDisposition disposition{
      PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE};
  std::optional<QualifiedPhysicalDisplayMode> target;
  PhysicalDisplayConfigurationRequirement configuration{};
};

[[nodiscard]] inline PlaybackDisplayRestorationAssessment AssessPlaybackDisplayRestoration(
    const std::optional<PhysicalDisplayModeObservation>& original,
    const std::optional<KodiVerifiedPhysicalDisplayMode>& lastKodiVerifiedMode,
    const QualifiedPhysicalDisplaySnapshot* snapshot,
    bool physicalOutputAvailable,
    bool nativeTransactionOutstanding,
    PhysicalDisplayRestorationScope scope = PhysicalDisplayRestorationScope::MODE_ONLY)
{
  using Disposition = PlaybackDisplayRestorationDisposition;
  using Comparison = PhysicalDisplayConfigurationComparison;
  if (nativeTransactionOutstanding)
    return {Disposition::WAITING_FOR_NATIVE_RESOLUTION, std::nullopt};
  if (!original || !original->IsStructurallyValid() ||
      original->state != DisplayQualificationState::CURRENT || !original->currentMode ||
      !original->currentNativeModeIdentity)
    return {Disposition::ORIGINAL_MODE_UNAVAILABLE, std::nullopt};
  if (!snapshot)
    return {physicalOutputAvailable ? Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE
                                    : Disposition::OUTPUT_REMOVED,
            std::nullopt};
  if (!snapshot->IsStructurallyValid())
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};
  if (!original->association.output.IsSamePhysicalDisplay(snapshot->inventory.association.output))
    return {Disposition::OUTPUT_IDENTITY_MISMATCH, std::nullopt};
  if (!snapshot->HasQualifiedCurrentMode())
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  const auto& current = *snapshot->currentObservation;
  // Never let a legacy call silently reduce the scope of a colour-aware verified owner.
  if ((lastKodiVerifiedMode && lastKodiVerifiedMode->scope != scope) ||
      !HasPhysicalConfigurationEvidence(*original, scope) ||
      !HasPhysicalConfigurationEvidence(current, scope))
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  const bool colourAware = scope == PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  const auto& capabilities = snapshot->capabilities;
  if (colourAware && (!capabilities.CanObserveModes() || !capabilities.CanObserveColour(current.colour) ||
                      current.colour.UsesNativeModes() != original->colour.UsesNativeModes()))
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  // Even an apparently restored baseline must not be certified using a replay older than the
  // last verified transaction. Legacy mode-only assessment remains unchanged.
  if (colourAware && lastKodiVerifiedMode &&
      CompareCurrentKodiVerifiedConfiguration(current, *lastKodiVerifiedMode) == Comparison::UNKNOWN)
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};
  if (ComparePhysicalDisplayConfiguration(current, *original, scope) == Comparison::MATCH)
    return {Disposition::ALREADY_AT_ORIGINAL_MODE, std::nullopt};

  if (!lastKodiVerifiedMode)
    return {Disposition::EXTERNAL_OWNERSHIP_SUPERSEDED, std::nullopt};
  const auto ownership = CompareCurrentKodiVerifiedConfiguration(current, *lastKodiVerifiedMode);
  if (ownership == Comparison::UNKNOWN)
    return {colourAware ? Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE
                        : Disposition::EXTERNAL_OWNERSHIP_SUPERSEDED,
            std::nullopt};
  if (ownership == Comparison::MISMATCH)
    return {Disposition::EXTERNAL_OWNERSHIP_SUPERSEDED, std::nullopt};

  // For R70, the unchanged exact native mode is a preservation witness rather than a mutation.
  const bool changeMode = current.currentNativeModeIdentity != original->currentNativeModeIdentity ||
                          !current.currentMode->Equivalent(*original->currentMode);
  const auto qualified = QualifyPlaybackRestorationTarget(*original, *snapshot,
                                                          !colourAware || changeMode);
  if (!qualified.target || !colourAware)
    return {qualified.disposition, qualified.target};

  if (current.colour.UsesNativeModes())
  {
    const auto& targetColour = original->colour.nativeMode;
    if (!capabilities.physicalModeVerification || !capabilities.CanVerifyColour(current.colour) ||
        !current.colour.SupportsNativeMode(*targetColour) ||
        (targetColour != current.colour.nativeMode && !capabilities.nativeColourModeSubmission))
      return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};
    PhysicalDisplayConfigurationRequirement configuration;
    configuration.mode = changeMode ? PhysicalDisplayModeRequirement::SELECT
                                    : PhysicalDisplayModeRequirement::RETAIN;
    configuration.hdr = targetColour->hdrEnabled;
    configuration.nativeColourMode = targetColour;
    configuration.requireColourWitness = true;
    configuration.requireNativeColourWitness = true;
    return {qualified.disposition, qualified.target, configuration};
  }

  const bool changeHdr = current.colour.hdrEnabled != original->colour.hdrEnabled;
  const bool changeWcg = current.colour.wcgEnabled != original->colour.wcgEnabled;
  // Require the ability to verify all preserved properties, not only those being changed.
  if (!capabilities.physicalModeVerification || !capabilities.physicalHdrVerification ||
      !capabilities.physicalWcgVerification ||
      (changeHdr && (!capabilities.nativeHdrSubmission || current.colour.hdrSupported != true)) ||
      (changeWcg && (!capabilities.nativeWcgSubmission || current.colour.wcgSupported != true)))
    return {Disposition::AUTHORITY_TEMPORARILY_UNAVAILABLE, std::nullopt};

  PhysicalDisplayConfigurationRequirement configuration;
  configuration.mode = changeMode ? PhysicalDisplayModeRequirement::SELECT
                                  : PhysicalDisplayModeRequirement::RETAIN;
  configuration.hdr = original->colour.hdrEnabled;
  configuration.wcg = original->colour.wcgEnabled;
  return {qualified.disposition, qualified.target, configuration};
}

[[nodiscard]] inline PlaybackDisplayRestorationAssessment AssessPlaybackDisplayRestoration(
    const std::optional<PhysicalDisplayModeObservation>& original,
    const std::optional<KodiVerifiedPhysicalDisplayMode>& lastKodiVerifiedMode,
    const std::optional<QualifiedPhysicalDisplaySnapshot>& snapshot,
    bool physicalOutputAvailable,
    bool nativeTransactionOutstanding,
    PhysicalDisplayRestorationScope scope = PhysicalDisplayRestorationScope::MODE_ONLY)
{
  return AssessPlaybackDisplayRestoration(original, lastKodiVerifiedMode,
                                         snapshot ? &*snapshot : nullptr, physicalOutputAvailable,
                                         nativeTransactionOutstanding, scope);
}

struct PlaybackDisplaySessionProgress
{
  PlaybackContentRevision contentRevision;
  std::optional<KodiVerifiedPhysicalDisplayMode> lastKodiVerifiedMode;
  std::optional<PlaybackSessionRequestIdentity> pendingRequest;
  std::optional<PlaybackSessionTransactionIdentity> submittedTransaction;
  bool restorationObligation{};
  PlaybackDisplayRestorationDisposition restorationDisposition{
      PlaybackDisplayRestorationDisposition::NOT_REQUIRED};

  [[nodiscard]] bool IsValidFor(PlaybackSessionIdentity session) const noexcept
  {
    const bool validRestorationDisposition =
        restorationDisposition >= PlaybackDisplayRestorationDisposition::NOT_REQUIRED &&
        restorationDisposition <=
            PlaybackDisplayRestorationDisposition::COLOUR_RESTORATION_FAILED;
    return contentRevision.IsValid() && validRestorationDisposition &&
           (!lastKodiVerifiedMode ||
            (lastKodiVerifiedMode->IsValid() && lastKodiVerifiedMode->session == session)) &&
           (!pendingRequest || (pendingRequest->IsValid() && pendingRequest->session == session)) &&
           (!submittedTransaction ||
            (submittedTransaction->IsValid() && submittedTransaction->session == session));
  }
};

//! Immutable-by-interface session snapshot. WithProgress changes only progress fields and
//! always retains the originally observed physical configuration and restoration scope.
class PlaybackDisplaySessionContract
{
public:
  [[nodiscard]] static std::optional<PlaybackDisplaySessionContract> Begin(
      PlaybackSessionIdentity session,
      PhysicalDisplayModeObservation originalPhysicalState,
      PlaybackContentRevision contentRevision,
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::duration maximumObservationAge,
      PhysicalDisplayRestorationScope scope = PhysicalDisplayRestorationScope::MODE_ONLY)
  {
    static_cast<void>(maximumObservationAge);
    if (!session.IsValid() || !contentRevision.IsValid() ||
        !HasPhysicalConfigurationEvidence(originalPhysicalState, scope))
      return std::nullopt;

    PlaybackDisplaySessionProgress initial;
    initial.contentRevision = contentRevision;
    return PlaybackDisplaySessionContract{session, std::move(originalPhysicalState),
                                          std::move(initial), scope};
  }

  [[nodiscard]] PlaybackSessionIdentity Session() const noexcept { return m_session; }
  [[nodiscard]] const PhysicalDisplayModeObservation& OriginalPhysicalState() const noexcept
  {
    return m_originalPhysicalState;
  }
  [[nodiscard]] PhysicalDisplayRestorationScope RestorationScope() const noexcept
  {
    return m_scope;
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
        (progress.lastKodiVerifiedMode->scope != m_scope ||
         !progress.lastKodiVerifiedMode->mode.association.output.IsSamePhysicalDisplay(
             m_originalPhysicalState.association.output)))
      return std::nullopt;
    return PlaybackDisplaySessionContract{m_session, m_originalPhysicalState, std::move(progress),
                                          m_scope};
  }

private:
  PlaybackDisplaySessionContract(PlaybackSessionIdentity session,
                                 PhysicalDisplayModeObservation originalPhysicalState,
                                 PlaybackDisplaySessionProgress progress,
                                 PhysicalDisplayRestorationScope scope)
    : m_session(session),
      m_originalPhysicalState(std::move(originalPhysicalState)),
      m_progress(std::move(progress)),
      m_scope(scope)
  {
  }

  PlaybackSessionIdentity m_session;
  PhysicalDisplayModeObservation m_originalPhysicalState;
  PlaybackDisplaySessionProgress m_progress;
  PhysicalDisplayRestorationScope m_scope;
};

} // namespace KODI::WINDOWING

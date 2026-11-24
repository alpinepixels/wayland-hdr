/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/AppParams.h"
#include "rendering/GraphicsSessionAuthority.h"
#include "rendering/RenderSystemTypes.h"

#include <optional>
#include <string_view>
#include <vector>

namespace KODI::VIDEO::SELECTION
{

//! The source of the effective value after applying CLI, saved, and default precedence.
enum class PreferenceSource
{
  COMMAND_LINE,
  SAVED,
  DEFAULT,
  STREAM_CONSTRAINT,
};

//! Preference layers keep an omitted CLI override distinct from an explicit Auto value.
template<typename Preference>
struct PreferenceLayers
{
  std::optional<Preference> commandLineOverride;
  std::optional<Preference> savedPreference;
  Preference defaultPreference{};
};

template<typename Preference>
struct EffectivePreference
{
  Preference value{};
  PreferenceSource source{PreferenceSource::DEFAULT};
};

template<typename Preference>
[[nodiscard]] constexpr EffectivePreference<Preference> ResolvePreference(
    const PreferenceLayers<Preference>& layers) noexcept
{
  if (layers.commandLineOverride)
    return {*layers.commandLineOverride, PreferenceSource::COMMAND_LINE};
  if (layers.savedPreference)
    return {*layers.savedPreference, PreferenceSource::SAVED};
  return {layers.defaultPreference, PreferenceSource::DEFAULT};
}

struct ParsedDecoderPreference
{
  bool valid{true};
  std::optional<StartupDecodeOverride> preference;
};

struct EffectiveStartupDecoderPreference
{
  bool valid{true};
  StartupDecodeOverride value{StartupDecodeOverride::AUTO};
  PreferenceSource source{PreferenceSource::DEFAULT};
};

[[nodiscard]] inline ParsedDecoderPreference ParseSavedDecoderPreference(std::string_view value)
{
  if (value.empty())
    return {};
  if (value == "auto")
    return {true, StartupDecodeOverride::AUTO};
  if (value == "vulkan")
    return {true, StartupDecodeOverride::VULKAN};
  if (value == "vaapi")
    return {true, StartupDecodeOverride::VAAPI};
  if (value == "software")
    return {true, StartupDecodeOverride::SOFTWARE};
  return {false, std::nullopt};
}

//! Resolve playback decoder preference without letting invalid lower-priority saved data defeat CLI.
[[nodiscard]] inline EffectiveStartupDecoderPreference ResolveStartupDecoderPreference(
    std::optional<StartupDecodeOverride> commandLineOverride,
    std::optional<std::string_view> savedValue)
{
  const auto isValid = [](StartupDecodeOverride value)
  {
    return value == StartupDecodeOverride::AUTO || value == StartupDecodeOverride::VULKAN ||
           value == StartupDecodeOverride::VAAPI || value == StartupDecodeOverride::SOFTWARE;
  };

  if (commandLineOverride)
    return {isValid(*commandLineOverride), *commandLineOverride, PreferenceSource::COMMAND_LINE};
  if (!savedValue || savedValue->empty())
    return {};

  const auto parsed = ParseSavedDecoderPreference(*savedValue);
  if (!parsed.valid || !parsed.preference)
    return {false, StartupDecodeOverride::AUTO, PreferenceSource::SAVED};
  return {true, *parsed.preference, PreferenceSource::SAVED};
}

//! Capability assessment supplied by the owning probe or qualification subsystem.
//!
//! UNKNOWN and every failure state reject the candidate. QUALIFIED is an assertion by the
//! evidence owner that all mandatory requirements have been checked. For Vulkan rendering,
//! that includes hardware rendering and the required driver/rendering features; loader,
//! instance, or device presence alone is not sufficient. SOFTWARE_IMPLEMENTATION identifies
//! a Vulkan implementation that is software-rendered and therefore cannot qualify as the
//! hardware Vulkan renderer preferred by Auto.
enum class CapabilityState
{
  UNKNOWN,
  //! This capability dimension imposes no stream requirement; it is not final qualification.
  NOT_REQUIRED,
  //! An independently established shared processing path exists for provisional admission.
  //! This is deliberately weaker than QUALIFIED and cannot satisfy C3 final qualification.
  SHARED_PATH_AVAILABLE,
  //! The primary decoder may be prepared, but a mandatory downstream processing path is pending.
  //! This is an explicit provisional-only state and never proves that processing is supported.
  PROVISIONAL_PRIMARY_PROCESSING_PENDING,
  NOT_COMPILED,
  UNAVAILABLE,
  UNQUALIFIED,
  BACKEND_IDENTITY_MISMATCH,
  SOFTWARE_IMPLEMENTATION,
  RENDERER_INCOMPATIBLE,
  STREAM_REQUIREMENTS_UNSUPPORTED,
  RESOURCE_INCOMPATIBLE,
  PROCESSING_REQUIREMENTS_UNSUPPORTED,
  TEMPORARILY_UNAVAILABLE,
  QUALIFIED,
};

//! Stable, typed explanation for an excluded candidate or unsatisfied request.
enum class RejectionReason
{
  NONE,
  UNKNOWN_QUALIFICATION,
  BACKEND_NOT_COMPILED,
  BACKEND_UNAVAILABLE,
  QUALIFICATION_FAILED,
  BACKEND_IDENTITY_MISMATCH,
  SOFTWARE_RENDERING_ONLY,
  RENDERER_DECODER_INCOMPATIBLE,
  STREAM_REQUIREMENTS_UNSUPPORTED,
  RESOURCE_INCOMPATIBLE,
  PROCESSING_REQUIREMENTS_UNSUPPORTED,
  TEMPORARY_RESOURCE_UNAVAILABLE,
  DUPLICATE_CAPABILITY,
  INVALID_BACKEND,
  INVALID_PREFERENCE,
  RENDERER_NOT_RESOLVED,
  GRAPHICS_SESSION_NOT_COMMITTED,
  GRAPHICS_SESSION_STALE,
  NOT_REQUESTED,
};

struct RendererCapability
{
  RenderBackend backend{RenderBackend::UNKNOWN};
  CapabilityState state{CapabilityState::UNKNOWN};
};

struct RendererCandidateDecision
{
  RenderBackend backend{RenderBackend::UNKNOWN};
  bool eligible{false};
  RejectionReason reason{RejectionReason::UNKNOWN_QUALIFICATION};
};

struct RendererSelectionResult
{
  StartupRendererOverride requested{StartupRendererOverride::AUTO};
  bool requestValid{true};
  bool requestCanBeSatisfied{false};
  bool preferredCandidateTemporarilyUnavailable{false};
  RejectionReason requestRejection{RejectionReason::NONE};

  //! Decisions use stable Vulkan, OpenGL order, independent of capability input order.
  std::vector<RendererCandidateDecision> decisions;
  //! Qualified candidates in preference order. Initialization is a later decision.
  std::vector<RenderBackend> orderedEligibleCandidates;
};

//! Overall decoder evidence plus renderer-specific compatibility evidence.
struct DecoderCapability
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  CapabilityState state{CapabilityState::UNKNOWN};
  CapabilityState vulkanRendererCompatibility{CapabilityState::UNKNOWN};
  CapabilityState openGlRendererCompatibility{CapabilityState::UNKNOWN};
};

struct DecoderCandidateDecision
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  bool eligible{false};
  RejectionReason reason{RejectionReason::UNKNOWN_QUALIFICATION};
};

struct DecoderSelectionResult
{
  RenderBackend renderer{RenderBackend::UNKNOWN};
  StartupDecodeOverride requested{StartupDecodeOverride::AUTO};
  bool requestValid{true};
  bool requestCanBeSatisfied{false};
  bool preferredCandidateTemporarilyUnavailable{false};
  RejectionReason requestRejection{RejectionReason::NONE};

  //! Decisions follow stable renderer-dependent priority order.
  std::vector<DecoderCandidateDecision> decisions;
  //! Qualified candidates in preference order. Decoder opening is a later decision.
  std::vector<StartupDecodeOverride> orderedEligibleCandidates;
};

//! Facts required before it is lawful to prepare a decoder candidate.
//!
//! Backend/stream facts must be QUALIFIED before a candidate may be prepared. mandatoryProcessing
//! may additionally use PROVISIONAL_PRIMARY_PROCESSING_PENDING when primary decode can be opened
//! but a downstream requirement awaits picture metadata. rendererResourceCompatibility is
//! different: UNKNOWN means exact renderer import/upload is deferred until a decoded resource
//! exists. This record never declares final decoder qualification; C3 remains authoritative.
struct DecoderPreparationCapability
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  CapabilityState compiledAndRegistered{CapabilityState::UNKNOWN};
  CapabilityState operationalAvailability{CapabilityState::UNKNOWN};
  CapabilityState streamRequirements{CapabilityState::UNKNOWN};
  CapabilityState mandatoryProcessing{CapabilityState::UNKNOWN};
  CapabilityState rendererResourceCompatibility{CapabilityState::UNKNOWN};
};

enum class DecoderPreparationEligibility
{
  INELIGIBLE,
  PROVISIONAL_ELIGIBLE,
};

struct DecoderPreparationDecision
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  DecoderPreparationEligibility eligibility{DecoderPreparationEligibility::INELIGIBLE};
  RejectionReason reason{RejectionReason::UNKNOWN_QUALIFICATION};
  bool rendererResourceEvidencePending{false};
  bool mandatoryProcessingEvidencePending{false};
};

struct DecoderAttemptOrderResult
{
  std::optional<KODI::RENDERING::GraphicsSessionIdentity> graphicsSession;
  RenderBackend renderer{RenderBackend::UNKNOWN};
  StartupDecodeOverride requested{StartupDecodeOverride::AUTO};
  bool sessionValid{false};
  bool requestValid{true};
  bool requestCanBeSatisfied{false};
  bool preferredCandidateTemporarilyUnavailable{false};
  RejectionReason requestRejection{RejectionReason::NONE};
  std::vector<DecoderPreparationDecision> decisions;
  //! Candidates permitted to start preparation, in C1's established stable order.
  std::vector<StartupDecodeOverride> orderedProvisionalCandidates;

  [[nodiscard]] bool IsCurrent(
      const KODI::RENDERING::CGraphicsSessionAuthority& authority) const
  {
    return sessionValid && graphicsSession && authority.IsCurrent(*graphicsSession);
  }
};

//! C1-owned backend order before per-stream evidence is collected.
//!
//! This is only the stable preference order. It does not qualify any decoder. Production
//! consumers must use ResolveProvisionalDecoderAttemptOrder() once owner evidence is available.
struct DecoderBackendAttemptOrder
{
  bool requestValid{true};
  bool requestCompatible{true};
  RejectionReason rejection{RejectionReason::NONE};
  std::vector<StartupDecodeOverride> orderedBackends;
};

//! Resolve a renderer preference to a deterministic ranking of qualified candidates.
[[nodiscard]] RendererSelectionResult ResolveRendererSelection(
    StartupRendererOverride requested, const std::vector<RendererCapability>& capabilities);

//! Return the stable order in which startup may gather qualification evidence.
//!
//! This is a provisional initialization order, not an eligibility result. Each attempt must be
//! assessed again with ResolveRendererSelection using evidence from the owning graphics backend.
[[nodiscard]] std::vector<RenderBackend> GetRendererStartupAttemptOrder(
    StartupRendererOverride requested);

//! Resolve decoder candidates for one qualified renderer candidate.
//!
//! The supplied backend must be present in the renderer result's qualified candidate list.
//! This function ranks decoder capabilities only; it does not probe hardware or open a decoder.
[[nodiscard]] DecoderSelectionResult ResolveDecoderSelection(
    const RendererSelectionResult& rendererSelection,
    RenderBackend renderer,
    StartupDecodeOverride requested,
    const std::vector<DecoderCapability>& capabilities);

//! Build deterministic decoder preparation order from the committed graphics-session owner.
//!
//! This is permission to prepare candidates, not a qualification result or decoder commitment.
//! Unknown exact renderer resource evidence can remain pending; backend/stream facts must be
//! qualified, while the specific primary-processing-pending state permits only primary decoder
//! preparation. The caller must revalidate the returned session with IsCurrent() before beginning
//! preparation. Final qualification still flows through C3 and ResolveDecoderSelection.
[[nodiscard]] DecoderAttemptOrderResult ResolveProvisionalDecoderAttemptOrder(
    const KODI::RENDERING::CGraphicsSessionAuthority& graphicsSession,
    StartupDecodeOverride requested,
    const std::vector<DecoderPreparationCapability>& capabilities);

//! Return C1's renderer-dependent decoder preference order without claiming capability.
[[nodiscard]] DecoderBackendAttemptOrder ResolveDecoderBackendAttemptOrder(
    RenderBackend renderer, StartupDecodeOverride requested);

//! Stable diagnostic label for a typed policy rejection.
[[nodiscard]] const char* RejectionReasonName(RejectionReason reason) noexcept;

} // namespace KODI::VIDEO::SELECTION

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoSelectionPolicy.h"
#include "VideoRenderers/LibPlacebo/LibplaceboResourcePreparationTransaction.h"
#include "rendering/GraphicsExecutionContext.h"
#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <optional>
#include <vector>

namespace KODI::VIDEO::SELECTION
{

//! Whether a fact is mandatory for this stream/candidate.
enum class EvidenceRequirement
{
  REQUIRED,
  NOT_REQUIRED,
  OPTIONAL_UNOBSERVED,
  UNKNOWN_MANDATORY,
};

//! One fact supplied by the subsystem that owns the capability.
struct CapabilityEvidence
{
  EvidenceRequirement requirement{EvidenceRequirement::REQUIRED};
  CapabilityState state{CapabilityState::UNKNOWN};

  [[nodiscard]] static constexpr CapabilityEvidence Qualified() noexcept
  {
    return {EvidenceRequirement::REQUIRED, CapabilityState::QUALIFIED};
  }
  [[nodiscard]] static constexpr CapabilityEvidence WithState(CapabilityState value) noexcept
  {
    return {EvidenceRequirement::REQUIRED, value};
  }
  [[nodiscard]] static constexpr CapabilityEvidence NotRequired() noexcept
  {
    return {EvidenceRequirement::NOT_REQUIRED, CapabilityState::UNKNOWN};
  }
  [[nodiscard]] static constexpr CapabilityEvidence OptionalUnobserved() noexcept
  {
    return {EvidenceRequirement::OPTIONAL_UNOBSERVED, CapabilityState::UNKNOWN};
  }
  [[nodiscard]] static constexpr CapabilityEvidence UnknownRequirement() noexcept
  {
    return {EvidenceRequirement::UNKNOWN_MANDATORY, CapabilityState::UNKNOWN};
  }
};

//! A requirement imposed by an observed stream feature.
//!
//! Optional features that have not appeared yet are not a codec-wide rejection. Once a stream
//! makes a feature mandatory, its per-decoder support must be positively qualified.
struct StreamFeatureEvidence
{
  EvidenceRequirement requirement{EvidenceRequirement::OPTIONAL_UNOBSERVED};
  CapabilityState preservation{CapabilityState::UNKNOWN};
};

struct VideoStreamProcessingRequirements
{
  StreamFeatureEvidence staticColourMetadata;
  StreamFeatureEvidence dynamicMetadata;
  StreamFeatureEvidence dolbyVisionBaseLayer;
  StreamFeatureEvidence dolbyVisionRpu;
  StreamFeatureEvidence dolbyVisionEnhancementLayer;
  StreamFeatureEvidence deinterlacing;
};

//! A renderer identity committed after complete graphics initialization.
//!
//! This is intentionally distinct from a requested preference or a qualified startup candidate.
//! The context is optional for software upload paths; hardware compatibility requires exact
//! execution/device identity evidence in addition to the committed backend.
struct ActiveRendererIdentity
{
  RenderBackend backend{RenderBackend::UNKNOWN};
  bool committed{false};
  std::optional<KODI::RENDERING::GraphicsExecutionContextIdentity> executionContext;
};

//! Renderer-specific consumption evidence supplied by the actual importer/upload owner.
struct RendererResourceEvidence
{
  std::optional<KODI::RENDERING::GraphicsExecutionContextIdentity> executionContext;
  CapabilityEvidence resourceConsumption;
  CapabilityEvidence formatModifierCompatibility;
  CapabilityEvidence crossDeviceTransfer;
};

//! Exact owner evidence from one imported picture, bound to its preparation and graph identities.
struct ExactRendererResourceEvidence
{
  KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity preparation;
  RendererResourceEvidence renderer;

  [[nodiscard]] bool IsQualifiedFor(
      const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
      uint64_t graphGeneration) const noexcept;
};

//! Convert a successful renderer-owner import into evidence for this exact picture/context only.
//! Failed or stale evidence remains UNKNOWN; it never manufactures a positive qualification.
[[nodiscard]] ExactRendererResourceEvidence MakeExactRendererResourceEvidence(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence& imported,
    const KODI::RENDERING::GraphicsExecutionContextIdentity& expectedContext,
    uint64_t expectedGraphGeneration);

//! Decoder facts collected from existing capability owners for one stream.
//!
//! This is evidence input only: it owns no hardware handle, probes no device, and does not open a
//! decoder. Codec/profile identifiers remain owned by their producer; this layer consumes only
//! the producer's typed support facts and never carries a codec table.
struct DecoderBackendEvidence
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  CapabilityEvidence compiledAndRegistered;
  CapabilityEvidence operationalAvailability;
  CapabilityEvidence codecProfile;
  CapabilityEvidence chromaAndBitDepth;
  uint32_t streamWidth{};
  uint32_t streamHeight{};
  CapabilityEvidence streamDimensions;
  CapabilityEvidence streamPixelFormat;
  CapabilityEvidence decoderOutputResource;
  CapabilityEvidence requiredExtensions;
  CapabilityEvidence decodeQueueOperation;
  CapabilityEvidence ffmpegHardwareConfiguration;
  CapabilityEvidence mandatoryProcessing;
  VideoStreamProcessingRequirements streamProcessing;

  KODI::RENDERING::GraphicsPhysicalDeviceIdentity decoderDevice;
  std::optional<KODI::RENDERING::GraphicsExecutionContextIdentity> decoderExecutionContext;
  RendererResourceEvidence vulkanRenderer;
  RendererResourceEvidence openGlRenderer;

  //! Static eligibility and opening a decoder are separate outcomes. C3 never opens it.
  enum class AdmissionOutcome
  {
    NOT_ATTEMPTED,
    OPENED,
    REJECTED,
    TEMPORARILY_UNAVAILABLE,
  } admission{AdmissionOutcome::NOT_ATTEMPTED};
};

struct DecoderQualificationDecision
{
  StartupDecodeOverride backend{StartupDecodeOverride::AUTO};
  bool eligibleForActiveRenderer{false};
  CapabilityState decoderState{CapabilityState::UNKNOWN};
  CapabilityState rendererCompatibility{CapabilityState::UNKNOWN};
  RejectionReason rejection{RejectionReason::UNKNOWN_QUALIFICATION};
  DecoderBackendEvidence::AdmissionOutcome admission{
      DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED};
};

struct DecoderCapabilityQualificationResult
{
  RenderBackend activeRenderer{RenderBackend::UNKNOWN};
  bool activeRendererValid{false};
  RejectionReason rendererRejection{RejectionReason::RENDERER_NOT_RESOLVED};
  //! Unique backend records consumable by C1's decoder resolver; this layer does not rank them.
  std::vector<DecoderCapability> capabilities;
  std::vector<DecoderQualificationDecision> decisions;
};

//! Convert authoritative decoder and renderer evidence into C1 capability records.
//!
//! `rendererSelection` records startup qualification; `activeRenderer` must independently name
//! the backend actually committed after full initialization. The active backend must be present
//! in the qualified startup result. No decoder preference is accepted or modified here.
[[nodiscard]] DecoderCapabilityQualificationResult QualifyDecoderCapabilities(
    const RendererSelectionResult& rendererSelection,
    const ActiveRendererIdentity& activeRenderer,
    const std::vector<DecoderBackendEvidence>& evidence);

//! Production-facing overload that derives active renderer identity from the committed session
//! owner and revalidates it after qualification. It never reads a saved/pending preference.
[[nodiscard]] DecoderCapabilityQualificationResult QualifyDecoderCapabilities(
    const RendererSelectionResult& rendererSelection,
    const KODI::RENDERING::CGraphicsSessionAuthority& graphicsSession,
    const std::vector<DecoderBackendEvidence>& evidence);

} // namespace KODI::VIDEO::SELECTION

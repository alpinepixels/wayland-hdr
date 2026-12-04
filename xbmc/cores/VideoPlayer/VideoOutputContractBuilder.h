/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputCoordinator.h"
#include "VideoGuiCompositeParticipant.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

enum class OutputPreparationSupport
{
  UNSUPPORTED,
  SUPPORTED,
};

enum class OutputMetadataPreparationKind
{
  PREPARED_RESOURCE,
  NATIVE_SDR,
  // Native Vulkan HDR10/PQ signalling owned by Gamescope WSI. Not a Kodi
  // image-description resource and never permission to create a swapchain.
  GAMESCOPE_WSI_HDR10,
};

struct PhysicalOutputSurfacePreparation
{
  uint64_t generation{0};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{0};
  OutputColorRange range{OutputColorRange::FULL};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
};

// A republished runtime-owned description is not an ordinary external description.
// Retain its exact physical identity across collector qualification lifetimes.
struct RetainedRuntimeMetadataIdentity
{
  OutputOwnerInstanceIdentity owner;
  OutputTransitionCorrelation correlation;
  OutputResourceToken token;
  [[nodiscard]] bool IsValid() const
  {
    return owner.IsValid() && correlation.IsValid() && token.IsValid();
  }
  bool operator==(const RetainedRuntimeMetadataIdentity&) const = default;
};

struct OutputImageDescriptionPreparation
{
  // Collector-owned normalized semantic generation.
  uint64_t generation{0};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  OutputPreparationSupport staticMetadata{OutputPreparationSupport::UNSUPPORTED};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  // Producer-owned identity of the concrete prepared metadata resource.
  uint64_t preparedResourceGeneration{0};
  OutputMetadataPreparationKind kind{OutputMetadataPreparationKind::PREPARED_RESOURCE};
  std::optional<RetainedRuntimeMetadataIdentity> retainedRuntimeMetadata{};
};

struct VideoRenderTargetPreparation
{
  // Collector generation includes exact per-frame qualification ordering. It is
  // not, by itself, an output-environment identity.
  uint64_t generation{0};
  uint64_t executionContextGeneration{0};
  OutputEncoding encoding{OutputEncoding::INVALID};
  OutputColorRange range{OutputColorRange::FULL};
  uint32_t allocationWidth{0};
  uint32_t allocationHeight{0};
  VideoRenderTargetFormat format{VideoRenderTargetFormat::RGBA16_FLOAT};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
};

struct GuiCompositePreparation
{
  uint64_t generation{0};
  GuiCompositeEncoding encoding{GuiCompositeEncoding::SDR_DIRECT};
  float sdrReferenceWhiteNits{0.0F};
  OutputColorRange range{OutputColorRange::FULL};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
  uint64_t preparedResourceGeneration{0};
};

struct VideoOutputAdapterPreparation
{
  PhysicalOutputSurfacePreparation surface;
  OutputImageDescriptionPreparation metadata;
  VideoRenderTargetPreparation target;
  GuiCompositePreparation gui;
};

// True when two complete adapter snapshots describe the same persistent output
// environment. A new exact frame-target qualification may advance target.generation
// while leaving its stable target contract and every physical adapter resource unchanged.
[[nodiscard]] bool HasSameOutputAdapterEnvironment(
    const VideoOutputAdapterPreparation& left,
    const VideoOutputAdapterPreparation& right);

struct VideoOutputPolicyContract
{
  VideoOutputColorState desiredOutput;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  // Present only for the modern output-authority path. It carries the one
  // query/policy snapshot used by both video and GUI contract construction.
  std::optional<OutputEnvironmentSnapshot> outputEnvironment;
  // This is output-preparation qualification, not frame execution state. It
  // distinguishes a direct signal from a processed render target without
  // importing picture identity or dynamic metadata into output authority.
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
};

struct VideoOutputContractGenerations
{
  uint64_t policyRendererGeneration{0};
  uint64_t policyDisplayGeneration{0};
  uint64_t policySettingsGeneration{0};
  uint64_t surfaceAdapterGeneration{0};
  uint64_t metadataAdapterGeneration{0};
  uint64_t metadataPreparedResourceGeneration{0};
  uint64_t renderTargetAdapterGeneration{0};
  uint64_t executionContextGeneration{0};
  uint64_t guiAdapterGeneration{0};
  uint64_t guiPreparedResourceGeneration{0};
};

enum class VideoOutputContractBuildStatus
{
  VALID,
  INVALID_POLICY_GENERATION,
  INVALID_OUTPUT_STATE,
  MISSING_SURFACE_FACTS,
  MISSING_METADATA_FACTS,
  MISSING_TARGET_FACTS,
  MISSING_GUI_FACTS,
  INVALID_ADAPTER_FACTS,
  UNSUPPORTED_OUTPUT_ENCODING,
  STATIC_METADATA_UNSUPPORTED,
  NATIVE_HLG_PATH_UNPROVEN,
  INCOHERENT_RANGE,
  UNAVAILABLE_OUTPUT_ENVIRONMENT,
  INCOHERENT_GUI_ENVIRONMENT,
};

struct VideoOutputContractBuildResult
{
  VideoOutputContractBuildStatus status{VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE};
  VideoOutputContracts contracts;
  VideoOutputContractGenerations generations;

  [[nodiscard]] bool IsValid() const { return status == VideoOutputContractBuildStatus::VALID; }
};

[[nodiscard]] std::optional<OutputImageDescriptionContract>
BuildOutputImageDescriptionPreparationContract(const VideoOutputColorState& output,
                                               OutputColorRange range);

// Normalizes only the physical EGL/Wayland surface requirement of an already
// validated output state. It deliberately has no source-frame input.
[[nodiscard]] std::optional<OutputSurfaceEncoding>
ResolveQualifiedOutputSurfaceEncoding(const VideoOutputColorState& output);

// Resolves the GUI representation required by an already-validated physical
// output state. SDR_DIRECT remains Kodi's ordinary GUI-layer path; HDR/HLG
// require an independently prepared GUI composite participant.
[[nodiscard]] std::optional<GuiCompositeEncoding>
ResolveGuiCompositeEncoding(const VideoOutputColorState& output);

[[nodiscard]] VideoOutputContractBuildResult BuildVideoOutputContracts(
    const VideoOutputPolicyContract& policy, const VideoOutputAdapterPreparation& preparation);

// Compares the immutable facts that select and qualify a physical output
// contract. Presentation identity/slot ownership and per-frame dynamic
// metadata deliberately do not participate here.
[[nodiscard]] bool HasSameQualifiedOutputPolicyContract(const VideoOutputPolicyContract& left,
                                                         const VideoOutputPolicyContract& right);

// Bootstrap request for the modern GUI participant. This is intentionally
// independent of VideoOutputAdapterPreparation: the request is the authority
// that permits the backend to create the GUI resource in the first place.
// Requiring an already-prepared GUI resource here would make HDR GUI
// preparation circular. SDR_DIRECT returns no request.
[[nodiscard]] std::optional<GuiCompositePreparationRequest> BuildGuiCompositePreparationRequest(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputPolicyContract& policy);

// Validation helper for an already-collected adapter tuple. It retains the
// full contract-coherence check used by output-preparation tests/callers.
[[nodiscard]] std::optional<GuiCompositePreparationRequest> BuildGuiCompositePreparationRequest(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputPolicyContract& policy,
    const VideoOutputAdapterPreparation& preparation);

} // namespace KODI::VIDEO

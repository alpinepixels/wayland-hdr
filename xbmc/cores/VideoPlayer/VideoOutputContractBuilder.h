/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputCoordinator.h"

#include <cstdint>

namespace KODI::VIDEO
{

enum class OutputPreparationSupport
{
  UNSUPPORTED,
  SUPPORTED,
};

struct PhysicalOutputSurfacePreparation
{
  uint64_t generation{0};
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{0};
  OutputColorRange range{OutputColorRange::FULL};
  OutputPreparationSupport nativeHlg{OutputPreparationSupport::UNSUPPORTED};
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
};

struct VideoRenderTargetPreparation
{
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
};

struct VideoOutputAdapterPreparation
{
  PhysicalOutputSurfacePreparation surface;
  OutputImageDescriptionPreparation metadata;
  VideoRenderTargetPreparation target;
  GuiCompositePreparation gui;
};

struct VideoOutputPolicyContract
{
  VideoOutputColorState desiredOutput;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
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

[[nodiscard]] VideoOutputContractBuildResult BuildVideoOutputContracts(
    const VideoOutputPolicyContract& policy, const VideoOutputAdapterPreparation& preparation);

} // namespace KODI::VIDEO

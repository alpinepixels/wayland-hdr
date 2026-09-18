/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorRenderRequest.h"
#include "VideoRenderers/RendererQualifiedExecution.h"
#include "VideoSignalEnvelope.h"

#include <cstdint>

namespace KODI::VIDEO
{

enum class LinearSignalEnvelopePolicyKind
{
  UNKNOWN,
  SDR_DIRECT_RGB_ONE_TO_ONE,
};

struct LinearSignalEnvelopePolicyIdentity
{
  LinearSignalEnvelopePolicyKind kind{LinearSignalEnvelopePolicyKind::UNKNOWN};
  uint64_t generation{};

  [[nodiscard]] bool IsQualified() const noexcept
  {
    return kind != LinearSignalEnvelopePolicyKind::UNKNOWN && generation != 0;
  }

  friend bool operator==(const LinearSignalEnvelopePolicyIdentity& left,
                         const LinearSignalEnvelopePolicyIdentity& right) = default;
};

struct VideoSignalEnvelopePolicyDecision
{
  LinearSignalEnvelope envelope;
  LinearSignalEnvelopePolicyIdentity identity;

  [[nodiscard]] bool IsQualified() const noexcept { return identity.IsQualified(); }
};

[[nodiscard]] inline VideoSignalEnvelopePolicyDecision ResolveVideoSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    uint32_t targetWidth,
    uint32_t targetHeight,
    bool fullFrame,
    uint64_t targetGeneration)
{
  const auto unknown = [](uint64_t targetGeneration) {
    return VideoSignalEnvelopePolicyDecision{LinearSignalEnvelope::Unknown({}, targetGeneration), {}};
  };

  if (!request.IsGenerationQualified() || request.execution != ColorExecutionDisposition::DIRECT ||
      request.disposition != PolicyDisposition::SUPPORTED ||
      request.safeFallbackExecution != SafeFallbackExecution::NONE || !fullFrame ||
      request.scanMode != SourceScanMode::PROGRESSIVE ||
      request.processing.path != ProcessingPath::DIRECT ||
      request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::NONE ||
      request.processing.toneMap != ToneMapMode::NONE ||
      request.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
      request.processing.colorMap.mode != VideoColorMapMode::LIBPLACEBO_DEFAULTS ||
      request.processing.colorMap.toneMapMethod != VideoToneMapMethod::OFF ||
      request.processing.colorMap.toneMapParameter != 1.0 ||
      request.processing.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED ||
      request.processing.fallback.mode != VideoColorFallbackMode::NONE ||
      request.processing.fallback.allowedTriggers != VideoColorFallbackTrigger::NONE ||
      request.desiredOutput.encoding != OutputEncoding::SDR_BT709 ||
      request.desiredOutput.mode != VideoOutputMode::SDR ||
      request.desiredOutput.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      !request.outputEnvironment || !request.outputEnvironment->HasAuthoritativeGuiFacts() ||
      !request.outputEnvironment->IsCurrentFor(request.displayGeneration,
                                               request.settingsGeneration) ||
      source.classification != VideoSourceClassification::SDR ||
      !source.IsStructurallyValid() ||
      source.layout.pixelStructure.organization != VideoSourcePixelOrganization::RGB ||
      source.layout.cropLeft != 0 || source.layout.cropTop != 0 || source.layout.cropRight != 0 ||
      source.layout.cropBottom != 0 || source.layout.visibleWidth != source.layout.decodedWidth ||
      source.layout.visibleHeight != source.layout.decodedHeight ||
      source.layout.visibleWidth != targetWidth || source.layout.visibleHeight != targetHeight ||
      source.encoding.primaries != AVCOL_PRI_BT709 ||
      source.encoding.transfer != AVCOL_TRC_BT709 || source.encoding.matrix != AVCOL_SPC_RGB ||
      source.encoding.range != VideoColorRange::FULL || source.dolbyVision ||
      source.HasUsableDynamicMetadata())
    return unknown(targetGeneration);

  const auto domain = GuiCompositionColorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  return {LinearSignalEnvelope::Proven(
              domain, 0.0F, 1.0F, *request.outputEnvironment->guiReferenceWhiteNits,
              LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT,
              targetGeneration),
          {LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE,
           request.settingsGeneration}};
}

} // namespace KODI::VIDEO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorRenderRequest.h"
#include "VideoRenderers/RendererQualifiedExecution.h"
#include "VideoSignalEnvelope.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace KODI::VIDEO
{

// Diagnostic identity for the canonical YUV packing gate. Bump this when the
// gate's supported storage/shift/alignment contract changes so a host capture
// can identify the exact resolver contract that produced it.
inline constexpr char VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION[] =
    "YUV_LSB_STORAGE_8_OR_16_V1";

enum class LinearSignalEnvelopePolicyKind
{
  UNKNOWN,
  SDR_DIRECT_RGB_ONE_TO_ONE,
  SDR_DIRECT_YUV_ONE_TO_ONE,
};

struct LinearSignalEnvelopePolicyIdentity
{
  LinearSignalEnvelopePolicyKind kind{LinearSignalEnvelopePolicyKind::UNKNOWN};
  uint64_t generation{};
  uint64_t executionQualificationIdentity{};

  [[nodiscard]] bool IsQualified() const noexcept
  {
    return kind != LinearSignalEnvelopePolicyKind::UNKNOWN && generation != 0 &&
           executionQualificationIdentity != 0;
  }

  friend bool operator==(const LinearSignalEnvelopePolicyIdentity& left,
                         const LinearSignalEnvelopePolicyIdentity& right) = default;
};

struct VideoSignalInterval
{
  double minimum{};
  double maximum{};
};

enum class VideoSignalEnvelopeQualificationFailure
{
  NONE,
  REQUEST_INVALID,
  SOURCE_MISMATCH,
  ROUTE_UNSUPPORTED,
  SCAN_UNSUPPORTED,
  GEOMETRY_UNSUPPORTED,
  SAMPLER_FAMILY_UNQUALIFIED,
  GAIN_INVALID,
  SOURCE_INTERVAL_INVALID,
  MATRIX_INTERVAL_INVALID,
  TRANSFER_INTERVAL_INVALID,
  COLOR_MAP_UNQUALIFIED,
  TARGET_DOMAIN_INVALID,
  GENERATION_MISMATCH,
  FINAL_INTERVAL_INVALID,
};

[[nodiscard]] inline const char* VideoSignalEnvelopeQualificationFailureName(
    VideoSignalEnvelopeQualificationFailure failure) noexcept
{
  switch (failure)
  {
    case VideoSignalEnvelopeQualificationFailure::NONE:
      return "NONE";
    case VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID:
      return "REQUEST_INVALID";
    case VideoSignalEnvelopeQualificationFailure::SOURCE_MISMATCH:
      return "SOURCE_MISMATCH";
    case VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED:
      return "ROUTE_UNSUPPORTED";
    case VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED:
      return "SCAN_UNSUPPORTED";
    case VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED:
      return "GEOMETRY_UNSUPPORTED";
    case VideoSignalEnvelopeQualificationFailure::SAMPLER_FAMILY_UNQUALIFIED:
      return "SAMPLER_FAMILY_UNQUALIFIED";
    case VideoSignalEnvelopeQualificationFailure::GAIN_INVALID:
      return "GAIN_INVALID";
    case VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID:
      return "SOURCE_INTERVAL_INVALID";
    case VideoSignalEnvelopeQualificationFailure::MATRIX_INTERVAL_INVALID:
      return "MATRIX_INTERVAL_INVALID";
    case VideoSignalEnvelopeQualificationFailure::TRANSFER_INTERVAL_INVALID:
      return "TRANSFER_INTERVAL_INVALID";
    case VideoSignalEnvelopeQualificationFailure::COLOR_MAP_UNQUALIFIED:
      return "COLOR_MAP_UNQUALIFIED";
    case VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID:
      return "TARGET_DOMAIN_INVALID";
    case VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH:
      return "GENERATION_MISMATCH";
    case VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID:
      return "FINAL_INTERVAL_INVALID";
  }
  return "UNKNOWN_FAILURE";
}

struct VideoSignalEnvelopeQualificationDiagnostics
{
  VideoSignalEnvelopeQualificationFailure failure{
      VideoSignalEnvelopeQualificationFailure::NONE};
  bool requestGenerationEvaluated{};
  bool requestGenerationQualified{};
  bool sourceSemanticEvaluated{};
  bool sourceSemanticValid{};
  bool requestIdentityEvaluated{};
  bool requestIdentityMatch{};
  bool routeEligibilityEvaluated{};
  bool routeEligible{};
  bool scanEligibilityEvaluated{};
  bool scanEligible{};
  bool fullFrameEligibilityEvaluated{};
  bool fullFrameEligible{};
  bool mainExtentEligibilityEvaluated{};
  bool mainExtentEligible{};
  bool colorMapQualificationEvaluated{};
  bool sourceComponentIntervalValid{};
  bool sourceComponentGateEvaluated{};
  bool matrixRangeIntervalValid{};
  bool matrixRangeIntervalEvaluated{};
  bool transferIntervalValid{};
  bool transferIntervalEvaluated{};
  bool colorMapQualified{};
  bool targetDomainGateEvaluated{};
  bool targetDomainQualified{};
  bool targetOutputEncodingEvaluated{};
  bool targetOutputEncodingSdrBt709{};
  bool targetOutputModeEvaluated{};
  bool targetOutputModeSdr{};
  bool targetRenderTargetModeEvaluated{};
  bool targetRenderTargetLinearComposition{};
  bool targetOutputContractEvaluated{};
  bool targetOutputContractValid{};
  bool targetEnvironmentPresenceEvaluated{};
  bool targetEnvironmentPresent{};
  bool targetEnvironmentFactsEvaluated{};
  bool targetRangeStatusAvailable{};
  bool targetRangeValuePresent{};
  bool targetReferenceWhiteStatusAvailable{};
  bool targetReferenceWhiteValuePresent{};
  bool targetReferenceWhiteValuePositive{};
  bool targetEnvironmentHasAuthoritativeFacts{};
  bool targetEnvironmentCurrentEvaluated{};
  bool targetEnvironmentDisplayGenerationNonzero{};
  bool targetEnvironmentSettingsGenerationNonzero{};
  bool targetEnvironmentDisplayGenerationMatches{};
  bool targetEnvironmentSettingsGenerationValid{};
  bool targetEnvironmentCurrent{};
  bool sourceTransferPrimariesEvaluated{};
  bool sourcePrimariesBt709Evaluated{};
  bool sourcePrimariesBt709{};
  bool sourceTransferBt709Evaluated{};
  bool sourceTransferBt709{};
  bool reconstructionGainEvaluated{};
  bool reconstructionGainValid{};
  bool sourceOrganizationYuvEvaluated{};
  bool sourceMatrixBt709Evaluated{};
  bool sourceAlphaAbsentEvaluated{};
  bool sourceSampleDepthSupportedEvaluated{};
  bool sourceStorageRepresentationSupportedEvaluated{};
  bool sourcePackingStructurallyValidEvaluated{};
  bool sourcePackingSampleDepthMatchesEvaluated{};
  bool sourceStorageMatchesPackingEvaluated{};
  bool sourceBitShiftSupportedEvaluated{};
  bool sourceAlignmentSupportedEvaluated{};
  bool sourceRangeSupportedEvaluated{};
  bool finalIntervalValid{};
  bool finalIntervalEvaluated{};
  bool sourceOrganizationYuv{};
  bool sourceMatrixBt709{};
  bool sourceAlphaAbsent{};
  bool sourceSampleDepthSupported{};
  bool sourceStorageRepresentationSupported{};
  bool sourcePackingStructurallyValid{};
  bool sourcePackingSampleDepthMatches{};
  bool sourceStorageMatchesPacking{};
  bool sourceBitShiftSupported{};
  bool sourceAlignmentSupported{};
  bool sourceRangeSupported{};
  VideoSignalInterval lumaCodeInterval;
  VideoSignalInterval chromaCodeInterval;
  VideoSignalInterval reconstructedLuma;
  VideoSignalInterval reconstructedChromaDifference;
  VideoSignalInterval encodedRgb;
  VideoSignalInterval linearTarget;
};

[[nodiscard]] inline VideoSignalInterval ApplyReconstructionGain(VideoSignalInterval input,
                                                                 double gain)
{
  // For normalized filter rows sum(w)=1 and sum(abs(w))<=gain, the largest
  // possible positive and negative weight sums are (gain+1)/2 and (1-gain)/2.
  const double positive = (gain + 1.0) / 2.0;
  const double negative = (1.0 - gain) / 2.0;
  return {positive * input.minimum + negative * input.maximum,
          positive * input.maximum + negative * input.minimum};
}

[[nodiscard]] inline VideoSignalInterval ScaleAndOffset(VideoSignalInterval input,
                                                        double scale,
                                                        double offset)
{
  const double first = input.minimum * scale + offset;
  const double second = input.maximum * scale + offset;
  return {std::min(first, second), std::max(first, second)};
}

struct VideoSignalEnvelopePolicyDecision
{
  LinearSignalEnvelope envelope;
  LinearSignalEnvelopePolicyIdentity identity;
  VideoSignalEnvelopeQualificationDiagnostics diagnostics;

  [[nodiscard]] bool IsQualified() const noexcept { return identity.IsQualified(); }
};

[[nodiscard]] inline bool IsSourceClassificationResolved(
    VideoSourceClassification classification) noexcept
{
  switch (classification)
  {
    case VideoSourceClassification::SDR:
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return true;
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
      return false;
  }
  return false;
}

[[nodiscard]] inline VideoSignalEnvelopePolicyDecision ResolveVideoSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoReconstructionGainQualification& reconstruction,
    uint32_t targetWidth,
    uint32_t targetHeight,
    bool fullFrame,
    uint64_t targetGeneration)
{
  VideoSignalEnvelopePolicyDecision decision{
      LinearSignalEnvelope::Unknown({}, targetGeneration), {}, {}};
  const auto unknown = [&decision](VideoSignalEnvelopeQualificationFailure failure) {
    decision.diagnostics.failure = failure;
    return decision;
  };

  decision.diagnostics.sourceSemanticEvaluated = true;
  decision.diagnostics.sourceSemanticValid =
      source.IsStructurallyValid() && IsSourceClassificationResolved(source.classification);
  decision.diagnostics.requestGenerationEvaluated = true;
  decision.diagnostics.requestGenerationQualified = request.IsGenerationQualified();
  if (!decision.diagnostics.requestGenerationQualified ||
      !decision.diagnostics.sourceSemanticValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID);

  decision.diagnostics.requestIdentityEvaluated = true;
  decision.diagnostics.requestIdentityMatch = HasSameSemanticSourceState(source, request.source);
  if (!decision.diagnostics.requestIdentityMatch)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_MISMATCH);

  decision.diagnostics.routeEligibilityEvaluated = true;
  decision.diagnostics.routeEligible =
      source.classification == VideoSourceClassification::SDR &&
      request.execution == ColorExecutionDisposition::DIRECT &&
      request.disposition == PolicyDisposition::SUPPORTED &&
      request.safeFallbackExecution == SafeFallbackExecution::NONE &&
      request.processing.path == ProcessingPath::DIRECT &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE && !source.dolbyVision &&
      !source.HasUsableDynamicMetadata() && !source.staticMetadata.masteringDisplay &&
      !source.staticMetadata.contentLight;
  if (!decision.diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  decision.diagnostics.scanEligibilityEvaluated = true;
  decision.diagnostics.scanEligible = request.scanMode == SourceScanMode::PROGRESSIVE;
  if (!decision.diagnostics.scanEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);

  decision.diagnostics.fullFrameEligibilityEvaluated = true;
  decision.diagnostics.fullFrameEligible = fullFrame && source.layout.cropLeft == 0 &&
                                           source.layout.cropTop == 0 &&
                                           source.layout.cropRight == 0 &&
                                           source.layout.cropBottom == 0 &&
                                           source.layout.visibleWidth ==
                                               source.layout.decodedWidth &&
                                           source.layout.visibleHeight ==
                                               source.layout.decodedHeight;
  if (!decision.diagnostics.fullFrameEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  decision.diagnostics.mainExtentEligibilityEvaluated = true;
  decision.diagnostics.mainExtentEligible = source.layout.visibleWidth == targetWidth &&
                                            source.layout.visibleHeight == targetHeight;
  if (!decision.diagnostics.mainExtentEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  decision.diagnostics.colorMapQualificationEvaluated = true;
  decision.diagnostics.colorMapQualified =
      request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
      request.processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
      request.processing.colorMap.toneMapParameter == 1.0 &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      request.processing.fallback.mode == VideoColorFallbackMode::NONE &&
      request.processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE;
  if (!decision.diagnostics.colorMapQualified)
    return unknown(VideoSignalEnvelopeQualificationFailure::COLOR_MAP_UNQUALIFIED);

  auto& diagnostics = decision.diagnostics;
  diagnostics.targetDomainGateEvaluated = true;
  diagnostics.targetOutputEncodingEvaluated = true;
  diagnostics.targetOutputEncodingSdrBt709 =
      request.desiredOutput.encoding == OutputEncoding::SDR_BT709;
  diagnostics.targetOutputModeEvaluated = true;
  diagnostics.targetOutputModeSdr = request.desiredOutput.mode == VideoOutputMode::SDR;
  diagnostics.targetRenderTargetModeEvaluated = true;
  diagnostics.targetRenderTargetLinearComposition =
      request.desiredOutput.renderTarget.mode ==
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid = diagnostics.targetOutputEncodingSdrBt709 &&
                                          diagnostics.targetOutputModeSdr &&
                                          diagnostics.targetRenderTargetLinearComposition;
  if (!diagnostics.targetOutputContractValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);

  diagnostics.targetEnvironmentPresenceEvaluated = true;
  diagnostics.targetEnvironmentPresent = request.outputEnvironment.has_value();
  if (!diagnostics.targetEnvironmentPresent)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);

  const auto& environment = *request.outputEnvironment;
  diagnostics.targetEnvironmentFactsEvaluated = true;
  diagnostics.targetRangeStatusAvailable =
      environment.rangeStatus == OutputEnvironmentFactStatus::AVAILABLE;
  diagnostics.targetRangeValuePresent = environment.range.has_value();
  diagnostics.targetReferenceWhiteStatusAvailable =
      environment.guiReferenceWhiteStatus == OutputEnvironmentFactStatus::AVAILABLE;
  diagnostics.targetReferenceWhiteValuePresent = environment.guiReferenceWhiteNits.has_value();
  diagnostics.targetReferenceWhiteValuePositive =
      environment.guiReferenceWhiteNits && *environment.guiReferenceWhiteNits > 0.0F;
  diagnostics.targetEnvironmentHasAuthoritativeFacts =
      environment.HasAuthoritativeGuiFacts();
  if (!diagnostics.targetEnvironmentHasAuthoritativeFacts)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);

  diagnostics.targetEnvironmentCurrentEvaluated = true;
  diagnostics.targetEnvironmentDisplayGenerationNonzero = environment.displayGeneration != 0;
  diagnostics.targetEnvironmentSettingsGenerationNonzero = environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentDisplayGenerationMatches =
      environment.displayGeneration == request.displayGeneration;
  diagnostics.targetEnvironmentSettingsGenerationValid =
      environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentCurrent =
      environment.IsValidForDisplay(request.displayGeneration);
  if (!diagnostics.targetEnvironmentCurrent)
    return unknown(VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
  diagnostics.targetDomainQualified = true;

  diagnostics.sourceTransferPrimariesEvaluated = true;
  diagnostics.sourcePrimariesBt709Evaluated = true;
  diagnostics.sourcePrimariesBt709 = source.encoding.primaries == AVCOL_PRI_BT709;
  diagnostics.sourceTransferBt709Evaluated = true;
  diagnostics.sourceTransferBt709 = source.encoding.transfer == AVCOL_TRC_BT709;
  if (!diagnostics.sourcePrimariesBt709 || !diagnostics.sourceTransferBt709)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  diagnostics.reconstructionGainEvaluated = true;
  diagnostics.reconstructionGainValid = reconstruction.IsValid();
  if (!diagnostics.reconstructionGainValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::GAIN_INVALID);

  const auto organization = source.layout.pixelStructure.organization;
  diagnostics.sourceComponentGateEvaluated = true;
  diagnostics.sourceOrganizationYuvEvaluated = true;
  diagnostics.sourceOrganizationYuv = organization == VideoSourcePixelOrganization::YUV;
  double encodedRgbMaximum = 0.0;
  if (organization == VideoSourcePixelOrganization::RGB)
  {
    if (source.encoding.matrix != AVCOL_SPC_RGB || source.encoding.range != VideoColorRange::FULL ||
        source.layout.pixelStructure.alpha.presence != VideoSourceAlphaPresence::ABSENT ||
        reconstruction.maximumGain < 1.0)
      return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
    // The admitted RGB route is full-frame and one-to-one, so the main-image
    // sampler is bypassed and no chroma reconstruction occurs.
    encodedRgbMaximum = 1.0;
  }
  else if (organization == VideoSourcePixelOrganization::YUV)
  {
    const uint8_t canonicalStorageDepth = source.layout.sampleDepth == 8 ? 8 : 16;
    diagnostics.sourceMatrixBt709Evaluated = true;
    diagnostics.sourceMatrixBt709 = source.encoding.matrix == AVCOL_SPC_BT709;
    diagnostics.sourceAlphaAbsentEvaluated = true;
    diagnostics.sourceAlphaAbsent =
        source.layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT;
    diagnostics.sourceSampleDepthSupportedEvaluated = true;
    diagnostics.sourceSampleDepthSupported =
        source.layout.sampleDepth >= 8 && source.layout.sampleDepth <= 16;
    diagnostics.sourceStorageRepresentationSupportedEvaluated = true;
    diagnostics.sourceStorageRepresentationSupported =
        source.layout.storageDepth == canonicalStorageDepth;
    diagnostics.sourcePackingStructurallyValidEvaluated = true;
    diagnostics.sourcePackingStructurallyValid = source.layout.packing.IsStructurallyValid();
    diagnostics.sourcePackingSampleDepthMatchesEvaluated = true;
    diagnostics.sourcePackingSampleDepthMatches =
        source.layout.packing.sampleDepth == source.layout.sampleDepth;
    diagnostics.sourceStorageMatchesPackingEvaluated = true;
    diagnostics.sourceStorageMatchesPacking =
        source.layout.packing.storageDepth == source.layout.storageDepth;
    diagnostics.sourceBitShiftSupportedEvaluated = true;
    diagnostics.sourceBitShiftSupported = source.layout.packing.bitShift == 0;
    diagnostics.sourceAlignmentSupportedEvaluated = true;
    diagnostics.sourceAlignmentSupported =
        source.layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
    diagnostics.sourceRangeSupportedEvaluated = true;
    diagnostics.sourceRangeSupported = source.encoding.range == VideoColorRange::FULL ||
                                       source.encoding.range == VideoColorRange::LIMITED;
    const bool supportedLsbPacking = diagnostics.sourceSampleDepthSupported &&
                                     diagnostics.sourceStorageRepresentationSupported &&
                                     diagnostics.sourcePackingStructurallyValid &&
                                     diagnostics.sourcePackingSampleDepthMatches &&
                                     diagnostics.sourceStorageMatchesPacking &&
                                     diagnostics.sourceBitShiftSupported &&
                                     diagnostics.sourceAlignmentSupported;
    if (!diagnostics.sourceMatrixBt709 || !diagnostics.sourceAlphaAbsent ||
        !supportedLsbPacking || !diagnostics.sourceRangeSupported)
      return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);

    decision.diagnostics.sourceComponentIntervalValid = true;
    const double gain = reconstruction.maximumGain;
    const double maxCode = std::ldexp(1.0, source.layout.sampleDepth) - 1.0;
    if (source.encoding.range == VideoColorRange::LIMITED)
    {
      const double scale = std::ldexp(1.0, source.layout.sampleDepth - 8);
      decision.diagnostics.lumaCodeInterval = {16.0 * scale, 235.0 * scale};
      decision.diagnostics.chromaCodeInterval = {16.0 * scale, 240.0 * scale};
    }
    else
    {
      decision.diagnostics.lumaCodeInterval = {0.0, maxCode};
      decision.diagnostics.chromaCodeInterval = {0.0, maxCode};
    }
    VideoSignalInterval luma{};
    VideoSignalInterval blueDifference{};
    VideoSignalInterval redDifference{};
    if (source.encoding.range == VideoColorRange::LIMITED)
    {
      const double scale = std::ldexp(1.0, source.layout.sampleDepth - 8);
      const double yOffset = 16.0 * scale / maxCode;
      const double yScale = maxCode / (219.0 * scale);
      const double yMaximum = 235.0 * scale / maxCode;
      const double cMinimum = 16.0 * scale / maxCode;
      const double cMaximum = 240.0 * scale / maxCode;
      const double cCenter = 128.0 * scale / maxCode;
      const double cScale = maxCode / (224.0 * scale);
      luma = ScaleAndOffset(ApplyReconstructionGain({yOffset, yMaximum}, gain), yScale,
                            -yOffset * yScale);
      blueDifference = ScaleAndOffset(
          ApplyReconstructionGain({cMinimum, cMaximum}, gain), cScale, -cCenter * cScale);
      redDifference = blueDifference;
    }
    else
    {
      const double cCenter = std::ldexp(1.0, source.layout.sampleDepth - 1) / maxCode;
      const double cScale = maxCode / std::ldexp(1.0, source.layout.sampleDepth);
      luma = {0.0, 1.0}; // One-to-one main-image route: luma is not reconstructed.
      blueDifference = ScaleAndOffset(ApplyReconstructionGain({0.0, 1.0}, gain), cScale,
                                      -cCenter * cScale);
      redDifference = blueDifference;
    }
    decision.diagnostics.reconstructedLuma = luma;
    decision.diagnostics.reconstructedChromaDifference = blueDifference;

    // Canonical BT.709 Y'CbCr coefficients, propagated as affine intervals.
    constexpr double kr = 0.2126;
    constexpr double kb = 0.0722;
    constexpr double kg = 1.0 - kr - kb;
    const auto combine = [](VideoSignalInterval a, double aScale,
                            VideoSignalInterval b, double bScale,
                            VideoSignalInterval c = {}, double cScale = 0.0) {
      const auto scaledA = ScaleAndOffset(a, aScale, 0.0);
      const auto scaledB = ScaleAndOffset(b, bScale, 0.0);
      const auto scaledC = ScaleAndOffset(c, cScale, 0.0);
      return VideoSignalInterval{scaledA.minimum + scaledB.minimum + scaledC.minimum,
                                 scaledA.maximum + scaledB.maximum + scaledC.maximum};
    };
    const auto red = combine(luma, 1.0, redDifference, 2.0 * (1.0 - kr));
    const auto green = combine(luma, 1.0, blueDifference,
                               -2.0 * kb * (1.0 - kb) / kg,
                               redDifference, -2.0 * kr * (1.0 - kr) / kg);
    const auto blue = combine(luma, 1.0, blueDifference, 2.0 * (1.0 - kb));
    encodedRgbMaximum = std::max({red.maximum, green.maximum, blue.maximum});
    decision.diagnostics.matrixRangeIntervalEvaluated = true;
    decision.diagnostics.matrixRangeIntervalValid = std::isfinite(red.minimum) &&
                                                    std::isfinite(red.maximum) &&
                                                    std::isfinite(green.minimum) &&
                                                    std::isfinite(green.maximum) &&
                                                    std::isfinite(blue.minimum) &&
                                                    std::isfinite(blue.maximum);
    if (!decision.diagnostics.matrixRangeIntervalValid)
      return unknown(VideoSignalEnvelopeQualificationFailure::MATRIX_INTERVAL_INVALID);
    decision.diagnostics.encodedRgb = {
        std::min({red.minimum, green.minimum, blue.minimum}), encodedRgbMaximum};
  }
  else
  {
    decision.diagnostics.matrixRangeIntervalEvaluated = true;
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  }

  if (organization == VideoSourcePixelOrganization::RGB)
  {
    decision.diagnostics.matrixRangeIntervalEvaluated = true;
    decision.diagnostics.matrixRangeIntervalValid = true;
  }
  if (!std::isfinite(encodedRgbMaximum))
  {
    decision.diagnostics.matrixRangeIntervalEvaluated = true;
    return unknown(VideoSignalEnvelopeQualificationFailure::MATRIX_INTERVAL_INVALID);
  }
  if (organization == VideoSourcePixelOrganization::RGB)
  {
    decision.diagnostics.sourceComponentIntervalValid = true;
    decision.diagnostics.matrixRangeIntervalValid = true;
    const double maxCode = std::ldexp(1.0, source.layout.sampleDepth) - 1.0;
    decision.diagnostics.lumaCodeInterval = {0.0, maxCode};
    decision.diagnostics.chromaCodeInterval = {0.0, maxCode};
    decision.diagnostics.reconstructedLuma = {0.0, 1.0};
    decision.diagnostics.encodedRgb = {0.0, encodedRgbMaximum};
  }

  // Libplacebo maps AVCOL_TRC_BT709 to BT.1886. Its non-scRGB linearization
  // clamps negative RGB before the monotone BT.1886 EOTF. This records that
  // existing execution behavior; it adds no pixel containment operation.
  decision.diagnostics.transferIntervalEvaluated = true;
  const double linearMaximum = std::pow(std::max(0.0, encodedRgbMaximum), 2.4);
  if (!std::isfinite(linearMaximum) ||
      linearMaximum > static_cast<double>(std::numeric_limits<float>::max()))
    return unknown(VideoSignalEnvelopeQualificationFailure::TRANSFER_INTERVAL_INVALID);
  decision.diagnostics.transferIntervalValid = true;
  decision.diagnostics.linearTarget = {0.0, linearMaximum};
  decision.diagnostics.finalIntervalEvaluated = true;
  decision.diagnostics.finalIntervalValid =
      std::isfinite(decision.diagnostics.linearTarget.minimum) &&
      std::isfinite(decision.diagnostics.linearTarget.maximum) &&
      decision.diagnostics.linearTarget.minimum <= decision.diagnostics.linearTarget.maximum;
  if (!decision.diagnostics.finalIntervalValid ||
      !request.outputEnvironment->guiReferenceWhiteNits ||
      !std::isfinite(*request.outputEnvironment->guiReferenceWhiteNits) ||
      *request.outputEnvironment->guiReferenceWhiteNits <= 0.0F)
    return unknown(VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID);

  const auto domain = GuiCompositionColorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto kind = organization == VideoSourcePixelOrganization::YUV
                        ? LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_ONE_TO_ONE
                        : LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE;
  decision.envelope = LinearSignalEnvelope::Proven(
      domain, 0.0F, static_cast<float>(linearMaximum),
      *request.outputEnvironment->guiReferenceWhiteNits,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, targetGeneration);
  decision.identity = {kind, request.settingsGeneration, reconstruction.qualificationIdentity};
  decision.diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

} // namespace KODI::VIDEO

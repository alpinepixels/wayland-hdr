/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorRenderRequest.h"
#include "VideoColorRenderExecution.h"
#include "VideoOutputSemanticTypes.h"
#include "VideoRenderers/RendererQualifiedExecution.h"
#include "VideoSignalEnvelope.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
[[nodiscard]] bool IsS084DolbyVisionFelProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);
}

namespace KODI::VIDEO
{

// Diagnostic identity for the canonical YUV packing gate. Bump this when the
// gate's supported storage/shift/alignment contract changes so a host capture
// can identify the exact resolver contract that produced it.
inline constexpr char VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION[] =
    "YUV_IMPORTED_PACKING_EXACT_SOFTWARE_LSB_HARDWARE_NV12_P010_V3";

enum class LinearSignalEnvelopePolicyKind
{
  UNKNOWN,
  SDR_DIRECT_RGB_ONE_TO_ONE,
  SDR_DIRECT_YUV_ONE_TO_ONE,
  SDR_TO_PQ_REFERENCE_WHITE,
  HDR10_YUV_PRE_PQ_CONTAINED,
  DOLBY_VISION_COMPATIBLE_BASE_PQ_DIRECT,
  LIBPLACEBO_PQ_OUTPUT_DOMAIN_CONTAINED,
  // SDR direct YUV output of one RenderManager-authorised Bob field pass. The
  // operation is identified by the reconstruction evidence; see the proof at
  // the SDR-direct scan gate in ResolveVideoSignalEnvelopePolicy.
  SDR_DIRECT_YUV_BOB_LINE_AVERAGE,
  // A qualified tone map to SDR whose final linear BT.709 output is contained to [0, SDR white]
  // by the producer's OUTPUT-stage containment, for any curve and with or without peak detection.
  LIBPLACEBO_SDR_OUTPUT_DOMAIN_CONTAINED,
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

// Qualify the common post-processing PQ signal domain. Source-route admission and any
// operation-specific containment are established by the caller; this helper only accepts the
// resulting linear BT.2020 interval in Kodi's fixed 203-nit working units.
[[nodiscard]] inline std::optional<LinearSignalEnvelope> BuildQualifiedPqLinearEnvelope(
    VideoSignalInterval interval, uint64_t targetGeneration) noexcept
{
  const double maximumPqWorking = static_cast<double>(
      HdrLinearWorkingScale::NitsToWorkingUnits(static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  if (targetGeneration == 0 || !std::isfinite(interval.minimum) ||
      !std::isfinite(interval.maximum) || interval.minimum < 0.0 ||
      interval.minimum > interval.maximum || interval.maximum > maximumPqWorking)
    return std::nullopt;

  const GuiCompositionColorDomain domain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                         GuiColorTransfer::LINEAR,
                                         GuiColorDomainQualification::QUALIFIED};
  auto envelope = LinearSignalEnvelope::Proven(
      domain, static_cast<float>(interval.minimum), static_cast<float>(interval.maximum),
      HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, targetGeneration);
  if (!envelope.IsStructurallyValid())
    return std::nullopt;
  return envelope;
}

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
  CONTAINMENT_UNQUALIFIED,
  PICTURE_ADJUSTMENT_UNQUALIFIED,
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
    case VideoSignalEnvelopeQualificationFailure::PICTURE_ADJUSTMENT_UNQUALIFIED:
      return "PICTURE_ADJUSTMENT_UNQUALIFIED";
    case VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED:
      return "CONTAINMENT_UNQUALIFIED";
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
  bool routeSdrToPqReferenceWhite{};
  bool routeSourceHdr10{};
  bool routeExecutionQualified{};
  bool routeDispositionSupported{};
  bool routeNoSafeFallback{};
  bool routeProcessingPathColorProcessor{};
  bool routeNoDolbyVisionReshape{};
  bool routeToneMapNone{};
  bool routeDynamicMetadataNone{};
  bool routeSourceNotDolbyVision{};
  bool routeNoUsableDynamicMetadata{};
  bool routeDolbyVisionCompatibleBase{};
  bool routeDirectSafeFallback{};
  bool routeOptionalReshapeSkipped{};
  bool routeNoAppliedDynamicMetadata{};
  bool routeAuthorizedProcessingOperation{};
  bool routeRequiredDynamicMetadataValid{};
  bool routeRequiredReshapeValid{};
  bool routeNoMandatoryResidual{};
  bool routeMandatoryResidualFelQualified{};
  bool outputDomainContainmentEvaluated{};
  bool outputDomainContainmentIdentityMatches{};
  bool outputDomainContainmentRangeValid{};
  bool baseLayerProofValid{};
  bool baseLayerNoEnhancement{};
  bool baseLayerNoResidual{};
  bool compatibleBaseSourceLayoutValid{};
  bool scanEligibilityEvaluated{};
  bool scanEligible{};
  bool fieldOperationEvaluated{};
  bool fieldOperationBobLineAverage{};
  bool fieldOperationAuthorized{};
  bool fullFrameEligibilityEvaluated{};
  bool fullFrameEligible{};
  bool mainExtentEligibilityEvaluated{};
  bool mainExtentEligible{};
  bool colorMapQualificationEvaluated{};
  bool sourceComponentIntervalValid{};
  bool sourceComponentGateEvaluated{};
  bool sourceHardwareImportLayoutEvaluated{};
  bool sourceHardwareImportLayoutValid{};
  bool matrixRangeIntervalValid{};
  bool matrixRangeIntervalEvaluated{};
  bool transferIntervalValid{};
  bool transferIntervalEvaluated{};
  bool colorMapQualified{};
  bool targetDomainGateEvaluated{};
  bool targetDomainQualified{};
  bool targetOutputEncodingEvaluated{};
  bool targetOutputEncodingSdrBt709{};
  bool targetOutputEncodingPqBt2020{};
  bool targetOutputModeEvaluated{};
  bool targetOutputModeSdr{};
  bool targetOutputModeHdrPq{};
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
  bool sourcePrimariesQualifiedEvaluated{};
  bool sourcePrimariesQualified{};
  bool sourceTransferQualifiedEvaluated{};
  bool sourceTransferQualified{};
  bool sourcePrimariesBt2020Evaluated{};
  bool sourcePrimariesBt2020{};
  bool sourceTransferPqEvaluated{};
  bool sourceTransferPq{};
  bool reconstructionGainEvaluated{};
  bool reconstructionGainValid{};
  bool sourceOrganizationYuvEvaluated{};
  bool sourceMatrixQualifiedEvaluated{};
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
  bool referenceWhiteScaleEvaluated{};
  double referenceWhiteScale{};
  bool sourceOrganizationYuv{};
  bool sourceMatrixQualified{};
  bool sourceAlphaAbsent{};
  bool sourceSampleDepthSupported{};
  bool sourceStorageRepresentationSupported{};
  bool sourcePackingStructurallyValid{};
  bool sourcePackingSampleDepthMatches{};
  bool sourceStorageMatchesPacking{};
  bool sourceBitShiftSupported{};
  bool sourceAlignmentSupported{};
  bool sourceRangeSupported{};
  bool sourceMatrixBt2020NclEvaluated{};
  bool sourceMatrixBt2020Ncl{};
  bool containmentEvaluated{};
  bool containmentValid{};
  bool containmentExecutionIdentityEvaluated{};
  bool containmentExecutionIdentityMatches{};
  bool containmentPreTransferApplied{};
  bool containmentLinearTargetApplied{};
  VideoSignalInterval containedTransferInput;
  VideoSignalInterval lumaCodeInterval;
  VideoSignalInterval chromaCodeInterval;
  VideoSignalInterval reconstructedLuma;
  VideoSignalInterval reconstructedChromaDifference;
  VideoSignalInterval encodedRgb;
  bool sourceGamutConversionEvaluated{};
  bool sourceGamutConversionValid{};
  // Smallest negative and largest positive coefficient sums over the rows of the linear
  // source-to-target primaries matrix. Identity primaries are exactly {0, 1}.
  VideoSignalInterval sourceGamutConversionGain;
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

// CIE 1931 xy chromaticities of the primaries the linear SDR routes admit, as the libplacebo
// producer defines them (pl_raw_primaries_get). All share the D65 white point, so converting
// between them needs no chromatic adaptation.
struct VideoPrimariesChromaticities
{
  std::array<double, 2> red;
  std::array<double, 2> green;
  std::array<double, 2> blue;
  std::array<double, 2> white;
};

[[nodiscard]] inline std::optional<VideoPrimariesChromaticities> LinearRouteChromaticities(
    AVColorPrimaries primaries)
{
  constexpr std::array<double, 2> d65{0.3127, 0.3290};
  switch (primaries)
  {
    case AVCOL_PRI_BT709:
      return VideoPrimariesChromaticities{{0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}, d65};
    case AVCOL_PRI_SMPTE170M:
      return VideoPrimariesChromaticities{{0.630, 0.340}, {0.310, 0.595}, {0.155, 0.070}, d65};
    case AVCOL_PRI_BT470BG:
      return VideoPrimariesChromaticities{{0.640, 0.330}, {0.290, 0.600}, {0.150, 0.060}, d65};
    case AVCOL_PRI_BT2020:
      return VideoPrimariesChromaticities{{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, d65};
    default:
      return std::nullopt;
  }
}

using VideoLinearRgbMatrix = std::array<double, 9>; // Row-major.

[[nodiscard]] inline std::optional<VideoLinearRgbMatrix> InvertLinearRgbMatrix(
    const VideoLinearRgbMatrix& m)
{
  const double c00 = m[4] * m[8] - m[5] * m[7];
  const double c01 = m[5] * m[6] - m[3] * m[8];
  const double c02 = m[3] * m[7] - m[4] * m[6];
  const double determinant = m[0] * c00 + m[1] * c01 + m[2] * c02;
  if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12)
    return std::nullopt;
  const double inverse = 1.0 / determinant;
  return VideoLinearRgbMatrix{c00 * inverse,
                              (m[2] * m[7] - m[1] * m[8]) * inverse,
                              (m[1] * m[5] - m[2] * m[4]) * inverse,
                              c01 * inverse,
                              (m[0] * m[8] - m[2] * m[6]) * inverse,
                              (m[2] * m[3] - m[0] * m[5]) * inverse,
                              c02 * inverse,
                              (m[1] * m[6] - m[0] * m[7]) * inverse,
                              (m[0] * m[4] - m[1] * m[3]) * inverse};
}

[[nodiscard]] inline VideoLinearRgbMatrix MultiplyLinearRgbMatrices(
    const VideoLinearRgbMatrix& left, const VideoLinearRgbMatrix& right)
{
  VideoLinearRgbMatrix result{};
  for (size_t row = 0; row < 3; ++row)
    for (size_t column = 0; column < 3; ++column)
      for (size_t k = 0; k < 3; ++k)
        result[row * 3 + column] += left[row * 3 + k] * right[k * 3 + column];
  return result;
}

// Linear RGB to CIE XYZ with the white point normalised to Y = 1.
[[nodiscard]] inline std::optional<VideoLinearRgbMatrix> LinearRgbToXyz(
    const VideoPrimariesChromaticities& primaries)
{
  const auto column = [](const std::array<double, 2>& xy) {
    return std::array<double, 3>{xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]};
  };
  const auto r = column(primaries.red);
  const auto g = column(primaries.green);
  const auto b = column(primaries.blue);
  const auto w = column(primaries.white);
  const VideoLinearRgbMatrix unscaled{r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]};
  const auto inverse = InvertLinearRgbMatrix(unscaled);
  if (!inverse)
    return std::nullopt;
  std::array<double, 3> scale{};
  for (size_t row = 0; row < 3; ++row)
    scale[row] = (*inverse)[row * 3] * w[0] + (*inverse)[row * 3 + 1] * w[1] +
                 (*inverse)[row * 3 + 2] * w[2];
  VideoLinearRgbMatrix result = unscaled;
  for (size_t row = 0; row < 3; ++row)
    for (size_t columnIndex = 0; columnIndex < 3; ++columnIndex)
      result[row * 3 + columnIndex] *= scale[columnIndex];
  return result;
}

// Bounds a linear gamut conversion applied to components in [0, M]: every output component lies
// in [M * gain.minimum, M * gain.maximum]. The producer's perceptual gamut mapping only moves
// an out-of-gamut color inside the target gamut, whose components lie in [0, SDR white], and
// the admitted SDR routes always have M >= 1 (white decodes to 1), so the box still holds.
[[nodiscard]] inline std::optional<VideoSignalInterval> ResolveLinearGamutConversionGain(
    AVColorPrimaries sourcePrimaries, AVColorPrimaries targetPrimaries)
{
  if (sourcePrimaries == targetPrimaries)
    return VideoSignalInterval{0.0, 1.0};
  const auto source = LinearRouteChromaticities(sourcePrimaries);
  const auto target = LinearRouteChromaticities(targetPrimaries);
  if (!source || !target)
    return std::nullopt;
  const auto sourceToXyz = LinearRgbToXyz(*source);
  const auto targetToXyz = LinearRgbToXyz(*target);
  if (!sourceToXyz || !targetToXyz)
    return std::nullopt;
  const auto xyzToTarget = InvertLinearRgbMatrix(*targetToXyz);
  if (!xyzToTarget)
    return std::nullopt;
  const auto conversion = MultiplyLinearRgbMatrices(*xyzToTarget, *sourceToXyz);
  VideoSignalInterval gain{0.0, 0.0};
  for (size_t row = 0; row < 3; ++row)
  {
    double negative = 0.0;
    double positive = 0.0;
    for (size_t column = 0; column < 3; ++column)
    {
      const double coefficient = conversion[row * 3 + column];
      if (!std::isfinite(coefficient))
        return std::nullopt;
      (coefficient < 0.0 ? negative : positive) += coefficient;
    }
    gain.minimum = std::min(gain.minimum, negative);
    gain.maximum = std::max(gain.maximum, positive);
  }
  return gain;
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

[[nodiscard]] inline uint64_t CombineEnvelopeExecutionIdentities(uint64_t first,
                                                                 uint64_t second) noexcept
{
  uint64_t hash = UINT64_C(14695981039346656037);
  for (const uint64_t value : {first, second})
  {
    for (unsigned int shift = 0; shift < 64; shift += 8)
    {
      hash ^= static_cast<uint8_t>(value >> shift);
      hash *= UINT64_C(1099511628211);
    }
  }
  return hash == 0 ? 1 : hash;
}

[[nodiscard]] inline VideoSignalEnvelopePolicyDecision ResolveHdr10SignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoReconstructionGainQualification& reconstruction,
    const VideoSignalContainmentQualification& containment,
    uint64_t producerOperationGeneration,
    uint32_t targetWidth,
    uint32_t targetHeight,
    bool fullFrame,
    uint64_t targetGeneration,
    VideoSignalEnvelopePolicyDecision decision)
{
  const auto unknown = [&decision](VideoSignalEnvelopeQualificationFailure failure) {
    decision.diagnostics.failure = failure;
    return decision;
  };
  auto& diagnostics = decision.diagnostics;

  diagnostics.routeEligibilityEvaluated = true;
  diagnostics.routeSourceHdr10 = source.classification == VideoSourceClassification::HDR10;
  diagnostics.routeExecutionQualified = request.execution == ColorExecutionDisposition::QUALIFIED;
  diagnostics.routeDispositionSupported = request.disposition == PolicyDisposition::SUPPORTED;
  diagnostics.routeNoSafeFallback = request.safeFallbackExecution == SafeFallbackExecution::NONE;
  diagnostics.routeProcessingPathColorProcessor =
      request.processing.path == ProcessingPath::COLOR_PROCESSOR;
  diagnostics.routeNoDolbyVisionReshape =
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE;
  diagnostics.routeToneMapNone = request.processing.toneMap == ToneMapMode::NONE;
  diagnostics.routeDynamicMetadataNone =
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE;
  diagnostics.routeSourceNotDolbyVision = !source.dolbyVision;
  diagnostics.routeNoUsableDynamicMetadata = !source.HasUsableDynamicMetadata();
  diagnostics.routeEligible =
      diagnostics.routeSourceHdr10 && diagnostics.routeExecutionQualified &&
      diagnostics.routeDispositionSupported && diagnostics.routeNoSafeFallback &&
      diagnostics.routeProcessingPathColorProcessor && diagnostics.routeNoDolbyVisionReshape &&
      diagnostics.routeToneMapNone && diagnostics.routeDynamicMetadataNone &&
      diagnostics.routeSourceNotDolbyVision && diagnostics.routeNoUsableDynamicMetadata;
  if (!diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  diagnostics.scanEligibilityEvaluated = true;
  diagnostics.scanEligible = request.scanMode == SourceScanMode::PROGRESSIVE;
  if (!diagnostics.scanEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);

  diagnostics.fullFrameEligibilityEvaluated = true;
  diagnostics.fullFrameEligible = fullFrame && source.layout.cropLeft == 0 &&
                                  source.layout.cropTop == 0 && source.layout.cropRight == 0 &&
                                  source.layout.cropBottom == 0 &&
                                  source.layout.visibleWidth == source.layout.decodedWidth &&
                                  source.layout.visibleHeight == source.layout.decodedHeight;
  if (!diagnostics.fullFrameEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  diagnostics.mainExtentEligibilityEvaluated = true;
  diagnostics.mainExtentEligible = source.layout.visibleWidth == targetWidth &&
                                   source.layout.visibleHeight == targetHeight;
  if (!diagnostics.mainExtentEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  diagnostics.colorMapQualificationEvaluated = true;
  diagnostics.colorMapQualified =
      request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      request.processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
      request.processing.colorMap.toneMapParameter == 1.0 &&
      IsVideoColorPeakDetectionQualified(request) &&
      request.processing.fallback.mode == VideoColorFallbackMode::NONE &&
      request.processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE;
  if (!diagnostics.colorMapQualified)
    return unknown(VideoSignalEnvelopeQualificationFailure::COLOR_MAP_UNQUALIFIED);

  diagnostics.targetDomainGateEvaluated = true;
  diagnostics.targetOutputEncodingEvaluated = true;
  diagnostics.targetOutputEncodingPqBt2020 =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  diagnostics.targetOutputModeEvaluated = true;
  diagnostics.targetOutputModeHdrPq = request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  diagnostics.targetRenderTargetModeEvaluated = true;
  diagnostics.targetRenderTargetLinearComposition =
      request.desiredOutput.renderTarget.mode ==
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid = diagnostics.targetOutputEncodingPqBt2020 &&
                                          diagnostics.targetOutputModeHdrPq &&
                                          diagnostics.targetRenderTargetLinearComposition &&
                                          IsVideoColorOutputStateValid(request.desiredOutput) &&
                                          request.desiredOutput.renderTarget.peakLuminanceNits &&
                                          std::isfinite(*request.desiredOutput.renderTarget
                                                             .peakLuminanceNits) &&
                                          *request.desiredOutput.renderTarget.peakLuminanceNits >
                                              0.0F;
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
  diagnostics.targetEnvironmentHasAuthoritativeFacts = environment.HasAuthoritativeGuiFacts();
  if (!diagnostics.targetEnvironmentHasAuthoritativeFacts)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);

  diagnostics.targetEnvironmentCurrentEvaluated = true;
  diagnostics.targetEnvironmentDisplayGenerationNonzero = environment.displayGeneration != 0;
  diagnostics.targetEnvironmentSettingsGenerationNonzero = environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentDisplayGenerationMatches =
      environment.displayGeneration == request.displayGeneration;
  diagnostics.targetEnvironmentSettingsGenerationValid = environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentCurrent = environment.IsValidForDisplay(request.displayGeneration);
  if (!diagnostics.targetEnvironmentCurrent)
    return unknown(VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
  diagnostics.targetDomainQualified = true;

  diagnostics.sourceTransferPrimariesEvaluated = true;
  diagnostics.sourcePrimariesBt2020Evaluated = true;
  diagnostics.sourcePrimariesBt2020 = source.encoding.primaries == AVCOL_PRI_BT2020;
  diagnostics.sourceTransferPqEvaluated = true;
  diagnostics.sourceTransferPq = source.encoding.transfer == AVCOL_TRC_SMPTE2084;
  if (!diagnostics.sourcePrimariesBt2020 || !diagnostics.sourceTransferPq)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);

  diagnostics.reconstructionGainEvaluated = true;
  diagnostics.reconstructionGainValid = reconstruction.IsValid();
  if (!diagnostics.reconstructionGainValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::GAIN_INVALID);

  const auto& layout = source.layout;
  const auto organization = layout.pixelStructure.organization;
  diagnostics.sourceComponentGateEvaluated = true;
  diagnostics.sourceOrganizationYuvEvaluated = true;
  diagnostics.sourceOrganizationYuv = organization == VideoSourcePixelOrganization::YUV;
  diagnostics.sourceMatrixBt2020NclEvaluated = true;
  diagnostics.sourceMatrixBt2020Ncl = source.encoding.matrix == AVCOL_SPC_BT2020_NCL;
  diagnostics.sourceAlphaAbsentEvaluated = true;
  diagnostics.sourceAlphaAbsent =
      layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT;
  diagnostics.sourceSampleDepthSupportedEvaluated = true;
  diagnostics.sourceSampleDepthSupported = layout.sampleDepth == 10;
  diagnostics.sourceStorageRepresentationSupportedEvaluated = true;
  diagnostics.sourceStorageRepresentationSupported = layout.storageDepth == 16;
  diagnostics.sourcePackingStructurallyValidEvaluated = true;
  diagnostics.sourcePackingStructurallyValid = layout.packing.IsStructurallyValid();
  diagnostics.sourcePackingSampleDepthMatchesEvaluated = true;
  diagnostics.sourcePackingSampleDepthMatches = layout.packing.sampleDepth == layout.sampleDepth;
  diagnostics.sourceStorageMatchesPackingEvaluated = true;
  diagnostics.sourceStorageMatchesPacking = layout.packing.storageDepth == layout.storageDepth;
  diagnostics.sourceHardwareImportLayoutEvaluated =
      layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES;
  const bool exactHardwareP010Layout =
      IsExactHardwareTenInSixteenP010Import(source, request.importedLayout);
  diagnostics.sourceHardwareImportLayoutValid = exactHardwareP010Layout;
  diagnostics.sourceBitShiftSupportedEvaluated = true;
  diagnostics.sourceBitShiftSupported = layout.packing.bitShift == 0 || exactHardwareP010Layout;
  diagnostics.sourceAlignmentSupportedEvaluated = true;
  diagnostics.sourceAlignmentSupported =
      layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED || exactHardwareP010Layout;
  diagnostics.sourceRangeSupportedEvaluated = true;
  diagnostics.sourceRangeSupported = source.encoding.range == VideoColorRange::LIMITED ||
                                     source.encoding.range == VideoColorRange::FULL;
  const bool softwareHdrStorage = layout.kind == VideoSourceLayoutKind::SOFTWARE_PLANES &&
                                  layout.packing.bitShift == 0 &&
                                  layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
  const bool canonicalHdrStorage =
      (softwareHdrStorage || exactHardwareP010Layout) && diagnostics.sourceOrganizationYuv &&
      diagnostics.sourceMatrixBt2020Ncl && diagnostics.sourceAlphaAbsent &&
      diagnostics.sourceSampleDepthSupported && diagnostics.sourceStorageRepresentationSupported &&
      diagnostics.sourcePackingStructurallyValid && diagnostics.sourcePackingSampleDepthMatches &&
      diagnostics.sourceStorageMatchesPacking && diagnostics.sourceBitShiftSupported &&
      diagnostics.sourceAlignmentSupported && diagnostics.sourceRangeSupported;
  if (!canonicalHdrStorage)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);

  diagnostics.sourceComponentIntervalValid = true;
  const double gain = reconstruction.maximumGain;
  const double maxCode = 1023.0;
  VideoSignalInterval luma{};
  VideoSignalInterval cb{};
  VideoSignalInterval cr{};
  if (source.encoding.range == VideoColorRange::LIMITED)
  {
    constexpr double scale = 4.0; // 10-bit limited code values use 4x 8-bit code values.
    const double yOffset = 16.0 * scale / maxCode;
    const double yMaximum = 235.0 * scale / maxCode;
    const double yScale = maxCode / (219.0 * scale);
    const double cMinimum = 16.0 * scale / maxCode;
    const double cMaximum = 240.0 * scale / maxCode;
    const double cCenter = 128.0 * scale / maxCode;
    const double cScale = maxCode / (224.0 * scale);
    luma = ScaleAndOffset(ApplyReconstructionGain({yOffset, yMaximum}, gain), yScale,
                          -yOffset * yScale);
    cb = ScaleAndOffset(ApplyReconstructionGain({cMinimum, cMaximum}, gain), cScale,
                        -cCenter * cScale);
    cr = cb;
    diagnostics.lumaCodeInterval = {64.0, 940.0};
    diagnostics.chromaCodeInterval = {64.0, 960.0};
  }
  else
  {
    const double center = 512.0 / maxCode;
    const double scale = maxCode / 1024.0;
    luma = {0.0, 1.0};
    cb = ScaleAndOffset(ApplyReconstructionGain({0.0, 1.0}, gain), scale, -center * scale);
    cr = cb;
    diagnostics.lumaCodeInterval = {0.0, maxCode};
    diagnostics.chromaCodeInterval = {0.0, maxCode};
  }
  diagnostics.reconstructedLuma = luma;
  diagnostics.reconstructedChromaDifference = cb;

  constexpr double kr = 0.2627;
  constexpr double kb = 0.0593;
  constexpr double kg = 1.0 - kr - kb;
  const auto combine = [](VideoSignalInterval a, double aScale, VideoSignalInterval b,
                          double bScale, VideoSignalInterval c = {}, double cScale = 0.0) {
    const auto scaledA = ScaleAndOffset(a, aScale, 0.0);
    const auto scaledB = ScaleAndOffset(b, bScale, 0.0);
    const auto scaledC = ScaleAndOffset(c, cScale, 0.0);
    return VideoSignalInterval{scaledA.minimum + scaledB.minimum + scaledC.minimum,
                               scaledA.maximum + scaledB.maximum + scaledC.maximum};
  };
  const auto red = combine(luma, 1.0, cr, 2.0 * (1.0 - kr));
  const auto green = combine(luma, 1.0, cb, -2.0 * kb * (1.0 - kb) / kg, cr,
                             -2.0 * kr * (1.0 - kr) / kg);
  const auto blue = combine(luma, 1.0, cb, 2.0 * (1.0 - kb));
  diagnostics.matrixRangeIntervalEvaluated = true;
  diagnostics.matrixRangeIntervalValid =
      std::isfinite(red.minimum) && std::isfinite(red.maximum) &&
      std::isfinite(green.minimum) && std::isfinite(green.maximum) &&
      std::isfinite(blue.minimum) && std::isfinite(blue.maximum);
  if (!diagnostics.matrixRangeIntervalValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::MATRIX_INTERVAL_INVALID);
  diagnostics.encodedRgb = {std::min({red.minimum, green.minimum, blue.minimum}),
                            std::max({red.maximum, green.maximum, blue.maximum})};

  diagnostics.containmentEvaluated = true;
  diagnostics.containmentExecutionIdentityEvaluated = true;
  diagnostics.containmentPreTransferApplied = containment.preTransferContainmentApplied;
  diagnostics.containmentLinearTargetApplied = containment.linearTargetContainmentApplied;
  diagnostics.containmentExecutionIdentityMatches =
      containment.execution.presentation.epoch == request.identity.epoch &&
      containment.execution.presentation.sequence == request.identity.sequence &&
      containment.execution.presentation.timelineGeneration ==
          request.identity.timelineGeneration &&
      containment.execution.targetGeneration == targetGeneration &&
      producerOperationGeneration != 0 &&
      containment.execution.operationGeneration == producerOperationGeneration;
  diagnostics.containmentValid =
      containment.IsValid() && diagnostics.containmentExecutionIdentityMatches &&
      containment.preTransferContainmentApplied && containment.linearTargetContainmentApplied &&
      containment.preTransferMinimum == HDR10_PQ_COMPONENT_MIN &&
      containment.preTransferMaximum == HDR10_PQ_COMPONENT_MAX &&
      containment.linearTargetMinimum == 0.0 &&
      containment.linearTargetMaximum ==
          static_cast<double>(HdrLinearWorkingScale::NitsToWorkingUnits(
              static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  if (!diagnostics.containmentValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  diagnostics.containedTransferInput = {containment.preTransferMinimum,
                                        containment.preTransferMaximum};
  diagnostics.transferIntervalEvaluated = true;
  diagnostics.transferIntervalValid = std::isfinite(diagnostics.encodedRgb.minimum) &&
                                      std::isfinite(diagnostics.encodedRgb.maximum) &&
                                      std::isfinite(containment.linearTargetMaximum);
  if (!diagnostics.transferIntervalValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::TRANSFER_INTERVAL_INVALID);
  diagnostics.linearTarget = {containment.linearTargetMinimum,
                              containment.linearTargetMaximum};
  diagnostics.finalIntervalEvaluated = true;
  const auto qualifiedEnvelope =
      BuildQualifiedPqLinearEnvelope(diagnostics.linearTarget, targetGeneration);
  diagnostics.finalIntervalValid = qualifiedEnvelope.has_value();
  if (!diagnostics.finalIntervalValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID);

  decision.envelope = *qualifiedEnvelope;
  decision.identity = {LinearSignalEnvelopePolicyKind::HDR10_YUV_PRE_PQ_CONTAINED,
                       request.settingsGeneration,
                       CombineEnvelopeExecutionIdentities(
                           reconstruction.qualificationIdentity,
                           containment.qualificationIdentity)};
  diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

// The operation has already been authorised by VideoColorPolicy. This resolver
// qualifies only its final linear BT.2020 output domain; it deliberately does
// not reconstruct a source interval or reinterpret a source-format label.
[[nodiscard]] inline VideoSignalEnvelopePolicyDecision
ResolveLibplaceboPqOutputDomainSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoSignalContainmentQualification& outputContainment,
    uint64_t producerOperationGeneration,
    uint64_t targetGeneration,
    VideoSignalEnvelopePolicyDecision decision)
{
  const auto unknown = [&decision](VideoSignalEnvelopeQualificationFailure failure) {
    decision.diagnostics.failure = failure;
    return decision;
  };
  auto& diagnostics = decision.diagnostics;
  const auto& processing = request.processing;

  diagnostics.routeEligibilityEvaluated = true;
  // Both qualified colour-processor shapes produce the same PQ output domain:
  // exact qualified execution and a policy-authorised qualified-processing
  // safe fallback (for example an HLG-compatible Dolby Vision base layer).
  // A direct-presentation fallback is not a processing operation.
  diagnostics.routeAuthorizedProcessingOperation =
      ((request.execution == ColorExecutionDisposition::QUALIFIED &&
        request.disposition == PolicyDisposition::SUPPORTED &&
        request.safeFallbackExecution == SafeFallbackExecution::NONE) ||
       (request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
        request.disposition == PolicyDisposition::SAFE_FALLBACK &&
        request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING)) &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      IsVideoColorProcessingStateValid(processing);
  // The unsupported-profile policy authorizes the required reshape from owned parsed
  // metadata even if the raw RPU representation is absent or unsupported. Preserve that
  // exact authorization here; the final output still requires operation-bound containment.
  const bool authorizedParsedMapping =
      source.classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED &&
      source.dolbyVision &&
      source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE &&
      request.disposition == PolicyDisposition::SUPPORTED &&
      request.execution == ColorExecutionDisposition::QUALIFIED &&
      request.safeFallbackExecution == SafeFallbackExecution::NONE &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED &&
      HasUsableParsedDolbyVisionMapping(source);
  diagnostics.routeRequiredDynamicMetadataValid =
      processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      (source.dolbyVision ? source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata() ||
                                authorizedParsedMapping
                          : source.HasUsableDynamicMetadata());
  diagnostics.routeRequiredReshapeValid =
      (processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE ||
       processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP) ||
      (source.dolbyVision && source.dolbyVisionReshape.IsComplete());
  diagnostics.routeNoMandatoryResidual =
      !source.dolbyVision ||
      source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::REQUIRED;
  diagnostics.routeMandatoryResidualFelQualified =
      source.dolbyVision &&
      source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED &&
      LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(request);
  diagnostics.routeProcessingPathColorProcessor =
      processing.path == ProcessingPath::COLOR_PROCESSOR;
  diagnostics.routeEligible = diagnostics.routeAuthorizedProcessingOperation &&
                              diagnostics.routeRequiredDynamicMetadataValid &&
                              diagnostics.routeRequiredReshapeValid &&
                              (diagnostics.routeNoMandatoryResidual ||
                               diagnostics.routeMandatoryResidualFelQualified) &&
                              diagnostics.routeProcessingPathColorProcessor;
  if (!diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  diagnostics.targetDomainGateEvaluated = true;
  diagnostics.targetOutputEncodingEvaluated = true;
  diagnostics.targetOutputEncodingPqBt2020 =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  diagnostics.targetOutputModeEvaluated = true;
  diagnostics.targetOutputModeHdrPq = request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  diagnostics.targetRenderTargetModeEvaluated = true;
  diagnostics.targetRenderTargetLinearComposition =
      request.desiredOutput.renderTarget.mode ==
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid = diagnostics.targetOutputEncodingPqBt2020 &&
                                          diagnostics.targetOutputModeHdrPq &&
                                          diagnostics.targetRenderTargetLinearComposition &&
                                          IsVideoColorOutputStateValid(request.desiredOutput) &&
                                          request.desiredOutput.renderTarget.peakLuminanceNits &&
                                          std::isfinite(*request.desiredOutput.renderTarget
                                                             .peakLuminanceNits) &&
                                          *request.desiredOutput.renderTarget
                                               .peakLuminanceNits > 0.0F;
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
  diagnostics.targetEnvironmentHasAuthoritativeFacts = environment.HasAuthoritativeGuiFacts();
  if (!diagnostics.targetEnvironmentHasAuthoritativeFacts)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);
  diagnostics.targetEnvironmentCurrentEvaluated = true;
  diagnostics.targetEnvironmentDisplayGenerationNonzero = environment.displayGeneration != 0;
  diagnostics.targetEnvironmentSettingsGenerationNonzero = environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentDisplayGenerationMatches =
      environment.displayGeneration == request.displayGeneration;
  // Output-environment settings and video-policy settings are independently
  // versioned. Validate the environment's own generation here; exact policy
  // and environment authority is established by the qualified request.
  diagnostics.targetEnvironmentSettingsGenerationValid =
      environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentCurrent = diagnostics.targetEnvironmentDisplayGenerationMatches &&
                                         diagnostics.targetEnvironmentSettingsGenerationValid &&
                                         environment.IsValidForDisplay(request.displayGeneration);
  if (!diagnostics.targetEnvironmentCurrent)
    return unknown(VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
  diagnostics.targetDomainQualified = true;

  diagnostics.outputDomainContainmentEvaluated = true;
  diagnostics.containmentExecutionIdentityEvaluated = true;
  diagnostics.outputDomainContainmentIdentityMatches =
      outputContainment.execution.presentation == request.identity &&
      outputContainment.execution.targetGeneration == targetGeneration &&
      targetGeneration != 0 && producerOperationGeneration != 0 &&
      outputContainment.execution.operationGeneration == producerOperationGeneration;
  diagnostics.containmentExecutionIdentityMatches =
      diagnostics.outputDomainContainmentIdentityMatches;
  const double maximum = static_cast<double>(
      HdrLinearWorkingScale::NitsToWorkingUnits(
          static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  diagnostics.outputDomainContainmentRangeValid =
      outputContainment.linearTargetMinimum == 0.0 &&
      outputContainment.linearTargetMaximum == maximum &&
      outputContainment.IsOutputDomainQualified();
  diagnostics.containmentLinearTargetApplied =
      outputContainment.linearTargetContainmentApplied;
  diagnostics.containmentValid = diagnostics.outputDomainContainmentRangeValid &&
                                 diagnostics.outputDomainContainmentIdentityMatches;
  if (!diagnostics.containmentValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  diagnostics.linearTarget = {outputContainment.linearTargetMinimum,
                              outputContainment.linearTargetMaximum};
  diagnostics.finalIntervalEvaluated = true;
  const auto qualifiedEnvelope =
      BuildQualifiedPqLinearEnvelope(diagnostics.linearTarget, targetGeneration);
  diagnostics.finalIntervalValid = qualifiedEnvelope.has_value();
  if (!diagnostics.finalIntervalValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID);

  uint64_t operationIdentity = CombineEnvelopeExecutionIdentities(
      static_cast<uint64_t>(processing.path),
      CombineEnvelopeExecutionIdentities(
          static_cast<uint64_t>(processing.dolbyVisionReshape),
          CombineEnvelopeExecutionIdentities(
              static_cast<uint64_t>(processing.toneMap),
              CombineEnvelopeExecutionIdentities(
                  static_cast<uint64_t>(processing.dynamicMetadata),
                  CombineEnvelopeExecutionIdentities(
                      static_cast<uint64_t>(processing.colorMap.mode),
                      CombineEnvelopeExecutionIdentities(
                          static_cast<uint64_t>(processing.colorMap.toneMapMethod),
                          std::bit_cast<uint64_t>(processing.colorMap.toneMapParameter)))))));
  operationIdentity = CombineEnvelopeExecutionIdentities(
      operationIdentity,
      CombineEnvelopeExecutionIdentities(
          static_cast<uint64_t>(processing.colorMap.peakDetection),
          CombineEnvelopeExecutionIdentities(request.rendererGeneration,
                                              request.rendererExecutionGeneration)));
  decision.envelope = *qualifiedEnvelope;
  decision.identity = {LinearSignalEnvelopePolicyKind::LIBPLACEBO_PQ_OUTPUT_DOMAIN_CONTAINED,
                       request.settingsGeneration,
                       CombineEnvelopeExecutionIdentities(
                           outputContainment.qualificationIdentity,
                           CombineEnvelopeExecutionIdentities(operationIdentity,
                                                              request.displayGeneration))};
  diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

// A qualified tone map to SDR rendered into the linear BT.709 composition target. Like the PQ
// output-domain route, this qualifies only the final output domain: the producer's OUTPUT-stage
// containment bounds it to [0, SDR white] whatever the tone curve or peak detection did, so no
// source interval is reconstructed.
[[nodiscard]] inline bool IsSdrToneMappedOutputDomainRoute(
    const VideoColorRenderRequest& request) noexcept
{
  return request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         (request.processing.toneMap == ToneMapMode::HDR_TO_SDR ||
          request.processing.toneMap == ToneMapMode::HLG_TO_SDR) &&
         request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
         request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
         request.desiredOutput.mode == VideoOutputMode::SDR &&
         request.desiredOutput.renderTarget.mode ==
             VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
}

[[nodiscard]] inline VideoSignalEnvelopePolicyDecision
ResolveLibplaceboSdrOutputDomainSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoSignalContainmentQualification& outputContainment,
    uint64_t producerOperationGeneration,
    uint64_t targetGeneration,
    VideoSignalEnvelopePolicyDecision decision)
{
  const auto unknown = [&decision](VideoSignalEnvelopeQualificationFailure failure) {
    decision.diagnostics.failure = failure;
    return decision;
  };
  auto& diagnostics = decision.diagnostics;
  const auto& processing = request.processing;

  diagnostics.routeEligibilityEvaluated = true;
  diagnostics.routeAuthorizedProcessingOperation =
      ((request.execution == ColorExecutionDisposition::QUALIFIED &&
        request.disposition == PolicyDisposition::SUPPORTED &&
        request.safeFallbackExecution == SafeFallbackExecution::NONE) ||
       (request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
        request.disposition == PolicyDisposition::SAFE_FALLBACK &&
        request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING)) &&
      IsSdrToneMappedOutputDomainRoute(request) && IsVideoColorProcessingStateValid(processing);
  diagnostics.routeRequiredDynamicMetadataValid =
      processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      (source.dolbyVision ? source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata()
                          : source.HasUsableDynamicMetadata());
  diagnostics.routeRequiredReshapeValid =
      (processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE ||
       processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP) ||
      (source.dolbyVision && source.dolbyVisionReshape.IsComplete());
  diagnostics.routeNoMandatoryResidual =
      !source.dolbyVision ||
      source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::REQUIRED;
  diagnostics.routeProcessingPathColorProcessor =
      processing.path == ProcessingPath::COLOR_PROCESSOR;
  diagnostics.routeEligible = diagnostics.routeAuthorizedProcessingOperation &&
                              diagnostics.routeRequiredDynamicMetadataValid &&
                              diagnostics.routeRequiredReshapeValid &&
                              diagnostics.routeNoMandatoryResidual &&
                              diagnostics.routeProcessingPathColorProcessor;
  if (!diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  diagnostics.targetDomainGateEvaluated = true;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid = IsVideoColorOutputStateValid(request.desiredOutput);
  if (!diagnostics.targetOutputContractValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);

  diagnostics.targetEnvironmentPresenceEvaluated = true;
  diagnostics.targetEnvironmentPresent = request.outputEnvironment.has_value();
  if (!diagnostics.targetEnvironmentPresent)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);
  const auto& environment = *request.outputEnvironment;
  diagnostics.targetEnvironmentFactsEvaluated = true;
  diagnostics.targetEnvironmentHasAuthoritativeFacts = environment.HasAuthoritativeGuiFacts();
  if (!diagnostics.targetEnvironmentHasAuthoritativeFacts)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);
  diagnostics.targetEnvironmentCurrentEvaluated = true;
  diagnostics.targetEnvironmentDisplayGenerationMatches =
      environment.displayGeneration == request.displayGeneration;
  // Output-environment settings and video-policy settings are independently
  // versioned. Validate the environment's own generation here; exact policy
  // and environment authority is established by the qualified request.
  diagnostics.targetEnvironmentSettingsGenerationValid =
      environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentCurrent = diagnostics.targetEnvironmentDisplayGenerationMatches &&
                                         diagnostics.targetEnvironmentSettingsGenerationValid &&
                                         environment.IsValidForDisplay(request.displayGeneration);
  if (!diagnostics.targetEnvironmentCurrent)
    return unknown(VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
  diagnostics.targetDomainQualified = true;

  diagnostics.outputDomainContainmentEvaluated = true;
  diagnostics.containmentExecutionIdentityEvaluated = true;
  diagnostics.outputDomainContainmentIdentityMatches =
      outputContainment.execution.presentation == request.identity &&
      outputContainment.execution.targetGeneration == targetGeneration &&
      targetGeneration != 0 && producerOperationGeneration != 0 &&
      outputContainment.execution.operationGeneration == producerOperationGeneration;
  diagnostics.containmentExecutionIdentityMatches =
      diagnostics.outputDomainContainmentIdentityMatches;
  diagnostics.outputDomainContainmentRangeValid =
      outputContainment.linearTargetMinimum == 0.0 &&
      outputContainment.linearTargetMaximum == SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM &&
      outputContainment.IsOutputDomainQualified();
  diagnostics.containmentLinearTargetApplied = outputContainment.linearTargetContainmentApplied;
  diagnostics.containmentValid = diagnostics.outputDomainContainmentRangeValid &&
                                 diagnostics.outputDomainContainmentIdentityMatches;
  if (!diagnostics.containmentValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  diagnostics.linearTarget = {outputContainment.linearTargetMinimum,
                              outputContainment.linearTargetMaximum};
  diagnostics.finalIntervalEvaluated = true;
  diagnostics.finalIntervalValid = true;

  uint64_t operationIdentity = CombineEnvelopeExecutionIdentities(
      static_cast<uint64_t>(processing.toneMap),
      CombineEnvelopeExecutionIdentities(
          static_cast<uint64_t>(processing.dolbyVisionReshape),
          CombineEnvelopeExecutionIdentities(
              static_cast<uint64_t>(processing.dynamicMetadata),
              CombineEnvelopeExecutionIdentities(
                  static_cast<uint64_t>(processing.colorMap.toneMapMethod),
                  CombineEnvelopeExecutionIdentities(
                      std::bit_cast<uint64_t>(processing.colorMap.toneMapParameter),
                      static_cast<uint64_t>(processing.colorMap.peakDetection))))));
  operationIdentity = CombineEnvelopeExecutionIdentities(
      operationIdentity, CombineEnvelopeExecutionIdentities(request.rendererGeneration,
                                                            request.rendererExecutionGeneration));
  decision.envelope = LinearSignalEnvelope::Proven(
      GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED},
      0.0F, static_cast<float>(SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM),
      HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, targetGeneration);
  decision.identity = {LinearSignalEnvelopePolicyKind::LIBPLACEBO_SDR_OUTPUT_DOMAIN_CONTAINED,
                       request.settingsGeneration,
                       CombineEnvelopeExecutionIdentities(
                           outputContainment.qualificationIdentity,
                           CombineEnvelopeExecutionIdentities(operationIdentity,
                                                              request.displayGeneration))};
  diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

// A P8.1 HDR10-compatible base is still represented by its original Dolby Vision source state.
// The direct frame builder deliberately leaves pl_frame.repr.dovi null when OPTIONAL_SKIP is
// selected; only the base's BT.2020/PQ signal is converted to the renderer's linear composition
// domain. Keep that route distinct from RPU processing and from the HDR10 color-processor route.
[[nodiscard]] inline VideoSignalEnvelopePolicyDecision
ResolveDolbyVisionCompatibleBaseSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoReconstructionGainQualification& reconstruction,
    uint32_t targetWidth,
    uint32_t targetHeight,
    bool fullFrame,
    uint64_t targetGeneration,
    VideoSignalEnvelopePolicyDecision decision)
{
  using namespace KODI::VIDEO;
  const auto unknown = [&decision](VideoSignalEnvelopeQualificationFailure failure) {
    decision.diagnostics.failure = failure;
    return decision;
  };
  auto& diagnostics = decision.diagnostics;

  diagnostics.routeEligibilityEvaluated = true;
  const bool p81 = source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 &&
                   source.dolbyVision && source.dolbyVision->profile == 8;
  const bool p10 = source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 &&
                   source.dolbyVision && source.dolbyVision->profile == 10;
  diagnostics.routeDolbyVisionCompatibleBase =
      (p81 || p10) && source.dolbyVision->compatibilityId == 1 &&
      source.dolbyVision->baseLayerPresent &&
      source.dolbyVision->baseLayerCompatibility ==
          DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  diagnostics.routeDirectSafeFallback =
      request.disposition == PolicyDisposition::SAFE_FALLBACK &&
      request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      request.safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION &&
      request.processing.path == ProcessingPath::DIRECT;
  diagnostics.routeOptionalReshapeSkipped =
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP;
  // RPU/source metadata remains on VideoSourceColorState for provenance. It is not applied by
  // this route: the execution request explicitly selects no dynamic-metadata processing.
  diagnostics.routeNoAppliedDynamicMetadata =
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
      request.processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
      request.processing.colorMap.toneMapParameter == 1.0 &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      request.processing.fallback.mode == VideoColorFallbackMode::NONE &&
      request.processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE;
  const bool p10NoReshape =
      p10 && request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE;
  diagnostics.routeEligible = diagnostics.routeDolbyVisionCompatibleBase &&
                              diagnostics.routeDirectSafeFallback &&
                              ((p81 && diagnostics.routeOptionalReshapeSkipped) || p10NoReshape) &&
                              diagnostics.routeNoAppliedDynamicMetadata;
  if (!diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  diagnostics.baseLayerProofValid = source.dolbyVision->baseLayerCompatibility ==
                                        DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
                                    source.dolbyVision->baseLayerPresent;
  diagnostics.baseLayerNoEnhancement = !source.dolbyVision->enhancementLayerPresent;
  diagnostics.baseLayerNoResidual = source.dolbyVision->residualRequirement ==
                                    DolbyVisionResidualRequirement::NONE;
  diagnostics.scanEligibilityEvaluated = true;
  diagnostics.scanEligible = request.scanMode == SourceScanMode::PROGRESSIVE;
  if (!diagnostics.scanEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);
  diagnostics.fullFrameEligibilityEvaluated = true;
  diagnostics.fullFrameEligible = fullFrame && source.layout.cropLeft == 0 &&
                                  source.layout.cropTop == 0 && source.layout.cropRight == 0 &&
                                  source.layout.cropBottom == 0 &&
                                  source.layout.visibleWidth == source.layout.decodedWidth &&
                                  source.layout.visibleHeight == source.layout.decodedHeight;
  if (!diagnostics.fullFrameEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);
  diagnostics.mainExtentEligibilityEvaluated = true;
  diagnostics.mainExtentEligible = source.layout.visibleWidth == targetWidth &&
                                   source.layout.visibleHeight == targetHeight;
  if (!diagnostics.mainExtentEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  diagnostics.targetDomainGateEvaluated = true;
  diagnostics.targetOutputEncodingEvaluated = true;
  diagnostics.targetOutputEncodingPqBt2020 =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  diagnostics.targetOutputModeEvaluated = true;
  diagnostics.targetOutputModeHdrPq = request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  diagnostics.targetRenderTargetModeEvaluated = true;
  diagnostics.targetRenderTargetLinearComposition =
      request.desiredOutput.renderTarget.mode ==
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid = diagnostics.targetOutputEncodingPqBt2020 &&
                                          diagnostics.targetOutputModeHdrPq &&
                                          diagnostics.targetRenderTargetLinearComposition &&
                                          IsVideoColorOutputStateValid(request.desiredOutput) &&
                                          request.desiredOutput.renderTarget.peakLuminanceNits &&
                                          std::isfinite(*request.desiredOutput.renderTarget
                                                             .peakLuminanceNits) &&
                                          *request.desiredOutput.renderTarget
                                               .peakLuminanceNits > 0.0F;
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
  diagnostics.targetEnvironmentHasAuthoritativeFacts = environment.HasAuthoritativeGuiFacts();
  if (!diagnostics.targetEnvironmentHasAuthoritativeFacts)
    return unknown(VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);
  diagnostics.targetEnvironmentCurrentEvaluated = true;
  diagnostics.targetEnvironmentDisplayGenerationNonzero = environment.displayGeneration != 0;
  diagnostics.targetEnvironmentSettingsGenerationNonzero = environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentDisplayGenerationMatches =
      environment.displayGeneration == request.displayGeneration;
  // Output-environment settings and video-policy settings are independently
  // versioned. Validate the environment's own generation here; exact policy
  // and environment authority is established by the qualified request.
  diagnostics.targetEnvironmentSettingsGenerationValid =
      environment.settingsGeneration != 0;
  diagnostics.targetEnvironmentCurrent = diagnostics.targetEnvironmentDisplayGenerationMatches &&
                                         diagnostics.targetEnvironmentSettingsGenerationValid &&
                                         environment.IsValidForDisplay(request.displayGeneration);
  if (!diagnostics.targetEnvironmentCurrent)
    return unknown(VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
  diagnostics.targetDomainQualified = true;

  const auto& layout = source.layout;
  // The compatible-base route has already established P8.1 or P10,
  // compatibility ID 1 and HDR10-compatible base authority. Validate the
  // physical imported P010 topology directly here: the ordinary HDR10 wrapper
  // intentionally rejects a source that retains its Dolby Vision class.
  const bool exactHardwareP010Layout =
      IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout);
  diagnostics.sourceHardwareImportLayoutEvaluated =
      layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES;
  diagnostics.sourceHardwareImportLayoutValid = exactHardwareP010Layout;
  const bool softwareHdrStorage = layout.kind == VideoSourceLayoutKind::SOFTWARE_PLANES &&
                                  layout.packing.bitShift == 0 &&
                                  layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
  const bool canonicalStorage =
      (softwareHdrStorage || exactHardwareP010Layout) &&
      layout.pixelStructure.organization == VideoSourcePixelOrganization::YUV &&
      layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT &&
      layout.sampleDepth == 10 && layout.storageDepth == 16 &&
      layout.packing.IsStructurallyValid() && layout.packing.sampleDepth == 10 &&
      layout.packing.storageDepth == 16 && layout.packing.sampleDepth == layout.sampleDepth &&
      layout.packing.storageDepth == layout.storageDepth &&
      (layout.packing.bitShift == 0 || exactHardwareP010Layout) &&
      (layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED || exactHardwareP010Layout) &&
      (source.encoding.range == VideoColorRange::LIMITED ||
       source.encoding.range == VideoColorRange::FULL) &&
      layout.pixelStructure.IsStructurallyValid() && request.importedLayout.IsStructurallyValid();
  diagnostics.compatibleBaseSourceLayoutValid = canonicalStorage &&
      source.encoding.primaries == AVCOL_PRI_BT2020 &&
      source.encoding.transfer == AVCOL_TRC_SMPTE2084 &&
      source.encoding.matrix == AVCOL_SPC_BT2020_NCL &&
      diagnostics.baseLayerProofValid && diagnostics.baseLayerNoEnhancement &&
      diagnostics.baseLayerNoResidual;
  if (!diagnostics.compatibleBaseSourceLayoutValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  if (!reconstruction.IsValid())
    return unknown(VideoSignalEnvelopeQualificationFailure::GAIN_INVALID);

  // HDR10-compatible P8.1 and P10 base samples use the standard PQ signal domain and the direct source
  // builder performs the same PQ-to-linear conversion in nits as the ordinary HDR10 path. The
  // full normative PQ range is used, not the display peak or RPU luminance statistics; the RPU
  // remains source metadata and cannot narrow or transform this envelope.
  const float maximumLinear = HdrLinearWorkingScale::NitsToWorkingUnits(
      static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS));
  diagnostics.finalIntervalEvaluated = true;
  diagnostics.linearTarget = {0.0, static_cast<double>(maximumLinear)};
  const auto qualifiedEnvelope =
      BuildQualifiedPqLinearEnvelope(diagnostics.linearTarget, targetGeneration);
  diagnostics.finalIntervalValid = qualifiedEnvelope.has_value();
  if (!diagnostics.finalIntervalValid)
    return unknown(VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID);
  decision.envelope = *qualifiedEnvelope;
  const auto sourceIdentity = CombineEnvelopeExecutionIdentities(
      CombineEnvelopeExecutionIdentities(request.identity.epoch, request.identity.sequence),
      request.identity.timelineGeneration);
  const auto targetIdentity = CombineEnvelopeExecutionIdentities(
      targetGeneration, request.rendererExecutionGeneration);
  decision.identity = {LinearSignalEnvelopePolicyKind::DOLBY_VISION_COMPATIBLE_BASE_PQ_DIRECT,
                       request.settingsGeneration,
                       CombineEnvelopeExecutionIdentities(
                           reconstruction.qualificationIdentity,
                           CombineEnvelopeExecutionIdentities(sourceIdentity, targetIdentity))};
  diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

[[nodiscard]] inline VideoSignalEnvelopePolicyDecision ResolveVideoSignalEnvelopePolicy(
    const VideoSourceColorState& source,
    const VideoColorRenderRequest& request,
    const VideoReconstructionGainQualification& reconstruction,
    uint32_t targetWidth,
    uint32_t targetHeight,
    bool fullFrame,
    uint64_t targetGeneration,
    const VideoSignalContainmentQualification& containment = {},
    uint64_t producerOperationGeneration = 0,
    const VideoSignalContainmentQualification& outputDomainContainment = {})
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

  if (IsSdrToneMappedOutputDomainRoute(request))
    return ResolveLibplaceboSdrOutputDomainSignalEnvelopePolicy(
        source, request, outputDomainContainment, producerOperationGeneration, targetGeneration,
        std::move(decision));
  if (source.classification == VideoSourceClassification::HDR10)
    return ResolveHdr10SignalEnvelopePolicy(source, request, reconstruction, containment,
                                            producerOperationGeneration, targetWidth, targetHeight,
                                            fullFrame, targetGeneration, std::move(decision));

  if (request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
      request.processing.colorMap.mode != VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE &&
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.desiredOutput.renderTarget.mode ==
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT)
    return ResolveLibplaceboPqOutputDomainSignalEnvelopePolicy(
        source, request, outputDomainContainment, producerOperationGeneration,
        targetGeneration, std::move(decision));

  if (source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ||
      source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10)
    return ResolveDolbyVisionCompatibleBaseSignalEnvelopePolicy(
        source, request, reconstruction, targetWidth, targetHeight, fullFrame, targetGeneration,
        std::move(decision));

  decision.diagnostics.routeEligibilityEvaluated = true;
  const bool sdrToPqReferenceWhite =
      source.classification == VideoSourceClassification::SDR &&
      IsSdrToPqReferenceWhiteProcessingQualified(request);
  const bool sdrDirect =
      source.classification == VideoSourceClassification::SDR &&
      request.execution == ColorExecutionDisposition::DIRECT &&
      request.disposition == PolicyDisposition::SUPPORTED &&
      request.safeFallbackExecution == SafeFallbackExecution::NONE &&
      request.processing.path == ProcessingPath::DIRECT &&
      request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
      request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
      request.desiredOutput.mode == VideoOutputMode::SDR;
  decision.diagnostics.routeSdrToPqReferenceWhite = sdrToPqReferenceWhite;
  decision.diagnostics.routeEligible =
      (sdrDirect || sdrToPqReferenceWhite) &&
      request.disposition == PolicyDisposition::SUPPORTED &&
      request.safeFallbackExecution == SafeFallbackExecution::NONE &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE && !source.dolbyVision &&
      !source.HasUsableDynamicMetadata() && !source.staticMetadata.masteringDisplay &&
      !source.staticMetadata.contentLight;
  if (!decision.diagnostics.routeEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  // Field operations are qualified by the operation that actually ran, never
  // by scan category alone. The authorised operation comes from RenderManager
  // (the field requirement in the qualified request); the realised operation
  // comes from the backend's reconstruction evidence. Only their agreement on
  // Bob line averaging, on the SDR direct YUV route, admits interlaced input.
  //
  // Proof that the SDR direct interval derivation below holds unchanged:
  // Bob leaves the current field's lines unmodified and writes each missing
  // line as (a + b) / 2 of two neighbouring same-field lines, per plane, in
  // the source code domain and before chroma reconstruction and the matrix.
  // For codes a, b in [lo, hi], (a + b) / 2 is in [lo, hi]. The per-plane code
  // intervals are therefore exactly those of a progressive frame of the same
  // source, and the chroma gain, matrix and transfer bounds are applied to the
  // same intervals. The resulting envelope is finite, ordered, in the same
  // working units and reference white, and bound to this target generation.
  // The envelope is a statement about the actual output range, not a claim
  // that the output equals the source; no clamp is involved.
  decision.diagnostics.fieldOperationEvaluated = true;
  const bool bobLineAverage =
      reconstruction.fieldOperation == VideoReconstructionFieldOperation::BOB_LINE_AVERAGE;
  decision.diagnostics.fieldOperationBobLineAverage = bobLineAverage;
  if (bobLineAverage)
  {
    decision.diagnostics.fieldOperationAuthorized =
        sdrDirect && !sdrToPqReferenceWhite &&
        source.layout.pixelStructure.organization == VideoSourcePixelOrganization::YUV &&
        request.scanMode == SourceScanMode::INTERLACED && request.fieldRequirement.supplied &&
        request.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB;
  }
  else
  {
    decision.diagnostics.fieldOperationAuthorized =
        reconstruction.fieldOperation == VideoReconstructionFieldOperation::NONE;
  }

  decision.diagnostics.scanEligibilityEvaluated = true;
  decision.diagnostics.scanEligible =
      decision.diagnostics.fieldOperationAuthorized &&
      (bobLineAverage ? request.scanMode == SourceScanMode::INTERLACED
                      : request.scanMode == SourceScanMode::PROGRESSIVE);
  if (!decision.diagnostics.scanEligible)
    return unknown(VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);

  // A Bob field pass is never a FULL/FRAME realisation, but it reconstructs the
  // whole frame height from one field: the geometry requirement is the same
  // uncropped, one-to-one main image, which the checks below still enforce.
  decision.diagnostics.fullFrameEligibilityEvaluated = true;
  decision.diagnostics.fullFrameEligible = (fullFrame || bobLineAverage) &&
                                           source.layout.cropLeft == 0 &&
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
      (sdrToPqReferenceWhite
           ? request.processing.colorMap.mode == VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE
           : request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS) &&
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
  diagnostics.targetOutputEncodingPqBt2020 =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  diagnostics.targetOutputModeEvaluated = true;
  diagnostics.targetOutputModeSdr = request.desiredOutput.mode == VideoOutputMode::SDR;
  diagnostics.targetOutputModeHdrPq =
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  diagnostics.targetRenderTargetModeEvaluated = true;
  diagnostics.targetRenderTargetLinearComposition =
      request.desiredOutput.renderTarget.mode ==
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  diagnostics.targetOutputContractEvaluated = true;
  diagnostics.targetOutputContractValid =
      sdrToPqReferenceWhite
          ? diagnostics.targetOutputEncodingPqBt2020 && diagnostics.targetOutputModeHdrPq &&
                diagnostics.targetRenderTargetLinearComposition
          : diagnostics.targetOutputEncodingSdrBt709 && diagnostics.targetOutputModeSdr &&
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
  diagnostics.sourcePrimariesQualifiedEvaluated = true;
  diagnostics.sourcePrimariesQualified = IsLinearSdrRoutePrimaries(source.encoding.primaries);
  diagnostics.sourceTransferQualifiedEvaluated = true;
  diagnostics.sourceTransferQualified = IsLinearSdrRouteTransfer(source.encoding.transfer);
  if (!diagnostics.sourcePrimariesQualified || !diagnostics.sourceTransferQualified)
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
    diagnostics.sourceMatrixQualifiedEvaluated = true;
    diagnostics.sourceMatrixQualified = IsLinearSdrRouteYuvMatrix(source.encoding.matrix);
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
    diagnostics.sourceHardwareImportLayoutEvaluated =
        source.layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES;
    const bool importedPackingMatches = HasExactImportedPacking(source, request.importedLayout);
    const bool exactHardwareNV12Layout =
        IsExactHardwareEightInEightNV12Representation(source, request.importedLayout);
    const bool exactHardwareP010Layout =
        IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout);
    diagnostics.sourceHardwareImportLayoutValid =
        source.layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES || exactHardwareNV12Layout ||
        exactHardwareP010Layout;
    diagnostics.sourceBitShiftSupportedEvaluated = true;
    const bool softwareLsbPacking =
        source.layout.kind == VideoSourceLayoutKind::SOFTWARE_PLANES &&
        source.layout.packing.bitShift == 0 &&
        source.layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
    const bool supportedImportedPacking = importedPackingMatches &&
                                          (softwareLsbPacking || exactHardwareNV12Layout ||
                                           exactHardwareP010Layout);
    diagnostics.sourceBitShiftSupported = supportedImportedPacking;
    diagnostics.sourceAlignmentSupportedEvaluated = true;
    diagnostics.sourceAlignmentSupported = supportedImportedPacking;
    diagnostics.sourceRangeSupportedEvaluated = true;
    diagnostics.sourceRangeSupported = source.encoding.range == VideoColorRange::FULL ||
                                       source.encoding.range == VideoColorRange::LIMITED;
    const bool supportedPacking = diagnostics.sourceSampleDepthSupported &&
                                     diagnostics.sourceStorageRepresentationSupported &&
                                     diagnostics.sourcePackingStructurallyValid &&
                                     diagnostics.sourcePackingSampleDepthMatches &&
                                     diagnostics.sourceStorageMatchesPacking &&
                                     diagnostics.sourceBitShiftSupported &&
                                     diagnostics.sourceAlignmentSupported;
    if (!diagnostics.sourceMatrixQualified || !diagnostics.sourceAlphaAbsent ||
        !supportedPacking || !diagnostics.sourceRangeSupported)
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

    // Canonical Y'CbCr coefficients of the admitted matrix, propagated as affine intervals.
    // SMPTE 170M and BT.470BG share the BT.601 coefficients.
    const bool bt601Matrix = source.encoding.matrix == AVCOL_SPC_SMPTE170M ||
                             source.encoding.matrix == AVCOL_SPC_BT470BG;
    const double kr = bt601Matrix ? 0.299 : 0.2126;
    const double kb = bt601Matrix ? 0.114 : 0.0722;
    const double kg = 1.0 - kr - kb;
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

  // Brightness and contrast are libplacebo's affine on the decoded encoded RGB, applied before
  // linearization: rgb' = contrast * rgb + brightness. Policy grants them only on processing
  // routes; of the routes resolved here only SDR-to-PQ reference white is one.
  const auto& pictureAdjustment = request.processing.pictureAdjustment;
  if (!pictureAdjustment.IsNeutral())
  {
    if (!sdrToPqReferenceWhite)
      return unknown(VideoSignalEnvelopeQualificationFailure::PICTURE_ADJUSTMENT_UNQUALIFIED);
    encodedRgbMaximum = static_cast<double>(pictureAdjustment.contrast) * encodedRgbMaximum +
                        static_cast<double>(pictureAdjustment.brightness);
    decision.diagnostics.encodedRgb =
        ScaleAndOffset(decision.diagnostics.encodedRgb, pictureAdjustment.contrast,
                       pictureAdjustment.brightness);
  }

  // Libplacebo maps AVCOL_TRC_BT709 and AVCOL_TRC_SMPTE170M to BT.1886. Its non-scRGB
  // linearization clamps negative RGB before the monotone BT.1886 EOTF. This records that
  // existing execution behavior; it adds no pixel containment operation.
  decision.diagnostics.transferIntervalEvaluated = true;
  double linearMaximum = std::pow(std::max(0.0, encodedRgbMaximum), 2.4);

  // The producer's color map converts the source gamut into the route's linear target
  // (BT.2020 for SDR-to-PQ, otherwise BT.709). Identity primaries leave [0, M] unchanged.
  decision.diagnostics.sourceGamutConversionEvaluated = true;
  const auto gamutGain = ResolveLinearGamutConversionGain(
      source.encoding.primaries, sdrToPqReferenceWhite ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709);
  if (!gamutGain)
    return unknown(VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  decision.diagnostics.sourceGamutConversionValid = true;
  decision.diagnostics.sourceGamutConversionGain = *gamutGain;
  double linearMinimum = linearMaximum * gamutGain->minimum;
  linearMaximum *= gamutGain->maximum;
  double referenceWhiteScale = 1.0;
  if (sdrToPqReferenceWhite)
  {
    referenceWhiteScale = HdrLinearWorkingScale::NitsToWorkingUnits(
        request.outputProcessingIntent->guiReferenceWhiteNits);
    decision.diagnostics.referenceWhiteScaleEvaluated = true;
    decision.diagnostics.referenceWhiteScale = referenceWhiteScale;
    linearMinimum *= referenceWhiteScale;
    linearMaximum *= referenceWhiteScale;
  }
  if (!std::isfinite(linearMinimum) || !std::isfinite(linearMaximum) ||
      linearMinimum < -static_cast<double>(std::numeric_limits<float>::max()) ||
      linearMaximum > static_cast<double>(std::numeric_limits<float>::max()))
    return unknown(VideoSignalEnvelopeQualificationFailure::TRANSFER_INTERVAL_INVALID);
  decision.diagnostics.transferIntervalValid = true;
  decision.diagnostics.linearTarget = {linearMinimum, linearMaximum};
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
      GuiColorModel::RGB,
      sdrToPqReferenceWhite ? GuiColorPrimaries::BT2020 : GuiColorPrimaries::BT709,
      GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
  const auto kind =
      sdrToPqReferenceWhite
          ? LinearSignalEnvelopePolicyKind::SDR_TO_PQ_REFERENCE_WHITE
                : bobLineAverage
                      ? LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_BOB_LINE_AVERAGE
                : organization == VideoSourcePixelOrganization::YUV
                      ? LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_ONE_TO_ONE
                      : LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE;
  // The envelope describes values in the fixed HDR working domain (1.0 = 203 nits).
  // GUI reference white is a separate environment input and has already been applied
  // to linearMaximum above; it is not the working-unit scale carried by the envelope.
  decision.envelope = LinearSignalEnvelope::Proven(
      domain, static_cast<float>(linearMinimum), static_cast<float>(linearMaximum),
      HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, targetGeneration);
  decision.identity =
      sdrToPqReferenceWhite
          ? LinearSignalEnvelopePolicyIdentity{
                kind, request.outputProcessingIntent->applicationRequest.generation,
                CombineEnvelopeExecutionIdentities(
                    reconstruction.qualificationIdentity,
                    CombineEnvelopeExecutionIdentities(
                        request.outputProcessingIntent->preparationIntentGeneration,
                        request.outputProcessingIntent->sourceRequirement.publicationGeneration))}
          : LinearSignalEnvelopePolicyIdentity{kind, request.settingsGeneration,
                                               reconstruction.qualificationIdentity};
  decision.diagnostics.failure = VideoSignalEnvelopeQualificationFailure::NONE;
  return decision;
}

} // namespace KODI::VIDEO

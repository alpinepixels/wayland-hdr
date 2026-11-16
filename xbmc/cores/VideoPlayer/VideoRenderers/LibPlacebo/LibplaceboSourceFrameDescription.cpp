/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboSourceFrameDescription.h"

#include "LibPlaceboUtils.h"
#include "LibplaceboFELCapability.h"
#include "LibplaceboHdr10PlusCapability.h"
#include "LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "utils/VulkanDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
float Rational(const KODI::VIDEO::VideoColorRational& value)
{
  return static_cast<float>(value.numerator) / value.denominator;
}

void MapStaticMetadata(const KODI::VIDEO::VideoStaticHdrMetadata& metadata, pl_hdr_metadata& hdr)
{
  if (metadata.masteringDisplay)
  {
    const auto& mastering = *metadata.masteringDisplay;
    if (mastering.primaries)
    {
      const auto point = [](const KODI::VIDEO::VideoChromaticity& value)
      { return pl_cie_xy{Rational(value.x), Rational(value.y)}; };
      hdr.prim = {point(mastering.primaries->red), point(mastering.primaries->green),
                  point(mastering.primaries->blue), point(mastering.primaries->whitePoint)};
    }
    if (mastering.luminance)
    {
      hdr.min_luma = Rational(mastering.luminance->minimum);
      hdr.max_luma = Rational(mastering.luminance->maximum);
    }
  }
  if (metadata.contentLight)
  {
    hdr.max_cll = metadata.contentLight->maxCll;
    hdr.max_fall = metadata.contentLight->maxFall;
  }
}

bool MapHdr10PlusMetadata(const KODI::VIDEO::VideoColorRenderRequest& request,
                          pl_hdr_metadata& hdr)
{
  using namespace KODI::VIDEO;
  if (request.processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      request.source.classification != VideoSourceClassification::HDR10_PLUS)
    return true;

  const auto& metadata = request.source.dynamicMetadata.hdr10Plus;
  if (!metadata.HasUsableDynamicMetadata())
    return false;

#ifdef PL_HAVE_LAV_HDR
  AVDynamicHDRPlus parsed{};
  if (av_dynamic_hdr_plus_from_t35(&parsed, metadata.payload.data(), metadata.payload.size()) < 0)
    return false;
  // pl_map_hdr_metadata copies dynamic HDR10+ values into pl_hdr_metadata;
  // neither the parser result nor request-owned payload escapes this call.
  const pl_av_hdr_metadata mapped{nullptr, nullptr, &parsed};
  pl_map_hdr_metadata(&hdr, &mapped);
  return true;
#else
  return false;
#endif
}

bool IsDolbyVisionReshapeRequested(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using KODI::VIDEO::DolbyVisionReshapeMode;
  return request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED ||
         request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_APPLY;
}

bool IsDolbyVisionClassification(KODI::VIDEO::VideoSourceClassification classification)
{
  using KODI::VIDEO::VideoSourceClassification;
  return classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 ||
         classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
}

bool RequiresUsableDolbyVisionRpu(KODI::VIDEO::VideoSourceClassification classification)
{
  // The policy's DOLBY_VISION_UNSUPPORTED parsed-mapping route deliberately
  // permits an owned complete reshape/luminance representation without raw
  // RPU bytes. The other reconstructed profiles require the usable-RPU gate.
  return classification != KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
}

void LogFelReshapeCopyRejection(const KODI::VIDEO::DolbyVisionReshapeState& source,
                                const char* predicate)
{
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
             "STAGE5-FEL source-frame rejected predicate={} reshapeComplete={} hasNlq={} "
             "residualDisabled={} elBitDepth={} coefficientLog2Denominator={} nlqActive={} "
             "nlq0={{offset={},inputMaximum={},slope={},threshold={}}}",
             predicate, source.IsComplete(), source.hasNlq, source.residualDisabled,
             source.enhancementLayerBitDepth, source.coefficientLog2Denominator,
             KODI::VIDEO::RequiresDolbyVisionResidualReconstruction(source), source.nlq[0].offset, source.nlq[0].inputMaximum,
             source.nlq[0].linearDeadzoneSlope, source.nlq[0].linearDeadzoneThreshold);
}

bool CopyDolbyVisionReshape(const KODI::VIDEO::DolbyVisionReshapeState& source,
                            bool residualFel,
                            pl_dovi_metadata& destination)
{
  if (!source.IsComplete())
  {
    if (residualFel)
      LogFelReshapeCopyRejection(source, "RESHAPE_INCOMPLETE");
    return false;
  }
  if (!residualFel && KODI::VIDEO::RequiresDolbyVisionResidualReconstruction(source))
    return false;
  if (residualFel && !KODI::VIDEO::RequiresDolbyVisionResidualReconstruction(source))
  {
    LogFelReshapeCopyRejection(source, "NLQ_INACTIVE_OR_INCOMPLETE");
    return false;
  }

  std::copy(source.nonlinearOffsets.begin(), source.nonlinearOffsets.end(),
            destination.nonlinear_offset);
  std::copy(source.nonlinearMatrix.begin(), source.nonlinearMatrix.end(),
            &destination.nonlinear.m[0][0]);
  std::copy(source.linearMatrix.begin(), source.linearMatrix.end(), &destination.linear.m[0][0]);
  for (std::size_t component = 0; component < source.components.size(); ++component)
  {
    const auto& sourceComponent = source.components[component];
    auto& destinationComponent = destination.comp[component];
    if (sourceComponent.pivots.size() > std::size(destinationComponent.pivots) ||
        sourceComponent.pieces.size() > std::size(destinationComponent.method))
    {
      if (residualFel)
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                   "STAGE5-FEL source-frame rejected predicate=RESHAPE_CAPACITY component={} "
                   "pivots={} destinationPivots={} pieces={} destinationPieces={}",
                   component, sourceComponent.pivots.size(), std::size(destinationComponent.pivots),
                   sourceComponent.pieces.size(), std::size(destinationComponent.method));
      }
      return false;
    }
    destinationComponent.num_pivots = sourceComponent.pivots.size();
    for (std::size_t pivot = 0; pivot < sourceComponent.pivots.size(); ++pivot)
    {
#if PL_API_VER >= 387
      // Kodi stores FFmpeg's pivot codes normalized by (2^BL_bit_depth - 1).
      // libplacebo 7.387 changed this field to pivot_code / 2^BL_bit_depth.
      const double pivotScale =
          1.0 - std::ldexp(1.0, -static_cast<int>(source.baseLayerBitDepth));
      destinationComponent.pivots[pivot] =
          static_cast<float>(sourceComponent.pivots[pivot] * pivotScale);
#else
      destinationComponent.pivots[pivot] = static_cast<float>(sourceComponent.pivots[pivot]);
#endif
    }
    for (std::size_t piece = 0; piece < sourceComponent.pieces.size(); ++piece)
    {
      const auto& sourcePiece = sourceComponent.pieces[piece];
      destinationComponent.method[piece] =
          sourcePiece.method == KODI::VIDEO::DolbyVisionMappingMethod::MMR ? 1 : 0;
      // VideoColorStateFFmpeg stores these values already normalized by the
      // parsed coefficient denominator, exactly as pl_dovi_metadata requires.
      std::copy(sourcePiece.polynomial.coefficients.begin(),
                sourcePiece.polynomial.coefficients.end(), destinationComponent.poly_coeffs[piece]);
      destinationComponent.mmr_order[piece] = sourcePiece.mmr.order;
      destinationComponent.mmr_constant[piece] = sourcePiece.mmr.constant;
      for (std::size_t order = 0; order < sourcePiece.mmr.coefficients.size(); ++order)
        std::copy(sourcePiece.mmr.coefficients[order].begin(),
                  sourcePiece.mmr.coefficients[order].end(),
                  destinationComponent.mmr_coeffs[piece][order]);
    }
  }
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  if (residualFel)
  {
    const double coefficientScale = std::ldexp(1.0, -source.coefficientLog2Denominator);
#if PL_API_VER < 387
    const double elScale = 1.0 / (static_cast<double>(UINT64_C(1) << source.enhancementLayerBitDepth) -
                                  1.0);
    const double slopeScale =
        (static_cast<double>(UINT64_C(1) << source.enhancementLayerBitDepth) - 1.0) *
        coefficientScale;
#endif
    destination.nlq_active = true;
    for (std::size_t component = 0; component < source.nlq.size(); ++component)
    {
      const auto& input = source.nlq[component];
      auto& output = destination.nlq[component];
#if PL_API_VER >= 387
      // libplacebo 7.387 dequantizes in EL code units:
      //   rr = e - offset
      //   residual = sign(rr) * ((|rr| - 0.5) * deadzone_slope + deadzone_threshold)
      // bounded to [-hdr_in_max, hdr_in_max]. The offset is therefore the raw
      // nlq_offset code, and slope, threshold and bound are only divided by the
      // coefficient denominator. This matches pl_map_avdovi_metadata(). Passing
      // the pre-387 normalized offset here makes every EL sample a large
      // positive residual on all three components.
      output.offset = static_cast<float>(input.offset);
      output.deadzone_slope =
          static_cast<float>(coefficientScale * static_cast<double>(input.linearDeadzoneSlope));
      output.deadzone_threshold = static_cast<float>(
          coefficientScale * static_cast<double>(input.linearDeadzoneThreshold));
      // Kodi's owned inputMaximum is the unscaled VDR code value from the parsed RPU.
      output.hdr_in_max = static_cast<float>(coefficientScale * input.inputMaximum);
#else
      // API 367-386: offset normalized by the EL code range, with the EL code
      // range folded into the slope and the half-code correction folded into
      // the threshold.
      output.offset = static_cast<float>(elScale * input.offset);
      output.deadzone_slope = static_cast<float>(slopeScale * input.linearDeadzoneSlope);
      output.deadzone_threshold = static_cast<float>(
          coefficientScale * (static_cast<double>(input.linearDeadzoneThreshold) -
                              0.5 * static_cast<double>(input.linearDeadzoneSlope)));
#endif
    }
  }
#else
  if (residualFel)
    return false;
#endif
  return true;
}

pl_color_system ResolveSourceColorSystem(
    const KODI::VIDEO::VideoSourceLayout& layout,
    AVColorSpace matrix)
{
  if (layout.pixelStructure.IsSpecified() &&
      layout.pixelStructure.organization ==
          KODI::VIDEO::VideoSourcePixelOrganization::RGB)
  {
    return PL_COLOR_SYSTEM_RGB;
  }

  // Compatibility path for source producers that do not yet carry the
  // descriptor-qualified pixel-organization fact.
  return AvToPlColorSystem(matrix);
}

bool ShouldApplySourceChromaLocation(
    const KODI::VIDEO::VideoSourceLayout& layout)
{
  if (!layout.pixelStructure.IsSpecified())
    return true;

  return layout.pixelStructure.organization ==
         KODI::VIDEO::VideoSourcePixelOrganization::YUV;
}

void ApplyChromaLocation(AVChromaLocation source,
                         const LibplaceboImportedResourceLayout& importedLayout,
                         pl_frame& frame)
{
  pl_chroma_location location = PL_CHROMA_UNKNOWN;
  switch (source)
  {
    case AVCHROMA_LOC_LEFT:
      location = PL_CHROMA_LEFT;
      break;
    case AVCHROMA_LOC_CENTER:
      location = PL_CHROMA_CENTER;
      break;
    case AVCHROMA_LOC_TOPLEFT:
      location = PL_CHROMA_TOP_LEFT;
      break;
    case AVCHROMA_LOC_TOP:
      location = PL_CHROMA_TOP_CENTER;
      break;
    case AVCHROMA_LOC_BOTTOMLEFT:
      location = PL_CHROMA_BOTTOM_LEFT;
      break;
    case AVCHROMA_LOC_BOTTOM:
      location = PL_CHROMA_BOTTOM_CENTER;
      break;
    default:
      return; // Keep the importer-established neutral shifts.
  }
  // pl_frame_set_chroma_location determines subsampling by dereferencing
  // pl_tex. The importer already recorded the exact plane dimensions, so use
  // the equivalent pinned libplacebo offset helper without assuming a live
  // backend object while merely constructing a transient description.
  const auto& reference = importedLayout.planes.front();
  for (std::size_t index = 1; index < importedLayout.planes.size(); ++index)
  {
    const auto& plane = importedLayout.planes[index];
    if (plane.width < reference.width || plane.height < reference.height)
      pl_chroma_location_offset(location, &frame.planes[index].shift_x,
                                &frame.planes[index].shift_y);
  }
}

bool IsDolbyVision(KODI::VIDEO::VideoSourceClassification classification)
{
  using KODI::VIDEO::VideoSourceClassification;
  return classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10;
}

/*! Verify the narrow direct interpretation of an HDR10-compatible DV base.
 *
 * The immutable source remains Dolby Vision.  This does not authorize RPU,
 * reshape, enhancement-layer, or residual execution; it only describes the
 * separately proven HDR10/PQ base that the policy explicitly selected as a
 * direct safe fallback.  In particular, a Profile 7 residual requirement is
 * not discarded: it remains a source fact and is permitted here only as an
 * explicitly classified base-layer fallback, never as full reconstruction.
 */
const char* CompatibleDolbyVisionBaseLayerDirectPresentationFailure(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization)
{
  using namespace KODI::VIDEO;
  const auto& source = authorization.source;
  if (!authorization.IsGenerationQualified()) return "DIRECT_AUTHORIZATION_NOT_GENERATION_QUALIFIED";
  if (authorization.disposition != PolicyDisposition::SAFE_FALLBACK)
    return "DIRECT_DISPOSITION_NOT_SAFE_FALLBACK";
  if (authorization.execution != ColorExecutionDisposition::SAFE_FALLBACK)
    return "DIRECT_EXECUTION_NOT_SAFE_FALLBACK";
  if (authorization.safeFallbackExecution != SafeFallbackExecution::DIRECT_PRESENTATION)
    return "DIRECT_FALLBACK_NOT_DIRECT_PRESENTATION";
  if (!source.IsStructurallyValid()) return "DIRECT_SOURCE_COLOR_INVALID";
  if (!source.dolbyVision) return "DV_METADATA_ABSENT";
  if (source.dolbyVision->baseLayerCompatibility !=
      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE)
    return "DV_BASE_NOT_HDR10_COMPATIBLE";
  if (authorization.desiredOutput.encoding != OutputEncoding::PQ_BT2020)
    return "DIRECT_OUTPUT_ENCODING_NOT_PQ_BT2020";
  if (authorization.desiredOutput.mode != VideoOutputMode::HDR_PQ)
    return "DIRECT_OUTPUT_MODE_NOT_HDR_PQ";
  switch (source.classification)
  {
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      break;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    {
      const auto& processing = authorization.processing;
      if (source.dolbyVision->profile != 8) return "DV_PROFILE_NOT_8";
      if (source.dolbyVision->compatibilityId != 1) return "DV_COMPATIBILITY_ID_NOT_1";
      if (!source.dolbyVision->baseLayerPresent) return "DV_BASE_LAYER_ABSENT";
      if (source.dolbyVision->enhancementLayerPresent) return "DV_ENHANCEMENT_LAYER_PRESENT";
      if (source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::NONE)
        return "DV_RESIDUAL_REQUIREMENT_NOT_NONE";
      if (source.encoding.primaries != AVCOL_PRI_BT2020) return "SOURCE_PRIMARIES_NOT_BT2020";
      if (source.encoding.transfer != AVCOL_TRC_SMPTE2084) return "SOURCE_TRANSFER_NOT_PQ";
      if (source.encoding.matrix != AVCOL_SPC_BT2020_NCL) return "SOURCE_MATRIX_NOT_BT2020_NCL";
      if (processing.path != ProcessingPath::DIRECT) return "PROCESSING_PATH_NOT_DIRECT";
      if (processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_SKIP)
        return "RESHAPE_NOT_OPTIONAL_SKIP";
      if (processing.toneMap != ToneMapMode::NONE) return "TONE_MAP_NOT_NONE";
      if (processing.dynamicMetadata != DynamicMetadataMode::NONE)
        return "DYNAMIC_METADATA_NOT_NONE";
      if (processing.colorMap.mode != VideoColorMapMode::LIBPLACEBO_DEFAULTS)
        return "COLOR_MAP_NOT_LIBPLACEBO_DEFAULTS";
      if (processing.colorMap.toneMapMethod != VideoToneMapMethod::OFF)
        return "COLOR_MAP_TONE_MAP_NOT_OFF";
      if (processing.colorMap.toneMapParameter != 1.0) return "COLOR_MAP_TONE_MAP_PARAMETER_NOT_DEFAULT";
      if (processing.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED)
        return "COLOR_MAP_PEAK_DETECTION_ENABLED";
      if (processing.fallback.mode != VideoColorFallbackMode::NONE)
        return "FALLBACK_MODE_NOT_NONE";
      if (processing.fallback.allowedTriggers != VideoColorFallbackTrigger::NONE)
        return "FALLBACK_TRIGGERS_NOT_NONE";
      break;
    }
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      if (source.dolbyVision->compatibilityId != 1)
        return "DV10_COMPATIBILITY_ID_NOT_1";
      break;
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::SDR:
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return "SOURCE_CLASSIFICATION_NOT_DIRECT_DV_BASE";
  }

  // REQUIRED residual data is meaningful only for Profile 7's BL+EL source
  // model. Its presence does not turn this fallback into reconstruction.
  return source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::REQUIRED ||
                 (source.dolbyVision->profile == 7 && source.dolbyVision->enhancementLayerPresent)
             ? nullptr
             : "REQUIRED_RESIDUAL_WITHOUT_P7_ENHANCEMENT_LAYER";
}

bool PopulateBackendLayout(const LibplaceboImportedResourceLayout& imported,
                           KODI::VIDEO::VideoColorBackendLayout& backend)
{
  if (!imported.IsStructurallyValid() || imported.planes.size() > backend.planes.size())
    return false;

  backend.kind = imported.sourceLayoutKind;
  backend.importedTextureCount = imported.planes.size();
  backend.libplaceboPlaneCount = imported.planes.size();
  backend.sampleDepth = imported.sampleDepth;
  backend.storageDepth = imported.storageDepth;
  backend.bitShift = imported.bitShift;
  for (std::size_t index = 0; index < imported.planes.size(); ++index)
  {
    backend.planes[index] = {imported.planes[index].width, imported.planes[index].height,
                             imported.planes[index].componentCount};
  }
  return true;
}

struct SourceGeometryValidation
{
  LibplaceboSourceFrameDescriptionStatus status{
      LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT};
  KODI::VIDEO::VideoColorCropRectangle crop{};
  const char* failure{"GEOMETRY_NOT_VALIDATED"};
};

bool SameImportedLayout(const KODI::VIDEO::VideoColorImportedLayout& left,
                        const KODI::VIDEO::VideoColorImportedLayout& right)
{
  if (left.importedTextureCount != right.importedTextureCount ||
      left.libplaceboPlaneCount != right.libplaceboPlaneCount ||
      left.packing.sampleDepth != right.packing.sampleDepth ||
      left.packing.storageDepth != right.packing.storageDepth ||
      left.packing.bitShift != right.packing.bitShift ||
      left.packing.alignment != right.packing.alignment)
    return false;

  for (std::size_t index = 0; index < left.importedTextureCount; ++index)
  {
    const auto& a = left.planes[index];
    const auto& b = right.planes[index];
    if (a.componentCount != b.componentCount || a.widthShift != b.widthShift ||
        a.heightShift != b.heightShift)
      return false;
  }
  return true;
}

uint64_t PlaneExtent(uint32_t extent, uint8_t shift)
{
  const uint64_t divisor = UINT64_C(1) << shift;
  return (static_cast<uint64_t>(extent) + divisor - 1) / divisor;
}

SourceGeometryValidation ValidateSourceGeometry(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const LibplaceboImportedResourceLayout& importedLayout)
{
  using namespace KODI::VIDEO;
  SourceGeometryValidation result;
  const auto& source = request.source;
  const auto& layout = source.layout;
  if (!layout.IsStructurallyValid())
  {
    result.failure = "SOURCE_LAYOUT_NOT_STRUCTURALLY_VALID";
    return result;
  }
  if (!importedLayout.IsStructurallyValid())
  {
    result.failure = "IMPORTED_LAYOUT_NOT_STRUCTURALLY_VALID";
    return result;
  }
  if (layout.kind != importedLayout.sourceLayoutKind)
  {
    result.failure = "SOURCE_LAYOUT_KIND_MISMATCH";
    return result;
  }
  if (layout.planeCount != importedLayout.planes.size())
  {
    result.failure = "SOURCE_IMPORTED_PLANE_COUNT_MISMATCH";
    return result;
  }
  if (layout.sampleDepth != importedLayout.sampleDepth ||
      layout.packing.sampleDepth != importedLayout.sampleDepth)
  {
    result.failure = "SOURCE_SAMPLE_DEPTH_MISMATCH";
    return result;
  }
  if (layout.storageDepth != importedLayout.storageDepth ||
      layout.packing.storageDepth != importedLayout.storageDepth)
  {
    result.failure = "SOURCE_STORAGE_DEPTH_MISMATCH";
    return result;
  }
  if (layout.packing.bitShift != importedLayout.bitShift)
  {
    result.failure = "SOURCE_BIT_SHIFT_MISMATCH";
    return result;
  }

  const bool exactDecodedExtent = layout.decodedWidth == importedLayout.decodedWidth &&
                                  layout.decodedHeight == importedLayout.decodedHeight;
  const bool physicalContainsDecoded = importedLayout.decodedWidth >= layout.decodedWidth &&
                                       importedLayout.decodedHeight >= layout.decodedHeight;
  const bool physicalContainsCoded = importedLayout.decodedWidth >= layout.codedWidth &&
                                     importedLayout.decodedHeight >= layout.codedHeight;
  if (!physicalContainsDecoded)
  {
    result.failure = "ALLOCATION_BELOW_DECODED_EXTENT";
    return result;
  }
  if (layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES && !exactDecodedExtent)
  {
    result.failure = "SOFTWARE_ALLOCATION_MUST_MATCH_DECODED_EXTENT";
    return result;
  }
  if (layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES && !physicalContainsCoded)
  {
    result.failure = "HARDWARE_ALLOCATION_BELOW_CODED_EXTENT";
    return result;
  }
  if (!exactDecodedExtent && !layout.pixelStructure.IsSpecified())
  {
    result.failure = "PADDING_WITHOUT_SOURCE_PIXEL_STRUCTURE";
    return result;
  }

  const char* importedLayoutFailure{};
  const auto qualifiedImported = ToQualifiedImportedLayout(importedLayout, &importedLayoutFailure);
  if (!qualifiedImported)
  {
    result.failure =
        importedLayoutFailure ? importedLayoutFailure : "IMPORTED_PLANE_GEOMETRY_UNQUALIFIED";
    return result;
  }
  if (!HasExactImportedPacking(source, *qualifiedImported))
  {
    result.failure = "SOURCE_IMPORTED_PACKING_MISMATCH";
    return result;
  }
  if (!request.importedLayout.IsStructurallyValid() ||
      !SameImportedLayout(request.importedLayout, *qualifiedImported))
  {
    result.failure = "REQUEST_IMPORTED_TOPOLOGY_MISMATCH";
    return result;
  }

  if (layout.pixelStructure.IsSpecified())
  {
    const auto& structure = layout.pixelStructure;
    if (!structure.IsStructurallyValid() ||
        structure.planeCount != qualifiedImported->importedTextureCount)
    {
      result.failure = "SOURCE_PIXEL_STRUCTURE_PLANE_COUNT_MISMATCH";
      return result;
    }
    for (std::size_t index = 0; index < structure.planeCount; ++index)
    {
      const auto& sourcePlane = structure.planes[index];
      const auto& importedPlane = qualifiedImported->planes[index];
      if (sourcePlane.componentCount != importedPlane.componentCount ||
          sourcePlane.widthShift != importedPlane.widthShift ||
          sourcePlane.heightShift != importedPlane.heightShift)
      {
        result.failure = "SOURCE_IMPORTED_CHROMA_OR_COMPONENT_LAYOUT_MISMATCH";
        return result;
      }
    }
    std::array<uint8_t, 4> componentIndexPerPlane{};
    for (std::size_t index = 0; index < structure.componentCount; ++index)
    {
      const auto& sourceComponent = structure.components[index];
      if (sourceComponent.planeIndex >= structure.planeCount ||
          sourceComponent.sampleDepth != layout.sampleDepth ||
          sourceComponent.bitShift != layout.packing.bitShift)
      {
        result.failure = "SOURCE_COMPONENT_PACKING_MISMATCH";
        return result;
      }
      const auto planeIndex = sourceComponent.planeIndex;
      const auto componentIndex = componentIndexPerPlane[planeIndex]++;
      const auto& importedPlane = importedLayout.planes[planeIndex];
      if (componentIndex >= importedPlane.componentCount ||
          importedPlane.componentMapping[componentIndex] !=
              LibplaceboChannelForSourceSemantic(sourceComponent.semantic))
      {
        result.failure = "SOURCE_IMPORTED_COMPONENT_MAPPING_MISMATCH";
        return result;
      }
    }
  }

  if (request.visibleCrop.left != layout.cropLeft || request.visibleCrop.top != layout.cropTop ||
      request.visibleCrop.right != layout.cropRight ||
      request.visibleCrop.bottom != layout.cropBottom)
  {
    result.status = LibplaceboSourceFrameDescriptionStatus::INVALID_CROP;
    result.failure = "VISIBLE_CROP_SOURCE_LAYOUT_MISMATCH";
    return result;
  }

  VideoColorBackendLayout backend;
  if (!PopulateBackendLayout(importedLayout, backend))
  {
    result.failure = "IMPORTED_BACKEND_LAYOUT_INVALID";
    return result;
  }
  // The required per-plane extent is the allocation contract already established above for this
  // layout kind: a hardware surface must contain the codec's coded extent, while a software
  // upload is exactly the decoded picture (SOFTWARE_ALLOCATION_MUST_MATCH_DECODED_EXTENT) and
  // never carries the codec's macroblock padding (for example 1080 decoded rows of a 1088-row
  // coded H.264 frame). Requiring the coded extent of a software upload contradicts that rule
  // and rejected every padded software frame.
  const bool hardwarePlanes = layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES;
  const uint32_t requiredWidth = hardwarePlanes ? layout.codedWidth : layout.decodedWidth;
  const uint32_t requiredHeight = hardwarePlanes ? layout.codedHeight : layout.decodedHeight;
  for (std::size_t index = 0; index < qualifiedImported->importedTextureCount; ++index)
  {
    const auto& plane = backend.planes[index];
    const auto& topology = qualifiedImported->planes[index];
    if (plane.width < PlaneExtent(requiredWidth, topology.widthShift) ||
        plane.height < PlaneExtent(requiredHeight, topology.heightShift))
    {
      result.failure = hardwarePlanes ? "IMPORTED_PLANE_BELOW_CODED_EXTENT"
                                      : "IMPORTED_PLANE_BELOW_DECODED_EXTENT";
      return result;
    }
  }

  if (!ResolveVideoColorCrop(request, backend, result.crop))
  {
    result.status = LibplaceboSourceFrameDescriptionStatus::INVALID_CROP;
    result.failure = "VISIBLE_CROP_OR_PLANE_CONTAINMENT_INVALID";
    return result;
  }
  result.status = LibplaceboSourceFrameDescriptionStatus::SUCCESS;
  result.failure = nullptr;
  return result;
}
} // namespace

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboSourceFrameDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame,
    const char** rejectionPredicate)
{
  if (rejectionPredicate)
    *rejectionPredicate = nullptr;
  if (!request.source.IsStructurallyValid() || !importedLayout.IsStructurallyValid())
  {
    if (rejectionPredicate)
      *rejectionPredicate = !request.source.IsStructurallyValid()
                                ? "SOURCE_COLOR_STATE_NOT_STRUCTURALLY_VALID"
                                : "IMPORTED_LAYOUT_NOT_STRUCTURALLY_VALID";
    if (IsS084DolbyVisionFelProcessingAdmitted(request))
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STAGE5-FEL source-frame rejected predicate=SOURCE_OR_IMPORTED_LAYOUT_INVALID "
          "sourceValid={} importedLayoutValid={}",
          request.source.IsStructurallyValid(), importedLayout.IsStructurallyValid());
    }
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;
  }
  const auto geometry = ValidateSourceGeometry(request, importedLayout);
  if (geometry.status != LibplaceboSourceFrameDescriptionStatus::SUCCESS)
  {
    if (rejectionPredicate)
      *rejectionPredicate = geometry.failure;
    if (IsS084DolbyVisionFelProcessingAdmitted(request))
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STAGE5-FEL source-frame rejected predicate=SOURCE_GEOMETRY failure={} "
          "sourceDecoded={}x{} sourceCoded={}x{} importedAllocation={}x{} "
          "planes={}",
          geometry.failure, request.source.layout.decodedWidth, request.source.layout.decodedHeight,
          request.source.layout.codedWidth, request.source.layout.codedHeight,
          importedLayout.decodedWidth, importedLayout.decodedHeight, importedLayout.planes.size());
    return geometry.status;
  }

  // A qualified Dolby Vision reshape constructs the authoritative libplacebo
  // representation below. In particular, Profile 5 commonly carries no
  // container colour triplet, so its unspecified transfer must not be
  // reinterpreted as SDR or rejected before PopulateLibplaceboDolbyVisionDescription
  // installs the DOVI/PQ representation. Every reshape qualification gate is
  // still re-checked by that mapper.
  const bool qualifiedDolbyVisionReshape =
      IsDolbyVision(request.source.classification) && IsDolbyVisionReshapeRequested(request) &&
      (IsS083DolbyVisionProcessingAdmitted(request) ||
       IsS084DolbyVisionFelProcessingAdmitted(request));
  if (IsDolbyVision(request.source.classification) &&
      request.source.encoding.transfer == AVCOL_TRC_UNSPECIFIED &&
      !qualifiedDolbyVisionReshape)
  {
    if (IsS084DolbyVisionFelProcessingAdmitted(request))
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STAGE5-FEL source-frame rejected predicate=DV_TRANSFER_UNSPECIFIED classification={}",
                 KODI::VIDEO::ToString(request.source.classification));
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;
  }
  frame.repr.sys = ResolveSourceColorSystem(request.source.layout,
                                           request.source.encoding.matrix);
  switch (request.source.encoding.range)
  {
    case KODI::VIDEO::VideoColorRange::FULL:
      frame.repr.levels = PL_COLOR_LEVELS_FULL;
      break;
    case KODI::VIDEO::VideoColorRange::LIMITED:
      frame.repr.levels = PL_COLOR_LEVELS_LIMITED;
      break;
    default:
      frame.repr.levels = PL_COLOR_LEVELS_UNKNOWN;
      break;
  }
  frame.repr.alpha = PL_ALPHA_NONE;
  frame.repr.bits.sample_depth = importedLayout.storageDepth;
  frame.repr.bits.color_depth = importedLayout.sampleDepth;
  frame.repr.bits.bit_shift = importedLayout.bitShift;
  frame.repr.dovi = nullptr;
  frame.color.primaries = AvToPlPrimaries(request.source.encoding.primaries);
  frame.color.transfer = AvToPlTransfer(request.source.encoding.transfer);
  MapStaticMetadata(request.source.staticMetadata, frame.color.hdr);
  if (!MapHdr10PlusMetadata(request, frame.color.hdr))
  {
    if (IsS084DolbyVisionFelProcessingAdmitted(request))
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STAGE5-FEL source-frame rejected predicate=HDR10PLUS_METADATA_MAPPING");
    return LibplaceboSourceFrameDescriptionStatus::INVALID_DYNAMIC_METADATA;
  }

  frame.crop = {static_cast<float>(geometry.crop.x0), static_cast<float>(geometry.crop.y0),
                static_cast<float>(geometry.crop.x1), static_cast<float>(geometry.crop.y1)};
  frame.rotation = PL_ROTATION_0;
  if (ShouldApplySourceChromaLocation(request.source.layout))
    ApplyChromaLocation(request.source.encoding.chromaLocation, importedLayout, frame);
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboDirectSourceFrameDescription(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame,
    const char** rejectionPredicate)
{
  if (rejectionPredicate)
    *rejectionPredicate = nullptr;
  const auto& source = authorization.source;
  const auto reject = [rejectionPredicate](const char* predicate)
  {
    if (rejectionPredicate)
      *rejectionPredicate = predicate;
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;
  };
  if (!authorization.IsGenerationQualified()) return reject("DIRECT_AUTHORIZATION_NOT_GENERATION_QUALIFIED");
  if (!source.IsStructurallyValid()) return reject("DIRECT_SOURCE_COLOR_INVALID");
  if (authorization.visibleCrop.left != source.layout.cropLeft ||
      authorization.visibleCrop.top != source.layout.cropTop ||
      authorization.visibleCrop.right != source.layout.cropRight ||
      authorization.visibleCrop.bottom != source.layout.cropBottom)
    return reject("AUTHORIZATION_CROP_SOURCE_CROP_MISMATCH");
  auto request = authorization.ToRenderRequest();
  const char* importedLayoutFailure{};
  const auto qualifiedImported = ToQualifiedImportedLayout(importedLayout, &importedLayoutFailure);
  if (!qualifiedImported)
    return reject(importedLayoutFailure ? importedLayoutFailure : "IMPORTED_LAYOUT_INVALID");
  request.importedLayout = *qualifiedImported;
  const auto geometry = ValidateSourceGeometry(request, importedLayout);
  if (geometry.status != LibplaceboSourceFrameDescriptionStatus::SUCCESS)
  {
    if (source.layout.decodedWidth != importedLayout.decodedWidth &&
        importedLayout.decodedWidth < source.layout.decodedWidth)
      return reject("SOURCE_DECODED_WIDTH_MISMATCH");
    if (source.layout.decodedHeight != importedLayout.decodedHeight &&
        importedLayout.decodedHeight < source.layout.decodedHeight)
      return reject("SOURCE_DECODED_HEIGHT_MISMATCH");
    return reject(geometry.failure ? geometry.failure : "SOURCE_GEOMETRY_INVALID");
  }
  if (source.classification == KODI::VIDEO::VideoSourceClassification::HDR10_PLUS)
    return reject("HDR10_PLUS_REJECTED_BY_DIRECT_ROUTE");
  if (IsDolbyVisionClassification(source.classification))
  {
    if (const char* failure = CompatibleDolbyVisionBaseLayerDirectPresentationFailure(authorization))
      return reject(failure);
  }

  frame.repr.sys = ResolveSourceColorSystem(source.layout,
                                           source.encoding.matrix);
  switch (source.encoding.range)
  {
    case KODI::VIDEO::VideoColorRange::FULL:
      frame.repr.levels = PL_COLOR_LEVELS_FULL;
      break;
    case KODI::VIDEO::VideoColorRange::LIMITED:
      frame.repr.levels = PL_COLOR_LEVELS_LIMITED;
      break;
    default:
      frame.repr.levels = PL_COLOR_LEVELS_UNKNOWN;
      break;
  }
  frame.repr.alpha = PL_ALPHA_NONE;
  frame.repr.bits.sample_depth = importedLayout.storageDepth;
  frame.repr.bits.color_depth = importedLayout.sampleDepth;
  frame.repr.bits.bit_shift = importedLayout.bitShift;
  frame.repr.dovi = nullptr;
  frame.color.primaries = AvToPlPrimaries(source.encoding.primaries);
  frame.color.transfer = AvToPlTransfer(source.encoding.transfer);
  MapStaticMetadata(source.staticMetadata, frame.color.hdr);
  frame.crop = {static_cast<float>(geometry.crop.x0), static_cast<float>(geometry.crop.y0),
                static_cast<float>(geometry.crop.x1), static_cast<float>(geometry.crop.y1)};
  frame.rotation = PL_ROTATION_0;
  if (ShouldApplySourceChromaLocation(source.layout))
    ApplyChromaLocation(source.encoding.chromaLocation, importedLayout, frame);
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboDolbyVisionDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    LibplaceboFrameDescriptionBacking& backing,
    pl_frame& frame)
{
  using namespace KODI::VIDEO;
  if (!IsDolbyVisionReshapeRequested(request))
    return LibplaceboSourceFrameDescriptionStatus::SUCCESS;

  const bool residualFel = IsS084DolbyVisionFelProcessingAdmitted(request);
  const bool reshapeOnly = IsS083DolbyVisionProcessingAdmitted(request);
  // S08.3/S08.4 are independent defense-in-depth gates. A residual request
  // cannot borrow the MEL mapping path, even if a caller has forged a
  // otherwise-qualified PROCESS request.
  const bool generationQualified = request.IsGenerationQualified();
  const bool dispositionSupported = request.disposition == PolicyDisposition::SUPPORTED;
  const bool executionQualified = request.execution == ColorExecutionDisposition::QUALIFIED;
  const bool noFallback = request.safeFallbackExecution == SafeFallbackExecution::NONE;
  const bool colorProcessor = request.processing.path == ProcessingPath::COLOR_PROCESSOR;
  const bool processingValid = IsVideoColorProcessingStateValid(request.processing);
  const bool dvClassification = IsDolbyVisionClassification(request.source.classification);
  const bool dynamicMetadataProcess = request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS;
  const bool usableRpu = !RequiresUsableDolbyVisionRpu(request.source.classification) ||
                         request.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata();
  const bool hasDvDescription = request.source.dolbyVision.has_value();
  const bool admittedPath = reshapeOnly || residualFel;
  const bool luminancePresent = request.source.dolbyVisionLuminance.present;
  const bool luminanceValid = request.source.dolbyVisionLuminance.IsStructurallyValid();
  if (!generationQualified || !dispositionSupported || !executionQualified || !noFallback ||
      !colorProcessor || !processingValid || !dvClassification || !dynamicMetadataProcess ||
      !usableRpu || !hasDvDescription || !admittedPath || !luminancePresent || !luminanceValid)
  {
    if (residualFel || (hasDvDescription && request.source.dolbyVision->profile == 7))
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STAGE5-FEL source-frame rejected predicate=DOVI_EXECUTION_GATE "
                 "classification={} profile={} residualRequirement={} capability={} "
                 "generationQualified={} dispositionSupported={} executionQualified={} noFallback={} "
                 "processingPath={} processingValid={} dynamicMetadataProcess={} usableRpu={} "
                 "reshapeOnly={} residualFel={} luminancePresent={} luminanceValid={}",
                 KODI::VIDEO::ToString(request.source.classification),
                 hasDvDescription ? request.source.dolbyVision->profile : 0,
                 hasDvDescription
                     ? KODI::VIDEO::ToString(request.source.dolbyVision->residualRequirement)
                     : "NONE",
                 static_cast<int>(LibplaceboDolbyVisionCapability()), generationQualified,
                 dispositionSupported, executionQualified, noFallback,
                 static_cast<int>(request.processing.path), processingValid,
                 dynamicMetadataProcess, usableRpu, reshapeOnly, residualFel, luminancePresent,
                 luminanceValid);
    }
    return LibplaceboSourceFrameDescriptionStatus::INVALID_DOLBY_VISION;
  }

  backing.dolbyVision.emplace();
  const bool doviBefore = frame.repr.dovi != nullptr;
  if (!CopyDolbyVisionReshape(request.source.dolbyVisionReshape, residualFel,
                              *backing.dolbyVision))
  {
    backing.dolbyVision.reset();
    return LibplaceboSourceFrameDescriptionStatus::INVALID_DOLBY_VISION;
  }

  const auto& luminance = request.source.dolbyVisionLuminance;
  frame.repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
  frame.repr.dovi = &*backing.dolbyVision;
  frame.color.primaries = PL_COLOR_PRIM_BT_2020;
  frame.color.transfer = PL_COLOR_TRC_PQ;
  frame.color.hdr.min_luma =
      pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, luminance.sourceMinimumPq / 4095.0F);
  frame.color.hdr.max_luma =
      pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, luminance.sourceMaximumPq / 4095.0F);
  if (luminance.maximumPqY)
    frame.color.hdr.max_pq_y = *luminance.maximumPqY;
  if (luminance.averagePqY)
    frame.color.hdr.avg_pq_y = *luminance.averagePqY;
  if (residualFel)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-FEL DOVI description qualified classification={} profile={} "
               "residualRequirement={} doviBefore={} doviAfter={} nlqActive={} nlqMethod=LINEAR "
               "sourceComplete={} nlqPresent={} elBitDepth={} primarySystem={} primaryLevels={} "
               "primaries={} transfer={} hdrPresent={}",
               KODI::VIDEO::ToString(request.source.classification), request.source.dolbyVision->profile,
               KODI::VIDEO::ToString(request.source.dolbyVision->residualRequirement), doviBefore,
               frame.repr.dovi != nullptr, frame.repr.dovi && frame.repr.dovi->nlq_active,
               request.source.dolbyVisionReshape.IsComplete(), request.source.dolbyVisionReshape.hasNlq,
               request.source.dolbyVisionReshape.enhancementLayerBitDepth,
               static_cast<int>(frame.repr.sys), static_cast<int>(frame.repr.levels),
               static_cast<int>(frame.color.primaries), static_cast<int>(frame.color.transfer),
               request.source.staticMetadata.IsStructurallyValid());
  }
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboEnhancementLayerDescription(
    const LibplaceboImportedResourceLayout& importedLayout, pl_frame& frame)
{
  if (!importedLayout.IsStructurallyValid())
    return LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT;

  frame.repr.sys = PL_COLOR_SYSTEM_UNKNOWN;
  frame.repr.levels = PL_COLOR_LEVELS_UNKNOWN;
  frame.repr.alpha = PL_ALPHA_NONE;
  frame.repr.bits.sample_depth = importedLayout.storageDepth;
  frame.repr.bits.color_depth = importedLayout.sampleDepth;
  frame.repr.bits.bit_shift = importedLayout.bitShift;
  frame.repr.dovi = nullptr;
  frame.crop = {0.0F, 0.0F, static_cast<float>(importedLayout.decodedWidth),
                static_cast<float>(importedLayout.decodedHeight)};
  frame.rotation = PL_ROTATION_0;
  frame.acquire = nullptr;
  frame.release = nullptr;
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

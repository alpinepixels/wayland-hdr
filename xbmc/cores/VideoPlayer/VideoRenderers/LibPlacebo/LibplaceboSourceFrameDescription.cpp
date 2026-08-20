/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboSourceFrameDescription.h"

#include "LibPlaceboUtils.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"

extern "C"
{
#include <libavutil/hdr_dynamic_metadata.h>
}
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>

#include <algorithm>
#include <cmath>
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
         classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
}

bool RequiresUsableDolbyVisionRpu(KODI::VIDEO::VideoSourceClassification classification)
{
  // The policy's DOLBY_VISION_UNSUPPORTED parsed-mapping route deliberately
  // permits an owned complete reshape/luminance representation without raw
  // RPU bytes. The other reconstructed profiles require the usable-RPU gate.
  return classification != KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
}

bool CopyDolbyVisionReshape(const KODI::VIDEO::DolbyVisionReshapeState& source,
                            pl_dovi_metadata& destination)
{
  if (!source.IsComplete() || source.hasNlq || !source.residualDisabled)
    return false;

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
      return false;
    destinationComponent.num_pivots = sourceComponent.pivots.size();
    std::copy(sourceComponent.pivots.begin(), sourceComponent.pivots.end(),
              destinationComponent.pivots);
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
  return true;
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
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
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
bool IsAuthorizedCompatibleDolbyVisionBaseLayerDirectPresentation(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    const LibplaceboImportedResourceLayout& importedLayout)
{
  using namespace KODI::VIDEO;
  const auto& source = authorization.source;
  if (!authorization.IsGenerationQualified() ||
      authorization.disposition != PolicyDisposition::SAFE_FALLBACK ||
      authorization.execution != ColorExecutionDisposition::SAFE_FALLBACK ||
      authorization.safeFallbackExecution != SafeFallbackExecution::DIRECT_PRESENTATION ||
      !source.IsStructurallyValid() || !source.dolbyVision ||
      source.dolbyVision->baseLayerCompatibility !=
          DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE ||
      authorization.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
      authorization.desiredOutput.mode != VideoOutputMode::HDR_PQ ||
      !importedLayout.IsStructurallyValid() ||
      source.layout.kind != importedLayout.sourceLayoutKind ||
      source.layout.decodedWidth != importedLayout.decodedWidth ||
      source.layout.decodedHeight != importedLayout.decodedHeight ||
      source.layout.packing.sampleDepth != importedLayout.sampleDepth ||
      source.layout.packing.storageDepth != importedLayout.storageDepth ||
      source.layout.packing.bitShift != importedLayout.bitShift ||
      authorization.visibleCrop.left != source.layout.cropLeft ||
      authorization.visibleCrop.top != source.layout.cropTop ||
      authorization.visibleCrop.right != source.layout.cropRight ||
      authorization.visibleCrop.bottom != source.layout.cropBottom)
  {
    return false;
  }

  switch (source.classification)
  {
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      break;
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::SDR:
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return false;
  }

  // REQUIRED residual data is meaningful only for Profile 7's BL+EL source
  // model. Its presence does not turn this fallback into reconstruction.
  return source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::REQUIRED ||
         (source.dolbyVision->profile == 7 && source.dolbyVision->enhancementLayerPresent);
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
} // namespace

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboSourceFrameDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame)
{
  if (!request.source.IsStructurallyValid() || !importedLayout.IsStructurallyValid())
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;
  if (request.source.layout.kind != importedLayout.sourceLayoutKind ||
      request.source.layout.decodedWidth != importedLayout.decodedWidth ||
      request.source.layout.decodedHeight != importedLayout.decodedHeight ||
      request.source.layout.packing.sampleDepth != importedLayout.sampleDepth ||
      request.source.layout.packing.storageDepth != importedLayout.storageDepth ||
      request.source.layout.packing.bitShift != importedLayout.bitShift)
    return LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT;

  // S04 deliberately does not reinterpret unspecified DV transfer as SDR.
  if (IsDolbyVision(request.source.classification) &&
      request.source.encoding.transfer == AVCOL_TRC_UNSPECIFIED)
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;

  frame.repr.sys = AvToPlColorSystem(request.source.encoding.matrix);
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
    return LibplaceboSourceFrameDescriptionStatus::INVALID_DYNAMIC_METADATA;

  KODI::VIDEO::VideoColorBackendLayout backend;
  KODI::VIDEO::VideoColorCropRectangle crop;
  if (!PopulateBackendLayout(importedLayout, backend) ||
      !KODI::VIDEO::ResolveVideoColorCrop(request, backend, crop))
    return LibplaceboSourceFrameDescriptionStatus::INVALID_CROP;
  frame.crop = {static_cast<float>(crop.x0), static_cast<float>(crop.y0),
                static_cast<float>(crop.x1), static_cast<float>(crop.y1)};
  frame.rotation = PL_ROTATION_0;
  ApplyChromaLocation(request.source.encoding.chromaLocation, importedLayout, frame);
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboDirectSourceFrameDescription(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame)
{
  const auto& source = authorization.source;
  if (!authorization.IsGenerationQualified() || !source.IsStructurallyValid() ||
      !importedLayout.IsStructurallyValid() ||
      source.layout.kind != importedLayout.sourceLayoutKind ||
      source.layout.decodedWidth != importedLayout.decodedWidth ||
      source.layout.decodedHeight != importedLayout.decodedHeight ||
      source.layout.packing.sampleDepth != importedLayout.sampleDepth ||
      source.layout.packing.storageDepth != importedLayout.storageDepth ||
      source.layout.packing.bitShift != importedLayout.bitShift ||
      authorization.visibleCrop.left != source.layout.cropLeft ||
      authorization.visibleCrop.top != source.layout.cropTop ||
      authorization.visibleCrop.right != source.layout.cropRight ||
      authorization.visibleCrop.bottom != source.layout.cropBottom ||
      source.classification == KODI::VIDEO::VideoSourceClassification::HDR10_PLUS ||
      (IsDolbyVisionClassification(source.classification) &&
       !IsAuthorizedCompatibleDolbyVisionBaseLayerDirectPresentation(authorization, importedLayout)))
  {
    return LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR;
  }

  frame.repr.sys = AvToPlColorSystem(source.encoding.matrix);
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
  frame.crop = {static_cast<float>(authorization.visibleCrop.left),
                static_cast<float>(authorization.visibleCrop.top),
                static_cast<float>(source.layout.decodedWidth - authorization.visibleCrop.right),
                static_cast<float>(source.layout.decodedHeight - authorization.visibleCrop.bottom)};
  frame.rotation = PL_ROTATION_0;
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

  // S08.0 is the primary capability/admission gate. These checks are defense
  // in depth for a malformed or stale qualified request: pinned libplacebo
  // v7.360.1 has no representation for NLQ or residual-layer reshapes.
  if (!request.IsGenerationQualified() ||
      request.disposition != PolicyDisposition::SUPPORTED ||
      request.execution != ColorExecutionDisposition::QUALIFIED ||
      request.safeFallbackExecution != SafeFallbackExecution::NONE ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      !IsVideoColorProcessingStateValid(request.processing) ||
      !IsDolbyVisionClassification(request.source.classification) ||
      request.processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      (RequiresUsableDolbyVisionRpu(request.source.classification) &&
       !request.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata()) ||
      !request.source.dolbyVision ||
      request.source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::NONE ||
      !request.source.dolbyVisionLuminance.present ||
      !request.source.dolbyVisionLuminance.IsStructurallyValid())
    return LibplaceboSourceFrameDescriptionStatus::INVALID_DOLBY_VISION;

  backing.dolbyVision.emplace();
  if (!CopyDolbyVisionReshape(request.source.dolbyVisionReshape, *backing.dolbyVision))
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
  return LibplaceboSourceFrameDescriptionStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

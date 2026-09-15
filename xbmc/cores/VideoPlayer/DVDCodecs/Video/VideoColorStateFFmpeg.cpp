/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoColorStateFFmpeg.h"

#include "cores/VideoPlayer/DVDStreamInfo.h"

extern "C"
{
#include <libavutil/dovi_meta.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
#include <libavutil/video_enc_params.h>
}

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace KODI::VIDEO
{
namespace
{
template<typename T>
bool SideDataContains(const AVFrameSideData& sideData)
{
  return sideData.data != nullptr && sideData.size >= sizeof(T);
}

bool RangeContains(size_t allocationSize, size_t offset, size_t objectSize)
{
  return offset <= allocationSize && objectSize <= allocationSize - offset;
}

bool IsHdr10PlusStructurallyValid(const AVDynamicHDRPlus& metadata)
{
  const auto validRational = [](AVRational value) { return value.den > 0; };
  if (metadata.num_windows < 1 || metadata.num_windows > 3 ||
      !validRational(metadata.targeted_system_display_maximum_luminance))
    return false;

  for (int window = 0; window < metadata.num_windows; ++window)
  {
    const AVHDRPlusColorTransformParams& params = metadata.params[window];
    for (const AVRational maxScl : params.maxscl)
    {
      if (!validRational(maxScl))
        return false;
    }
    if (!validRational(params.average_maxrgb) || !validRational(params.fraction_bright_pixels) ||
        params.num_distribution_maxrgb_percentiles > 15)
      return false;
    for (int index = 0; index < params.num_distribution_maxrgb_percentiles; ++index)
    {
      if (!validRational(params.distribution_maxrgb[index].percentile))
        return false;
    }
    if (params.tone_mapping_flag)
    {
      if (!validRational(params.knee_point_x) || !validRational(params.knee_point_y) ||
          params.num_bezier_curve_anchors > 15)
        return false;
      for (int index = 0; index < params.num_bezier_curve_anchors; ++index)
      {
        if (!validRational(params.bezier_curve_anchors[index]))
          return false;
      }
      if (params.color_saturation_mapping_flag && !validRational(params.color_saturation_weight))
        return false;
    }
  }
  return true;
}

VideoStoragePacking ResolveStoragePacking(AVPixelFormat format,
                                          uint8_t sampleDepth,
                                          uint8_t storageDepth)
{
  if (sampleDepth == 0 || storageDepth < sampleDepth)
    return {};

  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);
  if (descriptor == nullptr || descriptor->nb_components <= 0)
    return {};

  const int bitShift = descriptor->comp[0].shift;
  if (bitShift < 0 || bitShift > storageDepth - sampleDepth)
    return {};

  // VideoStoragePacking describes one uniform storage contract for the
  // decoded resource. Reject descriptor layouts whose components disagree
  // rather than publishing a partially true packing state.
  for (int component = 0; component < descriptor->nb_components; ++component)
  {
    if (descriptor->comp[component].depth != sampleDepth ||
        descriptor->comp[component].shift != bitShift)
    {
      return {};
    }
  }

  if (bitShift == 0)
  {
    // This also covers full-width samples such as P016: with no padding bits
    // there is no physical distinction between left and right alignment, and
    // the existing imported-layout convention represents 16/16/0 as LSB.
    return {sampleDepth, storageDepth, 0, VideoSamplePacking::LSB_ALIGNED};
  }

  if (bitShift == storageDepth - sampleDepth)
  {
    return {sampleDepth, storageDepth, static_cast<uint8_t>(bitShift),
            VideoSamplePacking::MSB_ALIGNED};
  }

  // The current model only claims exact edge-aligned packing. Keep unusual
  // interior-packed formats unqualified rather than inventing semantics.
  return {};
}

DolbyVisionLuminanceState CopyDoviLuminanceState(const AVFrameSideData* sideData)
{
  DolbyVisionLuminanceState result;
  if (!sideData || !IsDoviMetadataSideDataStructurallyValid(*sideData))
    return result;

  const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(sideData->data);
  const AVDOVIColorMetadata* color = av_dovi_get_color(metadata);
  if (!color)
    return result;

  result.present = true;
  result.sourceMinimumPq = color->source_min_pq;
  result.sourceMaximumPq = color->source_max_pq;
  if (const AVDOVIDmData* level1 = av_dovi_find_level(metadata, 1))
  {
    result.maximumPqY = level1->l1.max_pq / 4095.0F;
    result.averagePqY = level1->l1.avg_pq / 4095.0F;
  }
  if (!result.IsStructurallyValid())
    return {};
  return result;
}

DolbyVisionSignalMetadata CopyDoviSignalMetadata(const AVFrameSideData* sideData)
{
  DolbyVisionSignalMetadata result;
  if (!sideData)
    return result;
  if (!IsDoviMetadataSideDataStructurallyValid(*sideData))
  {
    result.status = DolbyVisionSignalStatus::INVALID;
    return result;
  }

  const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(sideData->data);
  const AVDOVIColorMetadata* color = av_dovi_get_color(metadata);
  if (!color)
  {
    result.status = DolbyVisionSignalStatus::INVALID;
    return result;
  }

  result.status = DolbyVisionSignalStatus::COMPLETE;
  result.dmMetadataId = color->dm_metadata_id;
  result.sceneRefreshFlag = color->scene_refresh_flag;
  result.signalEotf = color->signal_eotf;
  result.signalEotfParam0 = color->signal_eotf_param0;
  result.signalEotfParam1 = color->signal_eotf_param1;
  result.signalEotfParam2 = color->signal_eotf_param2;
  result.signalBitDepth = color->signal_bit_depth;
  result.signalColorSpace = color->signal_color_space;
  result.signalChromaFormat = color->signal_chroma_format;
  result.signalFullRangeFlag = color->signal_full_range_flag;
  result.sourceDiagonal = color->source_diagonal;
  if (!result.IsStructurallyValid())
    return {DolbyVisionSignalStatus::INVALID};
  return result;
}

DolbyVisionReshapeState CopyDoviReshapeState(const AVFrameSideData* sideData)
{
  DolbyVisionReshapeState result;
  if (!sideData)
    return result;
  if (!IsDoviMetadataSideDataStructurallyValid(*sideData))
  {
    result.status = DolbyVisionReshapeStatus::INVALID;
    return result;
  }

  const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(sideData->data);
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(metadata);
  const AVDOVIDataMapping* mapping = av_dovi_get_mapping(metadata);
  const AVDOVIColorMetadata* color = av_dovi_get_color(metadata);
  if (!header || !mapping || !color || header->coef_log2_denom > 63)
  {
    result.status = DolbyVisionReshapeStatus::INVALID;
    return result;
  }

  result.status = DolbyVisionReshapeStatus::COMPLETE;
  result.baseLayerBitDepth = header->bl_bit_depth;
  result.enhancementLayerBitDepth = header->el_bit_depth;
  result.outputBitDepth = header->vdr_bit_depth;
  result.coefficientLog2Denominator = header->coef_log2_denom;
  result.mappingColorSpace = mapping->mapping_color_space;
  result.mappingChromaFormat = mapping->mapping_chroma_format_idc;
  result.horizontalPartitions = mapping->num_x_partitions;
  result.verticalPartitions = mapping->num_y_partitions;
  result.residualDisabled = header->disable_residual_flag != 0;
  const double coefficientScale = std::ldexp(1.0, -header->coef_log2_denom);
  const double pivotScale = 1.0 / (std::ldexp(1.0, header->bl_bit_depth) - 1.0);

  for (size_t index = 0; index < result.nonlinearOffsets.size(); ++index)
    result.nonlinearOffsets[index] = av_q2d(color->ycc_to_rgb_offset[index]);
  for (size_t index = 0; index < result.nonlinearMatrix.size(); ++index)
  {
    result.nonlinearMatrix[index] = av_q2d(color->ycc_to_rgb_matrix[index]);
    result.linearMatrix[index] = av_q2d(color->rgb_to_lms_matrix[index]);
  }

  for (size_t componentIndex = 0; componentIndex < result.components.size(); ++componentIndex)
  {
    const AVDOVIReshapingCurve& source = mapping->curves[componentIndex];
    auto& destination = result.components[componentIndex];
    if (source.num_pivots < 2 || source.num_pivots > AV_DOVI_MAX_PIECES + 1)
    {
      result.status = DolbyVisionReshapeStatus::INVALID;
      return result;
    }
    destination.pivots.reserve(source.num_pivots);
    destination.pieces.reserve(source.num_pivots - 1);
    for (uint8_t index = 0; index < source.num_pivots; ++index)
      destination.pivots.emplace_back(source.pivots[index] * pivotScale);
    for (uint8_t index = 0; index + 1 < source.num_pivots; ++index)
    {
      DolbyVisionReshapePiece piece;
      if (source.mapping_idc[index] == AV_DOVI_MAPPING_POLYNOMIAL)
      {
        piece.method = DolbyVisionMappingMethod::POLYNOMIAL;
        piece.polynomial.order = source.poly_order[index];
        for (size_t coefficient = 0; coefficient < piece.polynomial.coefficients.size();
             ++coefficient)
          piece.polynomial.coefficients[coefficient] =
              coefficient <= piece.polynomial.order
                  ? source.poly_coef[index][coefficient] * coefficientScale
                  : 0.0;
      }
      else if (source.mapping_idc[index] == AV_DOVI_MAPPING_MMR)
      {
        piece.method = DolbyVisionMappingMethod::MMR;
        piece.mmr.order = source.mmr_order[index];
        piece.mmr.constant = source.mmr_constant[index] * coefficientScale;
        for (size_t order = 0; order < piece.mmr.order && order < 3; ++order)
          for (size_t coefficient = 0; coefficient < 7; ++coefficient)
            piece.mmr.coefficients[order][coefficient] =
                source.mmr_coef[index][order][coefficient] * coefficientScale;
      }
      else
      {
        result.status = DolbyVisionReshapeStatus::INVALID;
        return result;
      }
      destination.pieces.emplace_back(std::move(piece));
    }
  }

  if (mapping->nlq_method_idc == AV_DOVI_NLQ_LINEAR_DZ)
  {
    result.hasNlq = true;
    result.nlqPivots = {mapping->nlq_pivots[0], mapping->nlq_pivots[1]};
    for (size_t component = 0; component < result.nlq.size(); ++component)
      result.nlq[component] = {mapping->nlq[component].nlq_offset,
                               mapping->nlq[component].vdr_in_max,
                               mapping->nlq[component].linear_deadzone_slope,
                               mapping->nlq[component].linear_deadzone_threshold};
  }
  else if (mapping->nlq_method_idc != AV_DOVI_NLQ_NONE)
    result.status = DolbyVisionReshapeStatus::INVALID;

  if (!result.IsStructurallyValid())
    result.status = DolbyVisionReshapeStatus::INVALID;
  return result;
}

template<typename T>
struct ResolvedColorFact
{
  T value;
  VideoColorFactOrigin origin{VideoColorFactOrigin::UNRESOLVED};
};

ResolvedColorFact<AVColorPrimaries> ResolvePrimaries(const AVFrame& frame,
                                                       const AVCodecContext& codecContext,
                                                       const CDVDStreamInfo& streamInfo)
{
  if (frame.color_primaries != AVCOL_PRI_UNSPECIFIED)
    return {frame.color_primaries, VideoColorFactOrigin::FRAME};
  if (codecContext.color_primaries != AVCOL_PRI_UNSPECIFIED)
    return {codecContext.color_primaries, VideoColorFactOrigin::CODEC};
  if (streamInfo.colorPrimaries != AVCOL_PRI_UNSPECIFIED)
    return {streamInfo.colorPrimaries, VideoColorFactOrigin::STREAM};
  return {AVCOL_PRI_UNSPECIFIED, VideoColorFactOrigin::UNRESOLVED};
}

ResolvedColorFact<AVColorTransferCharacteristic> ResolveTransfer(
    const AVFrame& frame, const AVCodecContext& codecContext, const CDVDStreamInfo& streamInfo)
{
  if (frame.color_trc != AVCOL_TRC_UNSPECIFIED)
    return {frame.color_trc, VideoColorFactOrigin::FRAME};
  if (codecContext.color_trc != AVCOL_TRC_UNSPECIFIED)
    return {codecContext.color_trc, VideoColorFactOrigin::CODEC};
  if (streamInfo.colorTransferCharacteristic != AVCOL_TRC_UNSPECIFIED)
    return {streamInfo.colorTransferCharacteristic, VideoColorFactOrigin::STREAM};
  return {AVCOL_TRC_UNSPECIFIED, VideoColorFactOrigin::UNRESOLVED};
}

ResolvedColorFact<AVColorSpace> ResolveMatrix(const AVFrame& frame,
                                              const AVCodecContext& codecContext,
                                              const CDVDStreamInfo& streamInfo)
{
  if (frame.colorspace != AVCOL_SPC_UNSPECIFIED)
    return {frame.colorspace, VideoColorFactOrigin::FRAME};
  if (codecContext.colorspace != AVCOL_SPC_UNSPECIFIED)
    return {codecContext.colorspace, VideoColorFactOrigin::CODEC};
  if (streamInfo.colorSpace != AVCOL_SPC_UNSPECIFIED)
    return {streamInfo.colorSpace, VideoColorFactOrigin::STREAM};
  return {AVCOL_SPC_UNSPECIFIED, VideoColorFactOrigin::UNRESOLVED};
}

ResolvedColorFact<AVColorRange> ResolveRange(const AVFrame& frame,
                                             const AVCodecContext& codecContext,
                                             const CDVDStreamInfo& streamInfo)
{
  if (frame.color_range != AVCOL_RANGE_UNSPECIFIED)
    return {frame.color_range, VideoColorFactOrigin::FRAME};
  if (codecContext.color_range != AVCOL_RANGE_UNSPECIFIED)
    return {codecContext.color_range, VideoColorFactOrigin::CODEC};
  if (streamInfo.colorRange != AVCOL_RANGE_UNSPECIFIED)
    return {streamInfo.colorRange, VideoColorFactOrigin::STREAM};
  return {AVCOL_RANGE_UNSPECIFIED, VideoColorFactOrigin::UNRESOLVED};
}

ResolvedColorFact<AVChromaLocation> ResolveChromaLocation(const AVFrame& frame,
                                                          const AVCodecContext& codecContext)
{
  if (frame.chroma_location != AVCHROMA_LOC_UNSPECIFIED)
    return {frame.chroma_location, VideoColorFactOrigin::FRAME};
  if (codecContext.chroma_sample_location != AVCHROMA_LOC_UNSPECIFIED)
    return {codecContext.chroma_sample_location, VideoColorFactOrigin::CODEC};
  return {AVCHROMA_LOC_UNSPECIFIED, VideoColorFactOrigin::UNRESOLVED};
}

VideoColorRange ConvertRange(AVColorRange range)
{
  if (range == AVCOL_RANGE_JPEG)
    return VideoColorRange::FULL;
  if (range == AVCOL_RANGE_MPEG)
    return VideoColorRange::LIMITED;
  return VideoColorRange::UNKNOWN;
}

enum class SdrRasterFamily
{
  UNKNOWN,
  FAMILY_525,
  FAMILY_625,
};

struct SdrFamilyEvidence
{
  SdrRasterFamily family{SdrRasterFamily::UNKNOWN};
  VideoColorFactOrigin origin{VideoColorFactOrigin::UNRESOLVED};
};

bool MatchesStreamCadence(const CDVDStreamInfo& streamInfo, int rate, int scale)
{
  if (streamInfo.fpsrate <= 0 || streamInfo.fpsscale <= 0 || streamInfo.vfr ||
      streamInfo.stills)
    return false;

  return static_cast<long long>(streamInfo.fpsrate) * scale ==
         static_cast<long long>(rate) * streamInfo.fpsscale;
}

SdrFamilyEvidence ResolveSdrRasterFamily(const VideoSourceColorState& state,
                                         const CDVDStreamInfo& streamInfo)
{
  const auto matchesHeight = [&state](uint32_t height)
  {
    return state.layout.visibleHeight == height || state.layout.decodedHeight == height ||
           state.layout.codedHeight == height;
  };

  // Canonical active-picture raster evidence is stronger than cadence and
  // always wins when present.
  if (matchesHeight(240) || matchesHeight(480) || matchesHeight(486))
    return {SdrRasterFamily::FAMILY_525, VideoColorFactOrigin::INFERRED_SD_525};
  if (matchesHeight(288) || matchesHeight(576))
    return {SdrRasterFamily::FAMILY_625, VideoColorFactOrigin::INFERRED_SD_625};

  // Cropped/transcoded SD often no longer retains a canonical 480/576-line
  // raster. In that case use only established television-family cadences from
  // immutable demuxer stream facts. Deliberately do not infer from exact
  // 24/30/60 fps, unknown cadence, VFR, or still-image streams.
  //
  // This is weaker evidence than a canonical raster, so provenance remains
  // distinguishable from INFERRED_SD_525 / INFERRED_SD_625.
  if (MatchesStreamCadence(streamInfo, 24000, 1001) ||
      MatchesStreamCadence(streamInfo, 30000, 1001) ||
      MatchesStreamCadence(streamInfo, 60000, 1001))
  {
    return {SdrRasterFamily::FAMILY_525,
            VideoColorFactOrigin::INFERRED_SD_525_CADENCE};
  }

  if (MatchesStreamCadence(streamInfo, 25, 1) ||
      MatchesStreamCadence(streamInfo, 50, 1))
  {
    return {SdrRasterFamily::FAMILY_625,
            VideoColorFactOrigin::INFERRED_SD_625_CADENCE};
  }

  return {};
}

void NormalizeUnqualifiedSdr(VideoSourceColorState& state,
                             bool hasDoviFacts,
                             const CDVDStreamInfo& streamInfo)
{
  if ((state.classification != VideoSourceClassification::UNKNOWN &&
       state.classification != VideoSourceClassification::SDR) ||
      hasDoviFacts || state.dynamicMetadata.hdr10Plus.sideDataPresent ||
      state.staticMetadata.masteringDisplay.has_value() ||
      state.staticMetadata.contentLight.has_value())
    return;

  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(state.layout.pixelFormat);
  const bool yuvResource = descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB);

  const bool hd = state.layout.visibleWidth > 1024 || state.layout.visibleHeight >= 600;
  if (hd)
  {
    // Mirror Kodi's established HD matrix inference, but make it an explicit
    // source-normalization decision rather than a renderer-local guess. Never
    // overwrite an explicit incompatible fact.
    if ((state.encoding.primaries != AVCOL_PRI_UNSPECIFIED &&
         state.encoding.primaries != AVCOL_PRI_BT709) ||
        (state.encoding.matrix != AVCOL_SPC_UNSPECIFIED &&
         state.encoding.matrix != AVCOL_SPC_BT709))
      return;

    if (state.classification == VideoSourceClassification::UNKNOWN &&
        state.encoding.transfer != AVCOL_TRC_UNSPECIFIED)
      return;

    if (state.encoding.primaries == AVCOL_PRI_UNSPECIFIED)
    {
      state.encoding.primaries = AVCOL_PRI_BT709;
      state.encodingProvenance.primaries = VideoColorFactOrigin::INFERRED_HD_SDR;
    }
    if (state.encoding.transfer == AVCOL_TRC_UNSPECIFIED)
    {
      state.encoding.transfer = AVCOL_TRC_BT709;
      state.encodingProvenance.transfer = VideoColorFactOrigin::INFERRED_HD_SDR;
    }
    if (state.encoding.matrix == AVCOL_SPC_UNSPECIFIED)
    {
      state.encoding.matrix = AVCOL_SPC_BT709;
      state.encodingProvenance.matrix = VideoColorFactOrigin::INFERRED_HD_SDR;
    }
  }
  else
  {
    if (!yuvResource)
      return;

    const SdrFamilyEvidence family = ResolveSdrRasterFamily(state, streamInfo);
    if (family.family != SdrRasterFamily::UNKNOWN)
    {
      const AVColorPrimaries expectedPrimaries =
          family.family == SdrRasterFamily::FAMILY_525 ? AVCOL_PRI_SMPTE170M
                                                       : AVCOL_PRI_BT470BG;
      const AVColorSpace expectedMatrix =
          family.family == SdrRasterFamily::FAMILY_525 ? AVCOL_SPC_SMPTE170M
                                                       : AVCOL_SPC_BT470BG;
      constexpr AVColorTransferCharacteristic expectedTransfer = AVCOL_TRC_SMPTE170M;
      const VideoColorFactOrigin inferenceOrigin = family.origin;

      // FFmpeg's canonical BT.601 presets distinguish 525/625 primaries while
      // using SMPTE170M transfer for both. Preserve explicit compatible facts.
      if ((state.encoding.primaries != AVCOL_PRI_UNSPECIFIED &&
           state.encoding.primaries != expectedPrimaries) ||
          (state.encoding.matrix != AVCOL_SPC_UNSPECIFIED &&
           state.encoding.matrix != expectedMatrix))
        return;

      if (state.classification == VideoSourceClassification::UNKNOWN &&
          state.encoding.transfer != AVCOL_TRC_UNSPECIFIED)
        return;

      if (state.encoding.primaries == AVCOL_PRI_UNSPECIFIED)
      {
        state.encoding.primaries = expectedPrimaries;
        state.encodingProvenance.primaries = inferenceOrigin;
      }
      if (state.encoding.transfer == AVCOL_TRC_UNSPECIFIED)
      {
        state.encoding.transfer = expectedTransfer;
        state.encodingProvenance.transfer = inferenceOrigin;
      }
      if (state.encoding.matrix == AVCOL_SPC_UNSPECIFIED)
      {
        state.encoding.matrix = expectedMatrix;
        state.encodingProvenance.matrix = inferenceOrigin;
      }
    }
    else
    {
      // Final conservative YUV fallback. This mirrors libplacebo's generic
      // behavior without making the renderer-independent source contract
      // depend on libplacebo itself:
      //
      //   YCbCr system: BT.709 at >=1280 wide or >576 high, otherwise BT.601
      //   primaries:    BT.709 when no canonical 480/486/576 family is known
      //   transfer:     generic SDR, represented here as BT.709 and mapped by
      //                 LibPlaceboUtils to BT.1886
      //
      // Stronger explicit, canonical-raster, and cadence facts have already
      // won above. Never replace an explicit fact at this fallback tier.
      if (state.classification == VideoSourceClassification::UNKNOWN &&
          state.encoding.transfer != AVCOL_TRC_UNSPECIFIED)
        return;

      const bool genericHd =
          state.layout.visibleWidth >= 1280 || state.layout.visibleHeight > 576;
      constexpr VideoColorFactOrigin inferenceOrigin =
          VideoColorFactOrigin::INFERRED_GENERIC_YUV;

      if (state.encoding.primaries == AVCOL_PRI_UNSPECIFIED)
      {
        state.encoding.primaries = AVCOL_PRI_BT709;
        state.encodingProvenance.primaries = inferenceOrigin;
      }
      if (state.encoding.transfer == AVCOL_TRC_UNSPECIFIED)
      {
        state.encoding.transfer = AVCOL_TRC_BT709;
        state.encodingProvenance.transfer = inferenceOrigin;
      }
      if (state.encoding.matrix == AVCOL_SPC_UNSPECIFIED)
      {
        // SMPTE170M and BT470BG both map to libplacebo's generic BT.601
        // representation. Use SMPTE170M as the canonical AVColorSpace value
        // when the family is genuinely unknown; provenance records that this
        // is a generic inference, not a 525-line assertion.
        state.encoding.matrix = genericHd ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
        state.encodingProvenance.matrix = inferenceOrigin;
      }
    }
  }

  if (state.encoding.range == VideoColorRange::UNKNOWN && yuvResource)
  {
    state.encoding.range = VideoColorRange::LIMITED;
    state.encodingProvenance.range = VideoColorFactOrigin::DEFAULTED_YUV_RANGE;
  }

  if (state.classification == VideoSourceClassification::UNKNOWN)
    state.classification = VideoSourceClassification::SDR;
}

VideoColorRational CopyRational(AVRational value)
{
  return {value.num, value.den};
}

std::optional<VideoMasteringDisplayMetadata> CopyMasteringMetadata(
    const AVMasteringDisplayMetadata& source)
{
  VideoMasteringDisplayMetadata result;
  if (source.has_primaries)
  {
    VideoMasteringDisplayPrimaries primaries;
    primaries.red = {CopyRational(source.display_primaries[0][0]),
                     CopyRational(source.display_primaries[0][1])};
    primaries.green = {CopyRational(source.display_primaries[1][0]),
                       CopyRational(source.display_primaries[1][1])};
    primaries.blue = {CopyRational(source.display_primaries[2][0]),
                      CopyRational(source.display_primaries[2][1])};
    primaries.whitePoint = {CopyRational(source.white_point[0]),
                            CopyRational(source.white_point[1])};
    result.primaries = primaries;
  }
  if (source.has_luminance)
  {
    result.luminance = VideoMasteringDisplayLuminance{CopyRational(source.min_luminance),
                                                      CopyRational(source.max_luminance)};
  }

  if (!result.IsStructurallyValid())
    return std::nullopt;
  return result;
}

OwnedDynamicMetadata CopyHdr10PlusMetadata(const AVFrameSideData* sideData)
{
  if (!sideData)
    return {};

  OwnedDynamicMetadata result;
  result.sideDataPresent = true;
  if (!SideDataContains<AVDynamicHDRPlus>(*sideData))
  {
    result.status = DynamicMetadataStatus::MALFORMED;
    if (sideData->data && sideData->size)
      result.payload.assign(sideData->data, sideData->data + sideData->size);
    return result;
  }

  const auto* metadata = reinterpret_cast<const AVDynamicHDRPlus*>(sideData->data);
  if (!IsHdr10PlusStructurallyValid(*metadata))
  {
    result.status = DynamicMetadataStatus::MALFORMED;
    result.payload.assign(sideData->data, sideData->data + sideData->size);
    return result;
  }

  // FFmpeg's decoders validate and consume the outer ITU-T T.35 envelope before
  // av_dynamic_hdr_plus_from_t35() parses the application payload. The parser
  // therefore leaves the country-code member at its zero-initialized value.
  // Preserve compatibility with explicitly populated structures, but do not
  // require a field that is absent from the decoded-frame contract.
  // Older FFmpeg contracts exposed application_version 0, while current
  // CTA-861-H/FFmpeg parsing exposes 1. Accept both at this adapter boundary;
  // unknown future versions remain unsupported. This does not assert that the
  // two versions have identical external bitstream semantics.
  if ((metadata->itu_t_t35_country_code != 0 &&
       metadata->itu_t_t35_country_code != 0xb5) ||
      (metadata->application_version != 0 && metadata->application_version != 1))
  {
    result.status = DynamicMetadataStatus::UNSUPPORTED;
    result.payload.assign(sideData->data, sideData->data + sideData->size);
    return result;
  }

  uint8_t* serialized = nullptr;
  size_t serializedSize = 0;
  const int conversionResult = av_dynamic_hdr_plus_to_t35(metadata, &serialized, &serializedSize);
  if (conversionResult < 0 || !serialized || serializedSize == 0)
  {
    result.status = DynamicMetadataStatus::UNSUPPORTED;
    result.payload.assign(sideData->data, sideData->data + sideData->size);
  }
  else
  {
    result.status = DynamicMetadataStatus::VALID;
    result.payload.assign(serialized, serialized + serializedSize);
  }
  av_free(serialized);
  return result;
}

OwnedDynamicMetadata CopyDoviRpuMetadata(const AVFrameSideData* rpuSideData,
                                         const AVFrameSideData* metadataSideData,
                                         bool streamDeclaresRpu)
{
  if (!rpuSideData)
  {
    if (metadataSideData && !IsDoviMetadataSideDataStructurallyValid(*metadataSideData))
      return {DynamicMetadataStatus::MALFORMED, DynamicMetadataRole::PRIMARY, true, {}};
    return {};
  }

  OwnedDynamicMetadata result;
  result.sideDataPresent = true;
  if (rpuSideData->data && rpuSideData->size)
    result.payload.assign(rpuSideData->data, rpuSideData->data + rpuSideData->size);

  if (!rpuSideData->data || rpuSideData->size == 0 ||
      (metadataSideData && !IsDoviMetadataSideDataStructurallyValid(*metadataSideData)))
  {
    result.status = DynamicMetadataStatus::MALFORMED;
  }
  else if (!streamDeclaresRpu)
  {
    result.status = DynamicMetadataStatus::UNSUPPORTED;
  }
  else if (!metadataSideData)
  {
    // FFmpeg supplied raw bytes but no authoritative parse result for this
    // frame. Preserve them without authorizing a consumer to interpret them.
    result.status = DynamicMetadataStatus::UNVALIDATED;
  }
  else
  {
    result.status = DynamicMetadataStatus::VALID;
  }
  return result;
}

bool HasDoviConfiguration(const AVDOVIDecoderConfigurationRecord& config)
{
  return config.dv_profile != 0 || config.rpu_present_flag != 0 || config.el_present_flag != 0 ||
         config.bl_present_flag != 0;
}

DolbyVisionBaseLayerCompatibility ResolveDoviBaseLayerCompatibility(
    const VideoSourceColorEncoding& encoding, const DolbyVisionSourceDescription& description)
{
  if (!description.baseLayerPresent || encoding.primaries != AVCOL_PRI_BT2020 ||
      encoding.matrix != AVCOL_SPC_BT2020_NCL)
    return DolbyVisionBaseLayerCompatibility::UNPROVEN;

  if (encoding.transfer == AVCOL_TRC_SMPTE2084)
  {
    // Profile 7 carries an HDR10-compatible base independently of whether
    // complete Dolby Vision reconstruction also requires its enhancement
    // layer residual.
    if (description.profile == 7)
      return DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;

    if (!description.enhancementLayerPresent &&
        description.residualRequirement == DolbyVisionResidualRequirement::NONE &&
        ((description.profile == 8 && description.compatibilityId == 1) ||
         description.compatibilityId == 1))
      return DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  }

  if (encoding.transfer == AVCOL_TRC_ARIB_STD_B67 &&
      (description.profile == 8 || description.profile == 10) &&
      description.compatibilityId == 4 && !description.enhancementLayerPresent &&
      description.residualRequirement == DolbyVisionResidualRequirement::NONE)
    return DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE;

  return DolbyVisionBaseLayerCompatibility::UNPROVEN;
}

VideoSourceClassification ClassifySource(const VideoSourceColorEncoding& encoding,
                                         const VideoDynamicHdrMetadata& dynamicMetadata,
                                         const std::optional<DolbyVisionSourceDescription>& dovi,
                                         bool hasDoviFacts)
{
  if (hasDoviFacts)
  {
    const bool supportedDoviTransfer =
        encoding.transfer == AVCOL_TRC_UNSPECIFIED ||
        encoding.transfer == AVCOL_TRC_SMPTE2084 ||
        (encoding.transfer == AVCOL_TRC_ARIB_STD_B67 && dovi &&
         (dovi->profile == 8 || dovi->profile == 10) && dovi->compatibilityId == 4);
    if (!supportedDoviTransfer)
      return VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
    if (!dovi)
      return VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
    if (!dovi->baseLayerPresent)
      return VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
    if (dovi->profile == 5)
      return VideoSourceClassification::DOLBY_VISION_PROFILE_5;
    if (dovi->profile == 7)
      return VideoSourceClassification::DOLBY_VISION_PROFILE_7;
    if (dovi->profile == 8 && dovi->compatibilityId == 1)
      return VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
    if (dovi->profile == 8 && dovi->compatibilityId == 4)
      return VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
    if (dovi->profile == 10)
      return VideoSourceClassification::DOLBY_VISION_PROFILE_10;
    return VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
  }

  if (dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata() &&
      encoding.transfer == AVCOL_TRC_SMPTE2084)
    return VideoSourceClassification::HDR10_PLUS;
  if (encoding.transfer == AVCOL_TRC_ARIB_STD_B67)
    return VideoSourceClassification::HLG;
  if (encoding.transfer == AVCOL_TRC_SMPTE2084)
    return VideoSourceClassification::HDR10;
  if (encoding.transfer != AVCOL_TRC_UNSPECIFIED)
    return VideoSourceClassification::SDR;
  return VideoSourceClassification::UNKNOWN;
}
} // unnamed namespace

AVPixelFormat ResolveNormalizedResourceFormat(const AVFrame& frame,
                                              const AVCodecContext& codecContext,
                                              AVPixelFormat decoderProvidedFormat)
{
  const auto isResourceFormat = [](AVPixelFormat format)
  {
    const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);
    return descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL);
  };

  const AVPixelFormat frameFormat = static_cast<AVPixelFormat>(frame.format);
  if (isResourceFormat(frameFormat))
    return frameFormat;

  // A concrete frame representation is authoritative. An explicit producer
  // format is a fallback only when the frame itself is an opaque hardware
  // wrapper and therefore does not expose the underlying resource format.
  if (isResourceFormat(decoderProvidedFormat))
    return decoderProvidedFormat;

  // An opaque hardware AVFrame can carry the producer's concrete decoded
  // resource format through the standard FFmpeg hardware-frame contract.
  // This is producer/resource evidence, not VAAPI or renderer authority.
  // Prefer it to codec sw_pix_fmt, which describes the codec's software
  // fallback representation and need not match the hardware resource.
  if (frame.hw_frames_ctx != nullptr && frame.hw_frames_ctx->data != nullptr)
  {
    const auto* framesContext =
        reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data);

    if (isResourceFormat(framesContext->sw_format))
      return framesContext->sw_format;
  }

  if (isResourceFormat(codecContext.sw_pix_fmt))
    return codecContext.sw_pix_fmt;

  return AV_PIX_FMT_NONE;
}

bool IsDoviMetadataSideDataStructurallyValid(const AVFrameSideData& sideData)
{
  if (!SideDataContains<AVDOVIMetadata>(sideData))
    return false;

  const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(sideData.data);
  if (!RangeContains(sideData.size, metadata->header_offset, sizeof(AVDOVIRpuDataHeader)) ||
      !RangeContains(sideData.size, metadata->mapping_offset, sizeof(AVDOVIDataMapping)) ||
      !RangeContains(sideData.size, metadata->color_offset, sizeof(AVDOVIColorMetadata)))
    return false;

  if (metadata->num_ext_blocks < 0 || metadata->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS)
    return false;
  if (metadata->num_ext_blocks == 0)
    return true;
  if (metadata->ext_block_size < sizeof(AVDOVIDmData) ||
      static_cast<size_t>(metadata->num_ext_blocks) >
          std::numeric_limits<size_t>::max() / metadata->ext_block_size)
    return false;

  return RangeContains(sideData.size, metadata->ext_block_offset,
                       static_cast<size_t>(metadata->num_ext_blocks) * metadata->ext_block_size);
}

bool IsVideoEncParamsSideDataStructurallyValid(const AVFrameSideData& sideData)
{
  if (!SideDataContains<AVVideoEncParams>(sideData))
    return false;

  const auto* params = reinterpret_cast<const AVVideoEncParams*>(sideData.data);
  if (params->nb_blocks == 0)
    return true;
  if (params->blocks_offset < sizeof(AVVideoEncParams) ||
      params->block_size < sizeof(AVVideoBlockParams) ||
      params->nb_blocks > std::numeric_limits<size_t>::max() / params->block_size)
    return false;
  return RangeContains(sideData.size, params->blocks_offset,
                       static_cast<size_t>(params->nb_blocks) * params->block_size);
}

bool IsMasteringDisplaySideDataStructurallyValid(const AVFrameSideData& sideData)
{
  return SideDataContains<AVMasteringDisplayMetadata>(sideData);
}

bool IsContentLightSideDataStructurallyValid(const AVFrameSideData& sideData)
{
  return SideDataContains<AVContentLightMetadata>(sideData);
}

VideoSourceColorState BuildVideoSourceColorState(const AVFrame& frame,
                                                 const AVCodecContext& codecContext,
                                                 const CDVDStreamInfo& streamInfo,
                                                 AVPixelFormat decoderProvidedFormat)
{
  VideoSourceColorState state;
  const auto primaries = ResolvePrimaries(frame, codecContext, streamInfo);
  const auto transfer = ResolveTransfer(frame, codecContext, streamInfo);
  const auto matrix = ResolveMatrix(frame, codecContext, streamInfo);
  const auto range = ResolveRange(frame, codecContext, streamInfo);
  const auto chromaLocation = ResolveChromaLocation(frame, codecContext);
  state.encoding = {primaries.value, transfer.value, matrix.value, ConvertRange(range.value),
                    chromaLocation.value};
  state.encodingProvenance = {primaries.origin, transfer.origin, matrix.origin, range.origin,
                              chromaLocation.origin};

  state.layout.visibleWidth = std::max(frame.width, 0);
  state.layout.visibleHeight = std::max(frame.height, 0);
  state.layout.decodedWidth = std::max(frame.width, 0);
  state.layout.decodedHeight = std::max(frame.height, 0);
  uint32_t kodiCropRight = 0;
  uint32_t kodiCropBottom = 0;
  if (codecContext.coded_width > 0 && codecContext.coded_width < frame.width &&
      codecContext.coded_width > frame.width - 10)
    kodiCropRight = frame.width - codecContext.coded_width;
  if (codecContext.coded_height > 0 && codecContext.coded_height < frame.height &&
      codecContext.coded_height > frame.height - 10)
    kodiCropBottom = frame.height - codecContext.coded_height;

  const uint64_t horizontalCrop =
      static_cast<uint64_t>(frame.crop_left) + frame.crop_right + kodiCropRight;
  const uint64_t verticalCrop =
      static_cast<uint64_t>(frame.crop_top) + frame.crop_bottom + kodiCropBottom;
  if (horizontalCrop < state.layout.decodedWidth && verticalCrop < state.layout.decodedHeight)
  {
    state.layout.cropLeft = frame.crop_left;
    state.layout.cropTop = frame.crop_top;
    state.layout.cropRight = frame.crop_right + kodiCropRight;
    state.layout.cropBottom = frame.crop_bottom + kodiCropBottom;
    state.layout.visibleWidth = state.layout.decodedWidth - horizontalCrop;
    state.layout.visibleHeight = state.layout.decodedHeight - verticalCrop;
  }
  else
  {
    // Retain decoded dimensions while making an invalid crop explicit through
    // an invalid visible extent; no stream/global fallback hides the defect.
    state.layout.visibleWidth = 0;
    state.layout.visibleHeight = 0;
  }
  state.layout.codedWidth = std::max(state.layout.decodedWidth,
                                     static_cast<uint32_t>(std::max(codecContext.coded_width, 0)));
  state.layout.codedHeight = std::max(
      state.layout.decodedHeight, static_cast<uint32_t>(std::max(codecContext.coded_height, 0)));
  state.layout.pixelFormat =
      ResolveNormalizedResourceFormat(frame, codecContext, decoderProvidedFormat);

  if (const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(state.layout.pixelFormat))
  {
    const AVPixFmtDescriptor* frameDescriptor =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format));
    state.layout.kind = frameDescriptor && (frameDescriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)
                            ? VideoSourceLayoutKind::HARDWARE_PLANES
                            : VideoSourceLayoutKind::SOFTWARE_PLANES;
    int highestPlane = -1;
    int sampleDepth = 0;
    for (int component = 0; component < descriptor->nb_components; ++component)
    {
      highestPlane = std::max(highestPlane, static_cast<int>(descriptor->comp[component].plane));
      sampleDepth = std::max(sampleDepth, static_cast<int>(descriptor->comp[component].depth));
    }
    state.layout.planeCount = static_cast<uint8_t>(highestPlane + 1);
    state.layout.sampleDepth = static_cast<uint8_t>(sampleDepth);
    state.layout.storageDepth = static_cast<uint8_t>(sampleDepth <= 8 ? 8 : 16);
    state.layout.packing = ResolveStoragePacking(state.layout.pixelFormat, state.layout.sampleDepth,
                                                 state.layout.storageDepth);
    if (const auto pixelStructure = DescribeVideoSourcePixelStructure(state.layout.pixelFormat))
      state.layout.pixelStructure = *pixelStructure;
  }

  const AVFrameSideData* mastering =
      av_frame_get_side_data(&frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
  if (mastering)
  {
    if (IsMasteringDisplaySideDataStructurallyValid(*mastering))
      state.staticMetadata.masteringDisplay = CopyMasteringMetadata(
          *reinterpret_cast<const AVMasteringDisplayMetadata*>(mastering->data));
  }
  else if (streamInfo.masteringMetadata)
  {
    state.staticMetadata.masteringDisplay = CopyMasteringMetadata(*streamInfo.masteringMetadata);
  }

  const AVFrameSideData* contentLight =
      av_frame_get_side_data(&frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  if (contentLight)
  {
    if (IsContentLightSideDataStructurallyValid(*contentLight))
    {
      const auto* metadata = reinterpret_cast<const AVContentLightMetadata*>(contentLight->data);
      VideoContentLightMetadata value{metadata->MaxCLL, metadata->MaxFALL};
      if (value.IsStructurallyValid())
        state.staticMetadata.contentLight = value;
    }
  }
  else if (streamInfo.contentLightMetadata)
  {
    VideoContentLightMetadata value{streamInfo.contentLightMetadata->MaxCLL,
                                    streamInfo.contentLightMetadata->MaxFALL};
    if (value.IsStructurallyValid())
      state.staticMetadata.contentLight = value;
  }

  const AVFrameSideData* hdr10Plus = av_frame_get_side_data(&frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
  state.dynamicMetadata.hdr10Plus = CopyHdr10PlusMetadata(hdr10Plus);

  const AVFrameSideData* doviMetadata = av_frame_get_side_data(&frame, AV_FRAME_DATA_DOVI_METADATA);
  const AVFrameSideData* doviRpu = av_frame_get_side_data(&frame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
  const bool hasDoviConfig = HasDoviConfiguration(streamInfo.dovi);
  const bool hasDoviFacts = hasDoviConfig || doviMetadata || doviRpu;
  state.dynamicMetadata.dolbyVisionRpu =
      CopyDoviRpuMetadata(doviRpu, doviMetadata, streamInfo.dovi.rpu_present_flag != 0);
  state.dolbyVisionLuminance = CopyDoviLuminanceState(doviMetadata);
  state.dolbyVisionSignal = CopyDoviSignalMetadata(doviMetadata);
  state.dolbyVisionReshape = CopyDoviReshapeState(doviMetadata);

  if (hasDoviFacts)
  {
    DolbyVisionSourceDescription description;
    description.profile = streamInfo.dovi.dv_profile;
    description.level = streamInfo.dovi.dv_level;
    description.compatibilityId = streamInfo.dovi.dv_bl_signal_compatibility_id;
    description.baseLayerPresent = streamInfo.dovi.bl_present_flag != 0;
    description.enhancementLayerPresent = streamInfo.dovi.el_present_flag != 0;
    description.versionMajor = streamInfo.dovi.dv_version_major;
    description.versionMinor = streamInfo.dovi.dv_version_minor;

    if (doviMetadata && IsDoviMetadataSideDataStructurallyValid(*doviMetadata))
    {
      if (RequiresDolbyVisionResidualReconstruction(state.dolbyVisionReshape))
        description.residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
    }
    description.baseLayerCompatibility =
        ResolveDoviBaseLayerCompatibility(state.encoding, description);
    state.dolbyVision = description;
  }

  state.classification =
      ClassifySource(state.encoding, state.dynamicMetadata, state.dolbyVision, hasDoviFacts);

  if (state.dolbyVision && state.dynamicMetadata.hdr10Plus.status == DynamicMetadataStatus::VALID)
    state.dynamicMetadata.hdr10Plus.role = DynamicMetadataRole::SECONDARY_DIAGNOSTIC;
  else if (!state.dolbyVision && state.encoding.transfer == AVCOL_TRC_ARIB_STD_B67 &&
           state.dynamicMetadata.hdr10Plus.status != DynamicMetadataStatus::ABSENT)
  {
    state.dynamicMetadata.hdr10Plus.role = DynamicMetadataRole::SECONDARY_DIAGNOSTIC;
    state.classification = VideoSourceClassification::CONTRADICTORY;
  }

  const bool hasStaticHdrMetadata = state.staticMetadata.masteringDisplay.has_value() ||
                                    state.staticMetadata.contentLight.has_value();
  if (!state.dolbyVision && state.encoding.transfer != AVCOL_TRC_UNSPECIFIED &&
      state.encoding.transfer != AVCOL_TRC_SMPTE2084 &&
      state.encoding.transfer != AVCOL_TRC_ARIB_STD_B67 && hasStaticHdrMetadata)
    state.classification = VideoSourceClassification::CONTRADICTORY;

  NormalizeUnqualifiedSdr(state, hasDoviFacts, streamInfo);
  return state;
}

VideoSourceColorState BuildUnknownVideoSourceColorState(uint32_t visibleWidth,
                                                        uint32_t visibleHeight,
                                                        uint32_t codedWidth,
                                                        uint32_t codedHeight,
                                                        AVPixelFormat resourceFormat,
                                                        const VideoSourceColorEncoding& encoding)
{
  VideoSourceColorState state;
  state.classification = VideoSourceClassification::UNKNOWN;
  state.encoding = encoding;
  state.encodingProvenance = {
      encoding.primaries == AVCOL_PRI_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.transfer == AVCOL_TRC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.matrix == AVCOL_SPC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                : VideoColorFactOrigin::PRODUCER,
      encoding.range == VideoColorRange::UNKNOWN ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.chromaLocation == AVCHROMA_LOC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                           : VideoColorFactOrigin::PRODUCER};
  state.layout.decodedWidth = visibleWidth;
  state.layout.decodedHeight = visibleHeight;
  state.layout.visibleWidth = visibleWidth;
  state.layout.visibleHeight = visibleHeight;
  state.layout.codedWidth = std::max(visibleWidth, codedWidth);
  state.layout.codedHeight = std::max(visibleHeight, codedHeight);
  state.layout.pixelFormat = resourceFormat;

  if (const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(resourceFormat);
      descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL))
  {
    state.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    int highestPlane = -1;
    int sampleDepth = 0;
    for (int component = 0; component < descriptor->nb_components; ++component)
    {
      highestPlane = std::max(highestPlane, static_cast<int>(descriptor->comp[component].plane));
      sampleDepth = std::max(sampleDepth, static_cast<int>(descriptor->comp[component].depth));
    }
    state.layout.planeCount = static_cast<uint8_t>(highestPlane + 1);
    state.layout.sampleDepth = static_cast<uint8_t>(sampleDepth);
    state.layout.storageDepth = static_cast<uint8_t>(sampleDepth <= 8 ? 8 : 16);
    state.layout.packing = ResolveStoragePacking(state.layout.pixelFormat, state.layout.sampleDepth,
                                                 state.layout.storageDepth);
    if (const auto pixelStructure = DescribeVideoSourcePixelStructure(state.layout.pixelFormat))
      state.layout.pixelStructure = *pixelStructure;
  }
  return state;
}

VideoSourceColorState BuildOpaqueVideoSourceColorState(uint32_t decodedWidth,
                                                       uint32_t decodedHeight,
                                                       const VideoSourceColorEncoding& encoding,
                                                       VideoSourceClassification classification)
{
  VideoSourceColorState state;
  state.classification = classification;
  state.encoding = encoding;
  state.encodingProvenance = {
      encoding.primaries == AVCOL_PRI_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.transfer == AVCOL_TRC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.matrix == AVCOL_SPC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                : VideoColorFactOrigin::PRODUCER,
      encoding.range == VideoColorRange::UNKNOWN ? VideoColorFactOrigin::UNRESOLVED
                                                  : VideoColorFactOrigin::PRODUCER,
      encoding.chromaLocation == AVCHROMA_LOC_UNSPECIFIED ? VideoColorFactOrigin::UNRESOLVED
                                                           : VideoColorFactOrigin::PRODUCER};
  state.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  state.layout.decodedWidth = decodedWidth;
  state.layout.decodedHeight = decodedHeight;
  state.layout.visibleWidth = decodedWidth;
  state.layout.visibleHeight = decodedHeight;
  state.layout.codedWidth = decodedWidth;
  state.layout.codedHeight = decodedHeight;
  return state;
}

VideoSourceColorState BuildOpaqueVideoSourceColorState(uint32_t decodedWidth,
                                                       uint32_t decodedHeight,
                                                       const CDVDStreamInfo& streamInfo)
{
  VideoSourceClassification classification = VideoSourceClassification::UNKNOWN;
  std::optional<DolbyVisionSourceDescription> dovi;
  if (HasDoviConfiguration(streamInfo.dovi) ||
      streamInfo.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    DolbyVisionSourceDescription description;
    description.profile = streamInfo.dovi.dv_profile;
    description.level = streamInfo.dovi.dv_level;
    description.compatibilityId = streamInfo.dovi.dv_bl_signal_compatibility_id;
    description.baseLayerPresent = streamInfo.dovi.bl_present_flag != 0;
    description.enhancementLayerPresent = streamInfo.dovi.el_present_flag != 0;
    description.versionMajor = streamInfo.dovi.dv_version_major;
    description.versionMinor = streamInfo.dovi.dv_version_minor;
    description.baseLayerCompatibility = ResolveDoviBaseLayerCompatibility(
        {streamInfo.colorPrimaries, streamInfo.colorTransferCharacteristic, streamInfo.colorSpace,
         ConvertRange(streamInfo.colorRange), AVCHROMA_LOC_UNSPECIFIED},
        description);
    dovi = description;
    if (!description.baseLayerPresent)
      classification = VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
    else if (description.profile == 5)
      classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
    else if (description.profile == 7)
      classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
    else if (description.profile == 8 && description.compatibilityId == 1)
      classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
    else if (description.profile == 8 && description.compatibilityId == 4)
      classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
    else if (description.profile == 10)
      classification = VideoSourceClassification::DOLBY_VISION_PROFILE_10;
    else
      classification = VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
  }
  else if (streamInfo.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67)
    classification = VideoSourceClassification::HLG;
  else if (streamInfo.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084)
    classification = VideoSourceClassification::HDR10;
  else if (streamInfo.colorTransferCharacteristic != AVCOL_TRC_UNSPECIFIED)
    classification = VideoSourceClassification::SDR;

  VideoSourceColorState state = BuildOpaqueVideoSourceColorState(
      decodedWidth, decodedHeight,
      {streamInfo.colorPrimaries, streamInfo.colorTransferCharacteristic, streamInfo.colorSpace,
       ConvertRange(streamInfo.colorRange), AVCHROMA_LOC_UNSPECIFIED},
      classification);
  state.dolbyVision = dovi;
  if (streamInfo.masteringMetadata)
    state.staticMetadata.masteringDisplay = CopyMasteringMetadata(*streamInfo.masteringMetadata);
  if (streamInfo.contentLightMetadata)
  {
    VideoContentLightMetadata contentLight{streamInfo.contentLightMetadata->MaxCLL,
                                           streamInfo.contentLightMetadata->MaxFALL};
    if (contentLight.IsStructurallyValid())
      state.staticMetadata.contentLight = contentLight;
  }
  if (!state.dolbyVision && state.encoding.transfer != AVCOL_TRC_UNSPECIFIED &&
      state.encoding.transfer != AVCOL_TRC_SMPTE2084 &&
      state.encoding.transfer != AVCOL_TRC_ARIB_STD_B67 &&
      (state.staticMetadata.masteringDisplay || state.staticMetadata.contentLight))
    state.classification = VideoSourceClassification::CONTRADICTORY;
  return state;
}

} // namespace KODI::VIDEO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LinuxRendererGLColorTranslation.h"

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibPlaceboUtils.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"

extern "C"
{
#include <libavutil/pixdesc.h>
}
#include <algorithm>
#include <cmath>

namespace KODI::VIDEO::RENDERER
{
namespace
{
LinuxColorTranslationResult Failure(ColorExecutionReason reason, ColorExecutionStage stage)
{
  return {false, reason, stage};
}

float Rational(const VideoColorRational& value)
{
  return static_cast<float>(value.numerator) / value.denominator;
}

void MapStaticMetadata(const VideoStaticHdrMetadata& metadata, pl_hdr_metadata& hdr)
{
  if (metadata.masteringDisplay)
  {
    const auto& mastering = *metadata.masteringDisplay;
    if (mastering.primaries)
    {
      const auto point = [](const VideoChromaticity& value)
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

void HashBytes(uint64_t& hash, const void* bytes, size_t size)
{
  constexpr uint64_t PRIME = 1099511628211ULL;
  const auto* data = static_cast<const uint8_t*>(bytes);
  for (size_t index = 0; index < size; ++index)
  {
    hash ^= data[index];
    hash *= PRIME;
  }
}

template<typename T>
void HashValue(uint64_t& hash, const T& value)
{
  HashBytes(hash, &value, sizeof(value));
}

uint64_t HashReshape(const DolbyVisionReshapeState& reshape)
{
  uint64_t hash = 1469598103934665603ULL;
  for (const double value : reshape.nonlinearOffsets)
    HashValue(hash, value);
  for (const double value : reshape.nonlinearMatrix)
    HashValue(hash, value);
  for (const double value : reshape.linearMatrix)
    HashValue(hash, value);
  for (const auto& component : reshape.components)
  {
    HashValue(hash, component.pivots.size());
    for (const double pivot : component.pivots)
      HashValue(hash, pivot);
    for (const auto& piece : component.pieces)
    {
      HashValue(hash, piece.method);
      HashValue(hash, piece.polynomial.order);
      for (const double coefficient : piece.polynomial.coefficients)
        HashValue(hash, coefficient);
      HashValue(hash, piece.mmr.order);
      HashValue(hash, piece.mmr.constant);
      for (const auto& order : piece.mmr.coefficients)
        for (const double coefficient : order)
          HashValue(hash, coefficient);
    }
  }
  return hash;
}

void MapChromaLocation(AVChromaLocation source, pl_frame& frame)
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
      break;
  }
  pl_frame_set_chroma_location(&frame, location);
}
} // namespace

CQualifiedLinuxColorTranslation::CQualifiedLinuxColorTranslation()
  : m_colorMap(pl_color_map_default_params),
    m_peakDetect(pl_peak_detect_default_params),
    m_renderParams(pl_render_default_params)
{
  m_renderParams.border = PL_CLEAR_SKIP;
}

LinuxColorTranslationResult CQualifiedLinuxColorTranslation::Build(
    const LinuxColorTranslationInput& input)
{
  const auto& request = input.request;
  m_source = {};
  m_target = {};
  m_dovi = {};
  m_colorMap = pl_color_map_default_params;
  m_peakDetect = pl_peak_detect_default_params;
  m_renderParams = pl_render_default_params;
  m_renderParams.border = PL_CLEAR_SKIP;
  m_reshapeHash = 0;
  m_colorMapFunction = ColorMapFunctionDiagnostic::UNKNOWN;

  if (!request.source.IsStructurallyValid() ||
      !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput))
    return Failure(ColorExecutionReason::INVALID_PROCESSING_STATE,
                   ColorExecutionStage::SOURCE_VALIDATION);

  m_source.num_planes = request.importedLayout.libplaceboPlaneCount;
  const auto* descriptor = av_pix_fmt_desc_get(request.source.layout.pixelFormat);
  if (!descriptor)
    return Failure(ColorExecutionReason::BACKEND_LAYOUT_MISMATCH,
                   ColorExecutionStage::SOURCE_VALIDATION);
  const bool rgb = descriptor->flags & AV_PIX_FMT_FLAG_RGB;
  for (int plane = 0; plane < m_source.num_planes; ++plane)
  {
    m_source.planes[plane].texture = input.sourceTextures[plane];
    m_source.planes[plane].components = request.importedLayout.planes[plane].componentCount;
  }
  if (m_source.num_planes == 1 && rgb)
  {
    constexpr pl_channel RGB[] = {PL_CHANNEL_R, PL_CHANNEL_G, PL_CHANNEL_B, PL_CHANNEL_A};
    for (int component = 0; component < m_source.planes[0].components; ++component)
      m_source.planes[0].component_mapping[component] = RGB[component];
  }
  else
  {
    m_source.planes[0].component_mapping[0] = PL_CHANNEL_Y;
    if (m_source.num_planes == 2)
    {
      m_source.planes[1].component_mapping[0] = input.vuChroma ? PL_CHANNEL_CR : PL_CHANNEL_CB;
      m_source.planes[1].component_mapping[1] = input.vuChroma ? PL_CHANNEL_CB : PL_CHANNEL_CR;
    }
    else
    {
      m_source.planes[1].component_mapping[0] = PL_CHANNEL_CB;
      m_source.planes[2].component_mapping[0] = PL_CHANNEL_CR;
    }
  }

  m_source.repr.sys = LIBPLACEBO::AvToPlColorSystem(request.source.encoding.matrix);
  m_source.repr.levels = request.source.encoding.range == VideoColorRange::FULL
                             ? PL_COLOR_LEVELS_FULL
                             : PL_COLOR_LEVELS_LIMITED;
  m_source.repr.alpha = PL_ALPHA_NONE;
  m_source.repr.bits.sample_depth = request.importedLayout.packing.storageDepth;
  m_source.repr.bits.color_depth = request.importedLayout.packing.sampleDepth;
  m_source.repr.bits.bit_shift = request.importedLayout.packing.bitShift;
  m_source.color.primaries = LIBPLACEBO::AvToPlPrimaries(request.source.encoding.primaries);
  m_source.color.transfer = LIBPLACEBO::AvToPlTransfer(request.source.encoding.transfer);
  if (request.source.encoding.matrix == AVCOL_SPC_UNSPECIFIED)
    m_source.repr.sys = PL_COLOR_SYSTEM_BT_709;
  if (request.source.encoding.primaries == AVCOL_PRI_UNSPECIFIED)
    m_source.color.primaries = PL_COLOR_PRIM_BT_709;
  if (request.source.encoding.transfer == AVCOL_TRC_UNSPECIFIED)
    m_source.color.transfer = PL_COLOR_TRC_BT_1886;
  MapStaticMetadata(request.source.staticMetadata, m_source.color.hdr);

  const bool reshapeRequested =
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED ||
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_APPLY;
  if (reshapeRequested)
  {
    const auto& reshape = request.source.dolbyVisionReshape;
    if (!reshape.IsComplete())
      return Failure(reshape.status == DolbyVisionReshapeStatus::ABSENT
                         ? ColorExecutionReason::DV_RESHAPE_ABSENT
                         : ColorExecutionReason::DV_RESHAPE_INVALID,
                     ColorExecutionStage::DV_MAPPING);
    std::copy(reshape.nonlinearOffsets.begin(), reshape.nonlinearOffsets.end(),
              m_dovi.nonlinear_offset);
    std::copy(reshape.nonlinearMatrix.begin(), reshape.nonlinearMatrix.end(),
              &m_dovi.nonlinear.m[0][0]);
    std::copy(reshape.linearMatrix.begin(), reshape.linearMatrix.end(), &m_dovi.linear.m[0][0]);
    for (size_t component = 0; component < reshape.components.size(); ++component)
    {
      const auto& source = reshape.components[component];
      auto& destination = m_dovi.comp[component];
      destination.num_pivots = source.pivots.size();
      std::copy(source.pivots.begin(), source.pivots.end(), destination.pivots);
      for (size_t piece = 0; piece < source.pieces.size(); ++piece)
      {
        const auto& mapping = source.pieces[piece];
        destination.method[piece] = mapping.method == DolbyVisionMappingMethod::MMR ? 1 : 0;
        std::copy(mapping.polynomial.coefficients.begin(), mapping.polynomial.coefficients.end(),
                  destination.poly_coeffs[piece]);
        destination.mmr_order[piece] = mapping.mmr.order;
        destination.mmr_constant[piece] = mapping.mmr.constant;
        for (size_t order = 0; order < mapping.mmr.coefficients.size(); ++order)
          std::copy(mapping.mmr.coefficients[order].begin(), mapping.mmr.coefficients[order].end(),
                    destination.mmr_coeffs[piece][order]);
      }
    }
    const auto& luminance = request.source.dolbyVisionLuminance;
    if (!luminance.present || !luminance.IsStructurallyValid())
      return Failure(ColorExecutionReason::DV_MAPPING_FAILED, ColorExecutionStage::DV_MAPPING);
    m_source.repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
    m_source.repr.dovi = &m_dovi;
    m_source.color.primaries = PL_COLOR_PRIM_BT_2020;
    m_source.color.transfer = PL_COLOR_TRC_PQ;
    m_source.color.hdr.min_luma =
        pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, luminance.sourceMinimumPq / 4095.0F);
    m_source.color.hdr.max_luma =
        pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, luminance.sourceMaximumPq / 4095.0F);
    if (luminance.maximumPqY)
      m_source.color.hdr.max_pq_y = *luminance.maximumPqY;
    if (luminance.averagePqY)
      m_source.color.hdr.avg_pq_y = *luminance.averagePqY;
    m_reshapeHash = HashReshape(reshape);
  }

#ifdef PL_HAVE_LAV_HDR
  if (request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS &&
      request.source.classification == VideoSourceClassification::HDR10_PLUS)
  {
    const auto& metadata = request.source.dynamicMetadata.hdr10Plus;
    if (!metadata.HasUsableDynamicMetadata())
      return Failure(ColorExecutionReason::HDR10PLUS_PARSE_FAILED,
                     ColorExecutionStage::HDR10PLUS_MAPPING);
    AVDynamicHDRPlus parsed{};
    if (av_dynamic_hdr_plus_from_t35(&parsed, metadata.payload.data(), metadata.payload.size()) < 0)
      return Failure(ColorExecutionReason::HDR10PLUS_PARSE_FAILED,
                     ColorExecutionStage::HDR10PLUS_MAPPING);
    const pl_av_hdr_metadata mapped{nullptr, nullptr, &parsed};
    pl_map_hdr_metadata(&m_source.color.hdr, &mapped);
  }
#endif
  MapChromaLocation(request.source.encoding.chromaLocation, m_source);

  VideoColorCropRectangle crop;
  if (!ResolveVideoColorCrop(request, input.backend, crop))
    return Failure(ColorExecutionReason::INVALID_CROP, ColorExecutionStage::CROP_VALIDATION);
  m_source.crop = {static_cast<float>(crop.x0), static_cast<float>(crop.y0),
                   static_cast<float>(crop.x1), static_cast<float>(crop.y1)};

  m_target.num_planes = 1;
  m_target.planes[0].components = 4;
  m_target.planes[0].component_mapping[0] = PL_CHANNEL_R;
  m_target.planes[0].component_mapping[1] = PL_CHANNEL_G;
  m_target.planes[0].component_mapping[2] = PL_CHANNEL_B;
  m_target.planes[0].component_mapping[3] = PL_CHANNEL_A;
  m_target.repr.sys = PL_COLOR_SYSTEM_RGB;
  m_target.repr.levels = PL_COLOR_LEVELS_FULL;
  m_target.repr.alpha = PL_ALPHA_INDEPENDENT;
  m_target.repr.bits.sample_depth = 16;
  m_target.repr.bits.color_depth = 16;
  switch (request.desiredOutput.encoding)
  {
    case OutputEncoding::PQ_BT2020:
      m_target.color.primaries = PL_COLOR_PRIM_BT_2020;
      m_target.color.transfer = PL_COLOR_TRC_PQ;
      break;
    case OutputEncoding::SDR_BT709:
      m_target.color.primaries = PL_COLOR_PRIM_BT_709;
      m_target.color.transfer = PL_COLOR_TRC_BT_1886;
      break;
    default:
      return Failure(ColorExecutionReason::INVALID_OUTPUT_STATE,
                     ColorExecutionStage::SOURCE_TRANSLATION);
  }
  if (request.desiredOutput.renderTarget.minimumLuminanceNits)
    m_target.color.hdr.min_luma = *request.desiredOutput.renderTarget.minimumLuminanceNits == 0.0F
                                      ? PL_COLOR_HDR_BLACK
                                      : *request.desiredOutput.renderTarget.minimumLuminanceNits;
  if (request.desiredOutput.renderTarget.peakLuminanceNits)
    m_target.color.hdr.max_luma = *request.desiredOutput.renderTarget.peakLuminanceNits;
  m_target.crop = {0.0F, 0.0F, static_cast<float>(request.source.layout.visibleWidth),
                   static_cast<float>(request.source.layout.visibleHeight)};

  const auto& colorMap = request.processing.colorMap;
  switch (colorMap.mode)
  {
    case VideoColorMapMode::LIBPLACEBO_DEFAULTS:
      m_colorMapFunction = ColorMapFunctionDiagnostic::LIBPLACEBO_DEFAULT;
      break;
    case VideoColorMapMode::DISPLAY_PEAK_ADAPTATION:
      m_colorMap.tone_mapping_function = &pl_tone_map_spline;
      m_colorMapFunction = ColorMapFunctionDiagnostic::SPLINE;
      break;
    case VideoColorMapMode::EXPLICIT_TONE_MAP:
      if (colorMap.toneMapMethod == VideoToneMapMethod::REINHARD)
      {
        m_colorMap.tone_mapping_function = &pl_tone_map_reinhard;
        m_colorMap.tone_constants.reinhard_contrast = colorMap.toneMapParameter;
        m_colorMapFunction = ColorMapFunctionDiagnostic::REINHARD;
      }
      else if (colorMap.toneMapMethod == VideoToneMapMethod::HABLE)
      {
        m_colorMap.tone_mapping_function = &pl_tone_map_hable;
        m_colorMapFunction = ColorMapFunctionDiagnostic::HABLE;
      }
      else
        return Failure(ColorExecutionReason::INVALID_PROCESSING_STATE,
                       ColorExecutionStage::SOURCE_TRANSLATION);
      break;
    default:
      return Failure(ColorExecutionReason::INVALID_PROCESSING_STATE,
                     ColorExecutionStage::SOURCE_TRANSLATION);
  }
  m_renderParams.color_map_params = &m_colorMap;
  switch (colorMap.peakDetection)
  {
    case VideoPeakDetectionMode::DISABLED:
      m_renderParams.peak_detect_params = nullptr;
      break;
    case VideoPeakDetectionMode::ENABLED:
      if (!IsVideoColorPeakDetectionQualified(request))
        return Failure(ColorExecutionReason::INVALID_PROCESSING_STATE,
                       ColorExecutionStage::SOURCE_TRANSLATION);
      m_renderParams.peak_detect_params = &m_peakDetect;
      break;
    default:
      return Failure(ColorExecutionReason::INVALID_PROCESSING_STATE,
                     ColorExecutionStage::SOURCE_TRANSLATION);
  }
  return {true, ColorExecutionReason::NONE, ColorExecutionStage::LIBPLACEBO_RENDER};
}

void CQualifiedLinuxColorTranslation::BindTargetTexture(pl_tex texture)
{
  m_target.planes[0].texture = texture;
}

bool CQualifiedLinuxColorTranslation::Render(pl_renderer renderer, RenderFunction render) const
{
  return render && render(renderer, &m_source, &m_target, &m_renderParams);
}

ColorMapFunctionDiagnostic CQualifiedLinuxColorTranslation::ColorMapFunction() const
{
  return m_colorMapFunction;
}

} // namespace KODI::VIDEO::RENDERER

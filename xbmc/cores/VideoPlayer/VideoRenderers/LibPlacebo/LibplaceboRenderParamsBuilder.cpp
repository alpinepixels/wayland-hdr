/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderParamsBuilder.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
void HashByte(uint64_t& hash, uint8_t value)
{
  hash ^= value;
  hash *= UINT64_C(1099511628211);
}

void HashU32(uint64_t& hash, uint32_t value)
{
  for (unsigned int shift = 0; shift < 32; shift += 8)
    HashByte(hash, static_cast<uint8_t>(value >> shift));
}

KODI::VIDEO::VideoReconstructionGainQualification GenerateDefaultSamplerFamilyEvidence()
{
  // This is libplacebo execution evidence, generated from the same public
  // filter API and built-in configuration used by pl_render_default_params.
  constexpr int lutEntries = 256;
  constexpr int rowAlignment = 4;
  pl_filter_params filterParams{};
  filterParams.config = pl_filter_lanczos;
  filterParams.lut_entries = lutEntries;
  filterParams.max_row_size = 4096;
  filterParams.row_stride_align = rowAlignment;
  pl_filter filter = pl_filter_generate(nullptr, &filterParams);
  if (filter == nullptr || filter->params.config.polar || filter->insufficient ||
      filter->row_size <= 0 ||
      filter->row_stride < filter->row_size || filter->weights == nullptr)
  {
    if (filter != nullptr)
      pl_filter_free(&filter);
    return {};
  }

  double maximumOneAxisGain = 0.0;
  uint64_t identity = UINT64_C(14695981039346656037);
  HashU32(identity, PL_API_VER);
  HashU32(identity, static_cast<uint32_t>(filter->row_size));
  HashU32(identity, static_cast<uint32_t>(filter->row_stride));
  HashU32(identity, static_cast<uint32_t>(filterParams.lut_entries));
  for (int phase = 0; phase < filterParams.lut_entries; ++phase)
  {
    double phaseGain = 0.0;
    const float* const weights = filter->weights + phase * filter->row_stride;
    for (int tap = 0; tap < filter->row_size; ++tap)
    {
      phaseGain += std::abs(static_cast<double>(weights[tap]));
      HashU32(identity, std::bit_cast<uint32_t>(weights[tap]));
    }
    maximumOneAxisGain = std::max(maximumOneAxisGain, phaseGain);
  }
  pl_filter_free(&filter);

  if (!std::isfinite(maximumOneAxisGain) || maximumOneAxisGain < 1.0)
    return {};

  // Include the route class and the permitted direct/linear fallback family.
  // The small relative margin covers accumulation roundoff; it is not a
  // rendering change and the gain itself comes from generated filter weights.
  constexpr char routeIdentity[] =
      "one-to-one-main-image;zero-one-two-axis-plane-reconstruction;direct-fallback";
  for (const char value : routeIdentity)
    HashByte(identity, static_cast<uint8_t>(value));
  const double oneAxis = maximumOneAxisGain * (1.0 + 1e-6);
  const double familyGain = oneAxis * oneAxis;
  if (!std::isfinite(familyGain) || identity == 0)
    return {};
  return {familyGain, identity, true};
}

KODI::VIDEO::LIBPLACEBO::LibplaceboSamplerFamilyFailure
SamplerFamilyConfigurationFailure(const pl_render_params& params)
{
  using Failure = KODI::VIDEO::LIBPLACEBO::LibplaceboSamplerFamilyFailure;
  if (params.upscaler == nullptr || !pl_filter_config_eq(params.upscaler, &pl_filter_lanczos))
    return Failure::UPSCALER_CONFIGURATION;
  if (params.downscaler == nullptr || !pl_filter_config_eq(params.downscaler, &pl_filter_hermite))
    return Failure::DOWNSCALER_CONFIGURATION;
  if (params.plane_upscaler != nullptr &&
      !pl_filter_config_eq(params.plane_upscaler, &pl_filter_lanczos))
    return Failure::PLANE_UPSCALER_CONFIGURATION;
  if (params.plane_downscaler != nullptr &&
      !pl_filter_config_eq(params.plane_downscaler, &pl_filter_hermite))
    return Failure::PLANE_DOWNSCALER_CONFIGURATION;
  if (params.antiringing_strength != pl_render_default_params.antiringing_strength)
    return Failure::ANTIRINGING_CONFIGURATION;
  if (params.deband_params != nullptr)
    return Failure::DEBANDING_ENABLED;
  if (params.sigmoid_params != pl_render_default_params.sigmoid_params)
    return Failure::SIGMOID_CONFIGURATION;
  if (params.peak_detect_params != nullptr)
    return Failure::PEAK_DETECTION_ENABLED;
  if (params.deinterlace_params != nullptr)
    return Failure::DEINTERLACE_ENABLED;
  if (params.distort_params != nullptr)
    return Failure::DISTORTION_ENABLED;
  if (params.num_hooks != 0 || params.hooks != nullptr)
    return Failure::HOOKS_ENABLED;
  if (params.lut != nullptr)
    return Failure::LUT_ENABLED;
  if (params.cone_params != nullptr)
    return Failure::CONE_CONFIGURATION;
  if (params.blend_params != nullptr)
    return Failure::BLEND_CONFIGURATION;
  if (params.corner_rounding != 0.0F)
    return Failure::CORNER_ROUNDING_ENABLED;
  if (params.disable_linear_scaling)
    return Failure::LINEAR_SCALING_DISABLED;
  if (params.disable_builtin_scalers)
    return Failure::BUILTIN_SCALERS_DISABLED;
  if (params.correct_subpixel_offsets)
    return Failure::SUBPIXEL_CORRECTION_ENABLED;
  return Failure::NONE;
}

bool PrepareLibplaceboDeinterlaceParams(
    const RendererFieldRealizationIdentity& realization,
    std::unique_ptr<pl_deinterlace_params>& deinterlace)
{
  deinterlace.reset();

  if (!realization.IsValid())
    return false;

  if (realization.field == RendererFieldSelection::FULL)
    return realization.pass == RendererFieldPass::FRAME;

  // Physical field without FIELD0/FIELD1 is reserved for later
  // PresentSingle/PresentBlend execution. Do not guess here.
  if (realization.pass == RendererFieldPass::FRAME)
    return false;

  deinterlace =
      std::make_unique<pl_deinterlace_params>(
          pl_deinterlace_default_params);

  // Kodi RenderManager already selected Bob. Never substitute
  // libplacebo's default BWDIF policy.
  deinterlace->algo = PL_DEINTERLACE_BOB;

  return true;
}
} // namespace

const char* LibplaceboSamplerFamilyFailureName(LibplaceboSamplerFamilyFailure failure) noexcept
{
  switch (failure)
  {
    case LibplaceboSamplerFamilyFailure::NONE: return "NONE";
    case LibplaceboSamplerFamilyFailure::UPSCALER_CONFIGURATION: return "UPSCALER_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::DOWNSCALER_CONFIGURATION: return "DOWNSCALER_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::PLANE_UPSCALER_CONFIGURATION: return "PLANE_UPSCALER_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::PLANE_DOWNSCALER_CONFIGURATION: return "PLANE_DOWNSCALER_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::ANTIRINGING_CONFIGURATION: return "ANTIRINGING_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::DEBANDING_ENABLED: return "DEBANDING_ENABLED";
    case LibplaceboSamplerFamilyFailure::SIGMOID_CONFIGURATION: return "SIGMOID_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::PEAK_DETECTION_ENABLED: return "PEAK_DETECTION_ENABLED";
    case LibplaceboSamplerFamilyFailure::DEINTERLACE_ENABLED: return "DEINTERLACE_ENABLED";
    case LibplaceboSamplerFamilyFailure::DISTORTION_ENABLED: return "DISTORTION_ENABLED";
    case LibplaceboSamplerFamilyFailure::HOOKS_ENABLED: return "HOOKS_ENABLED";
    case LibplaceboSamplerFamilyFailure::LUT_ENABLED: return "LUT_ENABLED";
    case LibplaceboSamplerFamilyFailure::CONE_CONFIGURATION: return "CONE_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::BLEND_CONFIGURATION: return "BLEND_CONFIGURATION";
    case LibplaceboSamplerFamilyFailure::CORNER_ROUNDING_ENABLED: return "CORNER_ROUNDING_ENABLED";
    case LibplaceboSamplerFamilyFailure::LINEAR_SCALING_DISABLED: return "LINEAR_SCALING_DISABLED";
    case LibplaceboSamplerFamilyFailure::BUILTIN_SCALERS_DISABLED: return "BUILTIN_SCALERS_DISABLED";
    case LibplaceboSamplerFamilyFailure::SUBPIXEL_CORRECTION_ENABLED: return "SUBPIXEL_CORRECTION_ENABLED";
    case LibplaceboSamplerFamilyFailure::FILTER_GENERATION_FAILED: return "FILTER_GENERATION_FAILED";
    case LibplaceboSamplerFamilyFailure::GAIN_INVALID: return "GAIN_INVALID";
  }
  return "UNKNOWN_FAILURE";
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::Build(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization) const
{
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput))
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  std::unique_ptr<pl_deinterlace_params> deinterlace;
  if (!PrepareLibplaceboDeinterlaceParams(fieldRealization, deinterlace))
    return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};

  auto colorMap = std::make_unique<pl_color_map_params>(pl_color_map_default_params);
  std::unique_ptr<pl_peak_detect_params> peakDetect;
  switch (request.processing.colorMap.mode)
  {
    case VideoColorMapMode::LIBPLACEBO_DEFAULTS:
      break;
    case VideoColorMapMode::DISPLAY_PEAK_ADAPTATION:
      if (request.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
          request.desiredOutput.mode != VideoOutputMode::HDR_PQ)
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      colorMap->tone_mapping_function = &pl_tone_map_spline;
      break;
    case VideoColorMapMode::EXPLICIT_TONE_MAP:
      if ((request.processing.toneMap != ToneMapMode::HDR_TO_SDR &&
           request.processing.toneMap != ToneMapMode::HLG_TO_SDR) ||
          request.desiredOutput.encoding != OutputEncoding::SDR_BT709 ||
          request.desiredOutput.mode != VideoOutputMode::SDR)
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      switch (request.processing.colorMap.toneMapMethod)
      {
        case VideoToneMapMethod::REINHARD:
          colorMap->tone_mapping_function = &pl_tone_map_reinhard;
          colorMap->tone_constants.reinhard_contrast = request.processing.colorMap.toneMapParameter;
          break;
        case VideoToneMapMethod::HABLE:
          if (request.processing.colorMap.toneMapParameter != 1.0)
            return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
          colorMap->tone_mapping_function = &pl_tone_map_hable;
          break;
        case VideoToneMapMethod::ACES:
          return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
        default:
          return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      }
      break;
  }

  switch (request.processing.colorMap.peakDetection)
  {
    case VideoPeakDetectionMode::DISABLED:
      break;
    case VideoPeakDetectionMode::ENABLED:
      if (!IsVideoColorPeakDetectionQualified(request))
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      peakDetect = std::make_unique<pl_peak_detect_params>(pl_peak_detect_default_params);
      break;
    default:
      return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  }

  pl_render_params params = pl_render_default_params;
  params.color_map_params = colorMap.get();
  params.peak_detect_params = peakDetect.get();
  params.deinterlace_params = deinterlace.get();

  return {LibplaceboRenderParamsBuildStatus::SUCCESS,
          LibplaceboPreparedRenderParams{
              std::move(colorMap), std::move(peakDetect), std::move(deinterlace), params}};
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildDirect(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    RendererFieldRealizationIdentity fieldRealization) const
{
  if (!authorization.IsGenerationQualified())
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  std::unique_ptr<pl_deinterlace_params> deinterlace;
  if (!PrepareLibplaceboDeinterlaceParams(fieldRealization, deinterlace))
    return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};

  // DIRECT is S08's explicit no-transform authorization. Keep libplacebo's
  // renderer in the same target/ownership pipeline, but supply no color-map
  // or peak-detection policy that could invent processing.
  pl_render_params params = pl_render_default_params;
  params.color_map_params = nullptr;
  params.peak_detect_params = nullptr;
  params.deinterlace_params = deinterlace.get();

  return {LibplaceboRenderParamsBuildStatus::SUCCESS,
          LibplaceboPreparedRenderParams{
              nullptr, nullptr, std::move(deinterlace), params}};
}

KODI::VIDEO::VideoReconstructionGainQualification
CLibplaceboRenderParamsBuilder::QualifyOneToOneSamplerFamily(
    const pl_render_params& params) const noexcept
{
  return DiagnoseOneToOneSamplerFamily(params).evidence;
}

LibplaceboSamplerFamilyQualification CLibplaceboRenderParamsBuilder::
    DiagnoseOneToOneSamplerFamily(const pl_render_params& params) const noexcept
{
  const auto configurationFailure = SamplerFamilyConfigurationFailure(params);
  if (configurationFailure != LibplaceboSamplerFamilyFailure::NONE)
    return {{}, configurationFailure};
  static const auto evidence = GenerateDefaultSamplerFamilyEvidence();
  if (!evidence.valid)
    return {{}, LibplaceboSamplerFamilyFailure::FILTER_GENERATION_FAILED};
  if (!evidence.IsValid())
    return {{}, LibplaceboSamplerFamilyFailure::GAIN_INVALID};
  return {evidence, LibplaceboSamplerFamilyFailure::NONE};
}
} // namespace KODI::VIDEO::LIBPLACEBO

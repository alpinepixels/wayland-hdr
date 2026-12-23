/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderParamsBuilder.h"

#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"
#include "rendering/vulkan/VulkanGuiLegacyAppearance.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <system_error>

#include <libplacebo/shaders.h>
#include <libplacebo/shaders/colorspace.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
constexpr uint32_t HDR10_CONTAINMENT_RGB_STAGE = PL_HOOK_RGB;
constexpr uint32_t HDR10_CONTAINMENT_OUTPUT_STAGE = PL_HOOK_OUTPUT;
constexpr uint32_t HDR10_CONTAINMENT_REQUIRED_STAGES =
    HDR10_CONTAINMENT_RGB_STAGE | HDR10_CONTAINMENT_OUTPUT_STAGE;
constexpr uint64_t HDR10_CONTAINMENT_HOOK_SIGNATURE = UINT64_C(0x4b4f444948445031);
constexpr uint32_t PQ_OUTPUT_DOMAIN_REQUIRED_STAGES = PL_HOOK_OUTPUT;
constexpr uint64_t PQ_OUTPUT_DOMAIN_HOOK_SIGNATURE = UINT64_C(0x4b4f444950514f44);
constexpr uint64_t SDR_OUTPUT_DOMAIN_HOOK_SIGNATURE = UINT64_C(0x4b4f444953445244);
constexpr uint32_t SDR_TO_PQ_REFERENCE_WHITE_REQUIRED_STAGES = PL_HOOK_OUTPUT;
constexpr uint64_t SDR_TO_PQ_REFERENCE_WHITE_HOOK_SIGNATURE = UINT64_C(0x4b4f444953505131);
static_assert(KODI::VIDEO::HDR10_PQ_COMPONENT_MIN == 0.0 &&
              KODI::VIDEO::HDR10_PQ_COMPONENT_MAX == 1.0 &&
              KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS == 10000.0 &&
              KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT == 203.0F,
              "Update the route-scoped HDR10 containment shader with semantic bounds");
static_assert(KODI::VIDEO::SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM == 1.0,
              "Update the SDR output-domain containment shader with the semantic bound");

using ContainmentState = LibplaceboPreparedRenderParams::ContainmentState;
using ReferenceWhiteState = LibplaceboPreparedRenderParams::ReferenceWhiteState;
namespace Vulkan = KODI::RENDERING::VULKAN;

// OUTPUT is non-resizable: libplacebo requires the returned shader's output size to equal the
// stage's. With same-frame peak detection the stage shader arrives without a fixed size (it was
// rebuilt after the peak-detection indirection), so the hook fixes it to the stage rect, which is
// what libplacebo dispatches it at anyway. A shader that already has a size keeps it.
void SizeOutputStageShader(const pl_hook_params& params, pl_custom_shader& shader) noexcept
{
  int width{};
  int height{};
  if (pl_shader_output_size(params.sh, &width, &height))
    return;
  shader.output_w = static_cast<int>(std::lround(pl_rect_w(params.rect)));
  shader.output_h = static_cast<int>(std::lround(pl_rect_h(params.rect)));
}

pl_hook_res FailedHdr10ContainmentHook() noexcept
{
  pl_hook_res result{};
  result.failed = true;
  return result;
}

void ResetHdr10Containment(void* priv)
{
  auto* const state = static_cast<ContainmentState*>(priv);
  if (state)
    state->appliedStages = 0;
}

pl_hook_res ApplyPqOutputDomainContainment(void* priv, const pl_hook_params* params)
{
  auto* const state = static_cast<ContainmentState*>(priv);
  if (!state || !state->enabled || !params || !params->sh ||
      params->stage != PL_HOOK_OUTPUT || params->repr.sys != PL_COLOR_SYSTEM_RGB ||
      params->color.primaries != PL_COLOR_PRIM_BT_2020 ||
      params->color.transfer != PL_COLOR_TRC_LINEAR || params->components < 3)
    return FailedHdr10ContainmentHook();

  // OUTPUT is after libplacebo color management. For Kodi's linear BT.2020
  // target, constrain only values that the downstream PQ encoder cannot
  // represent. Invalid non-finite intermediates receive an unmistakable
  // magenta fault sentinel; they are never treated as ordinary black or white.
  constexpr const char* body =
      "const float kodiPqMax = 10000.0 / 203.0;\n"
      "if (any(isnan(color.rgb)) || any(isinf(color.rgb))) {\n"
      "  color.rgb = vec3(kodiPqMax, 0.0, kodiPqMax);\n"
      "} else {\n"
      "  color.rgb = clamp(color.rgb, vec3(0.0), vec3(kodiPqMax));\n"
      "}";
  pl_custom_shader shader{};
  shader.description = "Kodi qualified linear BT.2020 PQ output domain";
  shader.body = body;
  shader.input = PL_SHADER_SIG_COLOR;
  shader.output = PL_SHADER_SIG_COLOR;
  SizeOutputStageShader(*params, shader);
  if (!pl_shader_custom(params->sh, &shader))
    return FailedHdr10ContainmentHook();

  state->appliedStages |= static_cast<uint32_t>(PL_HOOK_OUTPUT);
  pl_hook_res result{};
  result.output = PL_HOOK_SIG_COLOR;
  result.sh = params->sh;
  result.repr = params->repr;
  result.color = params->color;
  result.components = params->components;
  result.rect = params->rect;
  return result;
}

void ResetPqOutputDomainContainment(void* priv)
{
  auto* const state = static_cast<ContainmentState*>(priv);
  if (state)
    state->appliedStages = 0;
}

pl_hook_res ApplySdrOutputDomainContainment(void* priv, const pl_hook_params* params)
{
  auto* const state = static_cast<ContainmentState*>(priv);
  if (!state || !state->enabled || !state->sdrOutputDomain || !params || !params->sh ||
      params->stage != PL_HOOK_OUTPUT || params->repr.sys != PL_COLOR_SYSTEM_RGB ||
      params->color.primaries != PL_COLOR_PRIM_BT_709 ||
      params->color.transfer != PL_COLOR_TRC_LINEAR || params->components < 3)
    return FailedHdr10ContainmentHook();

  // OUTPUT is after libplacebo's tone and gamut mapping. Every tone curve targets SDR white, but
  // its output is not proven to stay at or below it (Reinhard overshoots by about 0.1%), so
  // constrain the result to the domain the SDR encoder represents. Non-finite intermediates get
  // the magenta fault sentinel, never ordinary black or white.
  constexpr const char* body =
      "if (any(isnan(color.rgb)) || any(isinf(color.rgb))) {\n"
      "  color.rgb = vec3(1.0, 0.0, 1.0);\n"
      "} else {\n"
      "  color.rgb = clamp(color.rgb, vec3(0.0), vec3(1.0));\n"
      "}";
  pl_custom_shader shader{};
  shader.description = "Kodi qualified linear BT.709 SDR output domain";
  shader.body = body;
  shader.input = PL_SHADER_SIG_COLOR;
  shader.output = PL_SHADER_SIG_COLOR;
  SizeOutputStageShader(*params, shader);
  if (!pl_shader_custom(params->sh, &shader))
    return FailedHdr10ContainmentHook();

  state->appliedStages |= static_cast<uint32_t>(PL_HOOK_OUTPUT);
  pl_hook_res result{};
  result.output = PL_HOOK_SIG_COLOR;
  result.sh = params->sh;
  result.repr = params->repr;
  result.color = params->color;
  result.components = params->components;
  result.rect = params->rect;
  return result;
}

pl_hook_res ApplyHdr10Containment(void* priv, const pl_hook_params* params)
{
  auto* const state = static_cast<ContainmentState*>(priv);
  if (!state || !state->enabled || !params || !params->sh)
    return FailedHdr10ContainmentHook();

  const char* body = nullptr;
  switch (params->stage)
  {
    case PL_HOOK_RGB:
      // This is deliberately before libplacebo's ST.2084 inverse transfer.
      body = "color.rgb = clamp(color.rgb, vec3(0.0), vec3(1.0));";
      break;
    case PL_HOOK_OUTPUT:
      // The render target is linear BT.2020 with the fixed Kodi working unit
      // 1.0 = 203 nits. This final explicit producer bound accounts for any
      // later color-map operation before the target is published.
      body = "color.rgb = clamp(color.rgb, vec3(0.0), vec3(10000.0 / 203.0));";
      break;
    default:
      return FailedHdr10ContainmentHook();
  }

  pl_custom_shader shader{};
  shader.description = "Kodi qualified HDR10 producer containment";
  shader.body = body;
  shader.input = PL_SHADER_SIG_COLOR;
  shader.output = PL_SHADER_SIG_COLOR;
  // RGB is resizable, but returning a COLOR result still replaces the
  // renderer's image dimensions with the shader's dimensions. Preserve the
  // current RGB stage extent when the incoming shader has no fixed size.
  SizeOutputStageShader(*params, shader);
  if (!pl_shader_custom(params->sh, &shader))
    return FailedHdr10ContainmentHook();

  state->appliedStages |= static_cast<uint32_t>(params->stage);
  pl_hook_res result{};
  result.output = PL_HOOK_SIG_COLOR;
  result.sh = params->sh;
  result.repr = params->repr;
  result.color = params->color;
  result.components = params->components;
  result.rect = params->rect;
  return result;
}

void ResetSdrToPqReferenceWhite(void* priv)
{
  auto* const state = static_cast<ReferenceWhiteState*>(priv);
  if (state)
    state->applied = false;
}

pl_hook_res ApplySdrToPqReferenceWhite(void* priv, const pl_hook_params* params)
{
  auto* const state = static_cast<ReferenceWhiteState*>(priv);
  if (!state || !params || !params->sh || params->stage != PL_HOOK_OUTPUT ||
      !std::isfinite(state->scale) || state->scale <= 0.0F ||
      !std::isfinite(state->maximumLinearComponent) || state->maximumLinearComponent <= 0.0F ||
      state->shaderBody.empty())
  {
    pl_hook_res result{};
    result.failed = true;
    return result;
  }

  pl_custom_shader shader{};
  shader.description = "Kodi qualified SDR reference-white placement in linear PQ output";
  shader.body = state->shaderBody.c_str();
  shader.input = PL_SHADER_SIG_COLOR;
  shader.output = PL_SHADER_SIG_COLOR;
  SizeOutputStageShader(*params, shader);
  if (!pl_shader_custom(params->sh, &shader))
  {
    pl_hook_res result{};
    result.failed = true;
    return result;
  }

  state->applied = true;
  pl_hook_res result{};
  result.output = PL_HOOK_SIG_COLOR;
  result.sh = params->sh;
  result.repr = params->repr;
  result.color = params->color;
  result.components = params->components;
  result.rect = params->rect;
  return result;
}

bool GlslFloatLiteral(float value, std::string& literal)
{
  std::array<char, 64> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                    std::chars_format::general,
                                    std::numeric_limits<float>::max_digits10);
  if (result.ec != std::errc{})
    return false;
  literal.assign(buffer.data(), result.ptr);
  if (literal.find_first_of(".eE") == std::string::npos)
    literal += ".0";
  return true;
}

constexpr uint64_t LINEAR_COMPOSITION_HOOK_SIGNATURE = UINT64_C(0x4b4f444947334c31);
using LinearCompositionState = LibplaceboPreparedRenderParams::LinearCompositionState;

bool ResolveEncodedCompositionOutputColor(const KODI::VIDEO::VideoOutputColorState& output,
                                         pl_color_space& color) noexcept
{
  using namespace KODI::VIDEO;
  color = {};
  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (output.mode != VideoOutputMode::SDR || !IsVideoColorOutputStateValid(output))
        return false;
      color.primaries = PL_COLOR_PRIM_BT_709;
      color.transfer = PL_COLOR_TRC_BT_1886;
      color.hdr.max_luma = PL_COLOR_SDR_WHITE;
      color.hdr.min_luma = PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST;
      return true;
    case OutputEncoding::PQ_BT2020:
    {
      if (output.mode != VideoOutputMode::HDR_PQ || !IsVideoColorOutputStateValid(output) ||
          !output.renderTarget.peakLuminanceNits ||
          !std::isfinite(*output.renderTarget.peakLuminanceNits) ||
          *output.renderTarget.peakLuminanceNits <= 0.0F ||
          (output.renderTarget.minimumLuminanceNits &&
           (!std::isfinite(*output.renderTarget.minimumLuminanceNits) ||
            *output.renderTarget.minimumLuminanceNits < 0.0F ||
            *output.renderTarget.minimumLuminanceNits >
                *output.renderTarget.peakLuminanceNits)))
        return false;
      color.primaries = PL_COLOR_PRIM_BT_2020;
      color.transfer = PL_COLOR_TRC_PQ;
      color.hdr.min_luma = output.renderTarget.minimumLuminanceNits &&
                                   *output.renderTarget.minimumLuminanceNits > 0.0F
                               ? *output.renderTarget.minimumLuminanceNits
                               : PL_COLOR_HDR_BLACK;
      color.hdr.max_luma = *output.renderTarget.peakLuminanceNits;
      return true;
    }
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return false;
  }
  return false;
}

// The desired display encoding selects the working gamut and luminance policy.
// It does not identify the transfer stored in the composited offscreen image.
bool IsCompositionDestinationTransferValid(const LibplaceboLinearCompositionRequest& request,
                                           const pl_color_space& encodedColor) noexcept
{
  if (request.destinationTransfer == PL_COLOR_TRC_LINEAR)
    return request.targetFormat == LibplaceboRenderTargetFormat::FLOAT_RGBA_16;
  return request.destinationTransfer == encodedColor.transfer &&
         (encodedColor.transfer == PL_COLOR_TRC_PQ ||
          encodedColor.transfer == PL_COLOR_TRC_BT_1886);
}

bool IsRgba16FloatTexture(pl_tex texture, bool sampleable)
{
  if (!texture || !texture->params.format || texture->params.w <= 0 ||
      texture->params.h <= 0 || texture->params.d != 0)
    return false;
  const auto& params = texture->params;
  const auto& format = *params.format;
  return format.type == PL_FMT_FLOAT && format.num_components == 4 &&
         format.num_planes == 0 &&
         std::all_of(std::begin(format.component_depth), std::end(format.component_depth),
                     [](int depth) { return depth == 16; }) &&
         (sampleable ? params.sampleable && texture->sampler_type == PL_SAMPLER_NORMAL
                     : params.renderable);
}

void ResetLinearComposition(void* priv)
{
  if (auto* state = static_cast<LinearCompositionState*>(priv))
    state->status = LibplaceboCompositionHookStatus::NOT_INVOKED;
}

pl_hook_res ApplyLinearComposition(void* priv, const pl_hook_params* params)
{
  auto* const state = static_cast<LinearCompositionState*>(priv);
  if (!state)
    return FailedHdr10ContainmentHook();
  const bool firstInvocation = state->status == LibplaceboCompositionHookStatus::NOT_INVOKED;
  // Fail closed on duplicate invocation or failure, until the renderer resets the hook.
  state->status = LibplaceboCompositionHookStatus::FAILED;
  if (!firstInvocation || !params || !params->sh || params->gpu != state->request.gpu ||
      params->stage != PL_HOOK_OUTPUT || params->repr.sys != PL_COLOR_SYSTEM_RGB ||
      params->repr.levels != PL_COLOR_LEVELS_FULL ||
      params->color.primaries != state->encodedOutputColor.primaries ||
      params->color.transfer != PL_COLOR_TRC_LINEAR || params->components != 3 ||
      !IsCompositionDestinationTransferValid(state->request, state->encodedOutputColor) ||
      !IsLibplaceboRenderTargetTextureCompatible(state->request.targetFormat,
                                                 state->request.targetTexture) ||
      !IsLibplaceboRenderTargetFormatSupportedForOutput(state->request.targetFormat,
                                                        state->encodedOutputColor.transfer ==
                                                                PL_COLOR_TRC_PQ
                                                            ? KODI::VIDEO::OutputEncoding::PQ_BT2020
                                                            : KODI::VIDEO::OutputEncoding::SDR_BT709) ||
      (state->containment &&
       state->containment->appliedStages != state->containment->requiredStages) ||
      (state->referenceWhite && !state->referenceWhite->applied))
    return FailedHdr10ContainmentHook();

  const int canvasWidth = state->request.targetTexture->params.w;
  const int canvasHeight = state->request.targetTexture->params.h;
  const auto rectangle = state->request.videoRectangle.value_or(KODI::VIDEO::TargetPixelBounds{
      0, 0, static_cast<uint32_t>(canvasWidth), static_cast<uint32_t>(canvasHeight)});
  const int width = static_cast<int>(rectangle.right - rectangle.left);
  const int height = static_cast<int>(rectangle.bottom - rectangle.top);
  if (params->dst_rect.x0 != static_cast<int>(rectangle.left) ||
      params->dst_rect.y0 != static_cast<int>(rectangle.top) ||
      params->dst_rect.x1 != static_cast<int>(rectangle.right) ||
      params->dst_rect.y1 != static_cast<int>(rectangle.bottom))
    return FailedHdr10ContainmentHook();
  int shaderWidth{}, shaderHeight{};
  const bool sized = pl_shader_output_size(params->sh, &shaderWidth, &shaderHeight);
  if ((sized && (shaderWidth != width || shaderHeight != height)) ||
      (!sized && (pl_rect_w(params->rect) != width || pl_rect_h(params->rect) != height)))
    return FailedHdr10ContainmentHook();

  const auto uvFormat = pl_find_vertex_fmt(params->gpu, PL_FMT_FLOAT, 2);
  if (!uvFormat)
    return FailedHdr10ContainmentHook();
  const float left = static_cast<float>(rectangle.left) / canvasWidth;
  const float right = static_cast<float>(rectangle.right) / canvasWidth;
  float top = static_cast<float>(rectangle.top) / canvasHeight;
  float bottom = static_cast<float>(rectangle.bottom) / canvasHeight;
  if (state->request.rowOrder == LibplaceboGuiRowOrder::REVERSE_DESTINATION)
  {
    top = 1.0F - top;
    bottom = 1.0F - bottom;
  }
  const float uv[4][2]{{left, top}, {right, top}, {left, bottom}, {right, bottom}};
  pl_shader_va coordinates{};
  coordinates.attr.name = "kodiG3GuiUv";
  coordinates.attr.fmt = uvFormat;
  for (int i = 0; i < 4; ++i)
    coordinates.data[i] = uv[i];

  pl_shader_desc descriptor{};
  descriptor.desc.name = "kodiG3Gui";
  descriptor.desc.type = PL_DESC_SAMPLED_TEX;
  descriptor.binding.object = state->request.guiTexture;
  descriptor.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
  descriptor.binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
  pl_shader_var whiteScale{};
  whiteScale.var = pl_var_float("kodiG3WhiteScale");
  whiteScale.data = &state->guiWhiteScale;
  whiteScale.dynamic = true;

  // Keep the blend in the target's linear working primaries. PQ composition converts the GUI
  // from BT.709 to BT.2020 and scales its diffuse white; SDR is already BT.709 at SDR white.
  // The destination transfer is applied after this blend, in the same output shader.
  constexpr const char* pqBody =
      "vec4 gui = textureLod(kodiG3Gui, kodiG3GuiUv, 0.0);\n"
      "vec3 mapped = vec3(dot(vec3(0.6274040,0.3292820,0.0433136),gui.rgb),\n"
      "                   dot(vec3(0.0690970,0.9195400,0.0113620),gui.rgb),\n"
      "                   dot(vec3(0.0163916,0.0880132,0.8955950),gui.rgb)) "
      "* kodiG3WhiteScale;\n"
      "color.rgb = mapped + color.rgb * (1.0 - gui.a);\n"
      "color.a = 1.0;";
  constexpr const char* sdrBody =
      "vec4 gui = textureLod(kodiG3Gui, kodiG3GuiUv, 0.0);\n"
      "color.rgb = gui.rgb + color.rgb * (1.0 - gui.a);\n"
      "color.a = 1.0;";
  const bool pq = state->encodedOutputColor.transfer == PL_COLOR_TRC_PQ;
  const bool legacyAppearance =
      state->request.destinationTransfer == PL_COLOR_TRC_LINEAR &&
      Vulkan::GetVulkanGuiLegacyAppearance();
  std::string shaderBody = pq ? pqBody : sdrBody;
  if (legacyAppearance)
  {
    const std::string sample = "vec4 gui = textureLod(kodiG3Gui, kodiG3GuiUv, 0.0);\n";
    if (shaderBody.compare(0, sample.size(), sample) != 0)
      return FailedHdr10ContainmentHook();
    const std::string transform =
        "if (!(gui.a > 0.0) || gui.a > 1.0)\n"
        "  gui = vec4(0.0);\n"
        "else\n"
        "{\n"
        "  float kodiAlpha = gui.a;\n"
        "  vec3 kodiStraight = gui.rgb / kodiAlpha;\n"
        "  vec3 kodiLinear = clamp(kodiStraight, vec3(0.0), vec3(1.0));\n"
        "  vec3 kodiEncoded = clamp(pow(kodiLinear / vec3(0.870310545), vec3(1.0 / 2.4)) - "
        "vec3(0.0595848374), vec3(0.0), vec3(1.0));\n"
        "  vec3 kodiTransformed = pow(kodiEncoded, vec3(2.2));\n"
        "  kodiTransformed = mix(kodiTransformed, vec3(1.0), step(vec3(1.0), kodiStraight));\n"
        "  gui.rgb = kodiTransformed * kodiAlpha;\n"
        "}\n";
    shaderBody.insert(sample.size(), transform);
  }
  pl_custom_shader shader{};
  shader.description = legacyAppearance
                           ? "Kodi G3 legacy appearance retained GUI source over"
                           : "Kodi G3 linear retained GUI source over";
  shader.body = shaderBody.c_str();
  shader.input = PL_SHADER_SIG_COLOR;
  shader.output = PL_SHADER_SIG_COLOR;
  shader.descriptors = &descriptor;
  shader.num_descriptors = 1;
  shader.variables = &whiteScale;
  shader.num_variables = 1;
  shader.vertex_attribs = &coordinates;
  shader.num_vertex_attribs = 1;
  if (!sized)
  {
    shader.output_w = width;
    shader.output_h = height;
  }
  if (!pl_shader_custom(params->sh, &shader))
    return FailedHdr10ContainmentHook();

  // Both physical storages of the logical PQ output bound the same signal interval. Native
  // linear HDR then stores it as absolute linear BT.2020 normalised to the PQ peak
  // (1.0 = 10000 cd/m2), matching its ext_linear description with max_lum = 10000.
  const bool linearHdrDestination =
      pq && state->request.destinationTransfer == PL_COLOR_TRC_LINEAR;
  if (state->request.destinationTransfer == PL_COLOR_TRC_PQ || linearHdrDestination)
  {
    pl_custom_shader bound{};
    bound.description = linearHdrDestination ? "Kodi G3 final linear HDR signal"
                                             : "Kodi G3 final PQ signal interval";
    bound.input = PL_SHADER_SIG_COLOR;
    bound.output = PL_SHADER_SIG_COLOR;
    bound.body = linearHdrDestination ?
      "const float kodiJoinedPqMax = 10000.0 / 203.0;\n"
      "if (any(isnan(color.rgb)) || any(isinf(color.rgb)))\n"
      "  color.rgb = vec3(kodiJoinedPqMax, 0.0, kodiJoinedPqMax);\n"
      "else color.rgb = clamp(color.rgb, vec3(0.0), vec3(kodiJoinedPqMax));\n"
      "color.rgb *= 203.0 / 10000.0;\n" :
      "const float kodiJoinedPqMax = 10000.0 / 203.0;\n"
      "if (any(isnan(color.rgb)) || any(isinf(color.rgb)))\n"
      "  color.rgb = vec3(kodiJoinedPqMax, 0.0, kodiJoinedPqMax);\n"
      "else color.rgb = clamp(color.rgb, vec3(0.0), vec3(kodiJoinedPqMax));\n";
    if (!pl_shader_custom(params->sh, &bound))
      return FailedHdr10ContainmentHook();
  }

  // This is the single output transfer for the fused frame. libplacebo's colorspace helper
  // supplies its canonical BT.1886 or ST.2084 delinearization using the exact output luminance
  // facts sealed in encodedOutputColor.
  if (state->request.destinationTransfer != PL_COLOR_TRC_LINEAR)
    pl_shader_delinearize(params->sh, &state->encodedOutputColor);

  state->status = LibplaceboCompositionHookStatus::APPLIED;
  if (legacyAppearance)
    Vulkan::LogVulkanGuiLegacyAppearanceActivation(
        Vulkan::VulkanGuiLegacyAppearanceRoute::JOINED_COMPOSITION);
  pl_hook_res result{};
  result.output = PL_HOOK_SIG_COLOR;
  result.sh = params->sh;
  result.repr = params->repr;
  result.color = state->request.destinationTransfer == PL_COLOR_TRC_LINEAR
                     ? params->color : state->encodedOutputColor;
  result.components = params->components;
  result.rect = params->rect;
  return result;
}

bool IsOnlyHdr10ContainmentHook(const pl_render_params& params)
{
  // The sampler-family proof covers only this exact, exclusive hook set.
  return params.num_hooks == 1 &&
         CLibplaceboRenderParamsBuilder::FindHdr10ContainmentHook(params) != nullptr;
}

bool IsOnlySdrToPqReferenceWhiteHook(const pl_render_params& params)
{
  if (params.num_hooks != 1 || !params.hooks || !params.hooks[0])
    return false;
  const auto* const hook = params.hooks[0];
  return hook->signature == SDR_TO_PQ_REFERENCE_WHITE_HOOK_SIGNATURE &&
         hook->stages == SDR_TO_PQ_REFERENCE_WHITE_REQUIRED_STAGES &&
         hook->input == PL_HOOK_SIG_COLOR && hook->hook == ApplySdrToPqReferenceWhite &&
         hook->reset == ResetSdrToPqReferenceWhite && hook->priv != nullptr;
}

bool IsPqLinearCompositionOutput(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  const bool operationHasAdditionalProcessing =
      request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::NONE ||
      request.processing.toneMap != ToneMapMode::NONE ||
      request.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
      request.processing.colorMap.mode != VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  return operationHasAdditionalProcessing &&
         request.execution == ColorExecutionDisposition::QUALIFIED &&
         request.disposition == PolicyDisposition::SUPPORTED &&
         request.safeFallbackExecution == SafeFallbackExecution::NONE &&
         request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
         request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
         request.desiredOutput.renderTarget.mode ==
             VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT &&
         IsVideoColorProcessingStateValid(request.processing) &&
         IsVideoColorOutputStateValid(request.desiredOutput);
}

// A qualified tone map to SDR rendered into the linear BT.709 composition target. Both qualified
// shapes produce the same output domain: exact execution and a qualified-processing safe fallback.
bool IsSdrToneMappedLinearCompositionOutput(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  const bool qualifiedProcessing =
      (request.execution == ColorExecutionDisposition::QUALIFIED &&
       request.disposition == PolicyDisposition::SUPPORTED &&
       request.safeFallbackExecution == SafeFallbackExecution::NONE) ||
      (request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
       request.disposition == PolicyDisposition::SAFE_FALLBACK &&
       request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING);
  return qualifiedProcessing && request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         (request.processing.toneMap == ToneMapMode::HDR_TO_SDR ||
          request.processing.toneMap == ToneMapMode::HLG_TO_SDR) &&
         request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
         request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
         request.desiredOutput.mode == VideoOutputMode::SDR &&
         request.desiredOutput.renderTarget.mode ==
             VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT &&
         IsVideoColorProcessingStateValid(request.processing) &&
         IsVideoColorOutputStateValid(request.desiredOutput);
}

bool IsHdr10ContainmentRequestImpl(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const RendererFieldRealizationIdentity& fieldRealization) noexcept
{
  using namespace KODI::VIDEO;
  const bool softwareLsbTenInSixteen =
      request.source.layout.kind == VideoSourceLayoutKind::SOFTWARE_PLANES &&
      request.source.layout.packing.bitShift == 0 &&
      request.source.layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
  const bool exactHardwareP010 =
      IsExactHardwareTenInSixteenP010Import(request.source, request.importedLayout);
  return request.IsGenerationQualified() && request.source.IsStructurallyValid() &&
         request.source.classification == VideoSourceClassification::HDR10 &&
         !request.source.dolbyVision && !request.source.HasUsableDynamicMetadata() &&
         request.source.layout.pixelStructure.organization == VideoSourcePixelOrganization::YUV &&
         request.source.encoding.matrix == AVCOL_SPC_BT2020_NCL &&
         request.source.encoding.primaries == AVCOL_PRI_BT2020 &&
         request.source.encoding.transfer == AVCOL_TRC_SMPTE2084 &&
         request.source.layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT &&
         request.source.layout.sampleDepth == 10 && request.source.layout.storageDepth == 16 &&
         request.source.layout.packing.IsStructurallyValid() &&
         request.source.layout.packing.sampleDepth == request.source.layout.sampleDepth &&
         request.source.layout.packing.storageDepth == request.source.layout.storageDepth &&
         (softwareLsbTenInSixteen || exactHardwareP010) &&
         (request.source.encoding.range == VideoColorRange::LIMITED ||
          request.source.encoding.range == VideoColorRange::FULL) &&
         request.execution == ColorExecutionDisposition::QUALIFIED &&
         request.disposition == PolicyDisposition::SUPPORTED &&
         request.safeFallbackExecution == SafeFallbackExecution::NONE &&
         request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
         request.processing.toneMap == ToneMapMode::NONE &&
         request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
         request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
         request.processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
         request.processing.colorMap.toneMapParameter == 1.0 &&
         IsVideoColorPeakDetectionQualified(request) &&
         request.processing.fallback.mode == VideoColorFallbackMode::NONE &&
         request.processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE &&
         request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
         request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
         request.desiredOutput.renderTarget.mode ==
             VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT &&
         request.scanMode == SourceScanMode::PROGRESSIVE && fieldRealization.IsValid() &&
         fieldRealization.field == RendererFieldSelection::FULL &&
         fieldRealization.pass == RendererFieldPass::FRAME;
}

uint64_t Hdr10ContainmentQualificationIdentity()
{
  uint64_t hash = UINT64_C(14695981039346656037);
  for (const uint32_t value : {static_cast<uint32_t>(PL_API_VER),
                               HDR10_CONTAINMENT_REQUIRED_STAGES,
                               static_cast<uint32_t>(HDR10_CONTAINMENT_HOOK_SIGNATURE),
                               static_cast<uint32_t>(HDR10_CONTAINMENT_HOOK_SIGNATURE >> 32),
                               203U, 10000U})
  {
    for (unsigned int shift = 0; shift < 32; shift += 8)
    {
      hash ^= static_cast<uint8_t>(value >> shift);
      hash *= UINT64_C(1099511628211);
    }
  }
  return hash == 0 ? 1 : hash;
}

uint64_t PqOutputDomainQualificationIdentity()
{
  uint64_t hash = UINT64_C(14695981039346656037);
  for (const uint32_t value : {static_cast<uint32_t>(PL_API_VER),
                               PQ_OUTPUT_DOMAIN_REQUIRED_STAGES,
                               static_cast<uint32_t>(PQ_OUTPUT_DOMAIN_HOOK_SIGNATURE),
                               static_cast<uint32_t>(PQ_OUTPUT_DOMAIN_HOOK_SIGNATURE >> 32),
                               203U, 10000U})
  {
    for (unsigned int shift = 0; shift < 32; shift += 8)
    {
      hash ^= static_cast<uint8_t>(value >> shift);
      hash *= UINT64_C(1099511628211);
    }
  }
  return hash == 0 ? 1 : hash;
}

uint64_t SdrOutputDomainQualificationIdentity()
{
  uint64_t hash = UINT64_C(14695981039346656037);
  for (const uint32_t value : {static_cast<uint32_t>(PL_API_VER),
                               PQ_OUTPUT_DOMAIN_REQUIRED_STAGES,
                               static_cast<uint32_t>(SDR_OUTPUT_DOMAIN_HOOK_SIGNATURE),
                               static_cast<uint32_t>(SDR_OUTPUT_DOMAIN_HOOK_SIGNATURE >> 32),
                               203U, 1U})
  {
    for (unsigned int shift = 0; shift < 32; shift += 8)
    {
      hash ^= static_cast<uint8_t>(value >> shift);
      hash *= UINT64_C(1099511628211);
    }
  }
  return hash == 0 ? 1 : hash;
}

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

// Kodi's qualified scaler presets. Every entry is a separable (non-polar)
// libplacebo built-in filter, so its reconstruction gain is the generated
// one-axis weight sum squared, exactly as for the original lanczos default.
constexpr std::array<KODI::VIDEO::VideoScalerPreset, 6> QUALIFIED_SCALER_PRESETS{
    KODI::VIDEO::VideoScalerPreset::DEFAULT,   KODI::VIDEO::VideoScalerPreset::BILINEAR,
    KODI::VIDEO::VideoScalerPreset::MITCHELL,  KODI::VIDEO::VideoScalerPreset::CATMULL_ROM,
    KODI::VIDEO::VideoScalerPreset::SPLINE36,  KODI::VIDEO::VideoScalerPreset::LANCZOS};

const pl_filter_config* ScalerPresetFilter(KODI::VIDEO::VideoScalerPreset preset) noexcept
{
  switch (preset)
  {
    case KODI::VIDEO::VideoScalerPreset::DEFAULT:
    case KODI::VIDEO::VideoScalerPreset::LANCZOS:
      return &pl_filter_lanczos;
    case KODI::VIDEO::VideoScalerPreset::BILINEAR:
      return &pl_filter_bilinear;
    case KODI::VIDEO::VideoScalerPreset::MITCHELL:
      return &pl_filter_mitchell;
    case KODI::VIDEO::VideoScalerPreset::CATMULL_ROM:
      return &pl_filter_catmull_rom;
    case KODI::VIDEO::VideoScalerPreset::SPLINE36:
      return &pl_filter_spline36;
  }
  return nullptr;
}

// Exact identity of the upscaler against the qualified preset table. DEFAULT
// and LANCZOS share a filter, so the first match (DEFAULT) names it.
std::optional<std::size_t> QualifiedScalerPresetIndex(const pl_filter_config* upscaler) noexcept
{
  if (upscaler == nullptr)
    return std::nullopt;
  for (std::size_t index = 0; index < QUALIFIED_SCALER_PRESETS.size(); ++index)
  {
    const auto* const filter = ScalerPresetFilter(QUALIFIED_SCALER_PRESETS[index]);
    if (filter != nullptr && pl_filter_config_eq(upscaler, filter))
      return index;
  }
  return std::nullopt;
}

KODI::VIDEO::VideoReconstructionGainQualification GenerateSamplerFamilyEvidence(
    const pl_filter_config& config)
{
  // This is libplacebo execution evidence, generated from the same public
  // filter API and the exact built-in configuration handed to pl_render_image.
  constexpr int lutEntries = 256;
  constexpr int rowAlignment = 4;
  pl_filter_params filterParams{};
  filterParams.config = config;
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

  // Every built-in filter is normalised to unit DC gain, so the absolute
  // weight sum is at least 1. A convex kernel (bilinear) sums to 1 up to float
  // rounding; floor it at the exact bound rather than rejecting it.
  if (!std::isfinite(maximumOneAxisGain) || maximumOneAxisGain < 1.0 - 1e-6)
    return {};
  maximumOneAxisGain = std::max(maximumOneAxisGain, 1.0);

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

// Kodi's debanding presets: libplacebo's debanding with grain forced to zero (see
// SamplerFamilyConfigurationFailure). OFF builds nothing.
std::unique_ptr<pl_deband_params> MakeDebandParams(KODI::VIDEO::VideoDebandPreset preset)
{
  using KODI::VIDEO::VideoDebandPreset;
  if (preset == VideoDebandPreset::OFF || !KODI::VIDEO::IsVideoDebandPresetValid(preset))
    return {};
  auto deband = std::make_unique<pl_deband_params>(pl_deband_default_params);
  deband->grain = 0.0F;
  switch (preset)
  {
    case VideoDebandPreset::LOW:
      deband->iterations = 1;
      deband->threshold = 3.0F;
      deband->radius = 16.0F;
      break;
    case VideoDebandPreset::MEDIUM:
      deband->iterations = 2;
      deband->threshold = 4.0F;
      deband->radius = 16.0F;
      break;
    case VideoDebandPreset::HIGH:
      deband->iterations = 4;
      deband->threshold = 6.0F;
      deband->radius = 20.0F;
      break;
    case VideoDebandPreset::OFF:
      break;
  }
  return deband;
}

KODI::VIDEO::LIBPLACEBO::LibplaceboSamplerFamilyFailure
SamplerFamilyConfigurationFailure(const pl_render_params& params)
{
  using Failure = KODI::VIDEO::LIBPLACEBO::LibplaceboSamplerFamilyFailure;
  if (!QualifiedScalerPresetIndex(params.upscaler))
    return Failure::UPSCALER_CONFIGURATION;
  if (params.downscaler == nullptr || !pl_filter_config_eq(params.downscaler, &pl_filter_hermite))
    return Failure::DOWNSCALER_CONFIGURATION;
  // Chroma follows the main upscaler (NULL means "same as upscaler"). The
  // one-to-one family gain is derived from that single filter on both axes.
  if (params.plane_upscaler != nullptr &&
      !pl_filter_config_eq(params.plane_upscaler, params.upscaler))
    return Failure::PLANE_UPSCALER_CONFIGURATION;
  if (params.plane_downscaler != nullptr &&
      !pl_filter_config_eq(params.plane_downscaler, &pl_filter_hermite))
    return Failure::PLANE_DOWNSCALER_CONFIGURATION;
  if (params.antiringing_strength != pl_render_default_params.antiringing_strength)
    return Failure::ANTIRINGING_CONFIGURATION;
  // Grain-free debanding outputs a weighted average of real source samples, so the one-to-one
  // envelope bound still holds; grain adds noise that could leave it.
  if (params.deband_params != nullptr && params.deband_params->grain != 0.0F)
    return Failure::DEBANDING_ENABLED;
  if (params.sigmoid_params != pl_render_default_params.sigmoid_params)
    return Failure::SIGMOID_CONFIGURATION;
  if (params.peak_detect_params != nullptr)
    return Failure::PEAK_DETECTION_ENABLED;
  // Bob is the only field operation with a qualified envelope contract. Any
  // other algorithm (BWDIF, YADIF, weave) or configuration stays unqualified.
  if (params.deinterlace_params != nullptr &&
      (params.deinterlace_params->algo != PL_DEINTERLACE_BOB ||
       params.deinterlace_params->skip_spatial_check))
    return Failure::DEINTERLACE_ENABLED;
  if (params.distort_params != nullptr)
    return Failure::DISTORTION_ENABLED;
  if ((params.num_hooks != 0 || params.hooks != nullptr) &&
      !IsOnlyHdr10ContainmentHook(params) && !IsOnlySdrToPqReferenceWhiteHook(params) &&
      !(params.num_hooks == 1 && params.hooks && params.hooks[0] &&
        params.hooks[0]->signature == PQ_OUTPUT_DOMAIN_HOOK_SIGNATURE &&
        params.hooks[0]->stages == PQ_OUTPUT_DOMAIN_REQUIRED_STAGES &&
        params.hooks[0]->input == PL_HOOK_SIG_COLOR &&
        params.hooks[0]->hook == ApplyPqOutputDomainContainment &&
        params.hooks[0]->reset == ResetPqOutputDomainContainment &&
        params.hooks[0]->priv != nullptr) &&
      !(params.num_hooks == 1 && params.hooks && params.hooks[0] &&
        params.hooks[0]->signature == SDR_OUTPUT_DOMAIN_HOOK_SIGNATURE &&
        params.hooks[0]->stages == PQ_OUTPUT_DOMAIN_REQUIRED_STAGES &&
        params.hooks[0]->input == PL_HOOK_SIG_COLOR &&
        params.hooks[0]->hook == ApplySdrOutputDomainContainment &&
        params.hooks[0]->reset == ResetPqOutputDomainContainment &&
        params.hooks[0]->priv != nullptr))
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

bool CLibplaceboRenderParamsBuilder::CanUseHdr10Containment(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization) const noexcept
{
  return IsHdr10ContainmentRequestImpl(request, fieldRealization);
}

bool CLibplaceboRenderParamsBuilder::HasLinearCompositionHook(
    const pl_render_params& params) noexcept
{
  if (params.num_hooks <= 0 || !params.hooks)
    return false;
  for (int i = 0; i < params.num_hooks; ++i)
    if (params.hooks[i] && params.hooks[i]->signature == LINEAR_COMPOSITION_HOOK_SIGNATURE)
      return true;
  return false;
}

const pl_hook* CLibplaceboRenderParamsBuilder::FindHdr10ContainmentHook(
    const pl_render_params& params) noexcept
{
  if (params.num_hooks <= 0 || !params.hooks)
    return nullptr;

  const pl_hook* found = nullptr;
  for (int index = 0; index < params.num_hooks; ++index)
  {
    const auto* const hook = params.hooks[index];
    if (!hook)
      return nullptr;
    if (hook->signature != HDR10_CONTAINMENT_HOOK_SIGNATURE)
      continue;

    // libplacebo disables all hooks sharing a failing signature. Never
    // accept an ambiguous identity, even if one entry has the right callback.
    if (found || hook->stages != HDR10_CONTAINMENT_REQUIRED_STAGES ||
        hook->input != PL_HOOK_SIG_COLOR || hook->hook != ApplyHdr10Containment ||
        hook->reset != ResetHdr10Containment || !hook->priv)
      return nullptr;
    found = hook;
  }
  return found;
}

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
    RendererFieldRealizationIdentity fieldRealization,
    bool enableHdr10Containment) const
{
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput))
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  if (enableHdr10Containment && !CanUseHdr10Containment(request, fieldRealization))
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  const bool enableSdrToPqReferenceWhite =
      request.processing.colorMap.mode == VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  if (enableSdrToPqReferenceWhite &&
      (enableHdr10Containment || !IsSdrToPqReferenceWhiteProcessingQualified(request)))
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
        case VideoToneMapMethod::SPLINE:
          if (request.processing.colorMap.toneMapParameter != 1.0)
            return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
          colorMap->tone_mapping_function = &pl_tone_map_spline;
          break;
        case VideoToneMapMethod::BT2390:
          if (request.processing.colorMap.toneMapParameter != 1.0)
            return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
          colorMap->tone_mapping_function = &pl_tone_map_bt2390;
          break;
        case VideoToneMapMethod::ACES:
          return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
        default:
          return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      }
      break;
    case VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE:
      if (!enableSdrToPqReferenceWhite)
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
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
  params.upscaler = ScalerPresetFilter(request.processing.reconstruction.scaler);
  if (params.upscaler == nullptr)
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  // Policy granted it in libplacebo's own units; the request validation above has checked its
  // range and that this route processes colour.
  std::unique_ptr<pl_color_adjustment> colorAdjustment;
  if (!request.processing.pictureAdjustment.IsNeutral())
  {
    colorAdjustment = std::make_unique<pl_color_adjustment>(pl_color_adjustment_neutral);
    colorAdjustment->brightness = request.processing.pictureAdjustment.brightness;
    colorAdjustment->contrast = request.processing.pictureAdjustment.contrast;
  }

  std::unique_ptr<LibplaceboPreparedRenderParams::ContainmentState> containmentState;
  std::unique_ptr<LibplaceboPreparedRenderParams::ReferenceWhiteState> referenceWhiteState;
  std::unique_ptr<pl_hook> containmentHook;
  std::unique_ptr<const pl_hook*[]> hookArray;
  if (enableHdr10Containment)
  {
    containmentState = std::make_unique<LibplaceboPreparedRenderParams::ContainmentState>();
    containmentState->enabled = true;
    containmentState->requiredStages = HDR10_CONTAINMENT_REQUIRED_STAGES;
    containmentHook = std::make_unique<pl_hook>();
    containmentHook->stages = static_cast<pl_hook_stage>(HDR10_CONTAINMENT_REQUIRED_STAGES);
    containmentHook->input = PL_HOOK_SIG_COLOR;
    containmentHook->priv = containmentState.get();
    containmentHook->reset = ResetHdr10Containment;
    containmentHook->hook = ApplyHdr10Containment;
    containmentHook->signature = HDR10_CONTAINMENT_HOOK_SIGNATURE;
    hookArray = std::make_unique<const pl_hook*[]>(1);
    hookArray[0] = containmentHook.get();
    params.hooks = hookArray.get();
    params.num_hooks = 1;
  }
  else if (enableSdrToPqReferenceWhite)
  {
    referenceWhiteState =
        std::make_unique<LibplaceboPreparedRenderParams::ReferenceWhiteState>();
    constexpr float nitsPerWorkingUnit = HdrLinearWorkingScale::NITS_PER_UNIT;
    static_assert(nitsPerWorkingUnit == 203.0F,
                  "SDR reference-white placement is in Kodi's fixed 203-nit working units");
    referenceWhiteState->scale =
        request.outputProcessingIntent->guiReferenceWhiteNits / nitsPerWorkingUnit;
    referenceWhiteState->maximumLinearComponent =
        *request.desiredOutput.renderTarget.peakLuminanceNits / nitsPerWorkingUnit;
    std::string scaleLiteral;
    std::string maximumLiteral;
    if (!std::isfinite(referenceWhiteState->scale) || referenceWhiteState->scale <= 0.0F ||
        !std::isfinite(referenceWhiteState->maximumLinearComponent) ||
        referenceWhiteState->maximumLinearComponent <= 0.0F ||
        !GlslFloatLiteral(referenceWhiteState->scale, scaleLiteral) ||
        !GlslFloatLiteral(referenceWhiteState->maximumLinearComponent, maximumLiteral))
      return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
    referenceWhiteState->shaderBody =
        "color.rgb = clamp(color.rgb * " + scaleLiteral + ", vec3(0.0), vec3(" +
        maximumLiteral + "));";

    containmentHook = std::make_unique<pl_hook>();
    containmentHook->stages =
        static_cast<pl_hook_stage>(SDR_TO_PQ_REFERENCE_WHITE_REQUIRED_STAGES);
    containmentHook->input = PL_HOOK_SIG_COLOR;
    containmentHook->priv = referenceWhiteState.get();
    containmentHook->reset = ResetSdrToPqReferenceWhite;
    containmentHook->hook = ApplySdrToPqReferenceWhite;
    containmentHook->signature = SDR_TO_PQ_REFERENCE_WHITE_HOOK_SIGNATURE;
    hookArray = std::make_unique<const pl_hook*[]>(1);
    hookArray[0] = containmentHook.get();
    params.hooks = hookArray.get();
    params.num_hooks = 1;
  }
  else if (IsPqLinearCompositionOutput(request))
  {
    containmentState = std::make_unique<LibplaceboPreparedRenderParams::ContainmentState>();
    containmentState->enabled = true;
    containmentState->requiredStages = PQ_OUTPUT_DOMAIN_REQUIRED_STAGES;
    containmentHook = std::make_unique<pl_hook>();
    containmentHook->stages = static_cast<pl_hook_stage>(PQ_OUTPUT_DOMAIN_REQUIRED_STAGES);
    containmentHook->input = PL_HOOK_SIG_COLOR;
    containmentHook->priv = containmentState.get();
    containmentHook->reset = ResetPqOutputDomainContainment;
    containmentHook->hook = ApplyPqOutputDomainContainment;
    containmentHook->signature = PQ_OUTPUT_DOMAIN_HOOK_SIGNATURE;
    hookArray = std::make_unique<const pl_hook*[]>(1);
    hookArray[0] = containmentHook.get();
    params.hooks = hookArray.get();
    params.num_hooks = 1;
  }
  else if (IsSdrToneMappedLinearCompositionOutput(request))
  {
    containmentState = std::make_unique<LibplaceboPreparedRenderParams::ContainmentState>();
    containmentState->enabled = true;
    containmentState->requiredStages = PQ_OUTPUT_DOMAIN_REQUIRED_STAGES;
    containmentState->sdrOutputDomain = true;
    containmentHook = std::make_unique<pl_hook>();
    containmentHook->stages = static_cast<pl_hook_stage>(PQ_OUTPUT_DOMAIN_REQUIRED_STAGES);
    containmentHook->input = PL_HOOK_SIG_COLOR;
    containmentHook->priv = containmentState.get();
    containmentHook->reset = ResetPqOutputDomainContainment;
    containmentHook->hook = ApplySdrOutputDomainContainment;
    containmentHook->signature = SDR_OUTPUT_DOMAIN_HOOK_SIGNATURE;
    hookArray = std::make_unique<const pl_hook*[]>(1);
    hookArray[0] = containmentHook.get();
    params.hooks = hookArray.get();
    params.num_hooks = 1;
  }

  LibplaceboPreparedRenderParams prepared{
      std::move(colorMap), std::move(peakDetect), std::move(deinterlace),
      std::move(containmentState), std::move(referenceWhiteState),
      std::move(containmentHook), std::move(hookArray), params};
  if (colorAdjustment)
    prepared.AttachColorAdjustment(std::move(colorAdjustment));
  if (auto deband = MakeDebandParams(request.processing.reconstruction.deband))
    prepared.AttachDeband(std::move(deband));
  return {LibplaceboRenderParamsBuildStatus::SUCCESS, std::move(prepared)};
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildWithLinearComposition(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization,
    bool enableHdr10Containment,
    const LibplaceboLinearCompositionRequest& composition) const
{
  return BuildWithLinearCompositionImpl(request, fieldRealization, enableHdr10Containment,
                                        composition, nullptr);
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildWithLinearComposition(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    RendererFieldRealizationIdentity fieldRealization,
    const LibplaceboLinearCompositionRequest& composition) const
{
  using namespace KODI::VIDEO;
  // Keep DIRECT's authorized no-colour-map execution. The request copy supplies
  // only the exact composition destination and environment, not PROCESS policy.
  if (!authorization.IsGenerationQualified() ||
      authorization.execution != ColorExecutionDisposition::DIRECT ||
      authorization.source.classification != VideoSourceClassification::SDR ||
      authorization.desiredOutput.encoding != OutputEncoding::SDR_BT709)
    return {};
  return BuildWithLinearCompositionImpl(authorization.ToRenderRequest(), fieldRealization,
                                        false, composition, &authorization);
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildWithLinearCompositionImpl(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization,
    bool enableHdr10Containment,
    const LibplaceboLinearCompositionRequest& composition,
    const KODI::VIDEO::DirectVideoExecutionAuthorization* direct) const
{
  using namespace KODI::VIDEO;
  const auto reject = [] { return LibplaceboRenderParamsBuildResult{}; };
  const GuiCompositionColorDomain linear709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const bool pqOutput = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                        request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  const bool sdrOutput = request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                         request.desiredOutput.mode == VideoOutputMode::SDR;
  pl_color_space encodedOutputColor{};
  if ((!pqOutput && !sdrOutput) ||
      request.desiredOutput.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      !IsVideoColorOutputStateValid(request.desiredOutput) ||
      !ResolveEncodedCompositionOutputColor(request.desiredOutput, encodedOutputColor) ||
      !IsCompositionDestinationTransferValid(composition, encodedOutputColor) ||
      !IsLibplaceboRenderTargetTextureCompatible(composition.targetFormat,
                                                 composition.targetTexture) ||
      !IsLibplaceboRenderTargetFormatSupportedForOutput(composition.targetFormat,
                                                        request.desiredOutput.encoding) ||
      !request.outputEnvironment || !request.outputEnvironment->HasAuthoritativeGuiFacts() ||
      !request.outputEnvironment->IsValidForDisplay(request.displayGeneration) ||
      (pqOutput && request.outputEnvironment->guiReferenceWhiteProvenance ==
                       GuiReferenceWhiteProvenance::NONE) ||
      fieldRealization.field != RendererFieldSelection::FULL ||
      fieldRealization.pass != RendererFieldPass::FRAME ||
      request.scanMode != SourceScanMode::PROGRESSIVE ||
      !composition.gpu || composition.guiTexture == composition.targetTexture ||
      composition.guiDomain != linear709 ||
      composition.guiAlpha != GuiCompositeAlphaSemantics::Canonical() ||
      (composition.rowOrder != LibplaceboGuiRowOrder::MATCH_DESTINATION &&
       composition.rowOrder != LibplaceboGuiRowOrder::REVERSE_DESTINATION) ||
      !IsRgba16FloatTexture(composition.guiTexture, true) ||
      composition.guiTexture->params.w != composition.targetTexture->params.w ||
      composition.guiTexture->params.h != composition.targetTexture->params.h ||
      (composition.videoRectangle &&
       (!((sdrOutput && composition.destinationTransfer == PL_COLOR_TRC_LINEAR &&
           composition.targetFormat == LibplaceboRenderTargetFormat::FLOAT_RGBA_16) ||
          (pqOutput && composition.destinationTransfer == PL_COLOR_TRC_PQ &&
           composition.targetFormat == LibplaceboRenderTargetFormat::UNORM_A2B10G10R10) ||
          (pqOutput && composition.destinationTransfer == PL_COLOR_TRC_LINEAR &&
           composition.targetFormat == LibplaceboRenderTargetFormat::FLOAT_RGBA_16)) ||
        !IsLibplaceboPartialCanvasRectangleValid(*composition.videoRectangle,
            composition.targetTexture->params.w, composition.targetTexture->params.h))))
    return reject();
  float scale = 1.0F;
  if (pqOutput)
  {
    const float white = *request.outputEnvironment->guiReferenceWhiteNits;
    scale = HdrLinearWorkingScale::NitsToWorkingUnits(white);
    if (!std::isfinite(scale) || scale <= 0.0F ||
        static_cast<double>(white) > HDR10_PQ_OUTPUT_MAX_NITS ||
        (request.outputProcessingIntent &&
         request.outputProcessingIntent->guiReferenceWhiteNits != white))
      return reject();
  }

  auto result = direct ? BuildDirect(*direct, fieldRealization)
                       : Build(request, fieldRealization, enableHdr10Containment);
  if (!result.IsSuccess() || !result.prepared)
    return result;
  auto& prepared = *result.prepared;
  // Only append to the existing builder-owned hook set, after all video-specific
  // OUTPUT operations. Never grant the augmented set sampler-family evidence.
  const int count = prepared.m_params.num_hooks;
  if (count < 0 || count > 1 || (count == 1 && !prepared.m_containmentHook))
    return reject();
  prepared.m_linearComposition = std::make_unique<LinearCompositionState>(
      LinearCompositionState{composition, scale, encodedOutputColor,
                             prepared.m_containmentState.get(),
                             prepared.m_referenceWhiteState.get()});
  prepared.m_linearCompositionHook = std::make_unique<pl_hook>();
  auto& hook = *prepared.m_linearCompositionHook;
  hook.stages = PL_HOOK_OUTPUT;
  hook.input = PL_HOOK_SIG_COLOR;
  hook.priv = prepared.m_linearComposition.get();
  hook.reset = ResetLinearComposition;
  hook.hook = ApplyLinearComposition;
  hook.signature = LINEAR_COMPOSITION_HOOK_SIGNATURE;
  auto hooks = std::make_unique<const pl_hook*[]>(count + 1);
  if (count == 1)
    hooks[0] = prepared.m_containmentHook.get();
  hooks[count] = &hook;
  prepared.m_hookArray = std::move(hooks);
  prepared.m_params.hooks = prepared.m_hookArray.get();
  prepared.m_params.num_hooks = count + 1;
  return result;
}

KODI::VIDEO::VideoSignalContainmentQualification
LibplaceboPreparedRenderParams::Hdr10ContainmentEvidence() const noexcept
{
  if (!m_containmentState || !m_containmentState->enabled ||
      m_containmentState->requiredStages != HDR10_CONTAINMENT_REQUIRED_STAGES ||
      (m_containmentState->appliedStages & HDR10_CONTAINMENT_REQUIRED_STAGES) !=
          HDR10_CONTAINMENT_REQUIRED_STAGES ||
      !m_containmentState->execution.IsValid())
    return {};
  return {m_containmentState->execution,
          (m_containmentState->appliedStages & PL_HOOK_RGB) != 0,
          (m_containmentState->appliedStages & PL_HOOK_OUTPUT) != 0,
          KODI::VIDEO::HDR10_PQ_COMPONENT_MIN,
          KODI::VIDEO::HDR10_PQ_COMPONENT_MAX,
          0.0,
          static_cast<double>(KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
              static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS))),
          Hdr10ContainmentQualificationIdentity(),
          true};
}

KODI::VIDEO::VideoSignalContainmentQualification
LibplaceboPreparedRenderParams::OutputDomainContainmentEvidence() const noexcept
{
  if (!m_containmentState || !m_containmentState->enabled ||
      m_containmentState->requiredStages != PQ_OUTPUT_DOMAIN_REQUIRED_STAGES ||
      (m_containmentState->appliedStages & PQ_OUTPUT_DOMAIN_REQUIRED_STAGES) !=
          PQ_OUTPUT_DOMAIN_REQUIRED_STAGES ||
      !m_containmentState->execution.IsValid())
    return {};
  const bool sdr = m_containmentState->sdrOutputDomain;
  const double maximum =
      sdr ? KODI::VIDEO::SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM
          : static_cast<double>(KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
                static_cast<float>(KODI::VIDEO::HDR10_PQ_OUTPUT_MAX_NITS)));
  return {m_containmentState->execution,
          false,
          true,
          0.0,
          0.0,
          0.0,
          maximum,
          sdr ? SdrOutputDomainQualificationIdentity() : PqOutputDomainQualificationIdentity(),
          true};
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildDirect(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    RendererFieldRealizationIdentity fieldRealization) const
{
  if (!authorization.IsGenerationQualified() ||
      !authorization.processing.pictureAdjustment.IsNeutral())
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
  // A scaler preset is sample reconstruction, not a colour transform, so it
  // is part of DIRECT's authorization like the default scaler it replaces.
  params.upscaler = ScalerPresetFilter(authorization.processing.reconstruction.scaler);
  if (params.upscaler == nullptr)
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  LibplaceboPreparedRenderParams prepared{
      nullptr, nullptr, std::move(deinterlace), nullptr, nullptr, nullptr, nullptr, params};
  // Debanding is reconstruction, like the scaler, so DIRECT executes it too.
  if (auto deband = MakeDebandParams(authorization.processing.reconstruction.deband))
    prepared.AttachDeband(std::move(deband));
  return {LibplaceboRenderParamsBuildStatus::SUCCESS, std::move(prepared)};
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
  const auto presetIndex = QualifiedScalerPresetIndex(params.upscaler);
  if (!presetIndex)
    return {{}, LibplaceboSamplerFamilyFailure::UPSCALER_CONFIGURATION};
  // Generated once per preset; the table is immutable after first use.
  static const auto presetEvidence = []
  {
    std::array<KODI::VIDEO::VideoReconstructionGainQualification,
               QUALIFIED_SCALER_PRESETS.size()>
        table{};
    for (std::size_t index = 0; index < QUALIFIED_SCALER_PRESETS.size(); ++index)
    {
      const auto* const filter = ScalerPresetFilter(QUALIFIED_SCALER_PRESETS[index]);
      if (filter != nullptr)
        table[index] = GenerateSamplerFamilyEvidence(*filter);
    }
    return table;
  }();
  const auto& evidence = presetEvidence[*presetIndex];
  if (!evidence.valid)
    return {{}, LibplaceboSamplerFamilyFailure::FILTER_GENERATION_FAILED};
  if (!evidence.IsValid())
    return {{}, LibplaceboSamplerFamilyFailure::GAIN_INVALID};
  if (params.deinterlace_params == nullptr)
    return {evidence, LibplaceboSamplerFamilyFailure::NONE};

  // PL_DEINTERLACE_BOB (admitted above) keeps the current field's lines and
  // writes each missing line as the average of its two neighbouring field
  // lines. It runs per plane on the sampled source texture, before chroma
  // reconstruction and colour conversion. An equal-weight two-tap average is
  // convex: every output code lies inside the interval spanned by input codes,
  // so the operation's gain is exactly 1 and the downstream family gain is
  // unchanged. The identity is rebound so this evidence can never be confused
  // with whole-frame evidence.
  auto bob = evidence;
  bob.fieldOperation = KODI::VIDEO::VideoReconstructionFieldOperation::BOB_LINE_AVERAGE;
  constexpr char operationIdentity[] = "field-operation;libplacebo-bob-line-average";
  for (const char value : operationIdentity)
    HashByte(bob.qualificationIdentity, static_cast<uint8_t>(value));
  HashU32(bob.qualificationIdentity, static_cast<uint32_t>(PL_DEINTERLACE_BOB));
  if (bob.qualificationIdentity == 0 || bob.qualificationIdentity == evidence.qualificationIdentity)
    return {{}, LibplaceboSamplerFamilyFailure::GAIN_INVALID};
  return {bob, LibplaceboSamplerFamilyFailure::NONE};
}
} // namespace KODI::VIDEO::LIBPLACEBO

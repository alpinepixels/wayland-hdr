/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboFelQ1Diagnostic.h"

#include "LibplaceboFELCapability.h"
#include "LibplaceboTargetFrameBuilder.h"
#include "utils/Digest.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <string_view>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
constexpr uint64_t MAX_READBACK_BYTES = UINT64_C(256) * 1024 * 1024;
constexpr int READBACK_ROWS = 16;

struct FileCloser
{
  void operator()(std::FILE* file) const noexcept
  {
    if (file)
      std::fclose(file);
  }
};

struct RendererCloser
{
  const LibplaceboFelQ1Api* api{};
  void operator()(pl_renderer_t* renderer) const noexcept
  {
    if (renderer && api && api->destroyRenderer)
      api->destroyRenderer(&renderer);
  }
};

struct TextureCloser
{
  pl_gpu gpu{};
  const LibplaceboFelQ1Api* api{};
  void operator()(const pl_tex_t* texture) const noexcept
  {
    if (texture && api && api->destroyTexture)
    {
      pl_tex borrowed = texture;
      api->destroyTexture(gpu, &borrowed);
    }
  }
};

float HalfToFloat(uint16_t half) noexcept
{
  const bool negative = (half & 0x8000U) != 0;
  const uint16_t exponent = (half >> 10) & 0x1fU;
  const uint16_t fraction = half & 0x03ffU;
  float value{};
  if (exponent == 0)
    value = std::ldexp(static_cast<float>(fraction), -24);
  else if (exponent == 0x1fU)
    value = fraction == 0 ? std::numeric_limits<float>::infinity()
                          : std::numeric_limits<float>::quiet_NaN();
  else
    value = std::ldexp(1.0F + static_cast<float>(fraction) / 1024.0F,
                       static_cast<int>(exponent) - 15);
  return negative ? -value : value;
}

float ReadSample(const std::byte* bytes, uint8_t componentDepth)
{
  if (componentDepth == 16)
  {
    uint16_t half{};
    std::memcpy(&half, bytes, sizeof(half));
    return HalfToFloat(half);
  }
  float value{};
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

bool ReadPixels(pl_gpu gpu,
                pl_tex texture,
                int width,
                int height,
                std::size_t texelSize,
                const pl_fmt_t* format,
                const LibplaceboFelQ1Api& api,
                KODI::UTILITY::CDigest& digest,
                std::FILE* baseline,
                LibplaceboFelQ1Difference* difference,
                uint64_t& nonFinite)
{
  if (!texture || !format || !api.download)
    return false;
  const std::size_t rowBytes = static_cast<std::size_t>(width) * texelSize;
  std::vector<std::byte> pixels(rowBytes * READBACK_ROWS);
  std::vector<std::byte> reference(baseline ? pixels.size() : 0);
  for (int y = 0; y < height; y += READBACK_ROWS)
  {
    const int rows = std::min(READBACK_ROWS, height - y);
    const std::size_t bytes = rowBytes * static_cast<std::size_t>(rows);
    pl_tex_transfer_params transfer{};
    transfer.tex = texture;
    transfer.rc = {0, y, 0, width, y + rows, 1};
    transfer.ptr = pixels.data();
    transfer.row_pitch = rowBytes;
    if (!api.download(gpu, &transfer))
      return false;
    digest.Update(pixels.data(), bytes);

    if (baseline && difference)
    {
      if (std::fread(reference.data(), 1, bytes, baseline) != bytes)
        return false;
      if (difference)
      {
        for (std::size_t offset = 0; offset < bytes; offset += format->texel_size / 4)
        {
          const float lhs = ReadSample(reference.data() + offset,
                                       format->component_depth[(offset / (format->texel_size / 4)) % 4]);
          const float rhs = ReadSample(pixels.data() + offset,
                                       format->component_depth[(offset / (format->texel_size / 4)) % 4]);
          ++difference->sampleCount;
          if (!std::isfinite(lhs) || !std::isfinite(rhs))
          {
            ++difference->nonFiniteSamples;
            continue;
          }
          const double absolute = std::abs(static_cast<double>(lhs) -
                                           static_cast<double>(rhs));
          difference->maximumAbsolute = std::max(difference->maximumAbsolute, absolute);
          difference->meanAbsolute += absolute;
          difference->rms += absolute * absolute;
          if (absolute != 0.0)
            ++difference->differentSamples;
        }
      }
    }
    else if (baseline && std::fwrite(pixels.data(), 1, bytes, baseline) != bytes)
      return false;

    for (std::size_t offset = 0; offset < bytes; offset += format->texel_size / 4)
    {
      const std::size_t component = (offset / (format->texel_size / 4)) % 4;
      if (!std::isfinite(ReadSample(pixels.data() + offset, format->component_depth[component])))
        ++nonFinite;
    }
  }
  return true;
}

LibplaceboFelQ1Status RenderAndRead(pl_log log,
                                    pl_gpu gpu,
                                    const pl_frame& source,
                                    const pl_frame& targetTemplate,
                                    pl_fmt format,
                                    int width,
                                    int height,
                                    const pl_render_params& renderParams,
                                    const LibplaceboFelQ1ExecutionApi& executionApi,
                                    const LibplaceboFelQ1Api& api,
                                    KODI::UTILITY::CDigest& digest,
                                    std::FILE* baseline,
                                    LibplaceboFelQ1Difference* difference,
                                    uint64_t& nonFinite)
{
  pl_tex_params textureParams{};
  textureParams.w = width;
  textureParams.h = height;
  textureParams.format = format;
  textureParams.renderable = true;
  textureParams.host_readable = true;
  std::unique_ptr<const pl_tex_t, TextureCloser> texture{
      api.createTexture(gpu, &textureParams), TextureCloser{gpu, &api}};
  if (!texture)
    return LibplaceboFelQ1Status::TARGET_CREATE_FAILED;

  std::unique_ptr<pl_renderer_t, RendererCloser> renderer{api.createRenderer(log, gpu),
                                                          RendererCloser{&api}};
  if (!renderer)
    return LibplaceboFelQ1Status::RENDERER_CREATE_FAILED;

  pl_frame target = targetTemplate;
  target.planes[0].texture = texture.get();
  void* transaction{};
  if (executionApi.begin &&
      (!executionApi.end || !executionApi.begin(executionApi.context, &transaction)))
    return LibplaceboFelQ1Status::RENDER_FAILED;
  const bool rendered = api.render(renderer.get(), &source, &target, &renderParams);
  if (executionApi.finish)
    executionApi.finish();
  const bool read = rendered && ReadPixels(gpu, texture.get(), width, height,
                                           format->texel_size, format, api, digest,
                                           baseline, difference, nonFinite);
  if (executionApi.end)
    executionApi.end(executionApi.context, transaction);
  return !rendered ? LibplaceboFelQ1Status::RENDER_FAILED
                   : read ? LibplaceboFelQ1Status::SUCCESS
                          : LibplaceboFelQ1Status::READBACK_FAILED;
}

void NormalizeDifference(LibplaceboFelQ1Difference& difference)
{
  const uint64_t finite = difference.sampleCount - difference.nonFiniteSamples;
  if (finite != 0)
  {
    difference.meanAbsolute /= finite;
    difference.rms = std::sqrt(difference.rms / finite);
  }
}

std::string DigestHex(const void* data, std::size_t size)
{
  return KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, data, size);
}

bool ParsePictureSelection(std::string_view input,
                           uint32_t& epoch,
                           uint64_t& sequence,
                           uint64_t& timeline) noexcept
{
  const auto first = input.find(':');
  const auto second = first == std::string_view::npos ? first : input.find(':', first + 1);
  if (first == std::string_view::npos || second == std::string_view::npos ||
      input.find(':', second + 1) != std::string_view::npos)
    return false;
  const auto parse = [](std::string_view value, auto& result)
  {
    if (value.empty())
      return false;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    return error == std::errc{} && end == value.data() + value.size();
  };
  return parse(input.substr(0, first), epoch) &&
         parse(input.substr(first + 1, second - first - 1), sequence) &&
         parse(input.substr(second + 1), timeline);
}
} // namespace

bool FelQ1SelectionMatches(const char* selection, const VideoPictureIdentity& identity) noexcept
{
  if (!selection || !identity.IsPresentationAdmissible())
    return false;
  uint32_t epoch{};
  uint64_t sequence{};
  uint64_t timeline{};
  return ParsePictureSelection(selection, epoch, sequence, timeline) && epoch == identity.epoch &&
         sequence == identity.sequence && timeline == identity.timelineGeneration;
}

LibplaceboFelQ1Selection MakeLibplaceboFelQ1Selection(const char* source,
                                                       const char* resultPath)
{
  LibplaceboFelQ1Selection selection;
  if (!source || !resultPath || !*source || !*resultPath)
    return selection;
  const std::string_view sourceView{source};
  const std::string_view resultView{resultPath};
  if (sourceView.size() > 128 || resultView.size() > 4096)
    return selection;
  selection.firstQualified = sourceView == "first-qualified";
  if (!selection.firstQualified)
  {
    uint32_t epoch{};
    uint64_t sequence{};
    uint64_t timeline{};
    if (!ParsePictureSelection(sourceView, epoch, sequence, timeline))
      return selection;
  }
  selection.source.assign(sourceView);
  selection.resultPath.assign(resultView);
  selection.enabled = true;
  return selection;
}

bool BuildFelQ1ResidualOffControl(const pl_frame& fullFel,
                                  pl_dovi_metadata& metadata,
                                  pl_frame& control) noexcept
{
  if (!fullFel.repr.dovi || !fullFel.repr.dovi->nlq_active || !fullFel.enhancement_layer)
    return false;
  metadata = *fullFel.repr.dovi;
  metadata.nlq_active = false;
  control = fullFel;
  control.repr.dovi = &metadata;
  return control.enhancement_layer == fullFel.enhancement_layer;
}

LibplaceboFelQ1Result RunLibplaceboFelQ1(
    pl_log log,
    pl_gpu gpu,
    const pl_frame& fullFel,
    const pl_frame& productionTarget,
    pl_fmt productionTargetFormat,
    int width,
    int height,
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization,
    bool enableHdr10Containment,
    const LibplaceboFelQ1Identity& identity,
    const std::vector<uint8_t>& exactRpu,
    const LibplaceboFelQ1ExecutionApi& executionApi,
    LibplaceboFelQ1Api api)
{
  LibplaceboFelQ1Result result;
  result.identity = identity;
  result.width = width;
  result.height = height;
  if (!api.createRenderer || !api.destroyRenderer || !api.createTexture || !api.destroyTexture ||
      !api.render || !api.download || !log || !gpu || !productionTargetFormat ||
      productionTarget.num_planes != 1 || productionTarget.planes[0].texture == nullptr ||
      productionTarget.planes[0].texture->params.format != productionTargetFormat ||
      productionTargetFormat->type != PL_FMT_FLOAT || productionTargetFormat->num_components != 4 ||
      !pl_fmt_is_ordered(productionTargetFormat) ||
      (productionTargetFormat->caps & PL_FMT_CAP_RENDERABLE) == 0 ||
      (productionTargetFormat->caps & PL_FMT_CAP_HOST_READABLE) == 0 ||
      productionTargetFormat->texel_size == 0 ||
      (productionTargetFormat->component_depth[0] != 16 &&
       productionTargetFormat->component_depth[0] != 32) ||
      productionTargetFormat->component_depth[1] != productionTargetFormat->component_depth[0] ||
      productionTargetFormat->component_depth[2] != productionTargetFormat->component_depth[0] ||
      productionTargetFormat->component_depth[3] != productionTargetFormat->component_depth[0] ||
      productionTargetFormat->texel_size != static_cast<std::size_t>(
                                                (productionTargetFormat->component_depth[0] / 8) * 4))
  {
    result.status = LibplaceboFelQ1Status::OUTPUT_FORMAT_UNAVAILABLE;
    return result;
  }
  if (width <= 0 || height <= 0 || productionTargetFormat->texel_size == 0 ||
      static_cast<uint64_t>(width) * height * productionTargetFormat->texel_size >
          MAX_READBACK_BYTES)
  {
    result.status = LibplaceboFelQ1Status::SIZE_LIMIT_EXCEEDED;
    return result;
  }
  const bool sourceValid = request.source.classification ==
                               KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7 &&
                           KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(request) &&
                           request.identity == identity.picture &&
                           request.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata() &&
                           !exactRpu.empty() && request.source.dynamicMetadata.dolbyVisionRpu.payload == exactRpu &&
                           fullFel.repr.dovi && fullFel.repr.dovi->nlq_active &&
                           fullFel.enhancement_layer && identity.picture.IsPresentationAdmissible() &&
                           identity.bl.IsValid() && identity.el.IsValid() &&
                           identity.elDecoderEpoch != 0 && identity.rendererExecutionGeneration != 0 &&
                           identity.targetGeneration != 0 && identity.workGeneration != 0;
  if (!sourceValid)
  {
    result.status = LibplaceboFelQ1Status::INVALID_SOURCE;
    return result;
  }

  result.componentDepth = productionTargetFormat->component_depth[0];
  result.texelSize = productionTargetFormat->texel_size;
  result.rpuSha256 = DigestHex(exactRpu.data(), exactRpu.size());
  std::unique_ptr<std::FILE, FileCloser> baseline{std::tmpfile()};
  if (!baseline)
  {
    result.status = LibplaceboFelQ1Status::TEMP_STORAGE_FAILED;
    return result;
  }
  pl_dovi_metadata residualOffMetadata{};
  pl_frame residualOff{};
  if (!BuildFelQ1ResidualOffControl(fullFel, residualOffMetadata, residualOff))
  {
    result.status = LibplaceboFelQ1Status::INVALID_SOURCE;
    return result;
  }

  const auto runPass = [&](const pl_frame& source, std::FILE* reference,
                           LibplaceboFelQ1Difference* difference,
                           LibplaceboFelQ1PassResult& pass)
  {
    CLibplaceboRenderParamsBuilder builder;
    auto built = builder.Build(request, fieldRealization, enableHdr10Containment);
    if (!built.IsSuccess())
      return LibplaceboFelQ1Status::PARAMETER_BUILD_FAILED;
    const KODI::VIDEO::VideoSignalContainmentQualification::ExecutionIdentity containmentIdentity{
        identity.picture, identity.targetGeneration, identity.workGeneration};
    if ((built.prepared->Hdr10ContainmentEnabled() &&
         !built.prepared->BindHdr10ContainmentExecution(containmentIdentity)) ||
        (built.prepared->OutputDomainContainmentEnabled() &&
         !built.prepared->BindOutputDomainContainmentExecution(containmentIdentity)))
      return LibplaceboFelQ1Status::PARAMETER_BUILD_FAILED;
    KODI::UTILITY::CDigest digest{KODI::UTILITY::CDigest::Type::SHA256};
    const auto renderStatus = RenderAndRead(
        log, gpu, source, productionTarget, productionTargetFormat, width, height,
        built.prepared->Params(), executionApi, api, digest, reference, difference,
        pass.nonFiniteSamples);
    if (renderStatus != LibplaceboFelQ1Status::SUCCESS)
      return renderStatus;
    pass.sha256 = digest.Finalize();
    return LibplaceboFelQ1Status::SUCCESS;
  };

  result.status = runPass(fullFel, baseline.get(), nullptr, result.a1);
  if (result.status != LibplaceboFelQ1Status::SUCCESS || std::fflush(baseline.get()) != 0 ||
      std::fseek(baseline.get(), 0, SEEK_SET) != 0)
    return result;
  result.status = runPass(fullFel, baseline.get(), &result.a1a2, result.a2);
  if (result.status != LibplaceboFelQ1Status::SUCCESS ||
      std::fseek(baseline.get(), 0, SEEK_SET) != 0)
    return result;
  result.status = runPass(residualOff, baseline.get(), &result.a1b, result.b);
  if (result.status != LibplaceboFelQ1Status::SUCCESS)
    return result;
  NormalizeDifference(result.a1a2);
  NormalizeDifference(result.a1b);
  result.aDeterministic = result.a1.sha256 == result.a2.sha256 &&
                          result.a1a2.differentSamples == 0 &&
                          result.a1a2.nonFiniteSamples == 0;
  result.conclusion = !result.aDeterministic
                          ? "INCONCLUSIVE_AA_NONDETERMINISTIC"
                      : result.a1a2.nonFiniteSamples || result.a1.nonFiniteSamples ||
                                result.a2.nonFiniteSamples || result.b.nonFiniteSamples
                          ? "INCONCLUSIVE_NONFINITE_PIXELS"
                      : result.a1b.differentSamples != 0
                          ? "RPU_RESIDUAL_PIXEL_EFFECT_CONFIRMED"
                          : "INCONCLUSIVE_NO_MEASURABLE_RESIDUAL_EFFECT";
  return result;
}

bool WriteLibplaceboFelQ1Result(const std::string& path,
                                const LibplaceboFelQ1Result& result)
{
  if (path.empty() || path.size() > 4096)
    return false;
  std::ofstream output(path, std::ios::out | std::ios::trunc);
  if (!output)
    return false;
  output << "status=" << LibplaceboFelQ1StatusName(result.status) << '\n'
         << "picture=" << result.identity.picture.epoch << ':' << result.identity.picture.sequence
         << ':' << result.identity.picture.timelineGeneration << '\n'
         << "blDecoderEpoch=" << result.identity.picture.epoch << '\n'
         << "bl=" << result.identity.bl.packetSequence << ':' << result.identity.bl.timelineGeneration
         << '\n' << "el=" << result.identity.el.packetSequence << ':'
         << result.identity.el.timelineGeneration << " decoderEpoch=" << result.identity.elDecoderEpoch
         << '\n' << "runtimeGeneration=";
  if (result.identity.runtimeGeneration == 0)
    output << "not_applicable";
  else
    output << result.identity.runtimeGeneration;
  output << " rendererExecutionGeneration=" << result.identity.rendererExecutionGeneration
         << " targetGeneration=" << result.identity.targetGeneration
         << " workGeneration=" << result.identity.workGeneration << '\n'
         << "rpuSha256=" << result.rpuSha256 << '\n'
         << "dimensions=" << result.width << 'x' << result.height
         << " sampleRepresentation=RGBA_FLOAT componentDepth="
         << static_cast<unsigned int>(result.componentDepth) << " texelSize=" << result.texelSize
         << '\n'
         << "A1.sha256=" << result.a1.sha256 << " nonFinite=" << result.a1.nonFiniteSamples << '\n'
         << "A2.sha256=" << result.a2.sha256 << " nonFinite=" << result.a2.nonFiniteSamples << '\n'
         << "B.sha256=" << result.b.sha256 << " nonFinite=" << result.b.nonFiniteSamples << '\n'
         << "A1_A2.deterministic=" << (result.aDeterministic ? "true" : "false")
         << " differingSamples=" << result.a1a2.differentSamples << '\n'
         << "A1_B.samples=" << result.a1b.sampleCount
         << " differingSamples=" << result.a1b.differentSamples
         << " maxAbs=" << result.a1b.maximumAbsolute
         << " meanAbs=" << result.a1b.meanAbsolute << " rms=" << result.a1b.rms
         << " nonFinite=" << result.a1b.nonFiniteSamples << '\n'
         << "conclusion=" << result.conclusion << '\n';
  output.flush();
  return output.good();
}

const char* LibplaceboFelQ1StatusName(LibplaceboFelQ1Status status) noexcept
{
  switch (status)
  {
    case LibplaceboFelQ1Status::SUCCESS: return "SUCCESS";
    case LibplaceboFelQ1Status::INVALID_SELECTION: return "INVALID_SELECTION";
    case LibplaceboFelQ1Status::INVALID_SOURCE: return "INVALID_SOURCE";
    case LibplaceboFelQ1Status::OUTPUT_FORMAT_UNAVAILABLE: return "OUTPUT_FORMAT_UNAVAILABLE";
    case LibplaceboFelQ1Status::SIZE_LIMIT_EXCEEDED: return "SIZE_LIMIT_EXCEEDED";
    case LibplaceboFelQ1Status::PARAMETER_BUILD_FAILED: return "PARAMETER_BUILD_FAILED";
    case LibplaceboFelQ1Status::RENDERER_CREATE_FAILED: return "RENDERER_CREATE_FAILED";
    case LibplaceboFelQ1Status::TARGET_CREATE_FAILED: return "TARGET_CREATE_FAILED";
    case LibplaceboFelQ1Status::RENDER_FAILED: return "RENDER_FAILED";
    case LibplaceboFelQ1Status::READBACK_FAILED: return "READBACK_FAILED";
    case LibplaceboFelQ1Status::TEMP_STORAGE_FAILED: return "TEMP_STORAGE_FAILED";
  }
  return "UNKNOWN";
}
} // namespace KODI::VIDEO::LIBPLACEBO

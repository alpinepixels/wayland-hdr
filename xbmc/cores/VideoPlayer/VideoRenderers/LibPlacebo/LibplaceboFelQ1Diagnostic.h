/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SourceContributorIdentity.h"

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
struct LibplaceboFelQ1ExecutionApi
{
  bool (*begin)(void* context, void** transaction){};
  void (*end)(void* context, void* transaction){};
  void (*finish)(){};
  void* context{};
};

enum class LibplaceboFelQ1Status
{
  SUCCESS,
  INVALID_SELECTION,
  INVALID_SOURCE,
  OUTPUT_FORMAT_UNAVAILABLE,
  SIZE_LIMIT_EXCEEDED,
  PARAMETER_BUILD_FAILED,
  RENDERER_CREATE_FAILED,
  TARGET_CREATE_FAILED,
  RENDER_FAILED,
  READBACK_FAILED,
  TEMP_STORAGE_FAILED,
};

struct LibplaceboFelQ1Identity
{
  VideoPictureIdentity picture;
  SourceContributorIdentity bl;
  SourceContributorIdentity el;
  uint32_t elDecoderEpoch{};
  // OpenGL executions may not have a Vulkan runtime generation. Zero means
  // not applicable; it does not weaken picture/contributor identity checks.
  uint64_t runtimeGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t targetGeneration{};
  uint64_t workGeneration{};
};

struct LibplaceboFelQ1PassResult
{
  std::string sha256;
  uint64_t nonFiniteSamples{};
};

struct LibplaceboFelQ1Difference
{
  uint64_t sampleCount{};
  uint64_t differentSamples{};
  double maximumAbsolute{};
  double meanAbsolute{};
  double rms{};
  uint64_t nonFiniteSamples{};
};

struct LibplaceboFelQ1Result
{
  LibplaceboFelQ1Status status{LibplaceboFelQ1Status::INVALID_SOURCE};
  LibplaceboFelQ1Identity identity;
  int width{};
  int height{};
  uint8_t componentDepth{};
  std::size_t texelSize{};
  std::string rpuSha256;
  LibplaceboFelQ1PassResult a1;
  LibplaceboFelQ1PassResult a2;
  LibplaceboFelQ1PassResult b;
  LibplaceboFelQ1Difference a1a2;
  LibplaceboFelQ1Difference a1b;
  bool aDeterministic{};
  const char* conclusion{"INCONCLUSIVE"};
};

struct LibplaceboFelQ1Selection
{
  std::string source;
  std::string resultPath;
  bool enabled{};
  bool firstQualified{};
};

struct LibplaceboFelQ1Api
{
  pl_renderer (*createRenderer)(pl_log, pl_gpu){pl_renderer_create};
  void (*destroyRenderer)(pl_renderer*){pl_renderer_destroy};
  pl_tex (*createTexture)(pl_gpu, const pl_tex_params*){pl_tex_create};
  void (*destroyTexture)(pl_gpu, pl_tex*){pl_tex_destroy};
  bool (*render)(pl_renderer, const pl_frame*, const pl_frame*, const pl_render_params*){
    pl_render_image};
  bool (*download)(pl_gpu, const pl_tex_transfer_params*){pl_tex_download};
};

[[nodiscard]] bool FelQ1SelectionMatches(const char* selection,
                                         const VideoPictureIdentity& identity) noexcept;
[[nodiscard]] LibplaceboFelQ1Selection MakeLibplaceboFelQ1Selection(
    const char* source, const char* resultPath);
[[nodiscard]] bool BuildFelQ1ResidualOffControl(const pl_frame& fullFel,
                                               pl_dovi_metadata& metadata,
                                               pl_frame& control) noexcept;
[[nodiscard]] LibplaceboFelQ1Result RunLibplaceboFelQ1(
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
    LibplaceboFelQ1Api api = {});
[[nodiscard]] bool WriteLibplaceboFelQ1Result(const std::string& path,
                                              const LibplaceboFelQ1Result& result);
[[nodiscard]] const char* LibplaceboFelQ1StatusName(LibplaceboFelQ1Status status) noexcept;
} // namespace KODI::VIDEO::LIBPLACEBO

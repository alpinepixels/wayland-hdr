/*
 * Dolby Vision thumbnail conversion, intentionally independent of playback
 * devices, surface ownership, and presentation scheduling.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "utils/log.h"

#include <array>
#include <cstring>
#include <mutex>
#include <vector>

extern "C"
{
#include <libavutil/imgutils.h>
#include <libavutil/dovi_meta.h>
}

#include <libplacebo/vulkan.h>
#include <libplacebo/renderer.h>
#include <libplacebo/filters.h>
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>

namespace
{
struct DVThumbnailContext
{
  std::mutex mutex;
  pl_log log{nullptr};
  pl_vulkan vk{nullptr};
  pl_renderer renderer{nullptr};

  bool EnsureInitialized()
  {
    if (renderer)
      return true;
    if (!log)
      log = pl_log_create(PL_API_VER, nullptr);
    if (!log)
      return false;
    if (!vk)
      vk = pl_vulkan_create(log, nullptr);
    if (!vk)
      return false;
    renderer = pl_renderer_create(log, vk->gpu);
    return renderer != nullptr;
  }

  ~DVThumbnailContext()
  {
    if (renderer)
      pl_renderer_destroy(&renderer);
    if (vk)
      pl_vulkan_destroy(&vk);
    if (log)
      pl_log_destroy(&log);
  }
};

bool ShouldUseLibplaceboForDolbyVisionThumbnail(
    KODI::VIDEO::VideoSourceClassification classification)
{
  using KODI::VIDEO::VideoSourceClassification;
  return classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5 ||
         classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
}

bool RequiresDolbyVisionReshapeForThumbnail(
    KODI::VIDEO::VideoSourceClassification classification)
{
  return classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_5;
}

// Returns false without modifying the destination on failure.
bool ConvertDVThumbnailToBGRA(const VideoPicture& picture, unsigned int width,
                              unsigned int height, uint8_t* dst, unsigned int dstPitch)
{
#if !defined(PL_HAVE_LAV_DOLBY_VISION)
  return false;
#else
  const auto classification = picture.sourceColorState.classification;
  if (!ShouldUseLibplaceboForDolbyVisionThumbnail(classification) ||
      !picture.hasDoviMetadata ||
      picture.doviMetadataBlob.size() < sizeof(AVDOVIMetadata) ||
      !picture.videoBuffer || !width || !height || !dst || dstPitch < width * 4u)
    return false;

  const auto* metadata =
      reinterpret_cast<const AVDOVIMetadata*>(picture.doviMetadataBlob.data());
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(metadata);
  if (!header)
    return false;

  const bool requiresReshape = RequiresDolbyVisionReshapeForThumbnail(classification);
  // The qualification path for P5 must not silently omit a required residual.
  if (requiresReshape && !header->disable_residual_flag)
    return false;

  static DVThumbnailContext context;
  std::lock_guard<std::mutex> lock(context.mutex);
  if (!context.EnsureInitialized())
    return false;

  const auto pixelFormat = static_cast<AVPixelFormat>(picture.videoBuffer->GetFormat());
  AVFrame* input = av_frame_alloc();
  if (!input)
    return false;
  input->format = pixelFormat;
  input->width = static_cast<int>(picture.iWidth);
  input->height = static_cast<int>(picture.iHeight);
  bool success = false;
  pl_tex uploaded[4]{};
  pl_tex output = nullptr;
  pl_frame image{};
  bool mapped = false;

  do
  {
    if (av_frame_get_buffer(input, 32) < 0)
      break;
    uint8_t* sourcePlanes[YuvImage::MAX_PLANES]{};
    int sourceStrides[YuvImage::MAX_PLANES]{};
    picture.videoBuffer->GetPlanes(sourcePlanes);
    picture.videoBuffer->GetStrides(sourceStrides);
    const uint8_t* source[4] = {sourcePlanes[0], sourcePlanes[1], sourcePlanes[2], nullptr};
    const int srcStride[4] = {sourceStrides[0], sourceStrides[1], sourceStrides[2], 0};
    av_image_copy(input->data, input->linesize, source, srcStride, pixelFormat,
                  input->width, input->height);
    input->colorspace = picture.color_space;
    input->color_range = picture.color_range == 1 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    input->color_primaries = picture.color_primaries;
    input->color_trc = picture.color_transfer;
    input->chroma_location = picture.chroma_position;

    AVFrameSideData* sideData = av_frame_new_side_data(
        input, AV_FRAME_DATA_DOVI_METADATA, picture.doviMetadataBlob.size());
    if (!sideData)
      break;
    std::memcpy(sideData->data, picture.doviMetadataBlob.data(),
                picture.doviMetadataBlob.size());

    pl_avframe_params params{};
    params.frame = input;
    params.tex = uploaded;
    params.map_dovi = true;
    if (!pl_map_avframe_ex(context.vk->gpu, &image, &params))
      break;
    mapped = true;
    if (requiresReshape &&
        (image.repr.sys != PL_COLOR_SYSTEM_DOLBYVISION || !image.repr.dovi))
      break;

    pl_fmt fmt = pl_find_fmt(context.vk->gpu, PL_FMT_UNORM, 4, 8, 8,
                              static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE |
                                                       PL_FMT_CAP_HOST_READABLE));
    if (!fmt)
      break;
    pl_tex_params textureParams{};
    textureParams.w = static_cast<int>(width);
    textureParams.h = static_cast<int>(height);
    textureParams.format = fmt;
    textureParams.renderable = true;
    textureParams.host_readable = true;
    output = pl_tex_create(context.vk->gpu, &textureParams);
    if (!output)
      break;

    pl_frame target{};
    target.num_planes = 1;
    target.planes[0].texture = output;
    target.planes[0].components = 4;
    for (int i = 0; i < 4; ++i)
      target.planes[0].component_mapping[i] = i;
    target.repr = pl_color_repr_rgb;
    target.color = pl_color_space_bt709;

    pl_render_params renderParams = pl_render_high_quality_params;
    renderParams.upscaler = &pl_filter_ewa_lanczossharp;
    renderParams.downscaler = &pl_filter_ewa_lanczos;
    renderParams.plane_upscaler = &pl_filter_ewa_lanczossharp;
    renderParams.plane_downscaler = &pl_filter_ewa_lanczos;
    renderParams.antiringing_strength = 0.3f;

    if (!pl_render_image(context.renderer, &image, &target, &renderParams))
      break;

    std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u);
    pl_tex_transfer_params download{};
    download.tex = output;
    download.row_pitch = width * 4u;
    download.ptr = rgba.data();
    if (!pl_tex_download(context.vk->gpu, &download))
      break;
    for (unsigned int y = 0; y < height; ++y)
    {
      uint8_t* row = dst + static_cast<size_t>(y) * dstPitch;
      const uint8_t* src = rgba.data() + static_cast<size_t>(y) * width * 4u;
      for (unsigned int x = 0; x < width; ++x)
      {
        row[4*x + 0] = src[4*x + 2];
        row[4*x + 1] = src[4*x + 1];
        row[4*x + 2] = src[4*x + 0];
        row[4*x + 3] = 255;
      }
    }
    success = true;
  } while (false);

  if (mapped)
    pl_unmap_avframe(context.vk->gpu, &image);
  for (auto& tex : uploaded)
    if (tex)
      pl_tex_destroy(context.vk->gpu, &tex);
  if (output)
    pl_tex_destroy(context.vk->gpu, &output);
  av_frame_free(&input);
  if (success)
    CLog::LogF(LOGDEBUG,
               "Dolby Vision thumbnail converted to SDR using libplacebo classification={} requiresReshape={}",
               static_cast<int>(classification), requiresReshape);
  return success;
#endif
}
} // namespace

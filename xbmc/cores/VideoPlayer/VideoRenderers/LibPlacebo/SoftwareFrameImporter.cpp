/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "SoftwareFrameImporter.h"

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "utils/log.h"

extern "C"
{
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

#define PL_LIBAV_IMPLEMENTATION 0
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include <libplacebo/utils/libav.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
class CScopedVideoBufferReference
{
public:
  explicit CScopedVideoBufferReference(CVideoBuffer& buffer) : m_buffer(buffer)
  {
    m_buffer.Acquire();
  }
  ~CScopedVideoBufferReference() { m_buffer.Release(); }

private:
  CVideoBuffer& m_buffer;
};

class CScopedCpuAccess
{
public:
  explicit CScopedCpuAccess(CVideoBuffer& buffer) : m_buffer(buffer) { m_buffer.SyncStart(); }
  ~CScopedCpuAccess() { m_buffer.SyncEnd(); }

private:
  CVideoBuffer& m_buffer;
};

bool IsSoftwarePicture(const VideoPicture& picture)
{
  const auto& layout = picture.sourceColorState.layout;
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(layout.pixelFormat);
  return layout.kind == KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES &&
         descriptor != nullptr && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) &&
         layout.decodedWidth != 0 && layout.decodedHeight != 0;
}

int PlaneWidth(const AVPixFmtDescriptor& descriptor, int plane, int width)
{
  return plane > 0 && !(descriptor.flags & AV_PIX_FMT_FLAG_RGB)
             ? AV_CEIL_RSHIFT(width, descriptor.log2_chroma_w)
             : width;
}

int PlaneHeight(const AVPixFmtDescriptor& descriptor, int plane, int height)
{
  return plane > 0 && !(descriptor.flags & AV_PIX_FMT_FLAG_RGB)
             ? AV_CEIL_RSHIFT(height, descriptor.log2_chroma_h)
             : height;
}

void DestroyCandidate(const LibplaceboUploadApi& api,
                      pl_gpu gpu,
                      LibplaceboImportedResourceBundle& candidate)
{
  for (auto& plane : candidate.planes)
  {
    if (plane.texture != nullptr)
      api.destroyTexture(gpu, &plane.texture);
    plane.plane = {};
  }
  candidate.planes.clear();
}
} // namespace

LibplaceboUploadApi DefaultLibplaceboUploadApi()
{
  return {pl_plane_find_fmt, pl_upload_plane, pl_tex_destroy};
}

CSoftwareFrameImporter::CSoftwareFrameImporter(LibplaceboUploadApi api) : m_api(api)
{
}

LibplaceboFrameImportAdmission CSoftwareFrameImporter::CanImport(
    const LibplaceboFrameImportRequest& request) const
{
  if (!request.expectedExecutionContext.IsValid() || !request.backend.IsReady())
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  if (request.expectedExecutionContext != request.backend.executionContext)
    return LibplaceboFrameImportAdmission::STALE_CONTEXT;
  if (request.picture == nullptr || !request.resource.IsStructurallyValid())
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  if (request.picture->videoBuffer == nullptr || !IsSoftwarePicture(*request.picture))
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

  const auto& layout = request.picture->sourceColorState.layout;
  const int planes = av_pix_fmt_count_planes(layout.pixelFormat);
  if (planes <= 0 || planes > YuvImage::MAX_PLANES || layout.planeCount != planes)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  return LibplaceboFrameImportAdmission::ACCEPTED;
}

LibplaceboFrameImportResult CSoftwareFrameImporter::Import(
    const LibplaceboFrameImportRequest& request)
{
  const auto admission = CanImport(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    return {admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
                ? LibplaceboOperationStatus::STALE_CONTEXT
            : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  }

  CVideoBuffer& buffer = *request.picture->videoBuffer;
  CScopedVideoBufferReference bufferReference(buffer);
  CScopedCpuAccess cpuAccess(buffer);

  const auto& layout = request.picture->sourceColorState.layout;
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(layout.pixelFormat);
  const int planeCount = av_pix_fmt_count_planes(layout.pixelFormat);


  if (descriptor == nullptr || planeCount <= 0 || planeCount > YuvImage::MAX_PLANES)
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  std::array<pl_plane_data, 4> data{};
  pl_bit_encoding bitEncoding{};
  const int mappedPlanes =
      pl_plane_data_from_pixfmt(data.data(), &bitEncoding, layout.pixelFormat);
  if (mappedPlanes != planeCount || mappedPlanes <= 0)
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }
  if (bitEncoding.sample_depth != 0 &&
      (bitEncoding.sample_depth != layout.packing.storageDepth ||
       bitEncoding.color_depth != layout.packing.sampleDepth ||
       bitEncoding.bit_shift != layout.packing.bitShift))
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }


  uint8_t* sourcePlanes[YuvImage::MAX_PLANES]{};
  int sourceStrides[YuvImage::MAX_PLANES]{};
  buffer.GetPlanes(sourcePlanes);
  buffer.GetStrides(sourceStrides);



  std::vector<LibplaceboImportedImageDescriptor> images;
  LibplaceboImportedResourceLayout importedLayout;
  importedLayout.sourceLayoutKind = layout.kind;
  importedLayout.decodedWidth = layout.decodedWidth;
  importedLayout.decodedHeight = layout.decodedHeight;
  importedLayout.sampleDepth = layout.packing.sampleDepth;
  importedLayout.storageDepth = layout.packing.storageDepth;
  importedLayout.bitShift = layout.packing.bitShift;
  images.reserve(planeCount);
  importedLayout.planes.reserve(planeCount);
  for (int index = 0; index < planeCount; ++index)
  {
    const int width = PlaneWidth(*descriptor, index, static_cast<int>(layout.decodedWidth));
    const int height = PlaneHeight(*descriptor, index, static_cast<int>(layout.decodedHeight));
    if (width <= 0 || height <= 0 || sourcePlanes[index] == nullptr || sourceStrides[index] == 0 ||
        data[index].pixel_stride == 0 ||
        std::llabs(static_cast<long long>(sourceStrides[index])) <
            static_cast<long long>(width) * data[index].pixel_stride)
    {
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    }
    data[index].width = width;
    data[index].height = height;
    // Raw source pointers are synchronously consumed by the upload path. Do
    // not transfer a CVideoBuffer lifetime to libplacebo with a callback or a
    // pl_buf-backed asynchronous upload.
    data[index].buf = nullptr;
    data[index].buf_offset = 0;
    data[index].callback = nullptr;
    data[index].priv = nullptr;
    if (sourceStrides[index] < 0)
    {
      data[index].pixels = sourcePlanes[index] + (height - 1) * sourceStrides[index];
      data[index].row_stride = static_cast<size_t>(-sourceStrides[index]);
    }
    else
    {
      data[index].pixels = sourcePlanes[index];
      data[index].row_stride = static_cast<size_t>(sourceStrides[index]);
    }
    int componentMapping[4]{};
    if (m_api.planeFindFormat(request.backend.gpu, componentMapping, &data[index]) == nullptr)
    {
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    }
    images.push_back({static_cast<uint32_t>(index), static_cast<uint32_t>(width),
                      static_cast<uint32_t>(height)});

    LibplaceboImportedPlaneLayout planeLayout;
    planeLayout.planeIndex = index;
    planeLayout.width = width;
    planeLayout.height = height;
    planeLayout.componentMapping = {componentMapping[0], componentMapping[1], componentMapping[2],
                                    componentMapping[3]};
    for (int component = 0; component < 4; ++component)
    {
      if (componentMapping[component] != PL_CHANNEL_NONE)
        planeLayout.componentCount = component + 1;
    }
    if (!planeLayout.IsStructurallyValid())
    {
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    }
    importedLayout.planes.push_back(planeLayout);
  }

  LibplaceboImportedResourceBundle candidate{
      request.resource,
      request.expectedExecutionContext,
      Kind(),
      std::move(images),
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(importedLayout)};
  candidate.planes.reserve(planeCount);
  for (int index = 0; index < planeCount; ++index)
  {
    LibplaceboImportedPlane imported{candidate.images[index], {}, nullptr};
    if (!m_api.uploadPlane(request.backend.gpu, &imported.plane, &imported.texture, &data[index]))
    {
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    imported.plane.shift_x = 0;
    imported.plane.shift_y = 0;
    imported.plane.flipped = sourceStrides[index] < 0;
    if (imported.texture == nullptr || imported.plane.texture != imported.texture)
    {
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    const auto& expected = candidate.layout.planes[index];
    if (imported.plane.components != expected.componentCount ||
        !std::equal(std::begin(imported.plane.component_mapping),
                    std::begin(imported.plane.component_mapping) + imported.plane.components,
                    expected.componentMapping.begin()))
    {
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    candidate.planes.push_back(std::move(imported));
  }


  return {LibplaceboOperationStatus::SUCCESS, std::move(candidate)};
}

LibplaceboOperationStatus CSoftwareFrameImporter::Retire(LibplaceboImportedResourceBundle& imported,
                                                         const LibplaceboBackendSnapshot& backend)
{
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (imported.importer != Kind() || !imported.HasOwnedPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;

  DestroyCandidate(m_api, backend.gpu, imported);
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

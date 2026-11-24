/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "SoftwareFrameImporter.h"
#include "utils/VulkanDiagnosticControl.h"

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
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
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

#include <libplacebo/utils/libav.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
const char* ImportAdmissionName(LibplaceboFrameImportAdmission status) noexcept
{
  using enum LibplaceboFrameImportAdmission;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case UNSUPPORTED_SOURCE: return "UNSUPPORTED_SOURCE";
    case UNSUPPORTED_CONTEXT: return "UNSUPPORTED_CONTEXT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
  }
  return "UNKNOWN";
}

const char* OperationStatusName(LibplaceboOperationStatus status) noexcept
{
  using enum LibplaceboOperationStatus;
  switch (status)
  {
    case SUCCESS: return "SUCCESS";
    case RETRY_LATER: return "RETRY_LATER";
    case CPU_BUSY: return "CPU_BUSY";
    case UNSUPPORTED: return "UNSUPPORTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case STALE_TARGET: return "STALE_TARGET";
    case STALE_LAYOUT: return "STALE_LAYOUT";
    case STALE_SURFACE: return "STALE_SURFACE";
    case PRESENTATION_REVOKED: return "PRESENTATION_REVOKED";
    case BACKEND_OR_DEVICE_LOST: return "BACKEND_OR_DEVICE_LOST";
    case BACKEND_ERROR: return "BACKEND_ERROR";
    case UNSUPPORTED_SOURCE_RESOURCE: return "UNSUPPORTED_SOURCE_RESOURCE";
    case MALFORMED_EXTERNAL_DESCRIPTOR: return "MALFORMED_EXTERNAL_DESCRIPTOR";
    case UNSUPPORTED_EXTERNAL_FOURCC: return "UNSUPPORTED_EXTERNAL_FOURCC";
    case UNSUPPORTED_EXTERNAL_MODIFIER: return "UNSUPPORTED_EXTERNAL_MODIFIER";
    case UNSUPPORTED_EXTERNAL_TOPOLOGY: return "UNSUPPORTED_EXTERNAL_TOPOLOGY";
    case INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN: return "INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN";
    case EXTERNAL_IMPORT_UNAVAILABLE: return "EXTERNAL_IMPORT_UNAVAILABLE";
    case EXTERNAL_EXPORT_FAILED: return "EXTERNAL_EXPORT_FAILED";
    case EXTERNAL_SYNC_FAILED: return "EXTERNAL_SYNC_FAILED";
    case EXTERNAL_TEXTURE_IMPORT_FAILED: return "EXTERNAL_TEXTURE_IMPORT_FAILED";
  }
  return "UNKNOWN";
}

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

int PlaneWidth(const KODI::VIDEO::VideoSourceLayout& layout,
               const AVPixFmtDescriptor& descriptor,
               int plane)
{
  if (layout.pixelStructure.IsSpecified())
  {
    if (!layout.pixelStructure.IsStructurallyValid() || plane < 0 ||
        plane >= layout.pixelStructure.planeCount)
    {
      return 0;
    }

    return AV_CEIL_RSHIFT(static_cast<int>(layout.decodedWidth),
                          layout.pixelStructure.planes[plane].widthShift);
  }

  // Compatibility path for producers that have not yet attached qualified
  // source topology. FS1-qualified FFmpeg software frames do not use this.
  return plane > 0 && !(descriptor.flags & AV_PIX_FMT_FLAG_RGB)
             ? AV_CEIL_RSHIFT(static_cast<int>(layout.decodedWidth),
                              descriptor.log2_chroma_w)
             : static_cast<int>(layout.decodedWidth);
}

int PlaneHeight(const KODI::VIDEO::VideoSourceLayout& layout,
                const AVPixFmtDescriptor& descriptor,
                int plane)
{
  if (layout.pixelStructure.IsSpecified())
  {
    if (!layout.pixelStructure.IsStructurallyValid() || plane < 0 ||
        plane >= layout.pixelStructure.planeCount)
    {
      return 0;
    }

    return AV_CEIL_RSHIFT(static_cast<int>(layout.decodedHeight),
                          layout.pixelStructure.planes[plane].heightShift);
  }

  // Compatibility path for producers that have not yet attached qualified
  // source topology. FS1-qualified FFmpeg software frames do not use this.
  return plane > 0 && !(descriptor.flags & AV_PIX_FMT_FLAG_RGB)
             ? AV_CEIL_RSHIFT(static_cast<int>(layout.decodedHeight),
                              descriptor.log2_chroma_h)
             : static_cast<int>(layout.decodedHeight);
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

class CSecondaryContributorImportLifetime final : public IImportedSourceLifetime
{
public:
  explicit CSecondaryContributorImportLifetime(
      std::shared_ptr<const ::SecondaryVideoContributorFrame> contributor)
    : m_contributor(std::move(contributor))
  {
  }

private:
  std::shared_ptr<const ::SecondaryVideoContributorFrame> m_contributor;
};

LibplaceboOperationStatus ToImportStatus(LibplaceboFrameImportAdmission admission)
{
  return admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
             ? LibplaceboOperationStatus::STALE_CONTEXT
         : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE
             ? LibplaceboOperationStatus::UNSUPPORTED
             : LibplaceboOperationStatus::INVALID_REQUEST;
}

std::optional<KODI::VIDEO::VideoSourceLayout> SecondaryLayout(
    const ::SecondaryVideoContributorFrame& contributor)
{
  const AVFrame* frame = contributor.GetDecodedFrame();
  if (frame == nullptr || frame->format == AV_PIX_FMT_NONE || frame->width <= 0 || frame->height <= 0)
    return std::nullopt;

  const auto format = static_cast<AVPixelFormat>(frame->format);
  const auto capability = DescribeSoftwareFormatCapability(format);
  if (!capability)
    return std::nullopt;

  KODI::VIDEO::VideoSourceLayout layout;
  layout.kind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.pixelFormat = format;
  layout.decodedWidth = static_cast<uint32_t>(frame->width);
  layout.decodedHeight = static_cast<uint32_t>(frame->height);
  layout.visibleWidth = layout.decodedWidth;
  layout.visibleHeight = layout.decodedHeight;
  layout.codedWidth = layout.decodedWidth;
  layout.codedHeight = layout.decodedHeight;
  layout.planeCount = capability->planeCount;
  // libplacebo's mapper is authoritative for the upload representation. In
  // particular, FFmpeg's planar yuv420p10le has a component depth of 10 but
  // stores each sample in a 16-bit container. Deriving storage depth from
  // depth + shift would publish 10 and reject the mapper's correct 16/10/0
  // encoding before any plane is uploaded.
  layout.sampleDepth = capability->sampleDepth;
  layout.storageDepth = capability->storageDepth;
  layout.packing = {layout.sampleDepth, layout.storageDepth, capability->bitShift,
                    capability->bitShift == 0 ? KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED
                                               : KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED};

  const auto pixelStructure =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(format);
  if (!pixelStructure)
    return std::nullopt;

  layout.pixelStructure = *pixelStructure;

  return layout.IsStructurallyValid() ? std::optional{layout} : std::nullopt;
}

bool GpuStageFenceDiagnosticsEnabled()
{
  static const bool enabled = [] {
    const char* value = std::getenv("KODI_STAGE5_DIAGNOSTIC_GPU_STAGE_FENCES");
    return value != nullptr && std::strcmp(value, "1") == 0;
  }();
  return enabled;
}

LibplaceboFrameImportResult ImportSoftwarePlanes(
    CSoftwareFrameImporter& importer,
    const LibplaceboUploadApi& api,
    const LibplaceboResourceIdentity& resource,
    const GraphicsExecutionContextIdentity& executionContext,
    const LibplaceboBackendSnapshot& backend,
    const KODI::VIDEO::VideoSourceLayout& layout,
    uint8_t* const sourcePlanes[YuvImage::MAX_PLANES],
    const int sourceStrides[YuvImage::MAX_PLANES],
    std::unique_ptr<IImportedSourceLifetime> sourceLifetime = {})
{
  const auto logImport = [](const char* stage, const char* reason,
                            LibplaceboOperationStatus status, int plane) {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=SOFTWARE_IMPORT substage={} status={}({}) "
               "reason={} plane={}",
               stage, OperationStatusName(status), static_cast<int>(status), reason, plane);
  };
  const auto logEnhancementFailure = [&](const char* predicate, int plane) {
    if (!resource.IsPresentation() ||
        resource.presentation.role != PresentationResourceRole::ENHANCEMENT_LAYER)
      return;

    const auto identity = resource.presentation.auxiliaryIdentity.value_or(
        PresentationResourceLeaseIdentity{});
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STAGE5-FEL enhancement upload rejected predicate={} lease={}:{} format={} "
               "extent={}x{} planes={} sampleDepth={} storageDepth={} bitShift={} plane={} "
               "dataPresent={} stride={}",
               predicate, identity.resourceId, identity.lifetimeGeneration,
               static_cast<int>(layout.pixelFormat), layout.decodedWidth, layout.decodedHeight,
               layout.planeCount, layout.packing.sampleDepth, layout.packing.storageDepth,
               layout.packing.bitShift, plane,
               plane >= 0 && plane < YuvImage::MAX_PLANES && sourcePlanes[plane] != nullptr,
               plane >= 0 && plane < YuvImage::MAX_PLANES ? sourceStrides[plane] : 0);
  };

  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(layout.pixelFormat);
  const int planeCount = av_pix_fmt_count_planes(layout.pixelFormat);
  if (descriptor == nullptr || planeCount <= 0 || planeCount > YuvImage::MAX_PLANES)
  {
    logEnhancementFailure("PIXEL_FORMAT_OR_PLANE_COUNT", -1);
    logImport("PLANE_LAYOUT", "PIXEL_FORMAT_OR_PLANE_COUNT",
              LibplaceboOperationStatus::UNSUPPORTED, -1);
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  if (layout.pixelStructure.IsSpecified() &&
      (!layout.pixelStructure.IsStructurallyValid() ||
       layout.pixelStructure.planeCount != layout.planeCount ||
       layout.pixelStructure.planeCount != planeCount ||
       layout.pixelStructure.sampleDepth != layout.sampleDepth))
  {
    logEnhancementFailure("SOURCE_PIXEL_STRUCTURE", -1);
    logImport("PLANE_LAYOUT", "SOURCE_PIXEL_STRUCTURE",
              LibplaceboOperationStatus::INVALID_REQUEST, -1);
    return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  }

  std::array<pl_plane_data, 4> data{};
  pl_bit_encoding bitEncoding{};
  const int mappedPlanes = pl_plane_data_from_pixfmt(data.data(), &bitEncoding, layout.pixelFormat);
  if (mappedPlanes != planeCount || mappedPlanes <= 0 ||
      (bitEncoding.sample_depth != 0 &&
       (bitEncoding.sample_depth != layout.packing.storageDepth ||
        bitEncoding.color_depth != layout.packing.sampleDepth ||
        bitEncoding.bit_shift != layout.packing.bitShift)))
  {
    logEnhancementFailure("LIBPLACEBO_PIXEL_FORMAT_MAPPING", -1);
    logImport("PLANE_LAYOUT", "LIBPLACEBO_PIXEL_FORMAT_MAPPING",
              LibplaceboOperationStatus::UNSUPPORTED, -1);
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  std::vector<LibplaceboImportedImageDescriptor> images;
  std::vector<pl_fmt> formats;
  LibplaceboImportedResourceLayout importedLayout;
  const bool captureUploadDiagnostics = GpuStageFenceDiagnosticsEnabled();
  std::optional<LibplaceboSoftwareUploadDiagnostics> uploadDiagnostics;
  if (captureUploadDiagnostics)
    uploadDiagnostics.emplace();
  importedLayout.sourceLayoutKind = layout.kind;
  importedLayout.decodedWidth = layout.decodedWidth;
  importedLayout.decodedHeight = layout.decodedHeight;
  importedLayout.sampleDepth = layout.packing.sampleDepth;
  importedLayout.storageDepth = layout.packing.storageDepth;
  importedLayout.bitShift = layout.packing.bitShift;
  images.reserve(planeCount);
  formats.reserve(planeCount);
  importedLayout.planes.reserve(planeCount);
  for (int index = 0; index < planeCount; ++index)
  {
    const int width = PlaneWidth(layout, *descriptor, index);
    const int height = PlaneHeight(layout, *descriptor, index);
    if (width <= 0 || height <= 0 || sourcePlanes[index] == nullptr || sourceStrides[index] == 0 ||
        data[index].pixel_stride == 0 ||
        std::llabs(static_cast<long long>(sourceStrides[index])) <
            static_cast<long long>(width) * data[index].pixel_stride)
    {
      logEnhancementFailure("PLANE_DATA_OR_STRIDE", index);
      logImport("PLANE_LAYOUT", "PLANE_DATA_OR_STRIDE",
                LibplaceboOperationStatus::INVALID_REQUEST, index);
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    }
    data[index].width = width;
    data[index].height = height;
    // Source pointers are synchronously consumed by the upload. The optional
    // lifetime below protects the decoded contributor object, never a raw
    // pointer supplied to libplacebo for later use.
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
    const pl_fmt format = api.planeFindFormat(backend.gpu, componentMapping, &data[index]);
    if (format == nullptr)
    {
      logEnhancementFailure("PLANE_FORMAT_UNAVAILABLE", index);
      logImport("PLANE_LAYOUT", "PLANE_FORMAT_UNAVAILABLE",
                LibplaceboOperationStatus::UNSUPPORTED, index);
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    }
    if (uploadDiagnostics)
    {
      uint8_t componentSize{};
      for (const auto size : data[index].component_size)
        componentSize = std::max(componentSize, static_cast<uint8_t>(size));
      uploadDiagnostics->planes.emplace_back(LibplaceboSoftwareUploadPlaneDiagnostic{
          reinterpret_cast<uintptr_t>(sourcePlanes[index]),
          reinterpret_cast<uintptr_t>(data[index].pixels), sourceStrides[index],
          data[index].row_stride, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
          static_cast<uint64_t>(width) * data[index].pixel_stride, componentSize,
          format->name ? format->name : "unknown"});
    }
    images.push_back({static_cast<uint32_t>(index), static_cast<uint32_t>(width),
                      static_cast<uint32_t>(height)});
    formats.push_back(format);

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
      logEnhancementFailure("IMPORTED_PLANE_LAYOUT", index);
      logImport("PLANE_LAYOUT", "IMPORTED_PLANE_LAYOUT",
                LibplaceboOperationStatus::UNSUPPORTED, index);
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    }

    if (layout.pixelStructure.IsSpecified() &&
        planeLayout.componentCount !=
            layout.pixelStructure.planes[index].componentCount)
    {
      logEnhancementFailure("SOURCE_IMPORT_COMPONENT_TOPOLOGY", index);
      logImport("PLANE_LAYOUT", "SOURCE_IMPORT_COMPONENT_TOPOLOGY",
                LibplaceboOperationStatus::UNSUPPORTED, index);
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    }

    importedLayout.planes.push_back(planeLayout);
  }

  LibplaceboImportedResourceBundle candidate{
      resource, executionContext, LibplaceboFrameImporterKind::SOFTWARE, std::move(images),
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(importedLayout), std::nullopt, std::move(sourceLifetime),
      std::move(uploadDiagnostics)};
  candidate.planes.reserve(planeCount);
  for (int index = 0; index < planeCount; ++index)
  {
    LibplaceboImportedPlane imported{candidate.images[index], {}, nullptr, std::nullopt};
    const SoftwareTextureCompatibilityKey key{data[index].width, data[index].height,
                                              formats[index]};
    imported.texture = importer.TakeReusableTexture(backend, key);
    const pl_tex suppliedTexture = imported.texture;
    if (!api.uploadPlane(backend.gpu, &imported.plane, &imported.texture, &data[index]))
    {
      importer.RecordUploadOutcome(suppliedTexture, imported.texture);
      logEnhancementFailure("PLANE_UPLOAD", index);
      logImport("PLANE_UPLOAD", "PLANE_UPLOAD", LibplaceboOperationStatus::BACKEND_ERROR, index);
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(api, backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    importer.RecordUploadOutcome(suppliedTexture, imported.texture);
    imported.softwareTextureKey = key;
    imported.plane.shift_x = 0;
    imported.plane.shift_y = 0;
    imported.plane.flipped = sourceStrides[index] < 0;
    if (imported.texture == nullptr || imported.plane.texture != imported.texture)
    {
      logEnhancementFailure("UPLOADED_TEXTURE_IDENTITY", index);
      logImport("UPLOADED_TEXTURE_IDENTITY", "UPLOADED_TEXTURE_IDENTITY",
                LibplaceboOperationStatus::BACKEND_ERROR, index);
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(api, backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    const auto& expected = candidate.layout.planes[index];
    if (imported.plane.components != expected.componentCount ||
        !std::equal(std::begin(imported.plane.component_mapping),
                    std::begin(imported.plane.component_mapping) + imported.plane.components,
                    expected.componentMapping.begin()))
    {
      logEnhancementFailure("UPLOADED_COMPONENT_MAPPING", index);
      logImport("UPLOADED_COMPONENT_MAPPING", "UPLOADED_COMPONENT_MAPPING",
                LibplaceboOperationStatus::BACKEND_ERROR, index);
      candidate.planes.push_back(std::move(imported));
      DestroyCandidate(api, backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }
    candidate.planes.push_back(std::move(imported));
  }

  logImport("SUCCESS", "SUCCESS", LibplaceboOperationStatus::SUCCESS, -1);
  return {LibplaceboOperationStatus::SUCCESS, std::move(candidate)};
}
} // namespace

LibplaceboUploadApi DefaultLibplaceboUploadApi()
{
  return {pl_plane_find_fmt, pl_upload_plane, pl_tex_destroy};
}


std::optional<LibplaceboSoftwareFormatCapability> DescribeSoftwareFormatCapability(
    AVPixelFormat format)
{
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);
  const int planes = av_pix_fmt_count_planes(format);

  if (descriptor == nullptr || (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) || planes <= 0 ||
      planes > YuvImage::MAX_PLANES)
  {
    return std::nullopt;
  }

  std::array<pl_plane_data, 4> mappedPlanes{};
  pl_bit_encoding bitEncoding{};

  if (pl_plane_data_from_pixfmt(mappedPlanes.data(), &bitEncoding, format) != planes ||
      bitEncoding.sample_depth <= 0 || bitEncoding.color_depth <= 0 || bitEncoding.bit_shift < 0 ||
      bitEncoding.sample_depth > std::numeric_limits<uint8_t>::max() ||
      bitEncoding.color_depth > std::numeric_limits<uint8_t>::max() ||
      bitEncoding.bit_shift > std::numeric_limits<uint8_t>::max())
  {
    return std::nullopt;
  }

  return LibplaceboSoftwareFormatCapability{
      format,
      static_cast<uint8_t>(planes),
      static_cast<uint8_t>(bitEncoding.color_depth),
      static_cast<uint8_t>(bitEncoding.sample_depth),
      static_cast<uint8_t>(bitEncoding.bit_shift)};
}

std::vector<AVPixelFormat> GetMapperQualifiedSoftwareFormats()
{
  // This array is deliberately a candidate corpus, not a capability table.
  // Legacy Linux renderers establish that these families are meaningful Kodi
  // inputs; libplacebo's mapper remains the authority for standalone
  // advertisement.
  static constexpr std::array candidates{
      AV_PIX_FMT_YUV420P,
      AV_PIX_FMT_YUV420P9,
      AV_PIX_FMT_YUV420P10,
      AV_PIX_FMT_YUV420P12,
      AV_PIX_FMT_YUV420P14,
      AV_PIX_FMT_YUV420P16,

      AV_PIX_FMT_YUV422P,
      AV_PIX_FMT_YUV422P9,
      AV_PIX_FMT_YUV422P10,
      AV_PIX_FMT_YUV422P12,
      AV_PIX_FMT_YUV422P14,
      AV_PIX_FMT_YUV422P16,

      AV_PIX_FMT_YUV444P,
      AV_PIX_FMT_YUV444P9,
      AV_PIX_FMT_YUV444P10,
      AV_PIX_FMT_YUV444P12,
      AV_PIX_FMT_YUV444P14,
      AV_PIX_FMT_YUV444P16,

      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_P012,
      AV_PIX_FMT_P016,

      AV_PIX_FMT_GBRP,
      AV_PIX_FMT_GBRP10,
      AV_PIX_FMT_GBRP12,

      AV_PIX_FMT_YUYV422,
      AV_PIX_FMT_UYVY422,
  };

  std::vector<AVPixelFormat> formats;
  formats.reserve(candidates.size());

  for (const AVPixelFormat format : candidates)
  {
    if (DescribeSoftwareFormatCapability(format))
      formats.push_back(format);
  }

  return formats;
}


CSoftwareFrameImporter::CSoftwareFrameImporter(LibplaceboUploadApi api)
  : CSoftwareFrameImporter(0, api)
{
}

CSoftwareFrameImporter::CSoftwareFrameImporter(LibplaceboUploadApi api,
                                               std::size_t reusableTextureCapacity)
  : CSoftwareFrameImporter(reusableTextureCapacity, api)
{
}

CSoftwareFrameImporter::CSoftwareFrameImporter(std::size_t reusableTextureCapacity,
                                               LibplaceboUploadApi api)
  : m_api(api), m_reusableTextureCapacity(reusableTextureCapacity)
{
}

pl_tex CSoftwareFrameImporter::TakeReusableTexture(
    const LibplaceboBackendSnapshot& backend, const SoftwareTextureCompatibilityKey& key)
{
  const auto it = std::find_if(
      m_reusableTextures.rbegin(), m_reusableTextures.rend(),
      [&backend, &key](const auto& reusable)
      {
        return reusable.gpu == backend.gpu &&
               reusable.executionContext == backend.executionContext && reusable.key == key;
      });
  if (it == m_reusableTextures.rend())
  {
    ++m_poolMisses;
    return nullptr;
  }

  const pl_tex texture = it->texture;
  m_reusableTextures.erase(std::prev(it.base()));
  ++m_poolHits;
  return texture;
}

void CSoftwareFrameImporter::RecordUploadOutcome(pl_tex suppliedTexture, pl_tex uploadedTexture)
{
  if (suppliedTexture == nullptr)
    ++m_freshUploads;
  else if (uploadedTexture != suppliedTexture)
    ++m_compatibilityMismatches;
}

void CSoftwareFrameImporter::RetainOrDestroyTexture(
    pl_gpu gpu,
    const GraphicsExecutionContextIdentity& executionContext,
    pl_tex texture,
    const SoftwareTextureCompatibilityKey& key)
{
  if (texture == nullptr)
    return;

  if (m_reusableTextures.size() < m_reusableTextureCapacity)
  {
    m_reusableTextures.push_back({texture, key, gpu, executionContext});
    m_maxReusableTextureCount = std::max(m_maxReusableTextureCount, m_reusableTextures.size());
    return;
  }

  if (m_reusableTextureCapacity != 0)
  {
    const auto duplicate = std::find_if(
        m_reusableTextures.begin(), m_reusableTextures.end(),
        [&key, gpu, &executionContext](const auto& reusable) {
          return reusable.key == key && reusable.gpu == gpu &&
                 reusable.executionContext == executionContext;
        });
    if (duplicate == m_reusableTextures.end())
    {
      const auto sameBackend = std::find_if(
          m_reusableTextures.begin(), m_reusableTextures.end(),
          [gpu, &executionContext](const auto& reusable) {
            return reusable.gpu == gpu && reusable.executionContext == executionContext;
          });
      if (sameBackend == m_reusableTextures.end())
      {
        // A stale entry can only be destroyed by its creating backend/context.
        // Fail closed for this incoming texture rather than destroying through
        // a replacement context.
        m_api.destroyTexture(gpu, &texture);
        ++m_poolEvictions;
        return;
      }

      // All entries are free here. Replace one old allocation class with the
      // current one so geometry/format transitions remain bounded and useful.
      auto evicted = sameBackend;
      m_api.destroyTexture(evicted->gpu, &evicted->texture);
      m_reusableTextures.erase(evicted);
      ++m_poolEvictions;
      m_reusableTextures.push_back({texture, key, gpu, executionContext});
      m_maxReusableTextureCount = std::max(m_maxReusableTextureCount, m_reusableTextures.size());
      return;
    }
  }

  // The pool already retains this allocation class, so the incoming free
  // texture is the least useful duplicate. It is never in flight.
  m_api.destroyTexture(gpu, &texture);
  ++m_poolEvictions;
}

LibplaceboFrameImportAdmission CSoftwareFrameImporter::CanImport(
    const LibplaceboFrameImportRequest& request) const
{
  const auto logAdmission = [&](LibplaceboFrameImportAdmission admission, const char* reason) {
    const auto* picture = request.picture;
    const auto* layout = picture ? &picture->sourceColorState.layout : nullptr;
    const auto layoutKind = layout ? static_cast<int>(layout->kind) : -1;
    const auto pixelFormat = layout ? static_cast<int>(layout->pixelFormat) : -1;
    const auto planeCount = layout ? static_cast<int>(layout->planeCount) : 0;
    const auto sampleDepth = layout ? static_cast<int>(layout->sampleDepth) : 0;
    const auto storageDepth = layout ? static_cast<int>(layout->storageDepth) : 0;
    const auto bitShift = layout ? static_cast<int>(layout->packing.bitShift) : 0;
    const bool pixelStructureSpecified = layout && layout->pixelStructure.IsSpecified();
    const bool pixelStructureValid = layout && layout->pixelStructure.IsStructurallyValid();
    const bool executionContextMatch = request.expectedExecutionContext.IsValid() &&
                                       request.backend.executionContext.IsValid() &&
                                       request.expectedExecutionContext ==
                                           request.backend.executionContext;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=SOFTWARE_CAN_IMPORT admission={}({}) reason={} "
               "layoutKind={} pixelFormat={} planeCount={} sampleDepth={} storageDepth={} "
               "bitShift={} pixelStructureSpecified={} pixelStructureValid={} "
               "videoBufferPresent={} readinessPresent={} readinessKind={} readinessValid={} "
               "executionContextMatch={}",
               ImportAdmissionName(admission), static_cast<int>(admission), reason, layoutKind,
               pixelFormat, planeCount, sampleDepth, storageDepth, bitShift,
               pixelStructureSpecified, pixelStructureValid, picture && picture->videoBuffer != nullptr,
               request.readiness.has_value(),
               request.readiness ? static_cast<int>(request.readiness->kind) : -1,
               request.readiness && request.readiness->IsStructurallyValid(), executionContextMatch);
    return admission;
  };

  if (!request.expectedExecutionContext.IsValid() || !request.backend.IsReady())
    return logAdmission(LibplaceboFrameImportAdmission::INVALID_REQUEST,
                        "REQUEST_OR_BACKEND_INVALID");
  if (request.expectedExecutionContext != request.backend.executionContext)
    return logAdmission(LibplaceboFrameImportAdmission::STALE_CONTEXT, "CONTEXT_MISMATCH");
  if (request.picture == nullptr || !request.resource.IsStructurallyValid())
    return logAdmission(LibplaceboFrameImportAdmission::INVALID_REQUEST,
                        "PICTURE_OR_RESOURCE_INVALID");
  if (ValidateProducerReadiness(request.readiness ? &*request.readiness : nullptr,
                                request.resource, request.backend.executionContext.physicalDevice,
                                request.expectedExecutionContext) !=
      ProducerReadinessValidation::READY)
    return logAdmission(LibplaceboFrameImportAdmission::STALE_CONTEXT,
                        "READINESS_NOT_READY");
  if (request.picture->videoBuffer == nullptr || !IsSoftwarePicture(*request.picture))
    return logAdmission(LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE,
                        "VIDEO_BUFFER_OR_SOFTWARE_PICTURE_UNSUPPORTED");

  const auto& layout = request.picture->sourceColorState.layout;
  const auto capability = DescribeSoftwareFormatCapability(layout.pixelFormat);
  if (!capability || capability->pixelFormat != layout.pixelFormat ||
      capability->planeCount != layout.planeCount ||
      capability->sampleDepth != layout.sampleDepth ||
      capability->storageDepth != layout.storageDepth ||
      capability->bitShift != layout.packing.bitShift)
  {
    return logAdmission(LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE,
                        "SOFTWARE_FORMAT_CAPABILITY_MISMATCH");
  }

  const int planes = av_pix_fmt_count_planes(layout.pixelFormat);
  if (planes <= 0 || planes > YuvImage::MAX_PLANES || layout.planeCount != planes)
    return logAdmission(LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE,
                        "PLANE_COUNT_UNSUPPORTED");

  if (layout.pixelStructure.IsSpecified() &&
      (!layout.pixelStructure.IsStructurallyValid() ||
       layout.pixelStructure.planeCount != layout.planeCount ||
       layout.pixelStructure.sampleDepth != layout.sampleDepth))
  {
    return logAdmission(LibplaceboFrameImportAdmission::INVALID_REQUEST,
                        "PIXEL_STRUCTURE_INVALID");
  }

  return logAdmission(LibplaceboFrameImportAdmission::ACCEPTED, "ACCEPTED");
}

LibplaceboFrameImportResult CSoftwareFrameImporter::Import(
    const LibplaceboFrameImportRequest& request)
{
  const auto admission = CanImport(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=SOFTWARE_IMPORT substage=IMPORT_PRECONDITION "
               "status={}({}) reason=CAN_IMPORT_REJECTED",
               OperationStatusName(ToImportStatus(admission)),
               static_cast<int>(ToImportStatus(admission)));
    return {ToImportStatus(admission), std::nullopt};
  }

  CVideoBuffer& buffer = *request.picture->videoBuffer;
  CScopedVideoBufferReference bufferReference(buffer);
  CScopedCpuAccess cpuAccess(buffer);

  const auto& layout = request.picture->sourceColorState.layout;
  uint8_t* sourcePlanes[YuvImage::MAX_PLANES]{};
  int sourceStrides[YuvImage::MAX_PLANES]{};
  buffer.GetPlanes(sourcePlanes);
  buffer.GetStrides(sourceStrides);
  return ImportSoftwarePlanes(*this, m_api, request.resource, request.expectedExecutionContext,
                              request.backend, layout, sourcePlanes, sourceStrides);
}

LibplaceboFrameImportAdmission CSoftwareFrameImporter::CanImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request) const
{
  if (!request.IsStructurallyValid())
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  if (!request.contributor->IsValid() || !SecondaryLayout(*request.contributor))
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  return LibplaceboFrameImportAdmission::ACCEPTED;
}

LibplaceboFrameImportResult CSoftwareFrameImporter::ImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request)
{
  const auto admission = CanImportSecondary(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
    return {ToImportStatus(admission), std::nullopt};

  const auto layout = SecondaryLayout(*request.contributor);
  const AVFrame* frame = request.contributor->GetDecodedFrame();
  if (!layout || frame == nullptr)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STAGE5-FEL enhancement import rejected predicate=SECONDARY_FRAME_LAYOUT "
               "identity={}:{} epoch={} framePresent={}",
               request.contributor->GetIdentity().packetSequence,
               request.contributor->GetIdentity().timelineGeneration,
               request.contributor->GetFacts().decoderEpoch, frame != nullptr);
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  uint8_t* sourcePlanes[YuvImage::MAX_PLANES]{};
  int sourceStrides[YuvImage::MAX_PLANES]{};
  for (int index = 0; index < layout->planeCount; ++index)
  {
    sourcePlanes[index] = frame->data[index];
    sourceStrides[index] = frame->linesize[index];
  }
  auto result = ImportSoftwarePlanes(
      *this, m_api, request.resource, request.expectedExecutionContext, request.backend, *layout,
      sourcePlanes, sourceStrides,
      std::make_unique<CSecondaryContributorImportLifetime>(request.contributor));
  if (result.status != LibplaceboOperationStatus::SUCCESS || !result.imported)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STAGE5-FEL enhancement import failed status={} identity={}:{} epoch={} format={} "
               "extent={}x{} planes={}",
               static_cast<int>(result.status), request.contributor->GetIdentity().packetSequence,
               request.contributor->GetIdentity().timelineGeneration,
               request.contributor->GetFacts().decoderEpoch, static_cast<int>(layout->pixelFormat),
               layout->decodedWidth, layout->decodedHeight, layout->planeCount);
  }
  else
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-FEL enhancement import qualified format={} extent={}x{} planes={} textures={}",
               av_get_pix_fmt_name(layout->pixelFormat), layout->decodedWidth, layout->decodedHeight,
               layout->planeCount, result.imported->planes.size());
  }
  return {result.status, std::move(result.imported)};
}

LibplaceboOperationStatus CSoftwareFrameImporter::Retire(LibplaceboImportedResourceBundle& imported,
                                                         const LibplaceboBackendSnapshot& backend)
{
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (imported.importer != Kind() || !imported.HasValidPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;

  for (auto& plane : imported.planes)
  {
    if (!plane.softwareTextureKey)
      return LibplaceboOperationStatus::INVALID_REQUEST;
  }

  for (auto& plane : imported.planes)
  {
    const pl_tex texture = plane.texture;
    plane.texture = nullptr;
    plane.plane = {};
    RetainOrDestroyTexture(backend.gpu, backend.executionContext, texture,
                           *plane.softwareTextureKey);
    plane.softwareTextureKey.reset();
  }
  imported.planes.clear();
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboOperationStatus CSoftwareFrameImporter::DrainReusableTextures(
    const LibplaceboBackendSnapshot& backend)
{
  if (!backend.IsReady())
    return LibplaceboOperationStatus::STALE_CONTEXT;

  for (const auto& reusable : m_reusableTextures)
  {
    if (reusable.gpu != backend.gpu || reusable.executionContext != backend.executionContext)
      return LibplaceboOperationStatus::STALE_CONTEXT;
  }

  for (auto& reusable : m_reusableTextures)
    m_api.destroyTexture(backend.gpu, &reusable.texture);
  const auto diagnostics = GetReusableTextureDiagnostics();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STANDALONE-LIBPLACEBO software-texture-pool hits={} misses={} fresh={} "
             "mismatches={} evictions={} free={} maxFree={} capacity={}",
             diagnostics.poolHits, diagnostics.poolMisses, diagnostics.freshUploads,
             diagnostics.compatibilityMismatches, diagnostics.poolEvictions, diagnostics.currentFree,
             diagnostics.maximumFree, m_reusableTextureCapacity);
  m_reusableTextures.clear();
  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

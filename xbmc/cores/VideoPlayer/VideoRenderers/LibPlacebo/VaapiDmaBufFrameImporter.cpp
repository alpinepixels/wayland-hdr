/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VaapiDmaBufExportAdapter.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "utils/log.h"

#include <array>
#include <chrono>
#include <utility>

#include <drm_fourcc.h>
#include <sys/stat.h>
#include <va/va_drmcommon.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
constexpr std::array<int, 4> Y_MAPPING{PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE,
                                       PL_CHANNEL_NONE};
constexpr std::array<int, 4> UV_MAPPING{PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE,
                                        PL_CHANNEL_NONE};

class CVaapiImportedSourceLifetime final : public IImportedSourceLifetime
{
public:
  CVaapiImportedSourceLifetime(VAAPI::CVaapiRenderPicture& picture,
                               void (*releasePicture)(VAAPI::CVaapiRenderPicture&))
    : m_picture(&picture),
      m_releasePicture(releasePicture)
  {
  }
  ~CVaapiImportedSourceLifetime() override
  {
    if (m_picture != nullptr)
      m_releasePicture(*m_picture);
  }

  CVaapiImportedSourceLifetime(const CVaapiImportedSourceLifetime&) = delete;
  CVaapiImportedSourceLifetime& operator=(const CVaapiImportedSourceLifetime&) = delete;

private:
  VAAPI::CVaapiRenderPicture* m_picture{};
  void (*m_releasePicture)(VAAPI::CVaapiRenderPicture&){};
};

VAStatus ExportSurface(VADisplay display,
                       VASurfaceID surface,
                       uint32_t memoryType,
                       uint32_t flags,
                       VADRMPRIMESurfaceDescriptor* descriptor)
{
  return vaExportSurfaceHandle(display, surface, memoryType, flags, descriptor);
}

VAStatus SyncSurface(VADisplay display, VASurfaceID surface)
{
  return vaSyncSurface(display, surface);
}

void AcquirePicture(VAAPI::CVaapiRenderPicture& picture)
{
  picture.Acquire();
}

void ReleasePicture(VAAPI::CVaapiRenderPicture& picture)
{
  picture.Release();
}

bool IsSupportedPacking(const VideoSourceLayout& layout, bool p010)
{
  return layout.kind == VideoSourceLayoutKind::HARDWARE_PLANES && layout.decodedWidth != 0 &&
         layout.decodedHeight != 0 && layout.planeCount == 2 &&
         layout.sampleDepth == (p010 ? 10 : 8) && layout.storageDepth == (p010 ? 16 : 8) &&
         layout.packing.sampleDepth == layout.sampleDepth &&
         layout.packing.storageDepth == layout.storageDepth &&
         layout.packing.bitShift == (p010 ? 6 : 0);
}

VaapiDmaBufExportResult ExportFailure(LibplaceboOperationStatus status)
{
  return {status, std::nullopt, std::nullopt, {}, {}, {}};
}
} // namespace

CVaapiDmaBufExportAdapter::CVaapiDmaBufExportAdapter()
  : CVaapiDmaBufExportAdapter({ExportSurface, SyncSurface, AcquirePicture, ReleasePicture})
{
}

CVaapiDmaBufExportAdapter::CVaapiDmaBufExportAdapter(VaapiDmaBufExportApi api) : m_api(api)
{
}

uint64_t CVaapiDmaBufExportAdapter::NextExportSequence()
{
  const uint64_t sequence = m_nextExportSequence++;
  if (m_nextExportSequence == 0)
    m_nextExportSequence = 1;
  return sequence == 0 ? m_nextExportSequence++ : sequence;
}

LibplaceboFrameImportAdmission CVaapiDmaBufExportAdapter::CanExport(
    const CVideoBuffer* buffer, const VideoSourceLayout& layout) const
{
  const auto* picture = dynamic_cast<const VAAPI::CVaapiRenderPicture*>(buffer);
  if (picture == nullptr)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  if (!picture->valid || picture->vadsp == nullptr ||
      picture->procPic.videoSurface == VA_INVALID_ID)
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  if (picture->procPic.fourcc == VA_FOURCC_NV12)
    return IsSupportedPacking(layout, false) ? LibplaceboFrameImportAdmission::ACCEPTED
                                             : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  if (picture->procPic.fourcc == VA_FOURCC_P010)
    return IsSupportedPacking(layout, true) ? LibplaceboFrameImportAdmission::ACCEPTED
                                            : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
}

VaapiDmaBufExportResult CVaapiDmaBufExportAdapter::Export(CVideoBuffer& buffer,
                                                          const VideoSourceLayout& layout)
{
  auto* picture = dynamic_cast<VAAPI::CVaapiRenderPicture*>(&buffer);
  if (picture == nullptr || CanExport(picture, layout) != LibplaceboFrameImportAdmission::ACCEPTED)
    return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);

  const ExternalImageExportIdentity exportIdentity{
      NextExportSequence(), static_cast<uint64_t>(picture->procPic.videoSurface)};
  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO VAAPI DMA-BUF export begin sequence={} surface={}",
            exportIdentity.sequence, exportIdentity.sourceResourceId);

  // This is the decoder-surface reuse barrier. It moves into the returned
  // lifetime only after the complete descriptor has been imported.
  m_api.acquirePicture(*picture);
  std::unique_ptr<IImportedSourceLifetime> lifetime{
      std::make_unique<CVaapiImportedSourceLifetime>(*picture, m_api.releasePicture)};

  VADRMPRIMESurfaceDescriptor vaDescriptor{};
  const VAStatus exportStatus = m_api.exportSurface(
      picture->vadsp, picture->procPic.videoSurface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
      VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &vaDescriptor);
  if (exportStatus != VA_STATUS_SUCCESS)
    return ExportFailure(LibplaceboOperationStatus::EXTERNAL_EXPORT_FAILED);

  // Adopt every returned FD before any validation or synchronization. The
  // neutral descriptor owns each original FD and closes it on all failures.
  ExternalImageDescriptor descriptor;
  descriptor.width = layout.decodedWidth;
  descriptor.height = layout.decodedHeight;
  descriptor.sourceFormat = {static_cast<uint32_t>(vaDescriptor.fourcc)};
  if (vaDescriptor.num_objects == 0 || vaDescriptor.num_objects > std::size(vaDescriptor.objects))
    return ExportFailure(LibplaceboOperationStatus::MALFORMED_EXTERNAL_DESCRIPTOR);
  descriptor.objects.reserve(vaDescriptor.num_objects);
  for (uint32_t object = 0; object < vaDescriptor.num_objects; ++object)
  {
    const auto& vaObject = vaDescriptor.objects[object];
    const auto modifier = vaObject.drm_format_modifier == DRM_FORMAT_MOD_INVALID
                              ? ExternalImageModifier::ImplicitOrUnknown()
                              : ExternalImageModifier::Explicit(vaObject.drm_format_modifier);
    descriptor.objects.emplace_back(ExternalImageHandle{vaObject.fd}, vaObject.size, modifier);

    struct stat objectStat
    {
    };
    const int statResult = fstat(vaObject.fd, &objectStat);
    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF export object sequence={} surface={} "
              "object={} fd={} size={} modifier={:016x} fstat={} stDev={} stIno={}",
              exportIdentity.sequence, exportIdentity.sourceResourceId, object, vaObject.fd,
              vaObject.size, vaObject.drm_format_modifier, statResult,
              statResult == 0 ? static_cast<uint64_t>(objectStat.st_dev) : 0,
              statResult == 0 ? static_cast<uint64_t>(objectStat.st_ino) : 0);
  }
  for (const auto& object : descriptor.objects)
  {
    if (!object.IsStructurallyValid())
      return ExportFailure(LibplaceboOperationStatus::MALFORMED_EXTERNAL_DESCRIPTOR);
  }

  const auto syncStart = std::chrono::steady_clock::now();
  const VAStatus syncStatus = m_api.syncSurface(picture->vadsp, picture->procPic.videoSurface);
  const auto syncElapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - syncStart)
                                 .count();
  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO VAAPI DMA-BUF sync sequence={} surface={} "
            "status={} elapsedNs={}",
            exportIdentity.sequence, exportIdentity.sourceResourceId,
            static_cast<int>(syncStatus), syncElapsedNs);
  if (syncStatus != VA_STATUS_SUCCESS)
    return ExportFailure(LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED);

  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO VAAPI DMA-BUF descriptor sourceFourcc={} "
            "exportedFourcc={} objects={} layers={} extent={}x{}",
            picture->procPic.fourcc, vaDescriptor.fourcc, vaDescriptor.num_objects,
            vaDescriptor.num_layers, vaDescriptor.width, vaDescriptor.height);
  const auto loggedObjects =
      std::min<uint32_t>(vaDescriptor.num_objects, std::size(vaDescriptor.objects));
  for (uint32_t index = 0; index < loggedObjects; ++index)
  {
    const auto& object = vaDescriptor.objects[index];
    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF object={} size={} modifier={:016x}", index,
              object.size, object.drm_format_modifier);
  }
  const auto loggedLayers =
      std::min<uint32_t>(vaDescriptor.num_layers, std::size(vaDescriptor.layers));
  for (uint32_t index = 0; index < loggedLayers; ++index)
  {
    const auto& layer = vaDescriptor.layers[index];
    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF layer={} format={} planes={} "
              "object0={} offset0={} pitch0={}",
              index, layer.drm_format, layer.num_planes, layer.object_index[0], layer.offset[0],
              layer.pitch[0]);
  }

  const bool p010 = picture->procPic.fourcc == VA_FOURCC_P010;
  if (vaDescriptor.fourcc != static_cast<uint32_t>(picture->procPic.fourcc) ||
      vaDescriptor.num_layers != 2)
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected topology: expected fourcc={} "
              "and two layers, got fourcc={} layers={}",
              picture->procPic.fourcc, vaDescriptor.fourcc, vaDescriptor.num_layers);
    return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);
  }

  const std::array<uint32_t, 2> expectedFormats{p010 ? DRM_FORMAT_R16 : DRM_FORMAT_R8,
                                                p010 ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88};
  const std::array<uint32_t, 2> expectedWidths{layout.decodedWidth,
                                               (layout.decodedWidth + 1U) / 2U};
  const std::array<uint32_t, 2> expectedHeights{layout.decodedHeight,
                                                (layout.decodedHeight + 1U) / 2U};
  descriptor.layers.reserve(2);
  for (uint32_t index = 0; index < 2; ++index)
  {
    const auto& layer = vaDescriptor.layers[index];
    if (layer.num_planes != 1 || layer.drm_format != expectedFormats[index] ||
        layer.object_index[0] >= vaDescriptor.num_objects || layer.pitch[0] == 0)
    {
      CLog::Log(LOGWARNING,
                "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected layer={} expectedFormat={} "
                "actualFormat={} planes={} object={} pitch={}",
                index, expectedFormats[index], layer.drm_format, layer.num_planes,
                layer.object_index[0], layer.pitch[0]);
      return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);
    }

    ExternalImageLayerDescriptor exportedLayer;
    exportedLayer.planeIndex = index;
    exportedLayer.format = {layer.drm_format};
    exportedLayer.objectIndex = layer.object_index[0];
    exportedLayer.offset = layer.offset[0];
    exportedLayer.stride = layer.pitch[0];
    exportedLayer.width = expectedWidths[index];
    exportedLayer.height = expectedHeights[index];
    exportedLayer.componentCount = index == 0 ? 1 : 2;
    exportedLayer.componentMapping = index == 0 ? Y_MAPPING : UV_MAPPING;
    exportedLayer.sampleDepth = p010 ? 10 : 8;
    exportedLayer.storageDepth = p010 ? 16 : 8;
    exportedLayer.bitShift = p010 ? 6 : 0;
    descriptor.layers.emplace_back(std::move(exportedLayer));
  }
  if (!descriptor.IsStructurallyValid())
    return ExportFailure(LibplaceboOperationStatus::MALFORMED_EXTERNAL_DESCRIPTOR);

  LibplaceboImportedResourceLayout importedLayout;
  importedLayout.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  importedLayout.decodedWidth = layout.decodedWidth;
  importedLayout.decodedHeight = layout.decodedHeight;
  importedLayout.sampleDepth = p010 ? 10 : 8;
  importedLayout.storageDepth = p010 ? 16 : 8;
  importedLayout.bitShift = p010 ? 6 : 0;
  importedLayout.planes = {{0, expectedWidths[0], expectedHeights[0], 1, Y_MAPPING},
                           {1, expectedWidths[1], expectedHeights[1], 2, UV_MAPPING}};
  if (!importedLayout.IsStructurallyValid())
    return ExportFailure(LibplaceboOperationStatus::MALFORMED_EXTERNAL_DESCRIPTOR);

  const ExternalImageDeviceDomainIdentity decodeDomain{picture->renderNodeDeviceIdentity};
  if (!decodeDomain.IsValid())
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected missing decoder device domain "
              "for exported surface fourcc={}",
              vaDescriptor.fourcc);
    return ExportFailure(LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  }

  return {LibplaceboOperationStatus::SUCCESS, std::move(descriptor), std::move(importedLayout), decodeDomain, std::move(lifetime), exportIdentity};
}

CVaapiDmaBufFrameImporter::CVaapiDmaBufFrameImporter(
    ILibplaceboBackend& backend,
    const IExternalImageDeviceDomainProvider& importDomain,
    IVaapiDmaBufExportAdapter& exporter,
    COpenGLLibplaceboDmaBufImporter importer)
  : m_backend(backend),
    m_importDomain(importDomain),
    m_exporter(exporter),
    m_importer(std::move(importer))
{
}

LibplaceboFrameImportAdmission CVaapiDmaBufFrameImporter::CanImport(
    const LibplaceboFrameImportRequest& request) const
{
  if (!request.IsStructurallyValid())
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  if (request.picture->videoBuffer == nullptr)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  return m_exporter.CanExport(request.picture->videoBuffer,
                              request.picture->sourceColorState.layout);
}

LibplaceboFrameImportResult CVaapiDmaBufFrameImporter::Import(
    const LibplaceboFrameImportRequest& request)
{
  const auto admission = CanImport(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    return {admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
                ? LibplaceboOperationStatus::STALE_CONTEXT
            : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE
                ? LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  }

  // The exporter acquires the exact decoded-picture reference before it calls
  // VAAPI. Its result owns that reference until this importer atomically moves
  // it beneath a published bundle.
  auto exported =
      m_exporter.Export(*request.picture->videoBuffer, request.picture->sourceColorState.layout);
  if (exported.status != LibplaceboOperationStatus::SUCCESS || !exported.descriptor ||
      !exported.layout || !exported.sourceLifetime)
    return {exported.status, std::nullopt};

  const auto liveBackend = m_backend.Snapshot();
  if (!liveBackend.IsReady() || liveBackend.executionContext != request.expectedExecutionContext ||
      liveBackend.executionDomain != request.backend.executionDomain)
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  const auto executionLease = m_backend.AcquireExecutionLease(request.expectedExecutionContext,
                                                              liveBackend.executionDomain);
  if (!executionLease.IsAccepted())
  {
    return {executionLease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
                ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
            : executionLease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
                ? LibplaceboOperationStatus::RETRY_LATER
                : LibplaceboOperationStatus::STALE_CONTEXT,
            std::nullopt};
  }

  const auto importDomain = m_importDomain.DeviceDomain();
  const auto domainAdmission =
      AdmitExternalImageDeviceDomain(exported.decodeDeviceDomain, importDomain);
  if (domainAdmission != ExternalImageDeviceDomainAdmission::ACCEPTED)
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected device domain decode={} import={} "
              "admission={}",
              exported.decodeDeviceDomain.value, importDomain.value,
              static_cast<int>(domainAdmission));
    return {LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN, std::nullopt};
  }

  LibplaceboDmaBufImportRequest directRequest{
      &*exported.descriptor, request.resource, request.expectedExecutionContext,
      liveBackend,           executionLease,   importDomain,
      *exported.layout,      exported.exportIdentity};
  auto direct = m_importer.Import(directRequest);
  if (direct.status != LibplaceboOperationStatus::SUCCESS || !direct.imported)
    return {direct.status, std::nullopt};

  // Source-lifetime ownership transfers only after the complete direct import
  // is constructed. All earlier paths let the export-result destructor release
  // its acquired decoder reference and descriptor-owned FDs exactly once.
  direct.imported->sourceLifetime = std::move(exported.sourceLifetime);
  return {LibplaceboOperationStatus::SUCCESS, std::move(direct.imported)};
}

LibplaceboOperationStatus CVaapiDmaBufFrameImporter::Retire(
    LibplaceboImportedResourceBundle& imported, const LibplaceboBackendSnapshot& backend)
{
  return m_importer.Retire(imported, backend);
}

} // namespace KODI::VIDEO::LIBPLACEBO

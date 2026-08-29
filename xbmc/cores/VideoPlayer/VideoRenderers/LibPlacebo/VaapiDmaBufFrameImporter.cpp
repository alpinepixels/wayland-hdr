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



uint32_t ExpectedSeparatedLayerDrmFormat(uint8_t componentCount,
                                         uint8_t storageDepth)
{
  if (storageDepth == 8)
  {
    if (componentCount == 1)
      return DRM_FORMAT_R8;

    if (componentCount == 2)
      return DRM_FORMAT_GR88;
  }

  if (storageDepth == 16)
  {
    if (componentCount == 1)
      return DRM_FORMAT_R16;

    if (componentCount == 2)
      return DRM_FORMAT_GR1616;
  }

  return 0;
}



bool IsQualifiedHardwareSourceLayout(
    const KODI::VIDEO::VideoSourceLayout& layout)
{
  if (layout.kind !=
      VideoSourceLayoutKind::HARDWARE_PLANES)
  {
    return false;
  }

  const auto decodedImage =
      KODI::VIDEO::DescribeDecodedImage(
          layout);

  if (!decodedImage)
    return false;

  for (const auto& plane :
       decodedImage->planes)
  {
    if (ExpectedSeparatedLayerDrmFormat(
            plane.componentCount,
            decodedImage->packing.storageDepth) == 0)
    {
      return false;
    }
  }

  return true;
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
  const auto* picture =
      dynamic_cast<const VAAPI::CVaapiRenderPicture*>(buffer);

  if (picture == nullptr)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

  if (!picture->valid ||
      picture->vadsp == nullptr ||
      picture->procPic.videoSurface == VA_INVALID_ID)
  {
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }

  if (!IsQualifiedHardwareSourceLayout(layout))
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

  // Runtime admission is intentionally limited to the currently qualified
  // NV12/P010 VA transport paths. The fourcc is transport identity only;
  // broader VA formats require independent decoder, transport and backend
  // qualification before they can be admitted.
  switch (picture->procPic.fourcc)
  {
    case VA_FOURCC_NV12:
      return layout.pixelFormat == AV_PIX_FMT_NV12
                 ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

    case VA_FOURCC_P010:
      return layout.pixelFormat == AV_PIX_FMT_P010
                 ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

    default:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
}


VaapiDmaBufExportResult
CVaapiDmaBufExportAdapter::Export(
    CVideoBuffer& buffer,
    const VideoSourceLayout& layout)
{
  auto* picture =
      dynamic_cast<VAAPI::CVaapiRenderPicture*>(
          &buffer);

  if (picture == nullptr ||
      CanExport(
          picture,
          layout) !=
          LibplaceboFrameImportAdmission::ACCEPTED)
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            UNSUPPORTED_SOURCE_RESOURCE);
  }

  auto decodedImage =
      KODI::VIDEO::DescribeDecodedImage(
          layout);

  if (!decodedImage)
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            UNSUPPORTED_SOURCE_RESOURCE);
  }

  const ExternalImageExportIdentity
      exportIdentity{
          NextExportSequence(),
          static_cast<uint64_t>(
              picture->procPic.videoSurface)};

  CLog::Log(
      LOGDEBUG,
      "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
      "export begin sequence={} surface={}",
      exportIdentity.sequence,
      exportIdentity.sourceResourceId);

  // Decoder-surface reuse barrier.
  // Ownership semantics are unchanged.
  m_api.acquirePicture(*picture);

  std::unique_ptr<IImportedSourceLifetime>
      lifetime{
          std::make_unique<
              CVaapiImportedSourceLifetime>(
              *picture,
              m_api.releasePicture)};

  VADRMPRIMESurfaceDescriptor
      vaDescriptor{};

  const VAStatus exportStatus =
      m_api.exportSurface(
          picture->vadsp,
          picture->procPic.videoSurface,
          VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
          VA_EXPORT_SURFACE_READ_ONLY |
              VA_EXPORT_SURFACE_SEPARATE_LAYERS,
          &vaDescriptor);

  if (exportStatus != VA_STATUS_SUCCESS)
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            EXTERNAL_EXPORT_FAILED);
  }

  ExternalImageDescriptor descriptor;

  // Physical transport extent comes from the
  // actual exported VA descriptor, not a copy
  // of source semantic truth.
  descriptor.width =
      vaDescriptor.width;

  descriptor.height =
      vaDescriptor.height;

  descriptor.sourceFormat = {
      static_cast<uint32_t>(
          vaDescriptor.fourcc)};

  if (vaDescriptor.num_objects == 0 ||
      vaDescriptor.num_objects >
          std::size(vaDescriptor.objects))
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            MALFORMED_EXTERNAL_DESCRIPTOR);
  }

  descriptor.objects.reserve(
      vaDescriptor.num_objects);

  // Adopt every returned FD before any later
  // failure point.
  for (uint32_t objectIndex = 0;
       objectIndex <
           vaDescriptor.num_objects;
       ++objectIndex)
  {
    const auto& vaObject =
        vaDescriptor.objects[
            objectIndex];

    const auto modifier =
        vaObject.drm_format_modifier ==
                DRM_FORMAT_MOD_INVALID
            ? ExternalImageModifier::
                  ImplicitOrUnknown()
            : ExternalImageModifier::
                  Explicit(
                      vaObject
                          .drm_format_modifier);

    descriptor.objects.emplace_back(
        ExternalImageHandle{
            vaObject.fd},
        vaObject.size,
        modifier);

    struct stat objectStat
    {
    };

    const int statResult =
        fstat(
            vaObject.fd,
            &objectStat);

    CLog::Log(
        LOGDEBUG,
        "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
        "export object sequence={} surface={} "
        "object={} fd={} size={} modifier={:016x} "
        "fstat={} stDev={} stIno={}",
        exportIdentity.sequence,
        exportIdentity.sourceResourceId,
        objectIndex,
        vaObject.fd,
        vaObject.size,
        vaObject.drm_format_modifier,
        statResult,
        statResult == 0
            ? static_cast<uint64_t>(
                  objectStat.st_dev)
            : 0,
        statResult == 0
            ? static_cast<uint64_t>(
                  objectStat.st_ino)
            : 0);
  }

  for (const auto& object :
       descriptor.objects)
  {
    if (!object.IsStructurallyValid())
    {
      return ExportFailure(
          LibplaceboOperationStatus::
              MALFORMED_EXTERNAL_DESCRIPTOR);
    }
  }

  const auto syncStart =
      std::chrono::steady_clock::now();

  const VAStatus syncStatus =
      m_api.syncSurface(
          picture->vadsp,
          picture->procPic.videoSurface);

  const auto syncElapsedNs =
      std::chrono::duration_cast<
          std::chrono::nanoseconds>(
          std::chrono::steady_clock::now()
          - syncStart)
          .count();

  CLog::Log(
      LOGDEBUG,
      "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
      "sync sequence={} surface={} "
      "status={} elapsedNs={}",
      exportIdentity.sequence,
      exportIdentity.sourceResourceId,
      static_cast<int>(
          syncStatus),
      syncElapsedNs);

  if (syncStatus != VA_STATUS_SUCCESS)
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            EXTERNAL_SYNC_FAILED);
  }

  CLog::Log(
      LOGDEBUG,
      "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
      "descriptor sourceFourcc={} exportedFourcc={} "
      "objects={} layers={} exported={}x{} "
      "decoded={}x{}",
      picture->procPic.fourcc,
      vaDescriptor.fourcc,
      vaDescriptor.num_objects,
      vaDescriptor.num_layers,
      vaDescriptor.width,
      vaDescriptor.height,
      decodedImage->decodedWidth,
      decodedImage->decodedHeight);

  // Reconcile independently-owned facts.
  if (vaDescriptor.fourcc !=
          static_cast<uint32_t>(
              picture->procPic.fourcc) ||
      vaDescriptor.width !=
          decodedImage->decodedWidth ||
      vaDescriptor.height !=
          decodedImage->decodedHeight ||
      vaDescriptor.num_layers !=
          decodedImage->planes.size() ||
      vaDescriptor.num_layers >
          std::size(
              vaDescriptor.layers))
  {
    CLog::Log(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
        "rejected neutral/physical topology "
        "transportFourcc={} exportedFourcc={} "
        "sourcePlanes={} exportedLayers={} "
        "decoded={}x{} exported={}x{}",
        picture->procPic.fourcc,
        vaDescriptor.fourcc,
        decodedImage->planes.size(),
        vaDescriptor.num_layers,
        decodedImage->decodedWidth,
        decodedImage->decodedHeight,
        vaDescriptor.width,
        vaDescriptor.height);

    return ExportFailure(
        LibplaceboOperationStatus::
            UNSUPPORTED_EXTERNAL_TOPOLOGY);
  }

  descriptor.layers.reserve(
      decodedImage->planes.size());

  for (std::size_t index = 0;
       index <
           decodedImage->planes.size();
       ++index)
  {
    const auto& decodedPlane =
        decodedImage->planes[index];

    const uint32_t expectedDrmFormat =
        ExpectedSeparatedLayerDrmFormat(
            decodedPlane.componentCount,
            decodedImage
                ->packing.storageDepth);

    if (expectedDrmFormat == 0)
    {
      return ExportFailure(
          LibplaceboOperationStatus::
              UNSUPPORTED_EXTERNAL_TOPOLOGY);
    }

    const auto& layer =
        vaDescriptor.layers[index];

    // Physical transport qualification only.
    if (layer.num_planes != 1 ||
        layer.drm_format !=
            expectedDrmFormat ||
        layer.object_index[0] >=
            vaDescriptor.num_objects ||
        layer.pitch[0] == 0)
    {
      CLog::Log(
          LOGWARNING,
          "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
          "rejected physical layer={} "
          "expectedFormat={} actualFormat={} "
          "planes={} object={} pitch={}",
          index,
          expectedDrmFormat,
          layer.drm_format,
          layer.num_planes,
          layer.object_index[0],
          layer.pitch[0]);

      return ExportFailure(
          LibplaceboOperationStatus::
              UNSUPPORTED_EXTERNAL_TOPOLOGY);
    }

    ExternalImageLayerDescriptor
        exportedLayer;

    exportedLayer.planeIndex =
        decodedPlane.planeIndex;

    exportedLayer.format = {
        layer.drm_format};

    exportedLayer.objectIndex =
        layer.object_index[0];

    exportedLayer.offset =
        layer.offset[0];

    exportedLayer.stride =
        layer.pitch[0];

    descriptor.layers.emplace_back(
        std::move(exportedLayer));
  }

  if (!descriptor.IsStructurallyValid())
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            MALFORMED_EXTERNAL_DESCRIPTOR);
  }

  const ExternalImageDeviceDomainIdentity
      decodeDomain{
          picture
              ->renderNodeDeviceIdentity};

  if (!decodeDomain.IsValid())
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  }

  return {
      LibplaceboOperationStatus::SUCCESS,
      std::move(descriptor),
      std::move(*decodedImage),
      decodeDomain,
      std::move(lifetime),
      exportIdentity};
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
      !exported.decodedImage || !exported.sourceLifetime)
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
      *exported.decodedImage, exported.exportIdentity};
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

LibplaceboPreparedImportIssueResult CVaapiDmaBufFrameImporter::IssuePrepared(
    LibplaceboImportedResourceBundle& imported, const LibplaceboBackendSnapshot& backend)
{
  return m_importer.IssueStagingCopies(imported, backend);
}

} // namespace KODI::VIDEO::LIBPLACEBO

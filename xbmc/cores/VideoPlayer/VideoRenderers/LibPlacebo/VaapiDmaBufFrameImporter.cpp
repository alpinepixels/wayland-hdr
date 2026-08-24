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
#include <limits>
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

int ToLibplaceboComponent(
    KODI::VIDEO::VideoSourceComponentSemantic semantic)
{
  switch (semantic)
  {
    case KODI::VIDEO::VideoSourceComponentSemantic::LUMA:
      return PL_CHANNEL_Y;

    case KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_BLUE:
      return PL_CHANNEL_CB;

    case KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_RED:
      return PL_CHANNEL_CR;

    case KODI::VIDEO::VideoSourceComponentSemantic::RED:
      return PL_CHANNEL_R;

    case KODI::VIDEO::VideoSourceComponentSemantic::GREEN:
      return PL_CHANNEL_G;

    case KODI::VIDEO::VideoSourceComponentSemantic::BLUE:
      return PL_CHANNEL_B;

    case KODI::VIDEO::VideoSourceComponentSemantic::ALPHA:
      return PL_CHANNEL_A;

    default:
      return PL_CHANNEL_NONE;
  }
}

bool BuildSourcePlaneComponentMapping(
    const KODI::VIDEO::VideoSourcePixelStructure& structure,
    uint8_t planeIndex,
    std::array<int, 4>& mapping)
{
  mapping.fill(PL_CHANNEL_NONE);

  if (!structure.IsSpecified() ||
      !structure.IsStructurallyValid() ||
      planeIndex >= structure.planeCount)
  {
    return false;
  }

  const auto expectedComponents =
      structure.planes[planeIndex].componentCount;

  if (expectedComponents == 0 ||
      expectedComponents > mapping.size())
  {
    return false;
  }

  std::size_t mappedComponents = 0;

  for (uint8_t componentIndex = 0;
       componentIndex < structure.componentCount;
       ++componentIndex)
  {
    const auto& component =
        structure.components[componentIndex];

    if (component.planeIndex != planeIndex)
      continue;

    if (mappedComponents >= mapping.size())
      return false;

    const int channel =
        ToLibplaceboComponent(component.semantic);

    if (channel == PL_CHANNEL_NONE)
      return false;

    mapping[mappedComponents++] = channel;
  }

  return mappedComponents == expectedComponents;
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

bool ResolvePlaneExtent(uint32_t fullExtent,
                        uint8_t shift,
                        uint32_t& planeExtent)
{
  if (fullExtent == 0 || shift >= 32)
    return false;

  const uint64_t divisor = uint64_t{1} << shift;
  const uint64_t resolved =
      (static_cast<uint64_t>(fullExtent) + divisor - 1) /
      divisor;

  if (resolved == 0 ||
      resolved > std::numeric_limits<uint32_t>::max())
  {
    return false;
  }

  planeExtent = static_cast<uint32_t>(resolved);
  return true;
}

bool IsQualifiedHardwareSourceLayout(
    const VideoSourceLayout& layout)
{
  if (layout.kind != VideoSourceLayoutKind::HARDWARE_PLANES ||
      !layout.IsStructurallyValid() ||
      layout.decodedWidth == 0 ||
      layout.decodedHeight == 0 ||
      !layout.packing.IsStructurallyValid() ||
      !layout.pixelStructure.IsSpecified() ||
      !layout.pixelStructure.IsStructurallyValid() ||
      layout.pixelStructure.planeCount != layout.planeCount ||
      layout.pixelStructure.sampleDepth != layout.sampleDepth ||
      layout.packing.sampleDepth != layout.sampleDepth ||
      layout.packing.storageDepth != layout.storageDepth)
  {
    return false;
  }

  for (uint8_t plane = 0;
       plane < layout.pixelStructure.planeCount;
       ++plane)
  {
    const auto& sourcePlane =
        layout.pixelStructure.planes[plane];

    std::array<int, 4> mapping{};
    uint32_t width = 0;
    uint32_t height = 0;

    if (!BuildSourcePlaneComponentMapping(
            layout.pixelStructure, plane, mapping) ||
        ExpectedSeparatedLayerDrmFormat(
            sourcePlane.componentCount,
            layout.packing.storageDepth) == 0 ||
        !ResolvePlaneExtent(
            layout.decodedWidth,
            sourcePlane.widthShift,
            width) ||
        !ResolvePlaneExtent(
            layout.decodedHeight,
            sourcePlane.heightShift,
            height))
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

  // FS3-B2 changes semantic authority, not runtime format admission.
  // The fourcc remains transport identity only. P012/P016 and other
  // VA formats are deliberately deferred until the downstream GPU
  // DMA-BUF validator is generalized.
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

  const auto& sourceStructure =
      layout.pixelStructure;

  if (vaDescriptor.fourcc !=
          static_cast<uint32_t>(picture->procPic.fourcc) ||
      vaDescriptor.num_layers != sourceStructure.planeCount ||
      vaDescriptor.num_layers >
          std::size(vaDescriptor.layers))
  {
    CLog::Log(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected topology: "
        "transportFourcc={} exportedFourcc={} "
        "sourcePlanes={} exportedLayers={}",
        picture->procPic.fourcc,
        vaDescriptor.fourcc,
        sourceStructure.planeCount,
        vaDescriptor.num_layers);

    return ExportFailure(
        LibplaceboOperationStatus::
            UNSUPPORTED_EXTERNAL_TOPOLOGY);
  }

  descriptor.layers.reserve(sourceStructure.planeCount);

  LibplaceboImportedResourceLayout importedLayout;
  importedLayout.sourceLayoutKind =
      VideoSourceLayoutKind::HARDWARE_PLANES;
  importedLayout.decodedWidth = layout.decodedWidth;
  importedLayout.decodedHeight = layout.decodedHeight;
  importedLayout.sampleDepth =
      layout.packing.sampleDepth;
  importedLayout.storageDepth =
      layout.packing.storageDepth;
  importedLayout.bitShift =
      layout.packing.bitShift;
  importedLayout.planes.reserve(
      sourceStructure.planeCount);

  for (uint8_t index = 0;
       index < sourceStructure.planeCount;
       ++index)
  {
    const auto& sourcePlane =
        sourceStructure.planes[index];

    std::array<int, 4> componentMapping{};
    uint32_t planeWidth = 0;
    uint32_t planeHeight = 0;

    const uint32_t expectedDrmFormat =
        ExpectedSeparatedLayerDrmFormat(
            sourcePlane.componentCount,
            layout.packing.storageDepth);

    if (expectedDrmFormat == 0 ||
        !BuildSourcePlaneComponentMapping(
            sourceStructure,
            index,
            componentMapping) ||
        !ResolvePlaneExtent(
            layout.decodedWidth,
            sourcePlane.widthShift,
            planeWidth) ||
        !ResolvePlaneExtent(
            layout.decodedHeight,
            sourcePlane.heightShift,
            planeHeight))
    {
      CLog::Log(
          LOGWARNING,
          "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected "
          "source plane topology plane={} components={} "
          "widthShift={} heightShift={} storageDepth={}",
          index,
          sourcePlane.componentCount,
          sourcePlane.widthShift,
          sourcePlane.heightShift,
          layout.packing.storageDepth);

      return ExportFailure(
          LibplaceboOperationStatus::
              UNSUPPORTED_EXTERNAL_TOPOLOGY);
    }

    const auto& layer =
        vaDescriptor.layers[index];

    // VA_EXPORT_SURFACE_SEPARATE_LAYERS is physical descriptor
    // truth. Each source plane must arrive as one separately
    // importable DRM layer. DRM format/object/offset/pitch are
    // retained exactly from the VA descriptor.
    if (layer.num_planes != 1 ||
        layer.drm_format != expectedDrmFormat ||
        layer.object_index[0] >=
            vaDescriptor.num_objects ||
        layer.pitch[0] == 0)
    {
      CLog::Log(
          LOGWARNING,
          "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected "
          "layer={} expectedFormat={} actualFormat={} "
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

    ExternalImageLayerDescriptor exportedLayer;
    exportedLayer.planeIndex = index;

    // Physical import facts: preserve exactly.
    exportedLayer.format = {layer.drm_format};
    exportedLayer.objectIndex =
        layer.object_index[0];
    exportedLayer.offset = layer.offset[0];
    exportedLayer.stride = layer.pitch[0];

    // Semantic source facts: consume existing qualified truth.
    exportedLayer.width = planeWidth;
    exportedLayer.height = planeHeight;
    exportedLayer.componentCount =
        sourcePlane.componentCount;
    exportedLayer.componentMapping =
        componentMapping;
    exportedLayer.sampleDepth =
        layout.packing.sampleDepth;
    exportedLayer.storageDepth =
        layout.packing.storageDepth;
    exportedLayer.bitShift =
        layout.packing.bitShift;

    descriptor.layers.emplace_back(
        std::move(exportedLayer));

    importedLayout.planes.push_back(
        {index,
         planeWidth,
         planeHeight,
         sourcePlane.componentCount,
         componentMapping});
  }

  if (!descriptor.IsStructurallyValid())
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            MALFORMED_EXTERNAL_DESCRIPTOR);
  }

  if (!importedLayout.IsStructurallyValid())
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            MALFORMED_EXTERNAL_DESCRIPTOR);
  }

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

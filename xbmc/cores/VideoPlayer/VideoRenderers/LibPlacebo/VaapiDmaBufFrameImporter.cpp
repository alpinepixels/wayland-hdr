/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VaapiDmaBufExportAdapter.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
}
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <utility>

#include <drm_fourcc.h>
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

// Keep both the exact decoded contributor and any exporter-owned references
// beneath the same imported bundle until the renderer retires the textures.
class CSecondaryVaapiImportedSourceLifetime final : public IImportedSourceLifetime
{
public:
  CSecondaryVaapiImportedSourceLifetime(
      std::shared_ptr<const SecondaryVideoContributorFrame> contributor,
      std::unique_ptr<IImportedSourceLifetime> exported)
    : m_contributor(std::move(contributor)), m_exported(std::move(exported))
  {
  }

private:
  std::shared_ptr<const SecondaryVideoContributorFrame> m_contributor;
  std::unique_ptr<IImportedSourceLifetime> m_exported;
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

struct SecondaryVaapiSurface
{
  VADisplay display{};
  VASurfaceID surface{VA_INVALID_ID};
  ExternalImageDeviceDomainIdentity domain;
  VideoSourceLayout layout;
};

std::optional<SecondaryVaapiSurface> DescribeSecondaryVaapiSurface(
    const AVFrame* frame,
    ExternalImageDeviceDomainIdentity (*deviceIdentity)(const AVBufferRef*))
{
  // The FEL shader samples the EL using BL crop and texture dimensions.
  // Admit only the uncropped, exact P010 geometry qualified by the native probe.
  if (!frame || frame->format != AV_PIX_FMT_VAAPI || !frame->hw_frames_ctx ||
      !frame->hw_frames_ctx->data || frame->hw_frames_ctx->size < sizeof(AVHWFramesContext) ||
      frame->width <= 0 || frame->height <= 0 || frame->crop_left || frame->crop_top ||
      frame->crop_right || frame->crop_bottom || !frame->buf[0])
    return std::nullopt;
  const auto* frames = reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data);
  if (frames->format != AV_PIX_FMT_VAAPI || frames->sw_format != AV_PIX_FMT_P010 ||
      frames->width != frame->width || frames->height != frame->height || !frames->device_ctx ||
      !frames->device_ref || frames->device_ref->size < sizeof(AVHWDeviceContext) ||
      frames->device_ref->data != reinterpret_cast<const uint8_t*>(frames->device_ctx))
    return std::nullopt;
  if (frames->device_ctx->type != AV_HWDEVICE_TYPE_VAAPI || !frames->device_ctx->hwctx)
    return std::nullopt;
  const auto domain = deviceIdentity(frames->device_ref);
  if (!domain.IsValid())
    return std::nullopt;
  const auto* device = static_cast<const AVVAAPIDeviceContext*>(frames->device_ctx->hwctx);
  const auto surfaceValue = reinterpret_cast<uintptr_t>(frame->data[3]);
  if (!device || !device->display || surfaceValue >= VA_INVALID_ID)
    return std::nullopt;
  auto layout = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      frame->width, frame->height, frame->width, frame->height, AV_PIX_FMT_P010).layout;
  layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  if (!IsQualifiedHardwareSourceLayout(layout))
    return std::nullopt;
  return SecondaryVaapiSurface{device->display, static_cast<VASurfaceID>(surfaceValue),
                               domain, std::move(layout)};
}

class CSecondaryVaapiFrameLifetime final : public IImportedSourceLifetime
{
public:
  explicit CSecondaryVaapiFrameLifetime(OwnedSecondaryVideoContributorFrame frame)
    : m_frame(std::move(frame))
  {
  }
private:
  OwnedSecondaryVideoContributorFrame m_frame;
};

VaapiDmaBufExportResult ExportFailure(LibplaceboOperationStatus status)
{
  return {status, std::nullopt, std::nullopt, {}, {}, {}, {}};
}
} // namespace

CVaapiDmaBufExportAdapter::CVaapiDmaBufExportAdapter()
  : CVaapiDmaBufExportAdapter({ExportSurface, SyncSurface, AcquirePicture, ReleasePicture})
{
}

CVaapiDmaBufExportAdapter::CVaapiDmaBufExportAdapter(VaapiDmaBufExportApi api) : m_api(api)
{
  if (!m_api.secondaryDeviceIdentity)
    m_api.secondaryDeviceIdentity = VAAPI::CDecoder::SecondaryDecodeDeviceIdentity;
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

  // Runtime admission is intentionally limited to exact neutral source
  // layout/transport pairs. The fourcc is transport identity only; packed
  // and otherwise unqualified VA formats remain rejected.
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

    case VA_FOURCC_P012:
      return layout.pixelFormat == AV_PIX_FMT_P012
                 ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

    case VA_FOURCC_P016:
      return layout.pixelFormat == AV_PIX_FMT_P016
                 ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

    default:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
}


VaapiDmaBufExportResult
CVaapiDmaBufExportAdapter::Export(
    CVideoBuffer& buffer,
    const VideoSourceLayout& layout,
    const LibplaceboResourceIdentity& resource)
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

  m_api.acquirePicture(*picture);
  auto lifetime = std::make_unique<CVaapiImportedSourceLifetime>(*picture, m_api.releasePicture);
  return ExportNative(picture->vadsp, picture->procPic.videoSurface, picture->procPic.fourcc,
                      picture->renderNodeDeviceIdentity, std::move(lifetime), layout, resource,
                      false);
}

LibplaceboFrameImportAdmission CVaapiDmaBufExportAdapter::CanExportSecondary(
    const SecondaryVideoContributorFrame& contributor) const
{
  return DescribeSecondaryVaapiSurface(contributor.GetDecodedFrame(),
                                       m_api.secondaryDeviceIdentity)
             ? LibplaceboFrameImportAdmission::ACCEPTED
             : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
}

VaapiDmaBufExportResult CVaapiDmaBufExportAdapter::ExportSecondary(
    const SecondaryVideoContributorFrame& contributor, const LibplaceboResourceIdentity& resource)
{
  const auto surface = DescribeSecondaryVaapiSurface(contributor.GetDecodedFrame(),
                                                     m_api.secondaryDeviceIdentity);
  if (!surface)
    return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  OwnedSecondaryVideoContributorFrame frame{av_frame_clone(contributor.GetDecodedFrame())};
  if (!frame)
    return ExportFailure(LibplaceboOperationStatus::EXTERNAL_EXPORT_FAILED);
  auto lifetime = std::make_unique<CSecondaryVaapiFrameLifetime>(std::move(frame));
  return ExportNative(surface->display, surface->surface, VA_FOURCC_P010, surface->domain,
                      std::move(lifetime), surface->layout, resource, true);
}

VaapiDmaBufExportResult CVaapiDmaBufExportAdapter::ExportNative(
    VADisplay display, VASurfaceID surface, uint32_t fourcc,
    const ExternalImageDeviceDomainIdentity& decodeDomain,
    std::unique_ptr<IImportedSourceLifetime> lifetime,
    const VideoSourceLayout& layout, const LibplaceboResourceIdentity& resource,
    bool requireExactExtent)
{
  auto decodedImage = KODI::VIDEO::DescribeDecodedImage(layout);
  if (!decodedImage)
    return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  const ExternalImageExportIdentity exportIdentity{NextExportSequence(),
                                                    static_cast<uint64_t>(surface)};

  VADRMPRIMESurfaceDescriptor
      vaDescriptor{};

  const VAStatus exportStatus =
      m_api.exportSurface(
          display,
          surface,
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

  const VAStatus syncStatus =
      m_api.syncSurface(
          display,
          surface);

  if (syncStatus != VA_STATUS_SUCCESS)
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            EXTERNAL_SYNC_FAILED);
  }

  // Reconcile independently-owned facts. The decoded extent is semantic;
  // the exported VA extent is physical and may include alignment padding.
  if (vaDescriptor.fourcc !=
          static_cast<uint32_t>(
              fourcc) ||
      vaDescriptor.width <
          decodedImage->decodedWidth ||
      vaDescriptor.height <
          decodedImage->decodedHeight ||
      vaDescriptor.num_layers !=
          decodedImage->planes.size() ||
      vaDescriptor.num_layers >
          std::size(
              vaDescriptor.layers))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                              "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
                              "rejected neutral/physical topology coverage "
                              "transportFourcc={} exportedFourcc={} "
                              "sourcePlanes={} exportedLayers={} "
                              "decoded={}x{} exported={}x{}",
                              fourcc, vaDescriptor.fourcc,
                              decodedImage->planes.size(), vaDescriptor.num_layers,
                              decodedImage->decodedWidth, decodedImage->decodedHeight,
                              vaDescriptor.width, vaDescriptor.height);

    return ExportFailure(
        LibplaceboOperationStatus::
            UNSUPPORTED_EXTERNAL_TOPOLOGY);
  }

  // Realize the exported allocation, not only its decoded region. A VA
  // surface is created at the codec's coded extent (for example 1920x1088
  // for 1080-line H.264), and the exported descriptor reports that physical
  // extent. The realizer sizes each imported plane from this description,
  // so describing only the decoded extent produced textures smaller than
  // the hardware allocation the source frame description requires
  // (HARDWARE_ALLOCATION_BELOW_CODED_EXTENT). Express the padding as crop so
  // the visible picture is unchanged and is never widened to the padding;
  // this is the same physical/semantic split the Vulkan-frame importer uses.
  if (vaDescriptor.width != decodedImage->decodedWidth ||
      vaDescriptor.height != decodedImage->decodedHeight)
  {
    if (requireExactExtent)
      return ExportFailure(LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);
    auto allocation = layout;
    allocation.cropRight +=
        vaDescriptor.width - layout.decodedWidth;
    allocation.cropBottom +=
        vaDescriptor.height - layout.decodedHeight;
    allocation.decodedWidth = vaDescriptor.width;
    allocation.decodedHeight = vaDescriptor.height;
    allocation.codedWidth =
        std::max(allocation.codedWidth, allocation.decodedWidth);
    allocation.codedHeight =
        std::max(allocation.codedHeight, allocation.decodedHeight);

    auto allocationImage =
        KODI::VIDEO::DescribeDecodedImage(
            allocation);

    if (!allocationImage ||
        allocationImage->planes.size() !=
            decodedImage->planes.size())
    {
      return ExportFailure(
          LibplaceboOperationStatus::
              UNSUPPORTED_EXTERNAL_TOPOLOGY);
    }

    decodedImage = std::move(allocationImage);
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
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                                "STANDALONE-LIBPLACEBO VAAPI DMA-BUF "
                                "rejected physical layer={} "
                                "expectedFormat={} actualFormat={} "
                                "planes={} object={} pitch={}",
                                index, expectedDrmFormat, layer.drm_format, layer.num_planes,
                                layer.object_index[0], layer.pitch[0]);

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

  if (!decodeDomain.IsValid())
  {
    return ExportFailure(
        LibplaceboOperationStatus::
            INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  }

  std::optional<ProducerReadinessEvidence> readiness;
  if (resource.IsStructurallyValid())
    readiness = ProducerReadinessEvidence::ProducerSynchronized(resource, decodeDomain,
                                                                 exportIdentity);

  return {
      LibplaceboOperationStatus::SUCCESS,
      std::move(descriptor),
      std::move(*decodedImage),
      decodeDomain,
      std::move(lifetime),
      exportIdentity,
      readiness};
}

CVaapiDmaBufFrameImporter::CVaapiDmaBufFrameImporter(
    ILibplaceboBackend& backend,
    const IExternalImageDeviceDomainProvider& importDomain,
    IVaapiDmaBufExportAdapter& exporter,
    std::unique_ptr<IExternalImageRealizer> realizer,
    const IGraphicsExecutionContextObserver& contextObserver)
  : m_backend(backend),
    m_importDomain(importDomain),
    m_exporter(exporter),
    m_realizer(std::move(realizer)),
    m_contextObserver(contextObserver)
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
      m_exporter.Export(*request.picture->videoBuffer, request.picture->sourceColorState.layout,
                        request.resource);
  return RealizeExport(std::move(exported), request.resource,
                       request.expectedExecutionContext, request.backend);
}

LibplaceboFrameImportAdmission CVaapiDmaBufFrameImporter::CanImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request) const
{
  if (!request.IsStructurallyValid() || !request.contributor->IsValid() ||
      !request.resource.auxiliaryIdentity ||
      request.resource.auxiliaryIdentity->resourceId !=
          request.contributor->GetIdentity().packetSequence ||
      request.resource.auxiliaryIdentity->lifetimeGeneration !=
          request.contributor->GetFacts().decoderEpoch)
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;

  const AVFrame* frame = request.contributor->GetDecodedFrame();
  if (!frame || frame->format != AV_PIX_FMT_VAAPI || !frame->hw_frames_ctx)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  return m_exporter.CanExportSecondary(*request.contributor);
}

LibplaceboFrameImportResult CVaapiDmaBufFrameImporter::ImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request)
{
  const auto admission = CanImportSecondary(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
    return {admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
                ? LibplaceboOperationStatus::STALE_CONTEXT
            : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE
                ? LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};

  auto exported = m_exporter.ExportSecondary(*request.contributor, request.resource);
  if (exported.status == LibplaceboOperationStatus::SUCCESS && exported.sourceLifetime)
    exported.sourceLifetime = std::make_unique<CSecondaryVaapiImportedSourceLifetime>(
        request.contributor, std::move(exported.sourceLifetime));
  return RealizeExport(std::move(exported), request.resource,
                       request.expectedExecutionContext, request.backend);
}

LibplaceboFrameImportResult CVaapiDmaBufFrameImporter::RealizeExport(
    VaapiDmaBufExportResult exported, const LibplaceboResourceIdentity& resource,
    const GraphicsExecutionContextIdentity& expectedContext,
    const LibplaceboBackendSnapshot& backend)
{
  if (exported.status != LibplaceboOperationStatus::SUCCESS)
    return {exported.status, std::nullopt};
  if (!exported.descriptor || !exported.decodedImage || !exported.sourceLifetime)
    return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};

  const auto liveBackend = m_backend.Snapshot();
  if (!liveBackend.IsReady() || liveBackend.executionContext != expectedContext ||
      liveBackend.executionDomain != backend.executionDomain)
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  const auto executionLease = m_backend.AcquireExecutionLease(expectedContext,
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
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO VAAPI DMA-BUF rejected device domain decode={} import={} "
        "admission={}",
        exported.decodeDeviceDomain.value, importDomain.value, static_cast<int>(domainAdmission));
    return {LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN, std::nullopt};
  }

  const auto readinessAdmission = ValidateProducerReadiness(
      exported.readiness ? &*exported.readiness : nullptr, resource, importDomain,
      expectedContext, exported.exportIdentity);
  if (readinessAdmission != ProducerReadinessValidation::READY)
    return {LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED, std::nullopt};

  const auto executionContextObservation = m_contextObserver.Observe();
  if (!executionContextObservation.IsCurrentFor(expectedContext))
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};

  LibplaceboDmaBufImportRequest directRequest{
      &*exported.descriptor, resource, expectedContext,
      liveBackend,           executionLease,   importDomain,
      *exported.decodedImage, executionContextObservation, exported.exportIdentity,
      exported.readiness};
  auto direct = m_realizer->Import(directRequest);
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
  const auto status = m_realizer->Retire(imported, backend);
  // A failed retirement cannot discharge the source-surface ownership.
  if (status == LibplaceboOperationStatus::SUCCESS && imported.resource.IsPresentation() &&
      imported.resource.presentation.role == PresentationResourceRole::ENHANCEMENT_LAYER)
    imported.sourceLifetime.reset();
  return status;
}

} // namespace KODI::VIDEO::LIBPLACEBO

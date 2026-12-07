/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLibplaceboFrameImporter.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "utils/VideoDiagnosticControl.h"

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{

using VulkanDecodedPicture =
    KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture;

const AVVulkanDeviceContext* GetFrameVulkanDevice(
    const VulkanDecodedPicture& picture)
{
  const AVFrame* frame = picture.Frame();

  if (frame == nullptr ||
      frame->format != AV_PIX_FMT_VULKAN ||
      frame->hw_frames_ctx == nullptr ||
      frame->hw_frames_ctx->data == nullptr)
  {
    return nullptr;
  }

  const auto* frames =
      reinterpret_cast<const AVHWFramesContext*>(
          frame->hw_frames_ctx->data);

  if (frames->device_ref == nullptr ||
      frames->device_ref->data == nullptr)
  {
    return nullptr;
  }

  const auto* device =
      reinterpret_cast<const AVHWDeviceContext*>(
          frames->device_ref->data);

  if (device->type != AV_HWDEVICE_TYPE_VULKAN ||
      device->hwctx == nullptr)
  {
    return nullptr;
  }

  return static_cast<const AVVulkanDeviceContext*>(
      device->hwctx);
}

bool SameCanonicalVulkanDevice(
    const VulkanDecodedPicture& picture,
    pl_vulkan libplaceboVulkan)
{
  if (libplaceboVulkan == nullptr)
    return false;

  const AVVulkanDeviceContext* frameDevice =
      GetFrameVulkanDevice(picture);

  if (frameDevice == nullptr)
    return false;

  return
      frameDevice->inst ==
          libplaceboVulkan->instance &&
      frameDevice->phys_dev ==
          libplaceboVulkan->phys_device &&
      frameDevice->act_dev ==
          libplaceboVulkan->device;
}

void LogVd5ImportBegin(
    const VulkanDecodedPicture& picture,
    const LibplaceboBackendSnapshot& backend,
    const GraphicsExecutionContextIdentity& expectedContext,
    pl_vulkan libplaceboVulkan,
    bool executionLeaseValid,
    const char* status,
    const LibplaceboResourceIdentity& resource)
{
  const AVFrame* frame = picture.Frame();
  const auto* frames = frame && frame->hw_frames_ctx && frame->hw_frames_ctx->data
                           ? reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data)
                           : nullptr;
  const auto* frameDevice = GetFrameVulkanDevice(picture);
  const char* swFormat = frames ? av_get_pix_fmt_name(frames->sw_format) : nullptr;
  const bool instanceMatch = frameDevice && libplaceboVulkan &&
                             frameDevice->inst == libplaceboVulkan->instance;
  const bool physicalDeviceMatch = frameDevice && libplaceboVulkan &&
                                   frameDevice->phys_dev == libplaceboVulkan->phys_device;
  const bool deviceMatch = frameDevice && libplaceboVulkan &&
                           frameDevice->act_dev == libplaceboVulkan->device;
  const bool exactExecutionContext = expectedContext.IsValid() &&
                                     expectedContext == backend.executionContext;
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-DECODE-IMPORT-BEGIN status={} frameFormat={} swFormat={} instanceMatch={} "
      "physicalDeviceMatch={} deviceMatch={} executionLease={} executionContextMatch={} "
      "handle={}",
      status ? status : "unknown",
      frame && frame->format == AV_PIX_FMT_VULKAN ? "AV_PIX_FMT_VULKAN" : "NOT_AV_PIX_FMT_VULKAN",
      swFormat ? swFormat : "unknown", instanceMatch, physicalDeviceMatch, deviceMatch,
      executionLeaseValid ? "valid" : "invalid", exactExecutionContext,
      resource.presentation.primaryHandle ? resource.presentation.primaryHandle->ToString()
                                          : "none");
}

std::optional<LibplaceboImportedResourceLayout>
DescribeMappedVulkanLayout(
    const pl_frame& mapped,
    const VulkanDecodedPicture& picture)
{
  if (mapped.num_planes <= 0 ||
      mapped.num_planes > PL_MAX_PLANES)
  {
    return std::nullopt;
  }

  if (mapped.repr.bits.sample_depth <= 0 ||
      mapped.repr.bits.color_depth <= 0 ||
      mapped.repr.bits.color_depth >
          mapped.repr.bits.sample_depth ||
      mapped.repr.bits.bit_shift < 0)
  {
    return std::nullopt;
  }

  const AVFrame* frame = picture.Frame();

  if (frame == nullptr ||
      frame->hw_frames_ctx == nullptr ||
      frame->hw_frames_ctx->data == nullptr)
  {
    return std::nullopt;
  }

  const auto* frames =
      reinterpret_cast<const AVHWFramesContext*>(
          frame->hw_frames_ctx->data);

  if (frames->width <= 0 ||
      frames->height <= 0)
  {
    return std::nullopt;
  }

  LibplaceboImportedResourceLayout layout;

  layout.sourceLayoutKind =
      KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES;

  // Match libplacebo's AV_PIX_FMT_VULKAN mapper exactly: these are the
  // physical storage dimensions used when wrapping the decoded VkImage.
  layout.decodedWidth =
      static_cast<uint32_t>(frames->width);

  layout.decodedHeight =
      static_cast<uint32_t>(frames->height);

  // libplacebo:
  //   color_depth  = effective source precision
  //   sample_depth = sampled/storage precision
  layout.sampleDepth =
      static_cast<uint8_t>(
          mapped.repr.bits.color_depth);

  layout.storageDepth =
      static_cast<uint8_t>(
          mapped.repr.bits.sample_depth);

  layout.bitShift =
      static_cast<uint8_t>(
          mapped.repr.bits.bit_shift);

  layout.planes.reserve(
      static_cast<std::size_t>(mapped.num_planes));

  for (int index = 0;
       index < mapped.num_planes;
       ++index)
  {
    const pl_plane& mappedPlane =
        mapped.planes[index];

    if (mappedPlane.texture == nullptr ||
        mappedPlane.texture->params.w <= 0 ||
        mappedPlane.texture->params.h <= 0 ||
        mappedPlane.components <= 0 ||
        mappedPlane.components > 4)
    {
      return std::nullopt;
    }

    LibplaceboImportedPlaneLayout plane;

    plane.planeIndex =
        static_cast<uint32_t>(index);

    plane.width =
        static_cast<uint32_t>(
            mappedPlane.texture->params.w);

    plane.height =
        static_cast<uint32_t>(
            mappedPlane.texture->params.h);

    plane.componentCount =
        static_cast<uint8_t>(
            mappedPlane.components);

    std::copy(
        std::begin(mappedPlane.component_mapping),
        std::end(mappedPlane.component_mapping),
        plane.componentMapping.begin());

    if (!plane.IsStructurallyValid())
      return std::nullopt;

    layout.planes.push_back(
        std::move(plane));
  }

  if (!layout.IsStructurallyValid())
    return std::nullopt;

  return layout;
}

class CSecondaryVulkanImportLifetime final : public IImportedSourceLifetime
{
public:
  explicit CSecondaryVulkanImportLifetime(
      std::shared_ptr<const ::SecondaryVideoContributorFrame> contributor)
    : m_contributor(std::move(contributor))
  {
  }

private:
  std::shared_ptr<const ::SecondaryVideoContributorFrame> m_contributor;
};

void ClearBorrowedPlanes(
    LibplaceboImportedResourceBundle& imported)
{
  for (auto& plane : imported.planes)
  {
    plane.plane = {};
    plane.texture = nullptr;
  }

  imported.planes.clear();
}

} // namespace

CVulkanLibplaceboFrameImporter::
    CVulkanLibplaceboFrameImporter(
        pl_gpu gpu,
        GraphicsExecutionContextIdentity executionContext,
        VulkanLibplaceboFrameImportApi api)
  : m_gpu(gpu),
    m_executionContext(executionContext),
    m_api(api)
{
}

CVulkanLibplaceboFrameImporter::
    CVulkanLibplaceboFrameImporter(
        ILibplaceboBackend& backend,
        pl_gpu gpu,
        GraphicsExecutionContextIdentity executionContext,
        VulkanLibplaceboFrameImportApi api)
  : CVulkanLibplaceboFrameImporter(gpu, executionContext, api)
{
  m_backend = &backend;
}

std::optional<VulkanLibplaceboFrameImportRequest>
CVulkanLibplaceboFrameImporter::BuildRequest(
    const LibplaceboFrameImportRequest& request) const
{
  if (!m_backend || request.picture == nullptr ||
      request.picture->vulkanDecodedPicture == nullptr)
  {
    return std::nullopt;
  }

  auto executionLease = m_backend->AcquireExecutionLease(
      request.expectedExecutionContext, request.backend.executionDomain);
  if (!executionLease.IsAccepted())
    return std::nullopt;

  VulkanLibplaceboFrameImportRequest vulkanRequest;
  vulkanRequest.picture = request.picture->vulkanDecodedPicture;
  vulkanRequest.resource = request.resource;
  vulkanRequest.expectedExecutionContext = request.expectedExecutionContext;
  vulkanRequest.backend = request.backend;
  vulkanRequest.executionLease = std::move(executionLease);
  if (!vulkanRequest.IsStructurallyValid())
    return std::nullopt;
  return vulkanRequest;
}

LibplaceboFrameImportAdmission
CVulkanLibplaceboFrameImporter::CanImport(
    const LibplaceboFrameImportRequest& request) const
{
  if (request.picture == nullptr || request.picture->vulkanDecodedPicture == nullptr)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  if (!request.IsStructurallyValid())
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  const auto vulkanRequest = BuildRequest(request);
  if (!vulkanRequest)
  {
    if (KODI::UTILS::VideoDiagnosticControl::IsEnabled(KODI::UTILS::VideoDiagnosticCategory::VIDEO))
      LogVd5ImportBegin(*request.picture->vulkanDecodedPicture, request.backend,
                        request.expectedExecutionContext, m_api.getVulkan(m_gpu), false,
                        "rejected_execution_lease", request.resource);
    return LibplaceboFrameImportAdmission::STALE_CONTEXT;
  }

  const auto status = CanImport(*vulkanRequest);
  if (status != LibplaceboOperationStatus::SUCCESS &&
      KODI::UTILS::VideoDiagnosticControl::IsEnabled(KODI::UTILS::VideoDiagnosticCategory::VIDEO))
    LogVd5ImportBegin(*vulkanRequest->picture, vulkanRequest->backend,
                      vulkanRequest->expectedExecutionContext, m_api.getVulkan(m_gpu), true,
                      "rejected_identity_or_frame", vulkanRequest->resource);
  switch (status)
  {
    case LibplaceboOperationStatus::SUCCESS:
      return LibplaceboFrameImportAdmission::ACCEPTED;
    case LibplaceboOperationStatus::INVALID_REQUEST:
      return LibplaceboFrameImportAdmission::INVALID_REQUEST;
    case LibplaceboOperationStatus::STALE_CONTEXT:
      return LibplaceboFrameImportAdmission::STALE_CONTEXT;
    case LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
    default:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_CONTEXT;
  }
}

LibplaceboFrameImportResult
CVulkanLibplaceboFrameImporter::Import(
    const LibplaceboFrameImportRequest& request)
{
  const auto vulkanRequest = BuildRequest(request);
  if (!vulkanRequest)
  {
    const auto admission = CanImport(request);
    const auto status = admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
                            ? LibplaceboOperationStatus::STALE_CONTEXT
                            : LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return {status, std::nullopt};
  }
  return Import(*vulkanRequest);
}

LibplaceboOperationStatus CVulkanLibplaceboFrameImporter::BuildSecondaryRequest(
    const LibplaceboSecondaryContributorImportRequest& request,
    VulkanLibplaceboFrameImportRequest& result) const
{
  if (!request.IsStructurallyValid() || !request.contributor->IsValid() ||
      !request.resource.auxiliaryIdentity ||
      request.resource.auxiliaryIdentity->resourceId !=
          request.contributor->GetIdentity().packetSequence ||
      request.resource.auxiliaryIdentity->lifetimeGeneration !=
          request.contributor->GetFacts().decoderEpoch)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  const AVFrame* frame = request.contributor->GetDecodedFrame();
  if (!frame || frame->format != AV_PIX_FMT_VULKAN)
    return LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
  if (!m_backend)
    return LibplaceboOperationStatus::STALE_CONTEXT;

  result.executionLease = m_backend->AcquireExecutionLease(
      request.expectedExecutionContext, request.backend.executionDomain);
  if (!result.executionLease.IsAccepted())
    return LibplaceboOperationStatus::STALE_CONTEXT;
  result.picture = VulkanDecodedPicture::Retain(frame);
  if (!result.picture)
    return LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
  result.resource = request.resource;
  result.expectedExecutionContext = request.expectedExecutionContext;
  result.backend = request.backend;
  return CanImport(result);
}

LibplaceboFrameImportAdmission CVulkanLibplaceboFrameImporter::CanImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request) const
{
  VulkanLibplaceboFrameImportRequest candidate;
  switch (BuildSecondaryRequest(request, candidate))
  {
    case LibplaceboOperationStatus::SUCCESS:
      return LibplaceboFrameImportAdmission::ACCEPTED;
    case LibplaceboOperationStatus::INVALID_REQUEST:
      return LibplaceboFrameImportAdmission::INVALID_REQUEST;
    case LibplaceboOperationStatus::STALE_CONTEXT:
      return LibplaceboFrameImportAdmission::STALE_CONTEXT;
    case LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
    default:
      return LibplaceboFrameImportAdmission::UNSUPPORTED_CONTEXT;
  }
}

LibplaceboFrameImportResult CVulkanLibplaceboFrameImporter::ImportSecondary(
    const LibplaceboSecondaryContributorImportRequest& request)
{
  VulkanLibplaceboFrameImportRequest candidate;
  const auto status = BuildSecondaryRequest(request, candidate);
  if (status != LibplaceboOperationStatus::SUCCESS)
    return {status, std::nullopt};

  auto lifetime = std::make_unique<CSecondaryVulkanImportLifetime>(request.contributor);
  auto result = Import(candidate);
  if (result.status == LibplaceboOperationStatus::SUCCESS && result.imported)
  {
    result.imported->sourceLifetime = std::move(lifetime);
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                              "PLAYBACK-FEL enhancement import qualified format=vulkan planes={}",
                              result.imported->planes.size());
  }
  return result;
}

LibplaceboOperationStatus
CVulkanLibplaceboFrameImporter::CanImport(
    const VulkanLibplaceboFrameImportRequest& request) const
{
  if (!request.IsStructurallyValid() ||
      m_gpu == nullptr ||
      m_api.mapAvFrame == nullptr ||
      m_api.unmapAvFrame == nullptr ||
      m_api.getVulkan == nullptr)
  {
    return LibplaceboOperationStatus::INVALID_REQUEST;
  }

  if (request.backend.gpu != m_gpu ||
      request.expectedExecutionContext !=
          m_executionContext ||
      request.expectedExecutionContext !=
          request.backend.executionContext ||
      request.executionLease.executionContext !=
          request.expectedExecutionContext ||
      request.executionLease.executionDomain !=
          request.backend.executionDomain)
  {
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }

  const AVFrame* frame =
      request.picture->Frame();

  if (frame == nullptr ||
      frame->format != AV_PIX_FMT_VULKAN)
  {
    return LibplaceboOperationStatus::
        UNSUPPORTED_SOURCE_RESOURCE;
  }

  const pl_vulkan vk =
      m_api.getVulkan(m_gpu);

  if (vk == nullptr)
    return LibplaceboOperationStatus::UNSUPPORTED;

  if (!SameCanonicalVulkanDevice(
          *request.picture, vk))
  {
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }

  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboFrameImportResult
CVulkanLibplaceboFrameImporter::Import(
    const VulkanLibplaceboFrameImportRequest& request) const
{
  const auto admission =
      CanImport(request);

  if (admission !=
      LibplaceboOperationStatus::SUCCESS)
  {
    return {admission, std::nullopt};
  }

  auto mapped =
      std::make_unique<pl_frame>();

  *mapped = {};

  pl_avframe_params params{};
  params.frame = request.picture->Frame();
  params.map_dovi =
      request.resource.presentation.role != PresentationResourceRole::ENHANCEMENT_LAYER;

  if (KODI::UTILS::VideoDiagnosticControl::IsEnabled(KODI::UTILS::VideoDiagnosticCategory::VIDEO))
    LogVd5ImportBegin(
        *request.picture, request.backend, request.expectedExecutionContext,
        m_api.getVulkan(m_gpu),
        request.executionLease.IsAccepted() &&
            request.executionLease.executionContext == request.expectedExecutionContext &&
            request.executionLease.executionDomain == request.backend.executionDomain,
        "success", request.resource);

  const bool mapSucceeded = m_api.mapAvFrame(
          m_gpu,
          mapped.get(),
          &params);
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                             "VULKAN-DECODE-IMPORT-MAP map=pl_map_avframe_ex status={} "
                             "planeCount={} mappedFrame={} handle={}",
                             mapSucceeded ? "success" : "failure",
                             mapSucceeded ? mapped->num_planes : 0,
                             mapSucceeded ? "present" : "absent",
                             request.resource.presentation.primaryHandle
                                 ? request.resource.presentation.primaryHandle->ToString()
                                 : "none");
  if (!mapSucceeded)
  {
    return {
        LibplaceboOperationStatus::BACKEND_ERROR,
        std::nullopt};
  }

  const auto failMapped =
      [this, &mapped](
          LibplaceboOperationStatus status)
      {
        if (mapped)
          m_api.unmapAvFrame(
              m_gpu,
              mapped.get());

        mapped.reset();

        return LibplaceboFrameImportResult{
            status,
            std::nullopt};
      };

  if (request.resource.presentation.role == PresentationResourceRole::ENHANCEMENT_LAYER &&
      (!mapped->acquire || !mapped->release || !mapped->user_data))
    return failMapped(LibplaceboOperationStatus::BACKEND_ERROR);

  const auto layout =
      DescribeMappedVulkanLayout(
          *mapped,
          *request.picture);

  if (!layout)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-IMPORT-MAP status=failure reason=invalid_mapped_plane_layout planeCount={} "
        "mappedFrame=present handle={}",
        mapped->num_planes,
        request.resource.presentation.primaryHandle
            ? request.resource.presentation.primaryHandle->ToString()
            : "none");
    return failMapped(
        LibplaceboOperationStatus::BACKEND_ERROR);
  }

  auto images =
      DescribeLibplaceboImportedImages(*layout);

  if (images.size() !=
      static_cast<std::size_t>(
          mapped->num_planes))
  {
    return failMapped(
        LibplaceboOperationStatus::BACKEND_ERROR);
  }

  LibplaceboImportedResourceBundle candidate{
      request.resource,
      request.expectedExecutionContext,
      LibplaceboFrameImporterKind::VULKAN_FRAME,
      std::move(images),
      LibplaceboImportedResourceRetirementObligation::
          IMPORTER_RELEASE_REQUIRED,
      *layout};

  candidate.planes.reserve(
      static_cast<std::size_t>(
          mapped->num_planes));

  for (int index = 0;
       index < mapped->num_planes;
       ++index)
  {
    const auto& mappedPlane =
        mapped->planes[index];

    candidate.planes.emplace_back(
        candidate.images[
            static_cast<std::size_t>(index)],
        mappedPlane,
        mappedPlane.texture);
  }

  if (!candidate.HasValidPlanes())
  {
    return failMapped(
        LibplaceboOperationStatus::BACKEND_ERROR);
  }

  //
  // Ownership of the mapped libplacebo AVFrame transfers only after the
  // complete candidate has been validated.
  //
  // candidate.planes[] are borrowed views into this mapping.
  //
  candidate.mappedFrame =
      std::move(mapped);

  return {
      LibplaceboOperationStatus::SUCCESS,
      std::move(candidate)};
}

LibplaceboOperationStatus
CVulkanLibplaceboFrameImporter::Retire(
    LibplaceboImportedResourceBundle& imported,
    const LibplaceboBackendSnapshot& backend)
{
  if (!backend.IsReady() ||
      backend.gpu != m_gpu ||
      imported.executionContext !=
          m_executionContext ||
      imported.executionContext !=
          backend.executionContext)
  {
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }

  if (imported.importer !=
          LibplaceboFrameImporterKind::VULKAN_FRAME ||
      imported.retirement !=
          LibplaceboImportedResourceRetirementObligation::
              IMPORTER_RELEASE_REQUIRED ||
      imported.mappedFrame == nullptr)
  {
    return LibplaceboOperationStatus::INVALID_REQUEST;
  }

  //
  // Sole terminal release.
  //
  // pl_unmap_avframe() releases libplacebo's Vulkan wrapper state and the
  // AVFrame reference retained by pl_map_avframe_ex().
  //
  // Never pl_tex_destroy() candidate.planes[] individually: they are borrowed
  // views and may represent subplanes of one multiplanar VkImage.
  //
  m_api.unmapAvFrame(
      m_gpu,
      imported.mappedFrame.get());

  if (imported.resource.presentation.primaryHandle)
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-DECODE-UNMAP handle={} count=1 terminal=true",
                               imported.resource.presentation.primaryHandle->ToString());

  imported.mappedFrame.reset();
  imported.sourceLifetime.reset();

  ClearBorrowedPlanes(imported);
  imported.images.clear();

  imported.retirement =
      LibplaceboImportedResourceRetirementObligation::NONE;

  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

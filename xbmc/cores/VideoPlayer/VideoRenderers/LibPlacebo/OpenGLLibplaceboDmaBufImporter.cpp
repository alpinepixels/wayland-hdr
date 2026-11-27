/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboDmaBufImporter.h"

#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "system_gl.h"

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{

void DestroyCandidate(const LibplaceboDmaBufImportApi& api,
                      pl_gpu gpu,
                      LibplaceboImportedResourceBundle& candidate)
{
  for (auto& plane : candidate.planes)
  {
    if (plane.texture != nullptr)
    {
      api.destroyTexture(gpu, &plane.texture);
    }
    plane.plane = {};
  }
  candidate.planes.clear();
}


LibplaceboOperationStatus ValidateTopology(
    const ExternalImageDescriptor& descriptor,
    const KODI::VIDEO::VideoDecodedImageDescription& decodedImage)
{
  if (!IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decodedImage))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                              "STANDALONE-LIBPLACEBO GL DMA-BUF rejected "
                              "neutral/physical topology "
                              "descriptor={}x{} layers={} "
                              "decoded={}x{} planes={} "
                              "sampleDepth={} storageDepth={} bitShift={}",
                              descriptor.width, descriptor.height, descriptor.layers.size(),
                              decodedImage.decodedWidth, decodedImage.decodedHeight,
                              decodedImage.planes.size(), decodedImage.packing.sampleDepth,
                              decodedImage.packing.storageDepth, decodedImage.packing.bitShift);

    return LibplaceboOperationStatus::
        UNSUPPORTED_EXTERNAL_TOPOLOGY;
  }

  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboExternalImageLayout MakeExternalLayout(const ExternalImageDescriptor& descriptor)
{
  LibplaceboExternalImageLayout external;
  external.objectCount = static_cast<uint32_t>(descriptor.objects.size());
  external.planes.reserve(descriptor.layers.size());
  for (const auto& layer : descriptor.layers)
  {
    const auto& object = descriptor.objects[layer.objectIndex];
    external.planes.push_back({layer.format, layer.objectIndex, object.size, object.modifier,
                               layer.offset, layer.stride});
  }
  return external;
}
} // namespace

COpenGLLibplaceboDmaBufImporter::COpenGLLibplaceboDmaBufImporter(LibplaceboDmaBufImportApi api)
  : m_api(api)
{
}

LibplaceboOperationStatus COpenGLLibplaceboDmaBufImporter::CanImport(
    const LibplaceboDmaBufImportRequest& request) const
{
  if (!request.IsStructurallyValid())
    return LibplaceboOperationStatus::INVALID_REQUEST;
  if (request.expectedExecutionContext != request.backend.executionContext ||
      request.executionLease.executionContext != request.expectedExecutionContext ||
      request.executionLease.executionDomain != request.backend.executionDomain)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (!request.backend.capabilities.dmaBufTextureImport ||
      !request.backend.capabilities.externalImageImport)
    return LibplaceboOperationStatus::EXTERNAL_IMPORT_UNAVAILABLE;
  if (request.backend.capabilities.maxExternalImagePlanes < request.descriptor->layers.size())
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
  if (!request.importDeviceDomain.IsValid())
    return LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN;
  if (ValidateProducerReadiness(request.readiness ? &*request.readiness : nullptr,
                                request.resource, request.importDeviceDomain,
                                request.expectedExecutionContext, request.exportIdentity) !=
      ProducerReadinessValidation::READY)
    return LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED;

  const auto topology = ValidateTopology(*request.descriptor, request.decodedImage);
  if (topology != LibplaceboOperationStatus::SUCCESS)
    return topology;

  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object = request.descriptor->objects[layer.objectIndex];
    if (object.modifier.state != ExternalImageModifierState::EXPLICIT)
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER;

    const pl_fmt format = m_api.findFourcc(request.backend.gpu, layer.format.value);
    if (format == nullptr || !(format->caps & PL_FMT_CAP_SAMPLEABLE))
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_FOURCC;

    if (!request.backend.capabilities.dmaBufModifierQuery ||
        !m_api.hasModifier(format, object.modifier.value))
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER;
  }

  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboDmaBufImportResult COpenGLLibplaceboDmaBufImporter::Import(
    const LibplaceboDmaBufImportRequest& request) const
{
  const auto admission = CanImport(request);
  if (admission != LibplaceboOperationStatus::SUCCESS)
    return {admission, std::nullopt};

  const auto realizedLayout =
      DescribeLibplaceboImportedResourceLayout(
          request.decodedImage);

  if (!realizedLayout)
  {
    return {
        LibplaceboOperationStatus::
            UNSUPPORTED_EXTERNAL_TOPOLOGY,
        std::nullopt};
  }

  auto images =
      DescribeLibplaceboImportedImages(
          *realizedLayout);

  if (images.size() !=
      request.descriptor->layers.size())
  {
    return {
        LibplaceboOperationStatus::
            UNSUPPORTED_EXTERNAL_TOPOLOGY,
        std::nullopt};
  }

  LibplaceboImportedResourceBundle candidate{
      request.resource,
      request.expectedExecutionContext,
      LibplaceboFrameImporterKind::EXTERNAL_IMAGE,
      std::move(images),
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      *realizedLayout,
      MakeExternalLayout(*request.descriptor)};

  candidate.planes.reserve(
      request.descriptor->layers.size());
  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object =
        request.descriptor->objects[
            layer.objectIndex];

    const auto& realizedPlane =
        realizedLayout->planes[
            layer.planeIndex];

    const pl_fmt format =
        m_api.findFourcc(
            request.backend.gpu,
            layer.format.value);

    pl_tex_params externalParams{};
    externalParams.w = static_cast<int>(realizedPlane.width);
    externalParams.h = static_cast<int>(realizedPlane.height);
    externalParams.format = format;
    externalParams.sampleable = true;
    externalParams.import_handle = PL_HANDLE_DMA_BUF;
    externalParams.shared_mem.handle.fd = object.handle.Get();
    externalParams.shared_mem.size = static_cast<size_t>(object.size);
    externalParams.shared_mem.offset = static_cast<size_t>(layer.offset);
    externalParams.shared_mem.drm_format_mod = object.modifier.value;
    externalParams.shared_mem.stride_w = static_cast<size_t>(layer.stride);

    pl_tex externalTexture = m_api.createTexture(request.backend.gpu, &externalParams);

    if (externalTexture == nullptr)
    {
      CLog::Log(LOGERROR,
                "OpenGL DMA-BUF external texture import failed plane={}/{}",
                layer.planeIndex, request.descriptor->layers.size());
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::EXTERNAL_TEXTURE_IMPORT_FAILED, std::nullopt};
    }

    LibplaceboImportedPlane imported{candidate.images[layer.planeIndex], {}, externalTexture, {}};

    imported.plane.texture = imported.texture;
    imported.plane.components = realizedPlane.componentCount;
    std::copy(realizedPlane.componentMapping.begin(), realizedPlane.componentMapping.end(),
              std::begin(imported.plane.component_mapping));
    imported.plane.shift_x = 0;
    imported.plane.shift_y = 0;
    imported.plane.flipped = false;
    candidate.planes.push_back(std::move(imported));
  }

  if (request.expectedExecutionContext != request.backend.executionContext ||
      request.executionLease.executionContext != request.expectedExecutionContext ||
      request.executionLease.executionDomain != request.backend.executionDomain)
  {
    DestroyCandidate(m_api, request.backend.gpu, candidate);
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  }

  return {LibplaceboOperationStatus::SUCCESS, std::move(candidate)};
}

LibplaceboOperationStatus COpenGLLibplaceboDmaBufImporter::Retire(
    LibplaceboImportedResourceBundle& imported, const LibplaceboBackendSnapshot& backend) const
{
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (imported.importer != LibplaceboFrameImporterKind::EXTERNAL_IMAGE ||
      !imported.HasValidPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;

  DestroyCandidate(m_api, backend.gpu, imported);
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

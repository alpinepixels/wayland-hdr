/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLibplaceboDmaBufImporter.h"

#include "utils/log.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
void DestroyCandidate(const VulkanLibplaceboDmaBufImportApi& api,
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

CVulkanLibplaceboDmaBufImporter::CVulkanLibplaceboDmaBufImporter(
    pl_gpu gpu,
    GraphicsExecutionContextIdentity executionContext,
    ExternalImageDeviceDomainIdentity importDomain,
    bool directDmaBufImportCapable,
    VulkanLibplaceboDmaBufImportApi api)
  : m_gpu(gpu),
    m_executionContext(executionContext),
    m_importDomain(importDomain),
    m_directDmaBufImportCapable(directDmaBufImportCapable),
    m_api(api)
{
}

LibplaceboOperationStatus CVulkanLibplaceboDmaBufImporter::CanImport(
    const LibplaceboDmaBufImportRequest& request) const
{
  if (!request.IsStructurallyValid() || m_gpu == nullptr)
    return LibplaceboOperationStatus::INVALID_REQUEST;
  if (request.expectedExecutionContext != m_executionContext ||
      request.expectedExecutionContext != request.backend.executionContext ||
      request.executionLease.executionContext != request.expectedExecutionContext ||
      request.executionLease.executionDomain != request.backend.executionDomain)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (!m_directDmaBufImportCapable || !request.backend.capabilities.dmaBufTextureImport ||
      !request.backend.capabilities.externalImageImport)
    return LibplaceboOperationStatus::EXTERNAL_IMPORT_UNAVAILABLE;
  if (request.importDeviceDomain != m_importDomain || !m_importDomain.IsValid())
    return LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN;
  if (request.backend.capabilities.maxExternalImagePlanes < request.descriptor->layers.size())
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
  if (ValidateProducerReadiness(request.readiness ? &*request.readiness : nullptr,
                                request.resource, request.importDeviceDomain,
                                request.expectedExecutionContext, request.exportIdentity) !=
      ProducerReadinessValidation::READY)
    return LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED;
  if (!IsLibplaceboExternalImageTopologyCompatible(*request.descriptor, request.decodedImage))
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object = request.descriptor->objects[layer.objectIndex];
    if (object.modifier.state != ExternalImageModifierState::EXPLICIT)
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER;
    const pl_fmt format = m_api.findFourcc(m_gpu, layer.format.value);
    if (format == nullptr || !(format->caps & PL_FMT_CAP_SAMPLEABLE))
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_FOURCC;
    if (!m_api.hasModifier(format, object.modifier.value))
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER;
  }
  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboDmaBufImportResult CVulkanLibplaceboDmaBufImporter::Import(
    const LibplaceboDmaBufImportRequest& request) const
{
  const auto admission = CanImport(request);
  if (admission != LibplaceboOperationStatus::SUCCESS)
    return {admission, std::nullopt};
  const auto realizedLayout = DescribeLibplaceboImportedResourceLayout(request.decodedImage);
  if (!realizedLayout || realizedLayout->planes.size() != request.descriptor->layers.size())
    return {LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY, std::nullopt};
  auto images = DescribeLibplaceboImportedImages(*realizedLayout);
  LibplaceboImportedResourceBundle candidate{
      request.resource, request.expectedExecutionContext,
      LibplaceboFrameImporterKind::EXTERNAL_IMAGE, std::move(images),
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      *realizedLayout, MakeExternalLayout(*request.descriptor)};
  candidate.planes.reserve(request.descriptor->layers.size());
  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object = request.descriptor->objects[layer.objectIndex];
    const auto& realizedPlane = realizedLayout->planes[layer.planeIndex];
    const pl_fmt format = m_api.findFourcc(m_gpu, layer.format.value);
    pl_tex_params params{};
    params.w = static_cast<int>(realizedPlane.width);
    params.h = static_cast<int>(realizedPlane.height);
    params.format = format;
    params.sampleable = true;
    params.import_handle = PL_HANDLE_DMA_BUF;
    params.shared_mem.handle.fd = object.handle.Get();
    params.shared_mem.size = static_cast<size_t>(object.size);
    params.shared_mem.offset = static_cast<size_t>(layer.offset);
    params.shared_mem.drm_format_mod = object.modifier.value;
    params.shared_mem.stride_w = static_cast<size_t>(layer.stride);
    pl_tex texture = m_api.createTexture(m_gpu, &params);
    if (texture == nullptr)
    {
      DestroyCandidate(m_api, m_gpu, candidate);
      return {LibplaceboOperationStatus::EXTERNAL_TEXTURE_IMPORT_FAILED, std::nullopt};
    }
    LibplaceboImportedPlane imported{candidate.images[layer.planeIndex], {}, texture, {}};
    imported.plane.texture = texture;
    imported.plane.components = realizedPlane.componentCount;
    std::copy(realizedPlane.componentMapping.begin(), realizedPlane.componentMapping.end(),
              std::begin(imported.plane.component_mapping));
    candidate.planes.push_back(std::move(imported));
  }
  if (request.expectedExecutionContext != m_executionContext)
  {
    DestroyCandidate(m_api, m_gpu, candidate);
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  }
  return {LibplaceboOperationStatus::SUCCESS, std::move(candidate)};
}

LibplaceboOperationStatus CVulkanLibplaceboDmaBufImporter::Retire(
    LibplaceboImportedResourceBundle& imported,
    const LibplaceboBackendSnapshot& backend) const
{
  if (!backend.IsReady() || imported.executionContext != m_executionContext ||
      imported.executionContext != backend.executionContext)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (imported.importer != LibplaceboFrameImporterKind::EXTERNAL_IMAGE ||
      !imported.HasValidPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;
  DestroyCandidate(m_api, m_gpu, imported);
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}
} // namespace KODI::VIDEO::LIBPLACEBO

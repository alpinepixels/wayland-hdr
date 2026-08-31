/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboDmaBufImporter.h"

#include "utils/log.h"
#include "system_gl.h"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <atomic>
#include <filesystem>
#include <optional>
#include <system_error>
#include <utility>


namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
std::atomic<uint64_t> g_importAttemptSequence{0};
std::atomic<uint64_t> g_successfulTextureCreates{0};
std::atomic<uint64_t> g_textureDestroys{0};
std::atomic<int64_t> g_liveImportedTextures{0};

void RecordTextureDestroy(pl_tex texture)
{
  if (texture == nullptr)
    return;

  const uint64_t destroys = g_textureDestroys.fetch_add(1, std::memory_order_relaxed) + 1;
  const int64_t live = g_liveImportedTextures.fetch_sub(1, std::memory_order_relaxed) - 1;
  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO GL DMA-BUF texture destroy texture={} "
            "totalDestroys={} liveImportedTextures={}",
            static_cast<const void*>(texture), destroys, live);
}

std::optional<size_t> OpenFileDescriptorCount()
{
  std::error_code error;
  const std::filesystem::path fdDirectory{"/proc/self/fd"};
  if (!std::filesystem::exists(fdDirectory, error) || error)
    return std::nullopt;

  size_t count = 0;
  std::filesystem::directory_iterator iterator{fdDirectory, error};
  const std::filesystem::directory_iterator end;
  if (error)
    return std::nullopt;

  while (iterator != end)
  {
    ++count;
    iterator.increment(error);
    if (error)
      return std::nullopt;
  }

  return count;
}

uint64_t NextImportAttemptId()
{
  // Diagnostic sequencing only. Never use this value for ownership,
  // authorization, generation qualification or retry policy.
  return g_importAttemptSequence.fetch_add(1, std::memory_order_relaxed) + 1;
}

void DestroyCandidate(const LibplaceboDmaBufImportApi& api,
                      pl_gpu gpu,
                      LibplaceboImportedResourceBundle& candidate)
{
  for (auto& texture : candidate.stagingSources)
  {
    if (texture != nullptr)
    {
      RecordTextureDestroy(texture);
      api.destroyTexture(gpu, &texture);
    }
  }
  candidate.stagingSources.clear();

  for (auto& plane : candidate.planes)
  {
    if (plane.texture != nullptr)
    {

      RecordTextureDestroy(plane.texture);
      api.destroyTexture(gpu, &plane.texture);
    }
    plane.plane = {};
  }
  candidate.planes.clear();
  candidate.stagingCopyState = LibplaceboStagingCopyState::NOT_REQUIRED;
}


LibplaceboOperationStatus ValidateTopology(
    const ExternalImageDescriptor& descriptor,
    const KODI::VIDEO::VideoDecodedImageDescription& decodedImage)
{
  if (!IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decodedImage))
  {
    CLog::Log(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO GL DMA-BUF rejected "
        "neutral/physical topology "
        "descriptor={}x{} layers={} "
        "decoded={}x{} planes={} "
        "sampleDepth={} storageDepth={} bitShift={}",
        descriptor.width,
        descriptor.height,
        descriptor.layers.size(),
        decodedImage.decodedWidth,
        decodedImage.decodedHeight,
        decodedImage.planes.size(),
        decodedImage.packing.sampleDepth,
        decodedImage.packing.storageDepth,
        decodedImage.packing.bitShift);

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

  const auto topology = ValidateTopology(*request.descriptor, request.decodedImage);
  if (topology != LibplaceboOperationStatus::SUCCESS)
    return topology;

  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object = request.descriptor->objects[layer.objectIndex];
    if (object.modifier.state != ExternalImageModifierState::EXPLICIT)
      return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER;

    const pl_fmt format = m_api.findFourcc(request.backend.gpu, layer.format.value);
    if (format == nullptr || !(format->caps & PL_FMT_CAP_SAMPLEABLE) ||
        !(format->caps & PL_FMT_CAP_BLITTABLE))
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
  candidate.stagingSources.reserve(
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
    externalParams.blit_src = true;
    externalParams.import_handle = PL_HANDLE_DMA_BUF;
    externalParams.shared_mem.handle.fd = object.handle.Get();
    externalParams.shared_mem.size = static_cast<size_t>(object.size);
    externalParams.shared_mem.offset = static_cast<size_t>(layer.offset);
    externalParams.shared_mem.drm_format_mod = object.modifier.value;
    externalParams.shared_mem.stride_w = static_cast<size_t>(layer.stride);

    const uint64_t importAttemptId = NextImportAttemptId();
    const auto openFdsBefore = OpenFileDescriptorCount();

    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO GL DMA-BUF staging create attempt={} "
              "exportSequence={} sourceResource={} plane={}/{} "
              "candidateTexturesBefore={} format={} extent={}x{} fd={} "
              "pitchBytes={} eglPitchBytes={} offset={} objectSize={} "
              "modifier={:016x} openFdsBefore={}",
              importAttemptId, request.exportIdentity.sequence,
              request.exportIdentity.sourceResourceId, layer.planeIndex,
              request.descriptor->layers.size(), candidate.planes.size(),
              layer.format.value, realizedPlane.width, realizedPlane.height, object.handle.Get(),
              layer.stride, externalParams.shared_mem.stride_w, layer.offset,
              object.size, object.modifier.value,
              openFdsBefore.has_value() ? static_cast<int64_t>(*openFdsBefore) : -1);


    pl_tex externalTexture = m_api.createTexture(request.backend.gpu, &externalParams);
    const auto openFdsAfter = OpenFileDescriptorCount();

    if (externalTexture == nullptr)
    {
      const size_t rollbackTextures = candidate.planes.size();
      CLog::Log(LOGERROR,
                "STANDALONE-LIBPLACEBO GL DMA-BUF external texture import failed "
                "attempt={} exportSequence={} sourceResource={} plane={}/{} "
                "candidateTextures={} rollbackTextures={} format={} extent={}x{} "
                "fd={} pitchBytes={} eglPitchBytes={} offset={} objectSize={} "
                "modifier={:016x} openFdsBefore={} openFdsAfter={} "
                "totalSuccessfulCreates={} totalDestroys={} liveImportedTextures={}",
                importAttemptId, request.exportIdentity.sequence,
                request.exportIdentity.sourceResourceId, layer.planeIndex,
                request.descriptor->layers.size(), candidate.planes.size(),
                rollbackTextures, layer.format.value, realizedPlane.width, realizedPlane.height,
                object.handle.Get(), layer.stride, externalParams.shared_mem.stride_w,
                layer.offset, object.size, object.modifier.value,
                openFdsBefore.has_value() ? static_cast<int64_t>(*openFdsBefore) : -1,
                openFdsAfter.has_value() ? static_cast<int64_t>(*openFdsAfter) : -1,
                g_successfulTextureCreates.load(std::memory_order_relaxed),
                g_textureDestroys.load(std::memory_order_relaxed),
                g_liveImportedTextures.load(std::memory_order_relaxed));
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::EXTERNAL_TEXTURE_IMPORT_FAILED, std::nullopt};
    }

    const uint64_t externalCreates =
        g_successfulTextureCreates.fetch_add(1, std::memory_order_relaxed) + 1;
    const int64_t externalLive =
        g_liveImportedTextures.fetch_add(1, std::memory_order_relaxed) + 1;
    candidate.stagingSources.push_back(externalTexture);


    pl_tex_params ownedParams{};
    ownedParams.w = static_cast<int>(realizedPlane.width);
    ownedParams.h = static_cast<int>(realizedPlane.height);
    ownedParams.format = format;
    ownedParams.sampleable = true;
    ownedParams.blit_dst = true;

    pl_tex ownedTexture = m_api.createTexture(request.backend.gpu, &ownedParams);
    if (ownedTexture == nullptr)
    {
      CLog::Log(LOGERROR,
                "STANDALONE-LIBPLACEBO GL DMA-BUF owned staging texture create "
                "failed attempt={} exportSequence={} sourceResource={} plane={} "
                "format={} extent={}x{}",
                importAttemptId, request.exportIdentity.sequence,
                request.exportIdentity.sourceResourceId, layer.planeIndex,
                layer.format.value, realizedPlane.width, realizedPlane.height);

      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }

    const uint64_t ownedCreates =
        g_successfulTextureCreates.fetch_add(1, std::memory_order_relaxed) + 1;
    const int64_t ownedLive =
        g_liveImportedTextures.fetch_add(1, std::memory_order_relaxed) + 1;

    LibplaceboImportedPlane imported{candidate.images[layer.planeIndex], {}, ownedTexture, {}};


    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO GL DMA-BUF staged import success "
              "attempt={} exportSequence={} sourceResource={} plane={}/{} "
              "ownedTexture={} candidateTexturesAfter={} openFdsBefore={} "
              "openFdsAfter={} totalSuccessfulCreates={} totalDestroys={} "
              "liveImportedTextures={} externalCreateCount={} externalLiveAtCreate={} "
              "ownedCreateCount={} ownedLiveAtCreate={}",
              importAttemptId, request.exportIdentity.sequence,
              request.exportIdentity.sourceResourceId, layer.planeIndex,
              request.descriptor->layers.size(),
              static_cast<const void*>(imported.texture),
              candidate.planes.size() + 1,
              openFdsBefore.has_value() ? static_cast<int64_t>(*openFdsBefore) : -1,
              openFdsAfter.has_value() ? static_cast<int64_t>(*openFdsAfter) : -1,
              g_successfulTextureCreates.load(std::memory_order_relaxed),
              g_textureDestroys.load(std::memory_order_relaxed),
              g_liveImportedTextures.load(std::memory_order_relaxed),
              externalCreates, externalLive, ownedCreates, ownedLive);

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

  candidate.stagingCopyState = candidate.stagingSources.empty()
                                   ? LibplaceboStagingCopyState::NOT_REQUIRED
                                   : LibplaceboStagingCopyState::PREPARED;
  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO staging-prepare exportSequence={} sourceResource={} "
            "planes={} stagingSources={} resourceHandle={}",
            request.exportIdentity.sequence, request.exportIdentity.sourceResourceId,
            candidate.planes.size(), candidate.stagingSources.size(),
            request.resource.primaryHandle ? request.resource.primaryHandle->ToString() : "none");

  return {LibplaceboOperationStatus::SUCCESS, std::move(candidate)};
}

LibplaceboPreparedImportIssueResult COpenGLLibplaceboDmaBufImporter::IssueStagingCopies(
    LibplaceboImportedResourceBundle& imported,
    const LibplaceboBackendSnapshot& backend) const
{
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return {LibplaceboOperationStatus::STALE_CONTEXT, false};
  if (imported.importer != LibplaceboFrameImporterKind::EXTERNAL_IMAGE ||
      !imported.NeedsStagingIssue())
    return {imported.IsReadyForSampling() ? LibplaceboOperationStatus::SUCCESS
                                           : LibplaceboOperationStatus::INVALID_REQUEST,
            false};
  if (m_api.blitTexture == nullptr || imported.stagingSources.size() != imported.planes.size())
    return {LibplaceboOperationStatus::INVALID_REQUEST, false};

  for (std::size_t index = 0; index < imported.planes.size(); ++index)
  {
    if (imported.stagingSources[index] == nullptr || imported.planes[index].texture == nullptr)
      return {LibplaceboOperationStatus::INVALID_REQUEST, false};
  }

  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO staging-issue resourceHandle={} planes={}",
            imported.resource.primaryHandle ? imported.resource.primaryHandle->ToString() : "none",
            imported.planes.size());
  // This is the first point at which a native staging command may be issued.
  // The bundle must no longer claim PREPARED before entering the blit loop.
  imported.MarkStagingCopiesIssuedUntracked();
  for (std::size_t index = 0; index < imported.planes.size(); ++index)
  {
    pl_tex_blit_params blit{};
    blit.src = imported.stagingSources[index];
    blit.dst = imported.planes[index].texture;
    blit.sample_mode = PL_TEX_SAMPLE_NEAREST;
    m_api.blitTexture(backend.gpu, &blit);
    CLog::Log(LOGDEBUG,
              "STANDALONE-LIBPLACEBO staging-issue plane={} externalTexture={} ownedTexture={}",
              index, static_cast<const void*>(blit.src), static_cast<const void*>(blit.dst));
  }

  return {LibplaceboOperationStatus::SUCCESS, true};
}

LibplaceboOperationStatus COpenGLLibplaceboDmaBufImporter::Retire(
    LibplaceboImportedResourceBundle& imported, const LibplaceboBackendSnapshot& backend) const
{
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (imported.importer != LibplaceboFrameImporterKind::EXTERNAL_IMAGE ||
      !imported.HasOwnedPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;

  DestroyCandidate(m_api, backend.gpu, imported);
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

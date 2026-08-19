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
constexpr std::array<int, 4> Y_MAPPING{PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE,
                                       PL_CHANNEL_NONE};
constexpr std::array<int, 4> UV_MAPPING{PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE,
                                        PL_CHANNEL_NONE};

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

bool SameMapping(const std::array<int, 4>& left, const std::array<int, 4>& right)
{
  return std::equal(left.begin(), left.end(), right.begin());
}

void DestroyCandidate(const LibplaceboDmaBufImportApi& api,
                      pl_gpu gpu,
                      LibplaceboImportedResourceBundle& candidate)
{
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
}

LibplaceboOperationStatus ValidateTopology(const ExternalImageDescriptor& descriptor,
                                           const LibplaceboImportedResourceLayout& layout)
{
  if (descriptor.layers.size() != 2 || layout.planes.size() != 2 ||
      layout.sourceLayoutKind != KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES)
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO GL DMA-BUF rejected topology descriptorLayers={} "
              "layoutPlanes={} sourceLayout={}",
              descriptor.layers.size(), layout.planes.size(),
              static_cast<int>(layout.sourceLayoutKind));
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
  }

  const auto& y = descriptor.layers[0];
  const auto& uv = descriptor.layers[1];
  const bool p010 = layout.sampleDepth == 10 && layout.storageDepth == 16 && layout.bitShift == 6;
  const bool nv12 = layout.sampleDepth == 8 && layout.storageDepth == 8 && layout.bitShift == 0;
  if (!p010 && !nv12)
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO GL DMA-BUF rejected packing sampleDepth={} storageDepth={} "
              "bitShift={}",
              layout.sampleDepth, layout.storageDepth, layout.bitShift);
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
  }
  if (y.componentCount != 1 || !SameMapping(y.componentMapping, Y_MAPPING) ||
      uv.componentCount != 2 || !SameMapping(uv.componentMapping, UV_MAPPING) ||
      y.width != descriptor.width || y.height != descriptor.height ||
      uv.width != (descriptor.width + 1) / 2 || uv.height != (descriptor.height + 1) / 2 ||
      y.sampleDepth != (p010 ? 10 : 8) || uv.sampleDepth != (p010 ? 10 : 8) ||
      y.storageDepth != (p010 ? 16 : 8) || uv.storageDepth != (p010 ? 16 : 8) ||
      y.bitShift != (p010 ? 6 : 0) || uv.bitShift != (p010 ? 6 : 0) ||
      layout.sampleDepth != y.sampleDepth || layout.storageDepth != y.storageDepth ||
      layout.bitShift != y.bitShift || layout.planes[0].width != y.width ||
      layout.planes[0].height != y.height || layout.planes[1].width != uv.width ||
      layout.planes[1].height != uv.height ||
      !SameMapping(layout.planes[0].componentMapping, y.componentMapping) ||
      !SameMapping(layout.planes[1].componentMapping, uv.componentMapping))
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-LIBPLACEBO GL DMA-BUF rejected exact two-plane topology "
              "y={}x{} components={} uv={}x{} components={} expected={}x{}/{}x{}",
              y.width, y.height, y.componentCount, uv.width, uv.height, uv.componentCount,
              descriptor.width, descriptor.height, (descriptor.width + 1) / 2,
              (descriptor.height + 1) / 2);
    return LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY;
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

  const auto topology = ValidateTopology(*request.descriptor, request.layout);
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

  LibplaceboImportedResourceBundle candidate{
      request.resource,
      request.expectedExecutionContext,
      LibplaceboFrameImporterKind::EXTERNAL_IMAGE,
      {{0, request.descriptor->layers[0].width, request.descriptor->layers[0].height},
       {1, request.descriptor->layers[1].width, request.descriptor->layers[1].height}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      request.layout,
      MakeExternalLayout(*request.descriptor)};
  candidate.planes.reserve(request.descriptor->layers.size());

  for (const auto& layer : request.descriptor->layers)
  {
    const auto& object = request.descriptor->objects[layer.objectIndex];
    const pl_fmt format = m_api.findFourcc(request.backend.gpu, layer.format.value);

    pl_tex_params externalParams{};
    externalParams.w = static_cast<int>(layer.width);
    externalParams.h = static_cast<int>(layer.height);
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
              layer.format.value, layer.width, layer.height, object.handle.Get(),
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
                rollbackTextures, layer.format.value, layer.width, layer.height,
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


    pl_tex_params ownedParams{};
    ownedParams.w = static_cast<int>(layer.width);
    ownedParams.h = static_cast<int>(layer.height);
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
                layer.format.value, layer.width, layer.height);

      RecordTextureDestroy(externalTexture);
      m_api.destroyTexture(request.backend.gpu, &externalTexture);
      DestroyCandidate(m_api, request.backend.gpu, candidate);
      return {LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    }

    const uint64_t ownedCreates =
        g_successfulTextureCreates.fetch_add(1, std::memory_order_relaxed) + 1;
    const int64_t ownedLive =
        g_liveImportedTextures.fetch_add(1, std::memory_order_relaxed) + 1;

    pl_tex_blit_params blit{};
    blit.src = externalTexture;
    blit.dst = ownedTexture;
    blit.sample_mode = PL_TEX_SAMPLE_NEAREST;

    m_api.blitTexture(request.backend.gpu, &blit);

    RecordTextureDestroy(externalTexture);
    m_api.destroyTexture(request.backend.gpu, &externalTexture);

    LibplaceboImportedPlane imported{candidate.images[layer.planeIndex], {}, ownedTexture};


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
    imported.plane.components = layer.componentCount;
    std::copy(layer.componentMapping.begin(), layer.componentMapping.end(),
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
      !imported.HasOwnedPlanes())
    return LibplaceboOperationStatus::INVALID_REQUEST;

  DestroyCandidate(m_api, backend.gpu, imported);
  imported.images.clear();
  imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
  return LibplaceboOperationStatus::SUCCESS;
}

} // namespace KODI::VIDEO::LIBPLACEBO

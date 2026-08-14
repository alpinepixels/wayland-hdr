/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageDeviceDomain.h"
#include "LibplaceboBackend.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * Pinned libplacebo DMA-BUF calls behind a deterministic test seam. These
 * calls retain no source descriptor pointer or FD ownership.
 */
struct LibplaceboDmaBufImportApi
{
  pl_fmt (*findFourcc)(pl_gpu gpu, uint32_t fourcc){pl_find_fourcc};
  bool (*hasModifier)(pl_fmt format, uint64_t modifier){pl_fmt_has_modifier};
  pl_tex (*createTexture)(pl_gpu gpu, const pl_tex_params* params){pl_tex_create};
  void (*destroyTexture)(pl_gpu gpu, pl_tex* texture){pl_tex_destroy};
};

/*!
 * Exact neutral request for the OpenGL/libplacebo direct DMA-BUF realization.
 * S09.3 owns decode-domain publication and cross-domain equality admission;
 * this backend provider requires only its proven import-side domain.
 */
struct LibplaceboDmaBufImportRequest
{
  const ExternalImageDescriptor* descriptor{};
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;
  LibplaceboBackendExecutionLease executionLease;
  ExternalImageDeviceDomainIdentity importDeviceDomain;
  LibplaceboImportedResourceLayout layout;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return descriptor != nullptr && descriptor->IsStructurallyValid() &&
           resource.IsStructurallyValid() && expectedExecutionContext.IsValid() &&
           backend.IsReady() && executionLease.IsAccepted() && layout.IsStructurallyValid();
  }
};

struct LibplaceboDmaBufImportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::INVALID_REQUEST};
  std::optional<LibplaceboImportedResourceBundle> imported;
};

/*!
 * Backend-private realization of neutral DMA-BUF layers. libplacebo creates
 * and owns all EGLImage/GL texture/native FD objects under each returned
 * pl_tex; Kodi owns only the resulting pl_tex lifetime.
 */
class COpenGLLibplaceboDmaBufImporter final
{
public:
  explicit COpenGLLibplaceboDmaBufImporter(
      LibplaceboDmaBufImportApi api = LibplaceboDmaBufImportApi{});

  [[nodiscard]] LibplaceboOperationStatus CanImport(
      const LibplaceboDmaBufImportRequest& request) const;
  [[nodiscard]] LibplaceboDmaBufImportResult Import(
      const LibplaceboDmaBufImportRequest& request) const;
  [[nodiscard]] LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                                 const LibplaceboBackendSnapshot& backend) const;

private:
  LibplaceboDmaBufImportApi m_api;
};

} // namespace KODI::VIDEO::LIBPLACEBO

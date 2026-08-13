/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"

#include <optional>

class VideoPicture;

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboFrameImportAdmission
{
  ACCEPTED,
  INVALID_REQUEST,
  UNSUPPORTED_SOURCE,
  UNSUPPORTED_CONTEXT,
  STALE_CONTEXT,
};

/*!\brief Exact backend and source facts for importer selection/admission. */
struct LibplaceboFrameImportRequest
{
  const VideoPicture* picture{};
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return picture != nullptr && resource.IsStructurallyValid() &&
           expectedExecutionContext.IsValid() && backend.IsReady() &&
           expectedExecutionContext == backend.executionContext;
  }
};

struct LibplaceboFrameImportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<LibplaceboImportedResourceBundle> imported;
};

/*!\brief Backend-neutral source importer admission boundary.
 *
 * No concrete importer exists yet. Import() establishes the S03 result
 * contract without manufacturing pl_tex, backend texture or external memory
 * in this architecture slice.
 */
class ILibplaceboFrameImporter
{
public:
  virtual ~ILibplaceboFrameImporter() = default;

  [[nodiscard]] virtual LibplaceboFrameImporterKind Kind() const = 0;
  [[nodiscard]] virtual LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const = 0;
  [[nodiscard]] virtual LibplaceboFrameImportResult Import(
      const LibplaceboFrameImportRequest& request) = 0;
  [[nodiscard]] virtual LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "PresentationResources.h"

class VideoPicture;

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboFrameImporterKind
{
  UNKNOWN,
  SOFTWARE,
  VAAPI,
  EXTERNAL_IMAGE,
};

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
  LibplaceboBackendSnapshot backend;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return picture != nullptr && resource.IsStructurallyValid() && backend.IsReady();
  }
};

/*!\brief Backend-neutral source importer admission boundary.
 *
 * S02.0 defines only selection/admission. S03 will add the returned imported
 * resource contract after software-frame source ownership is inspected; no
 * pl_tex, backend texture, or external memory object is manufactured here.
 */
class ILibplaceboFrameImporter
{
public:
  virtual ~ILibplaceboFrameImporter() = default;

  [[nodiscard]] virtual LibplaceboFrameImporterKind Kind() const = 0;
  [[nodiscard]] virtual LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

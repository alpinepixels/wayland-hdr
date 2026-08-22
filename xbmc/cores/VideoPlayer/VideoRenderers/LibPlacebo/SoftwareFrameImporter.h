/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboFrameImporter.h"

#include <libplacebo/utils/upload.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * Narrow deterministic seam for host-plane upload ownership. Production uses
 * libplacebo directly; the seam never represents a backend or output policy.
 */
struct LibplaceboUploadApi
{
  pl_fmt (*planeFindFormat)(pl_gpu, int[4], const pl_plane_data*);
  bool (*uploadPlane)(pl_gpu, pl_plane*, pl_tex*, const pl_plane_data*);
  void (*destroyTexture)(pl_gpu, pl_tex*);
};

[[nodiscard]] LibplaceboUploadApi DefaultLibplaceboUploadApi();

class CSoftwareFrameImporter final : public ILibplaceboFrameImporter
{
public:
  explicit CSoftwareFrameImporter(LibplaceboUploadApi api = DefaultLibplaceboUploadApi());

  [[nodiscard]] LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::SOFTWARE;
  }
  [[nodiscard]] LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const override;
  [[nodiscard]] LibplaceboFrameImportResult Import(
      const LibplaceboFrameImportRequest& request) override;
  [[nodiscard]] LibplaceboFrameImportAdmission CanImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) const override;
  [[nodiscard]] LibplaceboFrameImportResult ImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) override;
  [[nodiscard]] LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) override;

private:
  LibplaceboUploadApi m_api;
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageRealization.h"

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
  void (*blitTexture)(pl_gpu gpu, const pl_tex_blit_params* params){pl_tex_blit};
};

/*!
 * Exact neutral request for the OpenGL/libplacebo direct DMA-BUF realization.
 * S09.3 owns decode-domain publication and cross-domain equality admission;
 * this backend provider requires only its proven import-side domain.
 */
/*!
 * Backend-private realization of neutral DMA-BUF layers.
 *
 * Each plane is prepared with an external DMA-BUF source and an ordinary
 * libplacebo-owned destination. The sources remain owned by the returned
 * bundle until the exact generation-qualified resource retirement after the
 * staging copies and render work complete; they are never exposed as pl_frame
 * sample planes.
 */
class COpenGLLibplaceboDmaBufImporter final : public IExternalImageRealizer
{
public:
  explicit COpenGLLibplaceboDmaBufImporter(
      LibplaceboDmaBufImportApi api = LibplaceboDmaBufImportApi{});

  [[nodiscard]] LibplaceboOperationStatus CanImport(
      const LibplaceboDmaBufImportRequest& request) const override;
  [[nodiscard]] LibplaceboDmaBufImportResult Import(
      const LibplaceboDmaBufImportRequest& request) const override;
  [[nodiscard]] LibplaceboPreparedImportIssueResult IssueStagingCopies(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) const override;
  [[nodiscard]] LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                                 const LibplaceboBackendSnapshot& backend) const override;

private:
  LibplaceboDmaBufImportApi m_api;
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboFrameImporter.h"

#include <libplacebo/utils/upload.h>

#include <cstdint>
#include <optional>
#include <vector>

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


/*!
 * \brief Context-free software pixel-format capability proven by libplacebo's
 * FFmpeg pixel mapper.
 *
 * This describes source storage semantics only. It does not imply that a
 * particular pl_gpu can allocate/upload the required plane formats.
 */
struct LibplaceboSoftwareFormatCapability
{
  AVPixelFormat pixelFormat{AV_PIX_FMT_NONE};
  uint8_t planeCount{};
  uint8_t sampleDepth{};
  uint8_t storageDepth{};
  uint8_t bitShift{};
};

/*!
 * \brief Describe one software AVPixelFormat using libplacebo's mapper.
 *
 * Hardware transport formats and formats whose plane/storage representation
 * cannot be expressed exactly are rejected.
 */
[[nodiscard]] std::optional<LibplaceboSoftwareFormatCapability>
DescribeSoftwareFormatCapability(AVPixelFormat format);

/*!
 * \brief Return the bounded Kodi/Linux candidate corpus intersected with
 * formats libplacebo's context-free mapper can describe exactly.
 *
 * The corpus is a discovery bound, not capability authority. A format is
 * returned only when DescribeSoftwareFormatCapability() proves it.
 */
[[nodiscard]] std::vector<AVPixelFormat> GetMapperQualifiedSoftwareFormats();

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

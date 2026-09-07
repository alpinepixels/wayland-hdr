/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboFrameImporter.h"

#include <libplacebo/utils/upload.h>

#include <cstddef>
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
  // The default keeps the historical destroy-on-retire behavior used by
  // isolated importer tests. The production renderer opts into a bounded
  // pool sized for its renderer-slot capacity.
  explicit CSoftwareFrameImporter(LibplaceboUploadApi api);
  explicit CSoftwareFrameImporter(LibplaceboUploadApi api,
                                  std::size_t reusableTextureCapacity);
  explicit CSoftwareFrameImporter(std::size_t reusableTextureCapacity = 0,
                                  LibplaceboUploadApi api = DefaultLibplaceboUploadApi());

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

  // Must be called while the exact backend/context that created the pooled
  // textures is current. The importer has no safe implicit destruction path.
  [[nodiscard]] LibplaceboOperationStatus DrainReusableTextures(
      const LibplaceboBackendSnapshot& backend) override;

  [[nodiscard]] std::size_t ReusableTextureCount() const
  {
    return m_reusableTextures.size();
  }

  [[nodiscard]] std::size_t ReusableTextureCapacity() const
  {
    return m_reusableTextureCapacity;
  }

  struct ReusableTextureDiagnostics
  {
    uint64_t poolHits{};
    uint64_t poolMisses{};
    uint64_t freshUploads{};
    uint64_t compatibilityMismatches{};
    uint64_t poolEvictions{};
    std::size_t currentFree{};
    std::size_t maximumFree{};
  };

  [[nodiscard]] ReusableTextureDiagnostics GetReusableTextureDiagnostics() const
  {
    return {m_poolHits, m_poolMisses, m_freshUploads, m_compatibilityMismatches,
            m_poolEvictions, m_reusableTextures.size(), m_maxReusableTextureCount};
  }

  void RecordUploadOutcome(pl_tex suppliedTexture, pl_tex uploadedTexture);

  // ImportSoftwarePlanes uses this narrow transfer operation to remove one
  // idle texture before passing it to pl_upload_plane. It is never called for
  // a texture still owned by an imported bundle.
  [[nodiscard]] pl_tex TakeReusableTexture(const LibplaceboBackendSnapshot& backend,
                                           const SoftwareTextureCompatibilityKey& key);

private:
  struct ReusableTexture
  {
    pl_tex texture{};
    SoftwareTextureCompatibilityKey key;
    pl_gpu gpu{};
    GraphicsExecutionContextIdentity executionContext;
  };

  void RetainOrDestroyTexture(pl_gpu gpu,
                              const GraphicsExecutionContextIdentity& executionContext,
                              pl_tex texture,
                              const SoftwareTextureCompatibilityKey& key);

  LibplaceboUploadApi m_api;
  std::size_t m_reusableTextureCapacity{};
  std::vector<ReusableTexture> m_reusableTextures;
  uint64_t m_poolHits{};
  uint64_t m_poolMisses{};
  uint64_t m_freshUploads{};
  uint64_t m_compatibilityMismatches{};
  uint64_t m_poolEvictions{};
  std::size_t m_maxReusableTextureCount{};
};

} // namespace KODI::VIDEO::LIBPLACEBO

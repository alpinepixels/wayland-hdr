/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoDecodedImageDescription.h"

#include "ExternalImageDeviceDomain.h"
#include "ExternalImageRealization.h"
#include "LibplaceboFrameImporter.h"

#include <memory>
#include <optional>

class CVideoBuffer;
namespace KODI::VIDEO
{
struct VideoSourceLayout;
}

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * VAAPI export result expressed entirely through the backend-neutral S09.1
 * ownership types. The concrete adapter alone knows VA native objects.
 */
struct VaapiDmaBufExportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE};
  std::optional<ExternalImageDescriptor> descriptor;
  std::optional<KODI::VIDEO::VideoDecodedImageDescription> decodedImage;
  ExternalImageDeviceDomainIdentity decodeDeviceDomain;
  std::unique_ptr<IImportedSourceLifetime> sourceLifetime;

  // Exact exported-resource identity used to bind producer readiness.
  ExternalImageExportIdentity exportIdentity;
  std::optional<ProducerReadinessEvidence> readiness;
};

/*!
 * Narrow seam separating VAAPI export/lifetime ownership from the generic
 * frame-importer orchestration. It intentionally names no VA native type.
 */
class IVaapiDmaBufExportAdapter
{
public:
  virtual ~IVaapiDmaBufExportAdapter() = default;
  [[nodiscard]] virtual LibplaceboFrameImportAdmission CanExport(
      const CVideoBuffer* buffer, const VideoSourceLayout& layout) const = 0;
  [[nodiscard]] virtual VaapiDmaBufExportResult Export(CVideoBuffer& buffer,
                                                       const VideoSourceLayout& layout,
                                                       const PresentationResourceLease& resource) = 0;
};

/*!
 * Existing ILibplaceboFrameImporter orchestration for VAAPI DMA-BUF sources.
 * This class never names CVaapiRenderPicture or a VA native object; those stay
 * in the concrete export adapter implementation.
 */
class CVaapiDmaBufFrameImporter final : public ILibplaceboFrameImporter
{
public:
  CVaapiDmaBufFrameImporter(ILibplaceboBackend& backend,
                            const IExternalImageDeviceDomainProvider& importDomain,
                            IVaapiDmaBufExportAdapter& exporter,
                            std::unique_ptr<IExternalImageRealizer> realizer,
                            const IGraphicsExecutionContextObserver& contextObserver);

  [[nodiscard]] LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::VAAPI;
  }
  [[nodiscard]] LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const override;
  [[nodiscard]] LibplaceboFrameImportResult Import(
      const LibplaceboFrameImportRequest& request) override;
  [[nodiscard]] LibplaceboPreparedImportIssueResult IssuePrepared(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) override;
  [[nodiscard]] LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                                 const LibplaceboBackendSnapshot& backend) override;

private:
  ILibplaceboBackend& m_backend;
  const IExternalImageDeviceDomainProvider& m_importDomain;
  IVaapiDmaBufExportAdapter& m_exporter;
  std::unique_ptr<IExternalImageRealizer> m_realizer;
  const IGraphicsExecutionContextObserver& m_contextObserver;
};

} // namespace KODI::VIDEO::LIBPLACEBO

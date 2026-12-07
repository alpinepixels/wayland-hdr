/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VaapiDmaBufFrameImporter.h"

#include <va/va.h>
#include <va/va_drmcommon.h>

extern "C"
{
#include <libavutil/buffer.h>
}

namespace VAAPI
{
class CVaapiRenderPicture;
}

namespace KODI::VIDEO::LIBPLACEBO
{

/*! Native-only adapter seam. VA types stop at this header and implementation;
 *  the generic importer boundary remains neutral. */
struct VaapiDmaBufExportApi
{
  VAStatus (*exportSurface)(
      VADisplay, VASurfaceID, uint32_t, uint32_t, VADRMPRIMESurfaceDescriptor*);
  VAStatus (*syncSurface)(VADisplay, VASurfaceID);
  void (*acquirePicture)(VAAPI::CVaapiRenderPicture&);
  void (*releasePicture)(VAAPI::CVaapiRenderPicture&);
  // Optional injected native-device identity observer, for deterministic tests.
  ExternalImageDeviceDomainIdentity (*secondaryDeviceIdentity)(const AVBufferRef*){};
};

class CVaapiDmaBufExportAdapter final : public IVaapiDmaBufExportAdapter
{
public:
  CVaapiDmaBufExportAdapter();
  explicit CVaapiDmaBufExportAdapter(VaapiDmaBufExportApi api);

  [[nodiscard]] LibplaceboFrameImportAdmission CanExport(
      const CVideoBuffer* buffer, const VideoSourceLayout& layout) const override;
  [[nodiscard]] VaapiDmaBufExportResult Export(CVideoBuffer& buffer,
                                               const VideoSourceLayout& layout,
                                               const LibplaceboResourceIdentity& resource = {}) override;

  [[nodiscard]] LibplaceboFrameImportAdmission CanExportSecondary(
      const SecondaryVideoContributorFrame& contributor) const override;
  [[nodiscard]] VaapiDmaBufExportResult ExportSecondary(
      const SecondaryVideoContributorFrame& contributor,
      const LibplaceboResourceIdentity& resource) override;

private:
  [[nodiscard]] VaapiDmaBufExportResult ExportNative(
      VADisplay display, VASurfaceID surface, uint32_t fourcc,
      const ExternalImageDeviceDomainIdentity& decodeDomain,
      std::unique_ptr<IImportedSourceLifetime> lifetime,
      const VideoSourceLayout& layout, const LibplaceboResourceIdentity& resource,
      bool requireExactExtent);
  [[nodiscard]] uint64_t NextExportSequence();

  VaapiDmaBufExportApi m_api;
  uint64_t m_nextExportSequence{1};
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageRealization.h"

namespace KODI::VIDEO::LIBPLACEBO
{

struct VulkanLibplaceboDmaBufImportApi
{
  pl_fmt (*findFourcc)(pl_gpu gpu, uint32_t fourcc){pl_find_fourcc};
  bool (*hasModifier)(pl_fmt format, uint64_t modifier){pl_fmt_has_modifier};
  pl_tex (*createTexture)(pl_gpu gpu, const pl_tex_params* params){pl_tex_create};
  void (*destroyTexture)(pl_gpu gpu, pl_tex* texture){pl_tex_destroy};
};

class CVulkanLibplaceboDmaBufImporter final : public IExternalImageRealizer
{
public:
  CVulkanLibplaceboDmaBufImporter(pl_gpu gpu,
                                  GraphicsExecutionContextIdentity executionContext,
                                  ExternalImageDeviceDomainIdentity importDomain,
                                  bool directDmaBufImportCapable,
                                  VulkanLibplaceboDmaBufImportApi api = {});

  [[nodiscard]] LibplaceboOperationStatus CanImport(
      const LibplaceboDmaBufImportRequest& request) const override;
  [[nodiscard]] LibplaceboDmaBufImportResult Import(
      const LibplaceboDmaBufImportRequest& request) const override;
  [[nodiscard]] LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) const override;

private:
  pl_gpu m_gpu{};
  GraphicsExecutionContextIdentity m_executionContext;
  ExternalImageDeviceDomainIdentity m_importDomain;
  bool m_directDmaBufImportCapable{};
  VulkanLibplaceboDmaBufImportApi m_api;
};

} // namespace KODI::VIDEO::LIBPLACEBO

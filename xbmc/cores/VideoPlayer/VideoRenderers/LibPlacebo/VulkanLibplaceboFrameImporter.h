/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboFrameImporter.h"

#include "rendering/vulkan/decode/VulkanDecodedPicture.h"

#include <memory>

#include <libplacebo/utils/libav.h>
#include <libplacebo/vulkan.h>

namespace KODI::VIDEO::LIBPLACEBO
{

struct VulkanLibplaceboFrameImportRequest
{
  std::shared_ptr<
      KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture>
      picture;

  LibplaceboResourceIdentity resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;
  LibplaceboBackendExecutionLease executionLease;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return picture != nullptr &&
           resource.IsStructurallyValid() &&
           expectedExecutionContext.IsValid() &&
           backend.IsReady() &&
           executionLease.IsAccepted() &&
           expectedExecutionContext == backend.executionContext &&
           executionLease.executionContext ==
               expectedExecutionContext &&
           executionLease.executionDomain ==
               backend.executionDomain &&
           (!resource.preparation ||
            (resource.preparation->executionContext == expectedExecutionContext &&
             resource.preparation->executionDomain == backend.executionDomain));
  }
};

/*!
 * Injectable API only for deterministic qualification.
 *
 * Production defaults are the exact libplacebo APIs used by the audited
 * v7.374 implementation.
 */
struct VulkanLibplaceboFrameImportApi
{
  bool (*mapAvFrame)(
      pl_gpu,
      pl_frame*,
      const pl_avframe_params*){pl_map_avframe_ex};

  void (*unmapAvFrame)(
      pl_gpu,
      pl_frame*){pl_unmap_avframe};

  pl_vulkan (*getVulkan)(
      pl_gpu){pl_vulkan_get};
};

/*!
 * Direct zero-copy AV_PIX_FMT_VULKAN -> libplacebo importer.
 *
 * Synchronization authority belongs exclusively to libplacebo's AVFrame
 * acquire/release callbacks installed by pl_map_avframe_ex().
 *
 * This importer must not use VulkanDecodedPicture::SubmissionStateGuard for
 * the same frame access.
 */
class CVulkanLibplaceboFrameImporter final : public ILibplaceboFrameImporter
{
public:
  CVulkanLibplaceboFrameImporter(
      pl_gpu gpu,
      GraphicsExecutionContextIdentity executionContext,
      VulkanLibplaceboFrameImportApi api = {});
  CVulkanLibplaceboFrameImporter(
      ILibplaceboBackend& backend,
      pl_gpu gpu,
      GraphicsExecutionContextIdentity executionContext,
      VulkanLibplaceboFrameImportApi api = {});

  [[nodiscard]] LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::VULKAN_FRAME;
  }
  [[nodiscard]] LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const override;
  [[nodiscard]] LibplaceboFrameImportResult Import(
      const LibplaceboFrameImportRequest& request) override;

  [[nodiscard]] LibplaceboFrameImportAdmission CanImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) const override;
  [[nodiscard]] LibplaceboFrameImportResult ImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) override;

  [[nodiscard]] LibplaceboOperationStatus CanImport(
      const VulkanLibplaceboFrameImportRequest& request) const;

  [[nodiscard]] LibplaceboFrameImportResult Import(
      const VulkanLibplaceboFrameImportRequest& request) const;

  [[nodiscard]] LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) override;

private:
  [[nodiscard]] std::optional<VulkanLibplaceboFrameImportRequest> BuildRequest(
      const LibplaceboFrameImportRequest& request) const;

  [[nodiscard]] LibplaceboOperationStatus BuildSecondaryRequest(
      const LibplaceboSecondaryContributorImportRequest& request,
      VulkanLibplaceboFrameImportRequest& result) const;

  pl_gpu m_gpu{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanLibplaceboFrameImportApi m_api;
  ILibplaceboBackend* m_backend{};
};

} // namespace KODI::VIDEO::LIBPLACEBO

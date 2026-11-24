/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"
#include "LibplaceboResourceIdentity.h"
#include "ProducerReadinessEvidence.h"

#include <optional>
#include <memory>

class VideoPicture;
class SecondaryVideoContributorFrame;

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

/*! \brief Select the only primary importer permitted by source layout. */
[[nodiscard]] constexpr std::optional<LibplaceboFrameImporterKind>
ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind layoutKind,
                                   bool hasVulkanDecodedPicture = false) noexcept
{
  // Vulkan frames also have a hardware-plane source layout. The typed owner
  // is the only discriminator and takes priority over the generic layout.
  if (hasVulkanDecodedPicture)
    return LibplaceboFrameImporterKind::VULKAN_FRAME;

  switch (layoutKind)
  {
    case KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES:
      return LibplaceboFrameImporterKind::SOFTWARE;
    case KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES:
      return LibplaceboFrameImporterKind::VAAPI;
    case KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE:
    case KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN:
      return std::nullopt;
  }

  return std::nullopt;
}

/*!\brief Exact backend and source facts for importer selection/admission. */
struct LibplaceboFrameImportRequest
{
  const VideoPicture* picture{};
  LibplaceboResourceIdentity resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;
  std::optional<ProducerReadinessEvidence> readiness;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return picture != nullptr && resource.IsStructurallyValid() &&
           expectedExecutionContext.IsValid() && backend.IsReady() &&
           expectedExecutionContext == backend.executionContext &&
           (!resource.preparation ||
            (resource.preparation->executionContext == expectedExecutionContext &&
             resource.preparation->executionDomain == backend.executionDomain));
  }
};

struct LibplaceboFrameImportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<LibplaceboImportedResourceBundle> imported;
};

/*! \brief Typed, non-presenting import handoff for an exact decoded auxiliary.
 *
 * The shared owner preserves the secondary decoded frame beneath the import
 * boundary. It deliberately carries no AVFrame pointer: concrete importers
 * may inspect the contributor only for their synchronous upload/export and
 * must retain the owner in the resulting imported bundle.
 */
struct LibplaceboSecondaryContributorImportRequest
{
  std::shared_ptr<const ::SecondaryVideoContributorFrame> contributor;
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return contributor != nullptr && resource.IsStructurallyValid() &&
           resource.IsStructurallyValid() &&
           resource.role == PresentationResourceRole::ENHANCEMENT_LAYER &&
           expectedExecutionContext.IsValid() && backend.IsReady() &&
           expectedExecutionContext == backend.executionContext;
  }
};

/*!\brief Backend-neutral source importer admission boundary.
 *
 * CanImport() performs source/context admission checks. Import() is the
 * authoritative resource operation and may allocate/import/upload GPU state;
 * callers that use it for provisional qualification must retain the result
 * under the renderer owner until commit or explicit importer retirement.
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
  // Secondary contributor import is opt-in. Existing primary importers fail
  // closed until they can retain the exact contributor owner beneath their
  // imported-resource bundle.
  [[nodiscard]] virtual LibplaceboFrameImportAdmission CanImportSecondary(
      const LibplaceboSecondaryContributorImportRequest&) const
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  [[nodiscard]] virtual LibplaceboFrameImportResult ImportSecondary(
      const LibplaceboSecondaryContributorImportRequest&)
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }
  [[nodiscard]] virtual LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) = 0;

  [[nodiscard]] virtual LibplaceboOperationStatus DrainReusableTextures(
      const LibplaceboBackendSnapshot&)
  {
    return LibplaceboOperationStatus::SUCCESS;
  }

};

} // namespace KODI::VIDEO::LIBPLACEBO

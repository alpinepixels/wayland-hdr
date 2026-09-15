/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"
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
ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind layoutKind) noexcept
{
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
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;
  std::optional<ProducerReadinessEvidence> readiness;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return picture != nullptr && resource.IsStructurallyValid() &&
           expectedExecutionContext.IsValid() && backend.IsReady() &&
           expectedExecutionContext == backend.executionContext;
  }
};

struct LibplaceboFrameImportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<LibplaceboImportedResourceBundle> imported;
};

/*! \brief Outcome of issuing a prepared import's GPU staging copies. */
struct LibplaceboPreparedImportIssueResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::INVALID_REQUEST};
  // Once true, the caller must retain the imported bundle and its completion
  // obligation even if attaching completion evidence subsequently fails.
  bool issueOccurred{};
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
           resource.role == PresentationResourceRole::ENHANCEMENT_LAYER &&
           expectedExecutionContext.IsValid() && backend.IsReady() &&
           expectedExecutionContext == backend.executionContext;
  }
};

/*!\brief Backend-neutral source importer admission boundary.
 *
 * No concrete importer exists yet. Import() establishes the S03 result
 * contract without manufacturing pl_tex, backend texture or external memory
 * in this architecture slice.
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
  // The default importer has no post-publication staging issue. External
  // image importers override this to issue copies only after the exact slot
  // resource owns the prepared bundle. An importer with staging must
  // transition the bundle to ISSUED_UNTRACKED immediately before its first
  // native command, before returning its issue result.
  [[nodiscard]] virtual LibplaceboPreparedImportIssueResult IssuePrepared(
      LibplaceboImportedResourceBundle&, const LibplaceboBackendSnapshot&)
  {
    return {LibplaceboOperationStatus::SUCCESS, false};
  }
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

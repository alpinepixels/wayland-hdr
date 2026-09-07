/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoDecodedImageDescription.h"

#include "ExternalImageDescriptor.h"
#include "ExternalImageDeviceDomain.h"
#include "GraphicsExecutionContext.h"
#include "LibplaceboBackend.h"
#include "LibplaceboFrameImporter.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

struct ExternalImageExportIdentity
{
  uint64_t sequence{};
  uint64_t sourceResourceId{};

  [[nodiscard]] bool IsValid() const { return sequence != 0; }
};

/*!
 * Neutral request for realizing one exported external-image description.
 * Native image and graphics API objects remain below this boundary.
 */
struct LibplaceboDmaBufImportRequest
{
  const ExternalImageDescriptor* descriptor{};
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity expectedExecutionContext;
  LibplaceboBackendSnapshot backend;
  LibplaceboBackendExecutionLease executionLease;
  ExternalImageDeviceDomainIdentity importDeviceDomain;
  KODI::VIDEO::VideoDecodedImageDescription decodedImage;
  GraphicsExecutionContextObservation executionContextObservation;

  // Diagnostic correlation only; deliberately excluded from structural admission.
  ExternalImageExportIdentity exportIdentity;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return descriptor != nullptr && descriptor->IsStructurallyValid() &&
           resource.IsStructurallyValid() && expectedExecutionContext.IsValid() &&
           backend.IsReady() && executionLease.IsAccepted() &&
           executionContextObservation.IsCurrentFor(expectedExecutionContext) &&
           decodedImage.IsStructurallyValid();
  }
};

struct LibplaceboDmaBufImportResult
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::INVALID_REQUEST};
  std::optional<LibplaceboImportedResourceBundle> imported;
};

/*!
 * Neutral lifetime boundary for external-image realization. The implementation
 * owns native realization details; callers retain only the neutral result.
 */
class IExternalImageRealizer
{
public:
  virtual ~IExternalImageRealizer() = default;

  [[nodiscard]] virtual LibplaceboOperationStatus CanImport(
      const LibplaceboDmaBufImportRequest& request) const = 0;
  [[nodiscard]] virtual LibplaceboDmaBufImportResult Import(
      const LibplaceboDmaBufImportRequest& request) const = 0;
  [[nodiscard]] virtual LibplaceboPreparedImportIssueResult IssueStagingCopies(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) const = 0;
  [[nodiscard]] virtual LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle& imported,
      const LibplaceboBackendSnapshot& backend) const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "LibplaceboExecutionDomain.h"

#include <cstdint>

#include <libplacebo/renderer.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend facts relevant to upcoming importer/target/completion path selection.
 *
 * These are resource-free facts. They are deliberately not HDR/output-policy
 * capabilities and must not be inferred by probing from renderer code.
 */
struct LibplaceboBackendCapabilities
{
  bool externalImageImport{false};
  bool explicitCompletionEvidence{false};
  bool renderTargetProvider{false};
  uint32_t maxExternalImagePlanes{};
  bool dmaBufTextureImport{false};
  bool dmaBufModifierQuery{false};

  [[nodiscard]] bool operator==(const LibplaceboBackendCapabilities& other) const
  {
    return externalImageImport == other.externalImageImport &&
           explicitCompletionEvidence == other.explicitCompletionEvidence &&
           renderTargetProvider == other.renderTargetProvider &&
           maxExternalImagePlanes == other.maxExternalImagePlanes &&
           dmaBufTextureImport == other.dmaBufTextureImport &&
           dmaBufModifierQuery == other.dmaBufModifierQuery;
  }
};

/*!\brief Borrowed backend facts required to create a libplacebo renderer.
 *
 * The backend owns the log and GPU. executionContext identifies the exact
 * backend/context lifetime that published them. capabilities describe only
 * backend path-selection facts and own no resources.
 */
struct LibplaceboBackendSnapshot
{
  pl_log log{};
 pl_gpu gpu{};
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboBackendCapabilities capabilities;
  bool ready{false};
  LibplaceboExecutionDomain executionDomain;

  [[nodiscard]] bool IsReady() const
  {
    return ready && log != nullptr && gpu != nullptr && executionContext.IsValid() &&
           executionDomain.IsValid();
  }
};

enum class LibplaceboExecutionLeaseStatus
{
  ACCEPTED,
  RETRY_LATER,
  STALE_CONTEXT,
  BACKEND_OR_DEVICE_LOST,
};

/*!
 * A backend admission lease holds the backend's execution authority across a
 * complete render call.  It intentionally carries no native API object.
 */
struct LibplaceboBackendExecutionLease
{
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
  LibplaceboExecutionLeaseStatus status{LibplaceboExecutionLeaseStatus::STALE_CONTEXT};

  [[nodiscard]] bool IsAccepted() const
  {
    return status == LibplaceboExecutionLeaseStatus::ACCEPTED && executionContext.IsValid() &&
           executionDomain.IsValid();
  }
};

/*!\brief Backend-neutral source of borrowed libplacebo backend facts. */
class ILibplaceboBackend
{
public:
  virtual ~ILibplaceboBackend() = default;

  [[nodiscard]] virtual LibplaceboBackendSnapshot Snapshot() const = 0;
  [[nodiscard]] virtual LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& expectedContext,
      const LibplaceboExecutionDomain& expectedDomain) const
  {
    const auto snapshot = Snapshot();
    if (!snapshot.IsReady())
      return {{}, {}, LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST};
    if (snapshot.executionContext != expectedContext || snapshot.executionDomain != expectedDomain)
      return {snapshot.executionContext, snapshot.executionDomain,
              LibplaceboExecutionLeaseStatus::STALE_CONTEXT};
    return {snapshot.executionContext, snapshot.executionDomain,
            LibplaceboExecutionLeaseStatus::ACCEPTED};
  }
  virtual void Shutdown() = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

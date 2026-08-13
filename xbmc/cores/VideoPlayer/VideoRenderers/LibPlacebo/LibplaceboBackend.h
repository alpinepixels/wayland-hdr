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

  [[nodiscard]] bool operator==(const LibplaceboBackendCapabilities& other) const
  {
    return externalImageImport == other.externalImageImport &&
           explicitCompletionEvidence == other.explicitCompletionEvidence &&
           renderTargetProvider == other.renderTargetProvider &&
           maxExternalImagePlanes == other.maxExternalImagePlanes;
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

/*!\brief Backend-neutral source of borrowed libplacebo backend facts. */
class ILibplaceboBackend
{
public:
  virtual ~ILibplaceboBackend() = default;

  [[nodiscard]] virtual LibplaceboBackendSnapshot Snapshot() const = 0;
  virtual void Shutdown() = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboRendererCapability.h"

namespace KODI::VIDEO::LIBPLACEBO
{

std::optional<RendererCapabilitySnapshot> BuildRendererCapabilitySnapshot(
    pl_gpu gpu,
    KODI::RENDERING::GraphicsExecutionContextIdentity executionContext,
    KODI::RENDERING::GraphicsBackendType backend,
    const LibplaceboPeakDetectionApi& peakDetectionApi,
    const LibplaceboRendererCapabilityApi& api)
{
  if (gpu == nullptr || !executionContext.IsValid() || api.isGpuFailed == nullptr ||
      api.isGpuFailed(gpu))
    return std::nullopt;

  RendererCapabilitySnapshot snapshot;
  snapshot.backend = backend;
  snapshot.executionContext = executionContext;

  // The existing probe has no UNKNOWN result. A missing probe dependency is
  // therefore kept indeterminate rather than being reported as unsupported.
  if (peakDetectionApi.findFormat == nullptr)
  {
    snapshot.processing.peakDetection = RendererCapabilitySupport::UNKNOWN;
  }
  else if (gpu->limits.max_ssbo_size == 0)
  {
    snapshot.processing.peakDetection = RendererCapabilitySupport::UNSUPPORTED;
  }
  else
  {
    snapshot.processing.peakDetection =
        CanExecuteLibplaceboPeakDetection(gpu, peakDetectionApi)
            ? RendererCapabilitySupport::SUPPORTED
            : RendererCapabilitySupport::UNSUPPORTED;
  }

  return snapshot;
}

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "../RendererCapabilitySnapshot.h"
#include "LibplaceboPeakDetectionCapability.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

struct LibplaceboRendererCapabilityApi
{
  bool (*isGpuFailed)(pl_gpu){pl_gpu_is_failed};
};

[[nodiscard]] std::optional<RendererCapabilitySnapshot> BuildRendererCapabilitySnapshot(
    pl_gpu gpu,
    KODI::RENDERING::GraphicsExecutionContextIdentity executionContext,
    KODI::RENDERING::GraphicsBackendType backend,
    const LibplaceboPeakDetectionApi& peakDetectionApi = {},
    const LibplaceboRendererCapabilityApi& api = {});

} // namespace KODI::VIDEO::LIBPLACEBO

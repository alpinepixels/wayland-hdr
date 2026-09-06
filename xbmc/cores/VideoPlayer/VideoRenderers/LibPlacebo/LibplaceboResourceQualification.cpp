/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboResourceQualification.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{

std::optional<RendererOperationQualification> QualifyLibplaceboResourceOperation(
    const LibplaceboBackendSnapshot& backend,
    const LibplaceboResourceQualificationRequest& request,
    const LibplaceboResourceQualificationApi& api)
{
  if (!backend.IsReady() || api.isGpuFailed == nullptr || api.isGpuFailed(backend.gpu))
    return std::nullopt;

  if (!request.IsWellFormed())
    return std::nullopt;

  const RendererCapabilityGeneration generation{
      backend.executionContext.contextGeneration};
  RendererOperationQualification result;
  result.generation = generation;

  if (backend.gpu->num_formats < 0)
  {
    result.support = RendererCapabilitySupport::UNKNOWN;
    return result;
  }

  if (backend.gpu->formats == nullptr || backend.gpu->num_formats == 0)
  {
    result.support = RendererCapabilitySupport::UNSUPPORTED;
    return result;
  }

  const auto formats = backend.gpu->formats;
  const auto end = formats + backend.gpu->num_formats;
  if (std::find(formats, end, request.format) == end)
  {
    result.support = RendererCapabilitySupport::UNSUPPORTED;
    return result;
  }

  if ((request.format->caps & request.requiredCaps) != request.requiredCaps)
  {
    result.support = RendererCapabilitySupport::UNSUPPORTED;
    return result;
  }

  if (backend.gpu->limits.max_tex_2d_dim == 0 ||
      request.width > backend.gpu->limits.max_tex_2d_dim ||
      request.height > backend.gpu->limits.max_tex_2d_dim)
  {
    result.support = RendererCapabilitySupport::UNSUPPORTED;
    return result;
  }

  result.support = RendererCapabilitySupport::SUPPORTED;
  return result;
}

} // namespace KODI::VIDEO::LIBPLACEBO

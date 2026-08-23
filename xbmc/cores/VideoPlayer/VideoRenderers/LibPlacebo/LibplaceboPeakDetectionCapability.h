/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <libplacebo/renderer.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*! \brief Backend facts required by libplacebo's immediate peak-detection path.
 *
 * This is deliberately narrower than general PQ tone mapping. Upstream's
 * pl_renderer path needs storage buffers for the histogram and a renderable,
 * storable intermediate FBO. It remains a conservative capability: source
 * luminance adaptation and shader construction are still evaluated by
 * libplacebo for each qualified render.
 */
struct LibplaceboPeakDetectionApi
{
  pl_fmt (*findFormat)(pl_gpu,
                       enum pl_fmt_type,
                       int,
                       int,
                       int,
                       enum pl_fmt_caps){pl_find_fmt};
};

[[nodiscard]] inline bool CanExecuteLibplaceboPeakDetection(
    pl_gpu gpu,
    const LibplaceboPeakDetectionApi& api = {})
{
  if (gpu == nullptr || api.findFormat == nullptr || gpu->limits.max_ssbo_size == 0)
    return false;

  // Mirror the format classes used by libplacebo's renderer FBO discovery,
  // adding STORABLE because peak detection uses a compute shader before the
  // same-frame render completes (allow_delayed is false in the default params).
  struct FormatCandidate
  {
    pl_fmt_type type;
    int depth;
    pl_fmt_caps caps;
  };
  constexpr FormatCandidate candidates[] = {
      {PL_FMT_FLOAT, 16, PL_FMT_CAP_LINEAR},
      {PL_FMT_FLOAT, 16, PL_FMT_CAP_SAMPLEABLE},
      {PL_FMT_UNORM, 16, PL_FMT_CAP_LINEAR},
      {PL_FMT_SNORM, 16, PL_FMT_CAP_LINEAR},
      {PL_FMT_UNORM, 16, PL_FMT_CAP_SAMPLEABLE},
      {PL_FMT_SNORM, 16, PL_FMT_CAP_SAMPLEABLE},
      {PL_FMT_UNORM, 8, PL_FMT_CAP_LINEAR},
      {PL_FMT_UNORM, 8, PL_FMT_CAP_SAMPLEABLE},
  };

  for (const auto& candidate : candidates)
  {
    if (api.findFormat(gpu, candidate.type, 4, candidate.depth, 0,
                       static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_STORABLE |
                                                candidate.caps)) != nullptr)
    {
      return true;
    }
  }
  return false;
}

} // namespace KODI::VIDEO::LIBPLACEBO

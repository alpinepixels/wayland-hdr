/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlushRequest.h"

namespace DRMPRIME
{

constexpr bool AllowsFlushReuse(const RenderFlushRequest& /*request*/)
{
  // Existing DRM imports retain their buffer and backend generation, so they
  // cannot transfer to a new logical lifetime.
  return false;
}

inline bool DirectReleaseComplete(const RenderFrameHandle& handle,
                                  bool retainedByScanout)
{
  return !handle.HasGeneration() || !retainedByScanout;
}

constexpr bool GLESReleaseComplete(uint64_t generation,
                                   uint64_t fenceGeneration,
                                   bool hasFence,
                                   bool fenceSignaled)
{
  return generation == 0 || fenceGeneration == 0 ||
         (fenceGeneration == generation && hasFence && fenceSignaled);
}

} // namespace DRMPRIME

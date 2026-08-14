/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <libplacebo/renderer.h>

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboSourceFrameDescriptionStatus
{
  SUCCESS,
  INVALID_SOURCE_COLOR,
  INVALID_DYNAMIC_METADATA,
  INVALID_CROP,
  INVALID_LAYOUT,
};

/*! Populate only source-description facts in a transient pl_frame.
 *
 * This helper consumes no output/target policy. Dynamic HDR and Dolby Vision
 * description attachment deliberately remain outside S04.
 */
[[nodiscard]] LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboSourceFrameDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame);

} // namespace KODI::VIDEO::LIBPLACEBO

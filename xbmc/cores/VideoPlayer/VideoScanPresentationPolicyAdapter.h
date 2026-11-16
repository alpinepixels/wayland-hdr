/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoScanPresentationPolicy.h"
#include "cores/VideoSettings.h"

namespace KODI::VIDEO
{

// Adapt Kodi's legacy player method at the RenderManager boundary. The central
// scan policy remains independent of EINTERLACEMETHOD.
[[nodiscard]] constexpr VideoScanDeinterlaceIntent ResolveVideoScanDeinterlaceIntent(
    EINTERLACEMETHOD method) noexcept
{
  switch (method)
  {
    case VS_INTERLACEMETHOD_NONE:
      return VideoScanDeinterlaceIntent::NONE;
    case VS_INTERLACEMETHOD_RENDER_BLEND:
      return VideoScanDeinterlaceIntent::RENDER_BLEND;
    case VS_INTERLACEMETHOD_RENDER_BOB:
      return VideoScanDeinterlaceIntent::RENDER_BOB;
    default:
      return VideoScanDeinterlaceIntent::OTHER;
  }
}

} // namespace KODI::VIDEO

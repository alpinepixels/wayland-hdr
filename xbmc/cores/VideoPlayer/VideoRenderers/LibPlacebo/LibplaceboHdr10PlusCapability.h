/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"

/*
 * libplacebo exposes the FFmpeg HDR metadata bridge, including
 * pl_map_hdr_metadata(), through this public header. PL_HAVE_LAV_HDR is
 * intentionally defined by that header from the FFmpeg headers visible to
 * this translation unit; it must never be supplied by Kodi build flags.
 */
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>

namespace KODI::VIDEO::LIBPLACEBO
{

inline constexpr bool LIBPLACEBO_HAS_LIBAV_HDR_API =
#ifdef PL_HAVE_LAV_HDR
    true;
#else
    false;
#endif

[[nodiscard]] constexpr Hdr10PlusCapability LibplaceboHdr10PlusCapability() noexcept
{
  return LIBPLACEBO_HAS_LIBAV_HDR_API ? Hdr10PlusCapability::PROCESS
                                      : Hdr10PlusCapability::NONE;
}

} // namespace KODI::VIDEO::LIBPLACEBO

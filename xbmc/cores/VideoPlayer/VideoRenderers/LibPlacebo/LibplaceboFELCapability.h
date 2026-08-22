/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"

#include <libplacebo/config.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * \brief Compile-time availability of libplacebo's complete DV FEL contract.
 *
 * API 367 is the first upstream API containing both the enhancement-layer
 * frame descriptor (367) and the NLQ parameters required for residual
 * composition (366). PL_HAVE_DOVI is required independently: an
 * API-compatible build without Dolby Vision support cannot execute FEL.
 *
 * This is deliberately an upstream API capability, not renderer admission.
 * Runtime FEL authorization additionally requires an exact EL contributor,
 * complete source metadata, qualified imports, output authorization, and
 * current presentation generations.
 */
inline constexpr bool LIBPLACEBO_HAS_DOVI_FEL_API =
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    true;
#else
    false;
#endif

[[nodiscard]] constexpr DolbyVisionProcessingCapability LibplaceboDolbyVisionCapability() noexcept
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  return DolbyVisionProcessingCapability::RESIDUAL_FEL;
#elif defined(PL_HAVE_DOVI)
  return DolbyVisionProcessingCapability::RESHAPE_ONLY;
#else
  return DolbyVisionProcessingCapability::NONE;
#endif
}

} // namespace KODI::VIDEO::LIBPLACEBO

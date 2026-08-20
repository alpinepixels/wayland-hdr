/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <libplacebo/config.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * \brief Compile-time availability of libplacebo's complete DV FEL contract.
 *
 * API 369 is the first upstream API containing both the enhancement-layer
 * frame descriptor and the shader decode arguments that consume its NLQ
 * residual. PL_HAVE_DOVI is required independently: an API-compatible build
 * without Dolby Vision support cannot execute FEL.
 *
 * This is deliberately an API capability, not renderer admission. Runtime
 * FEL authorization additionally requires an exact EL contributor, complete
 * source metadata, qualified imports, output authorization, and current
 * presentation generations.
 */
inline constexpr bool LIBPLACEBO_HAS_DOVI_FEL_API =
#if PL_API_VER >= 369 && defined(PL_HAVE_DOVI)
    true;
#else
    false;
#endif

} // namespace KODI::VIDEO::LIBPLACEBO

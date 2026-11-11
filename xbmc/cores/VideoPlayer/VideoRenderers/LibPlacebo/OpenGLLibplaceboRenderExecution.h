/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboRenderCore.h"
#include "LibplaceboFelQ1Diagnostic.h"

namespace KODI::VIDEO::LIBPLACEBO
{
/*! \brief Native transaction used by the standalone OpenGL render graph. */
[[nodiscard]] LibplaceboRenderExecutionApi CreateOpenGLLibplaceboRenderExecutionApi();
[[nodiscard]] LibplaceboFelQ1ExecutionApi CreateOpenGLLibplaceboFelQ1ExecutionApi();
}

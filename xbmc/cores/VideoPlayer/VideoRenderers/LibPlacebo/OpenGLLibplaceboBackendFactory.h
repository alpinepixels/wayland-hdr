/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackendBundle.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{
class CWinSystemWaylandEGLContextGL;
}

namespace KODI::VIDEO::LIBPLACEBO
{
class CLibplaceboGpuStageFenceTrace;
class CLibplaceboPresentationCoordinator;
class IVaapiDmaBufExportAdapter;
struct OpenGLLibplaceboContext;

[[nodiscard]] std::optional<LibplaceboBackendBundle> CreateOpenGLLibplaceboBackendBundle(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL& windowSystem,
    OpenGLLibplaceboContext backendContext,
    CLibplaceboPresentationCoordinator& presentationCoordinator,
    CLibplaceboGpuStageFenceTrace* gpuStageFences,
    IVaapiDmaBufExportAdapter& vaapiExporter,
    uint32_t completionCapacity,
    std::size_t softwareTextureCapacity);
}

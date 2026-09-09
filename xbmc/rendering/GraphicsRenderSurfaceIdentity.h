/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <cstdint>

namespace KODI::RENDERING
{

//! Exact lifetime identity of one committed graphics render surface.
struct GraphicsRenderSurfaceIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t surfaceGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && surfaceGeneration != 0;
  }

  bool operator==(const GraphicsRenderSurfaceIdentity&) const = default;
};

} // namespace KODI::RENDERING

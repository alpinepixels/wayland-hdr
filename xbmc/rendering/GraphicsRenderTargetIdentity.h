/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <cstdint>

namespace KODI::RENDERING
{

//! Exact lifetime identity of one graphics render-target allocation.
struct GraphicsRenderTargetIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && targetGeneration != 0;
  }

  [[nodiscard]] bool operator==(const GraphicsRenderTargetIdentity& other) const
  {
    return executionContext == other.executionContext &&
           targetGeneration == other.targetGeneration;
  }

  [[nodiscard]] bool operator!=(const GraphicsRenderTargetIdentity& other) const
  {
    return !(*this == other);
  }
};

} // namespace KODI::RENDERING

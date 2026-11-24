/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoRenderers/RenderManager.h"

constexpr bool ShouldRetryVideoOutput(
    CRenderManager::BufferWaitResult result) noexcept
{
  // Only a real reservation permits this picture to proceed to overlays and
  // renderer submission. Every other result retains the decoded candidate.
  return result != CRenderManager::BufferWaitResult::AVAILABLE;
}

constexpr bool ShouldPrioritizeRetainedPicture(bool hasRetainedPicture,
                                               bool outputRetryPending) noexcept
{
  return hasRetainedPicture && outputRetryPending;
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include <cstdint>
#include <mutex>

// Shared definition for the production friend used by renderer lifecycle tests.
class CTestRendererExecutionGenerationAccess
{
public:
  static RendererExecutionBindResult BindExecutionGeneration(CRenderManager& manager,
                                                             CBaseRenderer& renderer)
  {
    std::unique_lock lifecycleLock(manager.m_rendererLifecycleMutex);
    std::unique_lock stateLock(manager.m_statelock);
    return manager.PublishRendererExecutionLifetimeLocked(renderer);
  }

  static bool SetRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, true);
  }

  static uint64_t CurrentGeneration(const CRenderManager& manager)
  {
    return manager.m_rendererExecutionGeneration;
  }

  static CBaseRenderer* CurrentRenderer(const CRenderManager& manager)
  {
    return manager.m_pRenderer;
  }
};

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboRenderCore.h"

#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

CLibplaceboRenderCore::CLibplaceboRenderCore(LibplaceboRendererApi rendererApi)
  : m_rendererApi(rendererApi)
{
}

CLibplaceboRenderCore::~CLibplaceboRenderCore()
{
  Shutdown();
}

bool CLibplaceboRenderCore::Initialize(const LibplaceboBackendSnapshot& snapshot)
{
  if (m_renderer != nullptr)
    return IsExactFor(snapshot);

  if (!snapshot.IsReady() || m_rendererApi.create == nullptr || m_rendererApi.destroy == nullptr)
    return false;

  const pl_renderer renderer = m_rendererApi.create(snapshot.log, snapshot.gpu);
  if (renderer == nullptr)
    return false;

  m_renderer = renderer;
  m_log = snapshot.log;
  m_gpu = snapshot.gpu;
  m_contextGeneration = snapshot.contextGeneration;
  return true;
}

bool CLibplaceboRenderCore::IsExactFor(const LibplaceboBackendSnapshot& snapshot) const
{
  return m_renderer != nullptr && snapshot.IsReady() && snapshot.log == m_log &&
         snapshot.gpu == m_gpu && snapshot.contextGeneration == m_contextGeneration;
}

void CLibplaceboRenderCore::Shutdown()
{
  if (m_renderer == nullptr)
    return;

  pl_renderer renderer = std::exchange(m_renderer, nullptr);
  m_log = nullptr;
  m_gpu = nullptr;
  m_contextGeneration = 0;
  m_rendererApi.destroy(&renderer);
}

} // namespace KODI::VIDEO::LIBPLACEBO

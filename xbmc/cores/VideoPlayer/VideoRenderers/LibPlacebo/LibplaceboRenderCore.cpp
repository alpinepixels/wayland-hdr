/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboRenderCore.h"

#include "system_gl.h"
#include "utils/log.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <utility>

#include <libplacebo/opengl.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
struct RenderPassObservation
{
  unsigned int framePasses{};
  unsigned int blendPasses{};
};

void ObserveRenderPass(void* priv, const struct pl_render_info* info)
{
  if (priv == nullptr || info == nullptr)
    return;

  auto& observation = *static_cast<RenderPassObservation*>(priv);
  switch (info->stage)
  {
    case PL_RENDER_STAGE_FRAME:
      ++observation.framePasses;
      break;
    case PL_RENDER_STAGE_BLEND:
      ++observation.blendPasses;
      break;
    default:
      break;
  }
}


} // namespace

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
  m_executionContext = snapshot.executionContext;
  m_executionDomain = snapshot.executionDomain;
  return true;
}

bool CLibplaceboRenderCore::IsExactFor(const LibplaceboBackendSnapshot& snapshot) const
{
  return m_renderer != nullptr && snapshot.IsReady() && snapshot.log == m_log &&
         snapshot.gpu == m_gpu && snapshot.executionContext == m_executionContext &&
         snapshot.executionDomain == m_executionDomain;
}

LibplaceboRenderResult CLibplaceboRenderCore::ExecuteRenderRequest(
    const LibplaceboRenderRequest& request) const
{
  if (!request.IsStructurallyValid())
    return {request.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  if (m_renderer == nullptr)
    return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  if (request.target.executionContext != m_executionContext)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  if (request.executionDomain != m_executionDomain)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};

  // Rendering is intentionally deferred. Returning UNSUPPORTED is the
  // fail-closed S02.1A result and carries no fabricated completion evidence.
  return {request.work, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
}

LibplaceboRenderResult CLibplaceboRenderCore::ExecuteRenderRequest(
    const LibplaceboRenderExecutionRequest& request)
{
  const auto& authority = request.authority;
  if (!request.IsStructurallyValid())
    return {authority.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  if (m_renderer == nullptr || m_rendererApi.render == nullptr)
    return {authority.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  if (authority.target.executionContext != m_executionContext ||
      authority.executionDomain != m_executionDomain ||
      request.executionLease.executionContext != m_executionContext ||
      request.executionLease.executionDomain != m_executionDomain)
    return {authority.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};

  // libplacebo declares pl_renderer unsafe for concurrent use. The qualified
  // params and both descriptions are call-scoped and may disappear on return.
  std::lock_guard<std::mutex> lock(m_renderMutex);


  // libplacebo owns its internal OpenGL state while rendering, but Kodi owns the
  // surrounding context state. Preserve the caller's VAO across this foreign
  // renderer boundary so standalone video cannot invalidate subsequent GUI draws.
  GLint callerVao = 0;
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &callerVao);

  RenderPassObservation passObservation;
  pl_render_params observedParams{};
  const pl_render_params* renderParams = request.renderParams;

  static uint64_t lastObservedSourceWorkGeneration{};
  const bool submitted =
      m_rendererApi.render(m_renderer, request.sourceFrame, request.targetFrame, renderParams);




  glBindVertexArray(static_cast<GLuint>(callerVao));


  const RendererCompletionToken pending{m_executionContext, authority.work,
                                        RendererCompletionState::PENDING};
  // A successful return only proves submission. A false return can follow GPU
  // activity, so both paths retain exact PENDING containment ownership.
  return {authority.work,
          submitted ? LibplaceboOperationStatus::SUCCESS : LibplaceboOperationStatus::BACKEND_ERROR,
          pending};
}

void CLibplaceboRenderCore::Shutdown()
{
  if (m_renderer == nullptr)
    return;

  pl_renderer renderer = std::exchange(m_renderer, nullptr);
  m_log = nullptr;
  m_gpu = nullptr;
  m_executionContext = {};
  m_executionDomain = {};
  m_rendererApi.destroy(&renderer);
}

} // namespace KODI::VIDEO::LIBPLACEBO

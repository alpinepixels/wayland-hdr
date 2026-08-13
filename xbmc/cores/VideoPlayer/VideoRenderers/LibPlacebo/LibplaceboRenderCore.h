/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboRenderOperation.h"

#include <mutex>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Narrow renderer lifetime seam for deterministic core tests. */
struct LibplaceboRendererApi
{
  pl_renderer (*create)(pl_log log, pl_gpu gpu){pl_renderer_create};
  void (*destroy)(pl_renderer* renderer){pl_renderer_destroy};
  bool (*render)(pl_renderer renderer,
                 const pl_frame* source,
                 const pl_frame* target,
                 const pl_render_params* params){pl_render_image};
};

/*!\brief Owns one pl_renderer against one exact borrowed backend lifetime. */
class CLibplaceboRenderCore
{
public:
  explicit CLibplaceboRenderCore(LibplaceboRendererApi rendererApi = {});
  ~CLibplaceboRenderCore();

  CLibplaceboRenderCore(const CLibplaceboRenderCore&) = delete;
  CLibplaceboRenderCore& operator=(const CLibplaceboRenderCore&) = delete;

  /*!\brief Creates the renderer, or verifies an already-created exact lifetime. */
  [[nodiscard]] bool Initialize(const LibplaceboBackendSnapshot& snapshot);
  [[nodiscard]] bool IsExactFor(const LibplaceboBackendSnapshot& snapshot) const;
  [[nodiscard]] bool IsInitialized() const { return m_renderer != nullptr; }

  // S02.1A reserves the backend-neutral operation conduit only. It never
  // calls pl_render_image() and fails closed until the source/target slices
  // provide a real exact execution implementation.
  [[nodiscard]] LibplaceboRenderResult ExecuteRenderRequest(
      const LibplaceboRenderRequest& request) const;
  [[nodiscard]] LibplaceboRenderResult ExecuteRenderRequest(
      const LibplaceboRenderExecutionRequest& request);

  /*!\brief Borrowed renderer handle, valid only while this core is initialized. */
  [[nodiscard]] pl_renderer Renderer() const { return m_renderer; }

  /*!\brief Destroys only the core-owned renderer; safe to call repeatedly. */
  void Shutdown();

private:
  LibplaceboRendererApi m_rendererApi;
  pl_renderer m_renderer{};
  pl_log m_log{};
  pl_gpu m_gpu{};
  GraphicsExecutionContextIdentity m_executionContext;
  LibplaceboExecutionDomain m_executionDomain;
  std::mutex m_renderMutex;
};

} // namespace KODI::VIDEO::LIBPLACEBO

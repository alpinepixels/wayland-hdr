/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboRenderOperation.h"
#include "utils/FlightRecorder.h"

#include <libplacebo/dispatch.h>

#include <mutex>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

struct LibplaceboRenderExecutionRequest;

/*!\brief Narrow renderer lifetime seam for deterministic core tests. */
struct LibplaceboRendererApi
{
  pl_renderer (*create)(pl_log log, pl_gpu gpu){pl_renderer_create};
  void (*destroy)(pl_renderer* renderer){pl_renderer_destroy};
  bool (*render)(pl_renderer renderer,
                 const pl_frame* source,
                 const pl_frame* target,
                 const pl_render_params* params){pl_render_image};
  void (*flushCache)(pl_renderer renderer){pl_renderer_flush_cache};
};

/*! \brief Opaque backend work surrounding one pl_render_image() call.
 *
 * The core only observes the transaction boundary and its success. Backend
 * implementations own the transaction object and all native API details.
 */
struct LibplaceboRenderExecutionApi
{
  bool (*prepare)(void* context, void** transaction){};
  bool (*finalize)(void* context,
                   void* transaction,
                   bool submitted,
                   const LibplaceboRenderExecutionRequest& request){};
  void* context{};
  // Verify the existing backend transaction owns these exact borrowed textures.
  // A composition request without this backend admission fails before rendering.
  bool (*validateComposition)(void* context, pl_tex gui, pl_tex target){};
  bool (*validateCompositionTarget)(void* context,
                                    const LibplaceboRenderTargetIdentity& target){};
};

/*!\brief Owns one pl_renderer against one exact borrowed backend lifetime. */
class CLibplaceboRenderCore
{
public:
  explicit CLibplaceboRenderCore(LibplaceboRendererApi rendererApi = {},
                                 LibplaceboRenderExecutionApi executionApi = {});
  ~CLibplaceboRenderCore();

  CLibplaceboRenderCore(const CLibplaceboRenderCore&) = delete;
  CLibplaceboRenderCore& operator=(const CLibplaceboRenderCore&) = delete;

  /*!\brief Creates the renderer, or verifies an already-created exact lifetime. */
  [[nodiscard]] bool Initialize(const LibplaceboBackendSnapshot& snapshot);
  [[nodiscard]] bool IsExactFor(const LibplaceboBackendSnapshot& snapshot) const;
  [[nodiscard]] bool IsInitialized() const { return m_renderer != nullptr; }
  // Rebind a transaction-local execution adapter between fully reconciled
  // operations while retaining renderer-owned reusable GPU state.
  void SetExecutionApi(LibplaceboRenderExecutionApi executionApi);

  /*! \brief Reset libplacebo renderer temporal state on an authoritative source discontinuity.
   *
   * The caller must own the exact graphics execution context. This affects
   * libplacebo-internal reusable state only; it has no slot, target, or
   * presentation ownership authority.
   */
  void ResetTemporalState();

  // S02.1A reserves the backend-neutral operation conduit only. It never
  // calls pl_render_image() and fails closed until the source/target slices
  // provide a real exact execution implementation.
  [[nodiscard]] LibplaceboRenderResult ExecuteRenderRequest(
      const LibplaceboRenderRequest& request) const;
  [[nodiscard]] LibplaceboRenderResult ExecuteRenderRequest(
      const LibplaceboRenderExecutionRequest& request);

  /*!\brief Borrowed renderer handle, valid only while this core is initialized. */
  [[nodiscard]] pl_renderer Renderer() const { return m_renderer; }
  // Diagnostic correlation only; this carries no rendering authority.
  void SetFlightVideoIdentity(KODI::UTILS::FlightVideoWorkIdentity identity) noexcept
  {
    m_flightVideoIdentity = identity;
  }

  /*!\brief Destroys only the core-owned renderer; safe to call repeatedly. */
  void Shutdown();

private:
  LibplaceboRendererApi m_rendererApi;
  LibplaceboRenderExecutionApi m_executionApi;
  pl_renderer m_renderer{};
  pl_dispatch m_borderDispatch{};
  pl_log m_log{};
  pl_gpu m_gpu{};
  GraphicsExecutionContextIdentity m_executionContext;
  LibplaceboExecutionDomain m_executionDomain;
  std::mutex m_renderMutex;
  std::optional<bool> m_peakDetectionEnabled;
  std::optional<VideoPictureIdentity> m_peakDetectionSource;
  std::optional<VideoPictureIdentity> m_lastPresentationSource;
  uint64_t m_peakDetectionSettingsGeneration{};
  std::optional<KODI::UTILS::FlightVideoWorkIdentity> m_flightVideoIdentity;

  void ResetTemporalStateLocked();
  void PreparePeakDetectionStateLocked(const LibplaceboRenderExecutionRequest& request);
};

} // namespace KODI::VIDEO::LIBPLACEBO

/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboCompletion.h"
#include "LibplaceboRenderCore.h"
#include "LibplaceboRenderParamsBuilder.h"
#include "LibplaceboRenderWork.h"
#include "LibplaceboSourceFrameBuilder.h"
#include "LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SourceContributorIdentity.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

namespace KODI::VIDEO::LIBPLACEBO
{
class CLibplaceboGpuStageFenceTrace;
/*!
 * S06's narrow render admission. It is intentionally renderer-internal: the
 * public CBaseRenderer submission boundary remains caller-retained.
 */
class CLibplaceboRenderExecutor
{
public:
  [[nodiscard]] LibplaceboRenderResult ExecutePrimary(
      ILibplaceboBackend& backend,
      CLibplaceboRenderCore& core,
      IRendererCompletionProvider& completionProvider,
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& primary,
      const KODI::VIDEO::VideoColorRenderRequest& color);
  [[nodiscard]] LibplaceboRenderResult ExecutePrimary(
      ILibplaceboBackend& backend,
      CLibplaceboRenderCore& core,
      IRendererCompletionProvider& completionProvider,
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& primary,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      RendererFieldRealizationIdentity fieldRealization = {},
      CLibplaceboGpuStageFenceTrace* gpuStageFences = nullptr,
      // Only a joined owner may provide this input; it must retain the GUI access and
      // selected destination through accepted completion and route-specific publication.
      const LibplaceboLinearCompositionRequest* composition = nullptr);

  // Structural maintenance seam. Runtime selection will choose when to call
  // it in S11; this S10 path only polls and reconciles exact existing work.
  [[nodiscard]] RendererCompletionReconcileResult MaintainCompletions(
      ILibplaceboBackend& backend,
      IRendererCompletionProvider& completionProvider,
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target);
  [[nodiscard]] RendererCompletionReconcileResult MaintainCompletions(
      ILibplaceboBackend& backend,
      IRendererCompletionProvider& completionProvider,
      CLibplaceboRendererSlots& slots,
      const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver);
  [[nodiscard]] RendererCompletionReconcileResult MaintainCompletions(
      ILibplaceboBackend& backend,
      IRendererCompletionProvider& completionProvider,
      CLibplaceboRendererSlots& slots,
      const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver,
      const CLibplaceboCompletionCoordinator::RenderCompletionObserver& observer);

  [[nodiscard]] bool ReconcileSyntheticCompletion(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const LibplaceboRenderWorkReservation& reservation,
      const RendererCompletionToken& completion);

private:
  CLibplaceboSourceFrameBuilder m_sourceBuilder;
  CLibplaceboTargetFrameBuilder m_targetBuilder;
  CLibplaceboRenderParamsBuilder m_paramsBuilder;
  CLibplaceboRenderWorkCoordinator m_workCoordinator;
  CLibplaceboCompletionCoordinator m_completionCoordinator;
};
} // namespace KODI::VIDEO::LIBPLACEBO

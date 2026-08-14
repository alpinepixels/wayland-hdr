/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderCore.h"
#include "LibplaceboRenderParamsBuilder.h"
#include "LibplaceboRenderWork.h"
#include "LibplaceboSourceFrameBuilder.h"
#include "LibplaceboTargetFrameBuilder.h"

namespace KODI::VIDEO::LIBPLACEBO
{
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
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& primary,
      const KODI::VIDEO::VideoColorRenderRequest& color);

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
};
} // namespace KODI::VIDEO::LIBPLACEBO

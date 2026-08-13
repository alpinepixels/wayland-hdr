/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderTarget.h"
#include "RendererSlots.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboRenderWorkReservationStatus
{
  ACCEPTED,
  GENERATION_EXHAUSTED,
  STALE_SOURCE,
  STALE_TARGET,
  STALE_CONTEXT,
  ADMISSION_CLOSED,
};

struct LibplaceboRenderWorkReservation
{
  LibplaceboRenderWorkReservationStatus status{LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED};
  RendererWorkIdentity work;
  VideoPictureIdentity presentation;
  LibplaceboRenderTargetIdentity target;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == LibplaceboRenderWorkReservationStatus::ACCEPTED && work.IsValid();
  }
};

/*!
 * Issues work generations and commits one exact work record against all
 * participating owners.  S06 has one PRIMARY source and one target; the
 * identity/transaction deliberately does not make plane count the work unit.
 */
class CLibplaceboRenderWorkCoordinator
{
public:
  [[nodiscard]] LibplaceboRenderWorkReservation Reserve(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& primary,
      const GraphicsExecutionContextIdentity& context);

  [[nodiscard]] bool ReconcileSyntheticCompletion(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const LibplaceboRenderWorkReservation& reservation,
      const RendererCompletionToken& completion);

private:
  uint64_t m_lastGeneration{};
};
} // namespace KODI::VIDEO::LIBPLACEBO

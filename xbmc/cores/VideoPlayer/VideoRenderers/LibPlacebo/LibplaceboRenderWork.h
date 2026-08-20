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
  LibplaceboRenderWorkReservationStatus status{
      LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED};
  RendererWorkIdentity work;
  RendererWorkContributors contributors;
  VideoPictureIdentity presentation;
  LibplaceboRenderTargetIdentity target;
  RenderTargetContentIdentity content;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == LibplaceboRenderWorkReservationStatus::ACCEPTED && work.IsValid() &&
           contributors.IsStructurallyValid() && contributors.primary == work.resource &&
           content.IsValid() && content.renderedWork == work && content.target == target;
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
  // Deterministic ownership-test seam. Production uses the zero defaults and
  // never manufactures either generation from presentation or target facts.
  explicit CLibplaceboRenderWorkCoordinator(uint64_t lastWorkGeneration = 0,
                                            uint64_t lastContentGeneration = 1)
    : m_lastGeneration(lastWorkGeneration),
      m_lastContentGeneration(lastContentGeneration)
  {
  }

  [[nodiscard]] LibplaceboRenderWorkReservation Reserve(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const PresentationResourceLease& primary,
      const GraphicsExecutionContextIdentity& context,
      RendererFieldRealizationIdentity fieldRealization = {});

  [[nodiscard]] LibplaceboRenderWorkReservation Reserve(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const RendererSlotHandle& slot,
      const VideoPictureIdentity& presentation,
      const RendererWorkContributors& contributors,
      const GraphicsExecutionContextIdentity& context,
      RendererFieldRealizationIdentity fieldRealization = {});

  [[nodiscard]] bool ReconcileSyntheticCompletion(
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const LibplaceboRenderWorkReservation& reservation,
      const RendererCompletionToken& completion);

  // Cancels a fully registered S06 reservation only when no GPU work has
  // issued. The content generation remains consumed and cannot alias a later
  // attempted render.
  [[nodiscard]] bool CancelPreIssue(CLibplaceboRendererSlots& slots,
                                    LibplaceboRenderTargetResource& target,
                                    const LibplaceboRenderWorkReservation& reservation);

private:
  uint64_t m_lastGeneration{};
  uint64_t m_lastContentGeneration{1};
};
} // namespace KODI::VIDEO::LIBPLACEBO

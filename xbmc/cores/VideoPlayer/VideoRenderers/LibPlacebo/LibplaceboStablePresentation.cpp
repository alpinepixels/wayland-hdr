/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboStablePresentation.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
void RecordExactLibplaceboPresentationDraw(
    RendererFrameRealizationResult& result,
    const RendererPresentationAuthorization& authorization,
    const RendererPresentationDrawObservation& draw)
{
  if (!authorization.IsStructurallyValid() || !draw.IsValid() ||
      draw.identity != authorization.identity || draw.handle != authorization.handle ||
      draw.rendererExecutionGeneration != authorization.rendererExecutionGeneration ||
      result.status == RendererFrameRealizationStatus::PRE_GPU_FAILURE)
    return;

  // Repeated drawing of an already realized target has no new import result.
  // Populate its empty envelope from the exact draw, not from the candidate
  // picture. Preserve the independent import/failure evidence of other results.
  if (result.status == RendererFrameRealizationStatus::NOT_REPORTED &&
      result.identity == VideoPictureIdentity{} && !result.handle.HasGeneration() &&
      result.rendererExecutionGeneration == 0)
  {
    result.identity = draw.identity;
    result.handle = draw.handle;
    result.rendererExecutionGeneration = draw.rendererExecutionGeneration;
  }
  if (result.identity != draw.identity || result.handle != draw.handle ||
      result.rendererExecutionGeneration != draw.rendererExecutionGeneration)
    return;

  result.presentationDraw = draw;
}

bool CLibplaceboStablePresentationOwner::Promote(LibplaceboStablePresentation candidate)
{
  if (!candidate.IsStructurallyValid())
    return false;
  m_current = std::move(candidate);
  m_state = LibplaceboStablePresentationState::STABLE;
  return true;
}

std::optional<LibplaceboStablePresentation> CLibplaceboStablePresentationOwner::Invalidate()
{
  const auto previous = std::move(m_current);
  m_current.reset();
  m_state = LibplaceboStablePresentationState::EMPTY;
  return previous;
}

bool CLibplaceboStablePresentationOwner::MatchesCurrent(const VideoPictureIdentity& identity,
                                                        const RenderFrameHandle& handle) const
{
  return m_current && m_current->presentation.epoch == identity.epoch &&
         m_current->presentation.sequence == identity.sequence &&
         m_current->presentation.timelineGeneration == identity.timelineGeneration &&
         m_current->work.resource.primaryHandle && *m_current->work.resource.primaryHandle == handle;
}
} // namespace KODI::VIDEO::LIBPLACEBO

/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboIsolatedTargetPool.h"
#include "LibplaceboPresentationLayout.h"
#include "LibplaceboRenderTarget.h"

#include <optional>

struct RendererFrameRealizationResult;
struct RendererPresentationAuthorization;
struct RendererPresentationDrawObservation;

namespace KODI::VIDEO::LIBPLACEBO
{
// Report an actual native draw only for the exact selected picture. A stable
// fallback of a different picture is not current-picture presentation evidence.
void RecordExactLibplaceboPresentationDraw(
    RendererFrameRealizationResult& result,
    const RendererPresentationAuthorization& authorization,
    const RendererPresentationDrawObservation& draw);


// Stable fallback may redraw a different frame from the same decoder source
// lifecycle, but never a frame from a different decoder epoch or timeline.
[[nodiscard]] constexpr bool IsStablePresentationSourceLifecycleCompatible(
    const VideoPictureIdentity& stable,
    const VideoPictureIdentity& current)
{
  return stable.epoch == current.epoch &&
         stable.timelineGeneration == current.timelineGeneration;
}

enum class LibplaceboStablePresentationState
{
  EMPTY,
  STABLE,
};

/*! \brief Immutable identity of the one independently redrawable video image.
 *
 * This is output storage ownership, not a second RenderManager frame owner.
 * The target pool remains the sole physical target owner. The record permits
 * read-repeat presentation of already submitted content while a newer target
 * is being rendered or awaits its own presenter admission.
 */
struct LibplaceboStablePresentation
{
  RendererWorkIdentity work;
  VideoPictureIdentity presentation;
  RenderTargetContentIdentity content;
  RendererFieldRealizationIdentity field;
  LibplaceboRenderTargetIdentity targetIdentity;
  LibplaceboRenderSurfaceIdentity surface;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return work.IsValid() && presentation.IsPresentationAdmissible() && content.IsValid() &&
           content.renderedWork == work && field.IsValid() && targetIdentity.IsValid() &&
           surface.IsValid();
  }
};

class CLibplaceboStablePresentationOwner
{
public:
  [[nodiscard]] LibplaceboStablePresentationState State() const { return m_state; }
  [[nodiscard]] const std::optional<LibplaceboStablePresentation>& Current() const
  {
    return m_current;
  }

  [[nodiscard]] bool Promote(LibplaceboStablePresentation candidate);
  [[nodiscard]] std::optional<LibplaceboStablePresentation> Invalidate();
  [[nodiscard]] bool MatchesCurrent(const VideoPictureIdentity& identity,
                                    const RenderFrameHandle& handle) const;

private:
  LibplaceboStablePresentationState m_state{LibplaceboStablePresentationState::EMPTY};
  std::optional<LibplaceboStablePresentation> m_current;
};
} // namespace KODI::VIDEO::LIBPLACEBO

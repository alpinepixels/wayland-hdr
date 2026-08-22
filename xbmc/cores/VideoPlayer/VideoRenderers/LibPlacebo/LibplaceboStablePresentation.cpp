/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboStablePresentation.h"

#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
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

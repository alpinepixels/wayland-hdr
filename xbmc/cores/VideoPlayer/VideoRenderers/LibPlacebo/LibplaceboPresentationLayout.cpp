/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboPresentationLayout.h"

#include <limits>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
bool SameLayoutInput(const LibplaceboPresentationLayoutSnapshot& left,
                     const LibplaceboPresentationLayoutSnapshot& right)
{
  if (left.surface != right.surface || left.backbufferPixelWidth != right.backbufferPixelWidth ||
      left.backbufferPixelHeight != right.backbufferPixelHeight || left.sampling != right.sampling ||
      left.compositeAlpha != right.compositeAlpha || !(left.authorization == right.authorization))
    return false;
  for (std::size_t index = 0; index < left.destination.size(); ++index)
  {
    if (left.destination[index].x != right.destination[index].x ||
        left.destination[index].y != right.destination[index].y)
      return false;
  }
  return true;
}
} // namespace

std::optional<LibplaceboRenderSurfaceIdentity> CLibplaceboRenderSurfaceOwner::Publish(
    const GraphicsExecutionContextIdentity& context)
{
  if (!context.IsValid() || m_lastGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  m_current = {{context, ++m_lastGeneration}};
  return m_current;
}

std::optional<LibplaceboPresentationLayoutSnapshot> CLibplaceboPresentationLayoutOwner::Publish(
    const LibplaceboPresentationLayoutSnapshot& candidate)
{
  if (!candidate.surface.IsValid() || candidate.backbufferPixelWidth == 0 ||
      candidate.backbufferPixelHeight == 0 || candidate.compositeAlpha != 1.0F ||
      !candidate.authorization.IsValid() || m_lastGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  if (m_current && SameLayoutInput(*m_current, candidate))
    return m_current;
  auto published = candidate;
  published.layoutGeneration = ++m_lastGeneration;
  m_current = published;
  return m_current;
}

bool CLibplaceboPresentationLayoutOwner::IsCurrent(
    const LibplaceboPresentationLayoutSnapshot& snapshot) const
{
  return m_current && m_current->layoutGeneration == snapshot.layoutGeneration &&
         m_current->surface == snapshot.surface &&
         m_current->authorization == snapshot.authorization &&
         m_current->backbufferPixelWidth == snapshot.backbufferPixelWidth &&
         m_current->backbufferPixelHeight == snapshot.backbufferPixelHeight;
}
} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace OVERLAY
{
//! Observed visible subtitle content, independent of converted texture identity.
//! Owner-thread use under the overlay renderer lock. A revision is an observation,
//! not proof of GUI rendering, submission or completed publication.
class COverlayContentState
{
public:
  void BeginObservation() { m_next.clear(); }

  void ObserveVisible(const std::shared_ptr<CDVDOverlay>& overlay)
  {
    if (overlay)
      m_next.push_back({overlay, overlay.get(), overlay->m_stereoView});
  }

  bool FinishObservation(bool pixelsChanged = false)
  {
    const bool invalidated = std::exchange(m_invalidated, false);
    const bool changed = pixelsChanged || invalidated ||
                         !std::equal(m_current.begin(), m_current.end(), m_next.begin(),
                                     m_next.end());
    m_current.swap(m_next);
    m_next.clear();
    if (changed)
      ++m_revision;
    return changed;
  }

  void Invalidate() { m_invalidated = true; }

  [[nodiscard]] uint64_t Revision() const { return m_revision; }

private:
  struct Entry
  {
    std::weak_ptr<const CDVDOverlay> owner;
    const CDVDOverlay* address;
    DVDOverlayStereoView stereoView;

    bool operator==(const Entry& other) const
    {
      return address == other.address && stereoView == other.stereoView &&
             !owner.owner_before(other.owner) && !other.owner.owner_before(owner);
    }
  };

  std::vector<Entry> m_current;
  std::vector<Entry> m_next;
  uint64_t m_revision{0};
  bool m_invalidated{false};
};
} // namespace OVERLAY

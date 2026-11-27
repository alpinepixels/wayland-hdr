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
#include <atomic>
#include <optional>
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
  struct Stamp
  {
    uint64_t epoch{};
    uint64_t revision{};
    friend bool operator==(const Stamp&, const Stamp&) = default;
  };

  COverlayContentState() = default;
  COverlayContentState(const COverlayContentState&) = delete;
  COverlayContentState& operator=(const COverlayContentState&) = delete;

  void BeginObservation()
  {
    m_observed = false;
    m_next.clear();
  }

  void BeginEpoch()
  {
    m_epoch = NextEpoch();
    m_observed = false;
    Invalidate();
  }

  // This is a producer-side recording witness, not a publication acknowledgement.
  [[nodiscard]] std::optional<Stamp> StampIfComplete(bool complete) const
  {
    if (!complete || !m_observed || m_invalidated)
      return std::nullopt;
    return Stamp{m_epoch, m_revision};
  }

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
    m_observed = true;
    if (changed)
      ++m_revision;
    return changed;
  }

  // Slot mutation makes an observation unusable until the next preparation,
  // but does not itself change the visible content across video frames.
  void InvalidateObservation() { m_observed = false; }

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

  static uint64_t NextEpoch() noexcept
  {
    return s_nextEpoch.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  inline static std::atomic<uint64_t> s_nextEpoch{0};
  uint64_t m_epoch{NextEpoch()};
  bool m_observed{false};
  std::vector<Entry> m_current;
  std::vector<Entry> m_next;
  uint64_t m_revision{0};
  bool m_invalidated{false};
};
} // namespace OVERLAY

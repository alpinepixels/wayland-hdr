/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDVideoCodec.h"
#include "LayeredRecoveryQualification.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

/*! \brief Video-thread-confined decoded-primary FIFO and exact contributor completion boundary.
 *
 * A retained primary owns a VideoPicture reference, including its CVideoBuffer,
 * until the same SourceContributorIdentity has supplied the required secondary
 * contributor. It permits receive-side primary decoder draining behind a
 * blocked head. The queue is ordered by primary decoder output; only its head
 * may publish and secondary contributors are selected only by exact source
 * identity.
 */
class PendingPrimaryContributorQueue
{
public:
  enum class RetainResult
  {
    RETAINED,
    INVALID_PRIMARY,
    STALE_TIMELINE,
    CAPACITY_EXHAUSTED,
  };

  enum class CompleteResult
  {
    EMPTY,
    WAITING_FOR_EXACT_CONTRIBUTOR,
    COMPLETED,
    STALE_PRIMARY_DISCARDED,
    SECONDARY_RECOVERY_UNAVAILABLE,
    //! The secondary decoder will produce nothing more for this stream, so
    //! the head's exact contributor can never arrive. The head is released
    //! without it; the caller decides whether it is presented or retired.
    SECONDARY_TERMINAL,
  };

  explicit PendingPrimaryContributorQueue(uint64_t activeTimelineGeneration = 0,
                                          std::size_t maximumDepth = 1) noexcept
    : m_activeTimelineGeneration(activeTimelineGeneration),
      m_maximumDepth(std::max<std::size_t>(maximumDepth, 1))
  {
  }

  void SetMaximumDepth(std::size_t maximumDepth) noexcept
  {
    m_maximumDepth = std::max<std::size_t>(maximumDepth, 1);
  }

  [[nodiscard]] RetainResult Retain(const VideoPicture& picture,
                                    bool requiresExactContributor);
  [[nodiscard]] CompleteResult CompleteOldest(SecondaryVideoContributorMailbox& mailbox,
                                              VideoPicture& completed,
                                              const std::optional<LayeredRecoveryFact>& recoveryFact =
                                                  std::nullopt,
                                              LayeredRecoveryState layeredRecoveryState =
                                                  LayeredRecoveryState::CONVERGED,
                                              bool secondaryTerminal = false);
  [[nodiscard]] std::vector<SourceContributorIdentity> Invalidate(
      uint64_t activeTimelineGeneration);

  [[nodiscard]] bool HasPending() const noexcept { return !m_pending.empty(); }
  [[nodiscard]] bool IsAtCapacity() const noexcept { return m_pending.size() >= m_maximumDepth; }
  [[nodiscard]] std::size_t Size() const noexcept { return m_pending.size(); }
  [[nodiscard]] std::size_t MaximumDepth() const noexcept { return m_maximumDepth; }
  [[nodiscard]] std::optional<SourceContributorIdentity> OldestIdentity() const noexcept
  {
    if (m_pending.empty())
      return std::nullopt;
    return m_pending.front().picture.sourceContributorIdentity;
  }
  [[nodiscard]] std::optional<uint32_t> OldestDecoderEpoch() const noexcept
  {
    if (m_pending.empty())
      return std::nullopt;
    return m_pending.front().picture.identity.epoch;
  }
  [[nodiscard]] uint64_t GetActiveTimelineGeneration() const noexcept
  {
    return m_activeTimelineGeneration;
  }

private:
  struct PendingPrimary
  {
    VideoPicture picture;
    bool requiresExactContributor{false};
  };

  uint64_t m_activeTimelineGeneration{0};
  std::size_t m_maximumDepth{1};
  std::deque<PendingPrimary> m_pending;
};

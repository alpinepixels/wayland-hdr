/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "FFmpegVideoPacket.h"

#include <cstddef>
#include <deque>
#include <set>

/*! \brief Codec-private ownership of packed Profile-7 source packets.
 *
 * The generic codec API can only report whole-packet acceptance. A packed
 * Profile-7 source packet may already be owned by the secondary branch while
 * the primary decoder is back-pressured. This queue takes ownership of the
 * exact primary packet in that case, allowing VideoPlayer to advance source
 * input without replaying either branch. It is not a frame association queue:
 * contributor association remains exclusively SourceContributorIdentity at the
 * pending-primary boundary.
 */
class PackedP7InputAdmissionQueue
{
public:
  struct SourcePacketFacts
  {
    double pts{DVD_NOPTS_VALUE};
    double dts{DVD_NOPTS_VALUE};
    bool recoveryPoint{false};
  };

  struct Admission
  {
    enum class PrimaryFilterState
    {
      RAW_PENDING,
      FILTER_INPUT_ACCEPTED,
      FILTERED,
    };

    SourceContributorIdentity identity;
    OwnedFFmpegVideoPacket primaryPacket;
    // The primary branch owns a clone while dovi_split has not accepted it.
    // Once the splitter accepts that clone, primaryFilteredPacket owns the
    // exact BL+RPU packet until the primary decoder accepts it. This keeps
    // source-AU consumption independent per branch without replaying either.
    OwnedFFmpegVideoPacket primaryFilterInputPacket;
    OwnedFFmpegVideoPacket primaryFilteredPacket;
    PrimaryFilterState primaryFilterState{PrimaryFilterState::RAW_PENDING};
    SourcePacketFacts facts;
    bool primaryConsumed{false};
    bool secondaryConsumed{false};
  };

  enum class AdmitResult
  {
    ADMITTED,
    RETRY_EXISTING,
    PRIMARY_ALREADY_CONSUMED,
    CAPACITY_EXHAUSTED,
    INVALID_PACKET,
  };

  enum class CommitPrimaryResult
  {
    COMMITTED,
    NOT_OLDEST,
    MISSING,
  };

  void SetMaximumDepth(std::size_t maximumDepth) noexcept { m_maximumDepth = maximumDepth; }
  [[nodiscard]] std::size_t Size() const noexcept { return m_admissions.size(); }
  [[nodiscard]] std::size_t MaximumDepth() const noexcept { return m_maximumDepth; }
  [[nodiscard]] bool IsAtCapacity() const noexcept
  {
    return m_maximumDepth == 0 || m_admissions.size() >= m_maximumDepth;
  }

  [[nodiscard]] AdmitResult Admit(OwnedFFmpegVideoPacket packet, SourcePacketFacts facts);
  [[nodiscard]] Admission* Find(const SourceContributorIdentity& identity) noexcept;
  [[nodiscard]] const Admission* Find(const SourceContributorIdentity& identity) const noexcept;
  [[nodiscard]] Admission* OldestPrimary() noexcept;
  [[nodiscard]] const Admission* OldestPrimary() const noexcept;
  [[nodiscard]] Admission* OldestSecondary() noexcept;
  [[nodiscard]] bool IsPrimaryConsumed(const SourceContributorIdentity& identity) const noexcept;
  [[nodiscard]] bool MarkSecondaryConsumed(const SourceContributorIdentity& identity) noexcept;
  void MarkAllSecondaryConsumed() noexcept;
  void PruneCompleted() noexcept;
  [[nodiscard]] CommitPrimaryResult CommitOldestPrimary(
      const SourceContributorIdentity& identity) noexcept;
  void Reset() noexcept;

private:
  struct IdentityLess
  {
    [[nodiscard]] bool operator()(const SourceContributorIdentity& lhs,
                                  const SourceContributorIdentity& rhs) const noexcept
    {
      return lhs.packetSequence < rhs.packetSequence ||
             (lhs.packetSequence == rhs.packetSequence &&
              lhs.timelineGeneration < rhs.timelineGeneration);
    }
  };

  std::deque<Admission> m_admissions;
  std::set<SourceContributorIdentity, IdentityLess> m_primaryConsumed;
  std::size_t m_maximumDepth{0};
};

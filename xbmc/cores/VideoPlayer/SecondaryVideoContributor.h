/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/SourceContributorIdentity.h"
#include "Interface/TimingConstants.h"
#include "VideoColorState.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

extern "C"
{
#include <libavutil/frame.h>
}

struct SecondaryVideoContributorFrameDeleter
{
  void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};

using OwnedSecondaryVideoContributorFrame =
    std::unique_ptr<AVFrame, SecondaryVideoContributorFrameDeleter>;

struct SourceContributorTimestamps
{
  double pts{DVD_NOPTS_VALUE};
  double dts{DVD_NOPTS_VALUE};
};

/*!
 * \brief Immutable decoded-contributor facts, separate from presentation.
 *
 * decoderEpoch is codec provenance only. identity is the sole exact
 * packed-source association key: the base-layer access unit this contributor
 * is displayed with. timestamps are diagnostics and must never be used for
 * contributor association.
 *
 * sourcePacket is provenance: the access unit the contributor was decoded
 * from. It equals identity whenever both layers share picture order, and
 * differs only when the producing decoder established a display-position
 * association (see LayeredDisplayAssociation). It is never an association key.
 */
struct SecondaryVideoContributorFacts
{
  SourceContributorIdentity identity;
  uint32_t decoderEpoch{};
  SourceContributorTimestamps timestamps;
  std::optional<KODI::VIDEO::VideoSourceColorState> colorState;
  SourceContributorIdentity sourcePacket;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return identity.IsValid() &&
           (!sourcePacket.IsValid() ||
            sourcePacket.timelineGeneration == identity.timelineGeneration) &&
           (!colorState || colorState->IsStructurallyValid());
  }
};

enum class SecondaryVideoContributorFrameCreateStatus
{
  CREATED,
  INVALID_CONTRIBUTOR,
  MISSING_DECODED_FRAME,
  INVALID_COLOR_STATE,
};

class SecondaryVideoContributorFrame
{
public:
  struct CreateResult;

  static CreateResult Create(SourceContributorIdentity identity,
                             OwnedSecondaryVideoContributorFrame decodedFrame,
                             SourceContributorTimestamps timestamps,
                             std::optional<KODI::VIDEO::VideoSourceColorState> colorState,
                             uint32_t decoderEpoch = 0,
                             SourceContributorIdentity sourcePacket = {});

  SecondaryVideoContributorFrame(SecondaryVideoContributorFrame&&) noexcept = default;
  SecondaryVideoContributorFrame& operator=(SecondaryVideoContributorFrame&&) noexcept = default;
  ~SecondaryVideoContributorFrame() = default;

  SecondaryVideoContributorFrame(const SecondaryVideoContributorFrame&) = delete;
  SecondaryVideoContributorFrame& operator=(const SecondaryVideoContributorFrame&) = delete;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] const SourceContributorIdentity& GetIdentity() const noexcept { return m_identity; }
  [[nodiscard]] const SecondaryVideoContributorFacts& GetFacts() const noexcept { return m_facts; }
  //! Provenance of the decoded frame; not an association key.
  [[nodiscard]] const SourceContributorIdentity& GetSourcePacketIdentity() const noexcept
  {
    return m_facts.sourcePacket;
  }
  [[nodiscard]] const SourceContributorTimestamps& GetTimestamps() const noexcept
  {
    return m_timestamps;
  }
  [[nodiscard]] const AVFrame* GetDecodedFrame() const noexcept { return m_decodedFrame.get(); }
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoSourceColorState>& GetColorState() const noexcept
  {
    return m_colorState;
  }

private:
  SecondaryVideoContributorFrame(SourceContributorIdentity identity,
                                 OwnedSecondaryVideoContributorFrame decodedFrame,
                                 SourceContributorTimestamps timestamps,
                                 std::optional<KODI::VIDEO::VideoSourceColorState> colorState,
                                 uint32_t decoderEpoch,
                                 SourceContributorIdentity sourcePacket);

  SourceContributorIdentity m_identity;
  SecondaryVideoContributorFacts m_facts;
  OwnedSecondaryVideoContributorFrame m_decodedFrame;
  SourceContributorTimestamps m_timestamps;
  std::optional<KODI::VIDEO::VideoSourceColorState> m_colorState;
};

struct SecondaryVideoContributorFrame::CreateResult
{
  SecondaryVideoContributorFrameCreateStatus status{
      SecondaryVideoContributorFrameCreateStatus::MISSING_DECODED_FRAME};
  std::optional<SecondaryVideoContributorFrame> contributor;

  [[nodiscard]] bool IsCreated() const noexcept
  {
    return status == SecondaryVideoContributorFrameCreateStatus::CREATED && contributor.has_value();
  }
};

enum class SecondaryVideoContributorMailboxOfferResult
{
  ACCEPTED,
  INVALID_CONTRIBUTOR,
  STALE_TIMELINE,
  OCCUPIED,
};

[[nodiscard]] constexpr const char* SecondaryVideoContributorMailboxOfferResultName(
    SecondaryVideoContributorMailboxOfferResult result) noexcept
{
  switch (result)
  {
    case SecondaryVideoContributorMailboxOfferResult::ACCEPTED:
      return "accepted";
    case SecondaryVideoContributorMailboxOfferResult::INVALID_CONTRIBUTOR:
      return "invalid-contributor";
    case SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE:
      return "stale-timeline";
    case SecondaryVideoContributorMailboxOfferResult::OCCUPIED:
      return "occupied";
  }
  return "unknown";
}

enum class SecondaryVideoContributorMailboxTimelineResult
{
  APPLIED,
  INVALID_TIMELINE,
};

// Video-thread-confined non-presenting ownership. Multiple exact contributors
// may be pending because secondary decode completion can differ from primary
// presentation order. Every take remains keyed by SourceContributorIdentity;
// timeline invalidation releases all pending contributors.
class SecondaryVideoContributorMailbox
{
public:
  explicit SecondaryVideoContributorMailbox(uint64_t activeTimelineGeneration) noexcept
    : m_activeTimelineGeneration(activeTimelineGeneration)
  {
  }

  void SetMaximumDepth(std::size_t maximumDepth) noexcept { m_maximumDepth = maximumDepth; }
  [[nodiscard]] std::size_t MaximumDepth() const noexcept { return m_maximumDepth; }

  [[nodiscard]] SecondaryVideoContributorMailboxOfferResult Offer(
      SecondaryVideoContributorFrame&& contributor);
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> Take();
  // A mismatch leaves the pending contributor intact. This prevents a later
  // primary frame from consuming an enhancement decoded for another exact
  // source packet; no PTS/DTS matching is permitted here.
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> TakeExact(
      const SourceContributorIdentity& primaryIdentity);
  [[nodiscard]] bool HasExact(const SourceContributorIdentity& primaryIdentity) const noexcept;
  //! The primary picture for this identity was discarded and will never be released,
  //! so its contributor can never pair. Retire it now if pending, otherwise when it is
  //! offered; the offer is then accepted and the contributor released at once.
  //! Withdrawals are scoped to the active timeline.
  void Withdraw(const SourceContributorIdentity& primaryIdentity);
  [[nodiscard]] SecondaryVideoContributorMailboxTimelineResult SetActiveTimelineGeneration(
      uint64_t timelineGeneration);

  [[nodiscard]] uint64_t GetActiveTimelineGeneration() const noexcept
  {
    return m_activeTimelineGeneration;
  }
  [[nodiscard]] bool HasPendingContributor() const noexcept { return !m_pending.empty(); }
  [[nodiscard]] std::size_t Size() const noexcept { return m_pending.size(); }

private:
  uint64_t m_activeTimelineGeneration{0};
  std::size_t m_maximumDepth{0};
  std::deque<SecondaryVideoContributorFrame> m_pending;
  std::vector<SourceContributorIdentity> m_withdrawn;
};

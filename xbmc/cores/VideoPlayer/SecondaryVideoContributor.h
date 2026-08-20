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

#include <cstdint>
#include <memory>
#include <optional>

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
                             std::optional<KODI::VIDEO::VideoSourceColorState> colorState);

  SecondaryVideoContributorFrame(SecondaryVideoContributorFrame&&) noexcept = default;
  SecondaryVideoContributorFrame& operator=(SecondaryVideoContributorFrame&&) noexcept = default;
  ~SecondaryVideoContributorFrame() = default;

  SecondaryVideoContributorFrame(const SecondaryVideoContributorFrame&) = delete;
  SecondaryVideoContributorFrame& operator=(const SecondaryVideoContributorFrame&) = delete;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] const SourceContributorIdentity& GetIdentity() const noexcept { return m_identity; }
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
                                 std::optional<KODI::VIDEO::VideoSourceColorState> colorState);

  SourceContributorIdentity m_identity;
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

enum class SecondaryVideoContributorMailboxTimelineResult
{
  APPLIED,
  INVALID_TIMELINE,
};

// Video-thread-confined non-presenting ownership. The mailbox accepts one exact
// contributor for its active source timeline and releases it on take/invalidation.
class SecondaryVideoContributorMailbox
{
public:
  explicit SecondaryVideoContributorMailbox(uint64_t activeTimelineGeneration) noexcept
    : m_activeTimelineGeneration(activeTimelineGeneration)
  {
  }

  [[nodiscard]] SecondaryVideoContributorMailboxOfferResult Offer(
      SecondaryVideoContributorFrame contributor);
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> Take();
  [[nodiscard]] SecondaryVideoContributorMailboxTimelineResult SetActiveTimelineGeneration(
      uint64_t timelineGeneration);

  [[nodiscard]] uint64_t GetActiveTimelineGeneration() const noexcept
  {
    return m_activeTimelineGeneration;
  }
  [[nodiscard]] bool HasPendingContributor() const noexcept { return m_pending.has_value(); }

private:
  uint64_t m_activeTimelineGeneration{0};
  std::optional<SecondaryVideoContributorFrame> m_pending;
};

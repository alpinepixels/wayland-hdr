/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "FFmpegVideoPacket.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"

#include <memory>
#include <optional>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
}

enum class FFmpegSecondaryContributorDecoderStatus
{
  READY,
  CAPABILITY_UNAVAILABLE,
  INITIALIZATION_FAILED,
  INVALID_PACKET,
  STALE_TIMELINE,
  DECODER_ERROR,
  MAILBOX_REJECTED,
};

class FFmpegSecondaryContributorDecoder
{
public:
  explicit FFmpegSecondaryContributorDecoder(SecondaryVideoContributorMailbox& mailbox)
    : m_mailbox(mailbox)
  {
  }
  ~FFmpegSecondaryContributorDecoder();

  FFmpegSecondaryContributorDecoder(const FFmpegSecondaryContributorDecoder&) = delete;
  FFmpegSecondaryContributorDecoder& operator=(const FFmpegSecondaryContributorDecoder&) = delete;

  [[nodiscard]] static bool IsDoviSplitElAvailable() noexcept;
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Initialize(const AVCodecParameters& input,
                                                                    AVRational timeBase);
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Submit(OwnedFFmpegVideoPacket packet);
  void SetActiveTimeline(uint64_t activeTimelineGeneration) noexcept;
  void Reset(uint64_t activeTimelineGeneration) noexcept;
  [[nodiscard]] std::optional<SecondaryVideoContributorFrame> TakeContributor();

  // This is the sole decoded-frame admission boundary and is public for focused
  // tests. It never creates a VideoPicture or presentation identity.
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus AdmitDecodedFrame(
      OwnedSecondaryVideoContributorFrame frame);

private:
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus Drain();
  [[nodiscard]] FFmpegSecondaryContributorDecoderStatus EnsureTimeline(
      const SourceContributorIdentity& identity);

  SecondaryVideoContributorMailbox& m_mailbox;
  AVBSFContext* m_splitter{nullptr};
  AVCodecContext* m_decoder{nullptr};
  AVRational m_timeBase{0, 1};
};

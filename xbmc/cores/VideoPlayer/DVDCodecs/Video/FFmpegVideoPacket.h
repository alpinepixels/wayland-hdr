/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "FFmpegVideoPacketProvenance.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"

#include <memory>
#include <optional>

extern "C"
{
#include <libavcodec/packet.h>
#include <libavutil/avutil.h>
}

struct FFmpegVideoPacketDeleter
{
  void operator()(AVPacket* packet) const noexcept { av_packet_free(&packet); }
};

using OwnedFFmpegVideoPacket = std::unique_ptr<AVPacket, FFmpegVideoPacketDeleter>;

enum class MakeOwnedFFmpegVideoPacketStatus
{
  SUCCESS,
  INVALID_INPUT,
  ALLOCATION_FAILED,
};

struct MakeOwnedFFmpegVideoPacketResult
{
  MakeOwnedFFmpegVideoPacketStatus status{MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT};
  OwnedFFmpegVideoPacket packet{nullptr};

  [[nodiscard]] bool IsSuccess() const noexcept
  {
    return status == MakeOwnedFFmpegVideoPacketStatus::SUCCESS && packet != nullptr;
  }
};

[[nodiscard]] MakeOwnedFFmpegVideoPacketResult MakeOwnedFFmpegVideoPacket(
    const DemuxPacket& source,
    uint32_t decoderEpoch,
    const std::optional<LayeredContributionAssociation>& layeredAssociation = std::nullopt);

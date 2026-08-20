/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FFmpegVideoPacket.h"

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <cstring>

MakeOwnedFFmpegVideoPacketResult MakeOwnedFFmpegVideoPacket(const DemuxPacket& source,
                                                             uint32_t decoderEpoch)
{
  if (source.iSize < 0 || (source.iSize > 0 && source.pData == nullptr) ||
      source.iSideDataElems < 0 || (source.iSideDataElems > 0 && source.pSideData == nullptr))
  {
    return {MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT, nullptr};
  }

  OwnedFFmpegVideoPacket packet{av_packet_alloc()};
  if (!packet)
    return {MakeOwnedFFmpegVideoPacketStatus::ALLOCATION_FAILED, nullptr};

  if (av_new_packet(packet.get(), source.iSize) < 0)
    return {MakeOwnedFFmpegVideoPacketStatus::ALLOCATION_FAILED, nullptr};

  if (source.iSize > 0)
    std::memcpy(packet->data, source.pData, source.iSize);

  const auto* sourceSideData = static_cast<const AVPacketSideData*>(source.pSideData);
  for (int index = 0; index < source.iSideDataElems; ++index)
  {
    const AVPacketSideData& sideData = sourceSideData[index];
    if (sideData.size > 0 && sideData.data == nullptr)
      return {MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT, nullptr};

    uint8_t* ownedSideData = av_packet_new_side_data(packet.get(), sideData.type, sideData.size);
    if (ownedSideData == nullptr)
      return {MakeOwnedFFmpegVideoPacketStatus::ALLOCATION_FAILED, nullptr};

    if (sideData.size > 0)
      std::memcpy(ownedSideData, sideData.data, sideData.size);
  }

#if LIBAVCODEC_VERSION_MAJOR >= 60
  packet->opaque_ref = av_buffer_alloc(sizeof(FFmpegVideoPacketProvenance));
  if (!packet->opaque_ref)
    return {MakeOwnedFFmpegVideoPacketStatus::ALLOCATION_FAILED, nullptr};

  *reinterpret_cast<FFmpegVideoPacketProvenance*>(packet->opaque_ref->data) = {
      {source.m_packetSequence, source.m_timelineGeneration}, decoderEpoch};
#endif

  packet->dts = source.dts == DVD_NOPTS_VALUE
                    ? AV_NOPTS_VALUE
                    : static_cast<int64_t>(source.dts / DVD_TIME_BASE * AV_TIME_BASE);
  packet->pts = source.pts == DVD_NOPTS_VALUE
                    ? AV_NOPTS_VALUE
                    : static_cast<int64_t>(source.pts / DVD_TIME_BASE * AV_TIME_BASE);

  return {MakeOwnedFFmpegVideoPacketStatus::SUCCESS, std::move(packet)};
}

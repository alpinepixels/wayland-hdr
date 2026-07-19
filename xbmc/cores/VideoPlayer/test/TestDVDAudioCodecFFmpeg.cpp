/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecFFmpeg.h"

#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"

#include <array>
#include <memory>

#include <gtest/gtest.h>

TEST(TestDVDAudioCodecFFmpeg, PropagatesPacketIdentityThroughRealDecoder)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecFFmpeg codec{*processInfo};

  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_PCM_S16LE;
  hints.channels = 1;
  hints.samplerate = 48000;
  hints.blockalign = 2;
  hints.bitspersample = 16;
  hints.channellayout = AV_CH_LAYOUT_MONO;

  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  std::array<uint8_t, 16> encodedSamples{0x00, 0x00, 0x01, 0x00, 0xff, 0xff, 0x00, 0x40,
                                         0x00, 0xc0, 0xff, 0x7f, 0x00, 0x80, 0x34, 0x12};
  DemuxPacket packet;
  packet.pData = encodedSamples.data();
  packet.iSize = encodedSamples.size();
  packet.pts = DVD_NOPTS_VALUE;
  packet.dts = DVD_NOPTS_VALUE;
  packet.m_packetSequence = 37;
  packet.m_timelineGeneration = 5;

  const AudioPacketIdentity expectedIdentity{packet.m_packetSequence, packet.m_timelineGeneration};
  ASSERT_TRUE(codec.AddData(packet));

  packet.m_packetSequence = 0;
  packet.m_timelineGeneration = 0;

  DVDAudioFrame frame{};
  for (unsigned int attempt = 0; attempt < 4 && frame.nb_frames == 0; ++attempt)
  {
    codec.GetData(frame);
    if (frame.nb_frames == 0)
    {
      EXPECT_FALSE(frame.packetIdentity.IsValid());
    }
  }

  ASSERT_GT(frame.nb_frames, 0u);
  EXPECT_EQ(frame.packetIdentity, expectedIdentity);
  EXPECT_TRUE(frame.packetIdentity.IsValid());
  EXPECT_EQ(frame.pts, DVD_NOPTS_VALUE);
#endif
}

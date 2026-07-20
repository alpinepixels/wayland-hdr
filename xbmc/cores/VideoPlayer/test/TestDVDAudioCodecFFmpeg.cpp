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

#include <algorithm>
#include <array>
#include <memory>

#include <gtest/gtest.h>

namespace
{
std::array<uint8_t, 16> PCM_S16LE_SAMPLES{0x00, 0x00, 0x01, 0x00, 0xff, 0xff,
                                          0x00, 0x40, 0x00, 0xc0, 0xff, 0x7f,
                                          0x00, 0x80, 0x34, 0x12};

CDVDStreamInfo MakePcmS16LeHints()
{
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_PCM_S16LE;
  hints.channels = 1;
  hints.samplerate = 48000;
  hints.blockalign = 2;
  hints.bitspersample = 16;
  hints.channellayout = AV_CH_LAYOUT_MONO;
  return hints;
}

bool OpenPcmS16Le(CDVDAudioCodecFFmpeg& codec)
{
  CDVDStreamInfo hints = MakePcmS16LeHints();
  CDVDCodecOptions options;
  return codec.Open(hints, options);
}

bool SubmitAndReceive(CDVDAudioCodecFFmpeg& codec,
                      const AudioPacketIdentity& identity,
                      DVDAudioFrame& frame)
{
  DemuxPacket packet;
  packet.pData = PCM_S16LE_SAMPLES.data();
  packet.iSize = PCM_S16LE_SAMPLES.size();
  packet.pts = DVD_NOPTS_VALUE;
  packet.dts = DVD_NOPTS_VALUE;
  packet.m_packetSequence = identity.packetSequence;
  packet.m_timelineGeneration = identity.timelineGeneration;

  if (!codec.AddData(packet))
    return false;

  for (unsigned int attempt = 0; attempt < 4 && frame.nb_frames == 0; ++attempt)
    codec.GetData(frame);

  return frame.nb_frames > 0;
}

CDVDStreamInfo MakeWmaV2Hints()
{
  constexpr std::array<uint8_t, 10> extradata{0x00, 0x00, 0x00, 0x00, 0x01,
                                               0x00, 0x00, 0x00, 0x00, 0x00};
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_WMAV2;
  hints.channels = 1;
  hints.samplerate = 16000;
  hints.bitrate = 32000;
  hints.blockalign = 128;
  hints.bitspersample = 16;
  hints.channellayout = AV_CH_LAYOUT_MONO;
  hints.extradata = FFmpegExtraData{extradata.data(), extradata.size()};
  return hints;
}

std::array<uint8_t, 128> MakeWmaV2SilencePacket()
{
  // Generated with FFmpeg's wmav2 encoder from 16 kHz mono silence at 32 kbit/s.
  std::array<uint8_t, 128> packet;
  packet.fill(0x4e);
  std::copy_n(std::array<uint8_t, 7>{0x80, 0x0f, 0xf4, 0x00, 0x00, 0x03, 0xc0}.begin(), 7,
              packet.begin());
  return packet;
}
} // unnamed namespace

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

TEST(TestDVDAudioCodecFFmpeg, ResetDoesNotRetainPreviousPacketIdentity)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecFFmpeg codec{*processInfo};
  ASSERT_TRUE(OpenPcmS16Le(codec));

  const AudioPacketIdentity identityA{41, 7};
  DVDAudioFrame frameA{};
  ASSERT_TRUE(SubmitAndReceive(codec, identityA, frameA));
  ASSERT_EQ(frameA.packetIdentity, identityA);

  codec.Reset();

  DVDAudioFrame frameAfterReset{};
  codec.GetData(frameAfterReset);
  EXPECT_EQ(frameAfterReset.nb_frames, 0u);
  EXPECT_FALSE(frameAfterReset.packetIdentity.IsValid());
  EXPECT_NE(frameAfterReset.packetIdentity, identityA);

  const AudioPacketIdentity identityB{42, 8};
  DVDAudioFrame frameB{};
  ASSERT_TRUE(SubmitAndReceive(codec, identityB, frameB));
  EXPECT_EQ(frameB.packetIdentity, identityB);
  EXPECT_NE(frameB.packetIdentity, identityA);
  EXPECT_EQ(frameB.pts, DVD_NOPTS_VALUE);
#endif
}

TEST(TestDVDAudioCodecFFmpeg, ReopenStartsWithoutRetainedPacketIdentity)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  const AudioPacketIdentity identityA{51, 9};

  {
    CDVDAudioCodecFFmpeg codec{*processInfo};
    ASSERT_TRUE(OpenPcmS16Le(codec));

    DVDAudioFrame frameA{};
    ASSERT_TRUE(SubmitAndReceive(codec, identityA, frameA));
    ASSERT_EQ(frameA.packetIdentity, identityA);
  }

  CDVDAudioCodecFFmpeg reopenedCodec{*processInfo};
  ASSERT_TRUE(OpenPcmS16Le(reopenedCodec));

  DVDAudioFrame frameBeforeInput{};
  reopenedCodec.GetData(frameBeforeInput);
  EXPECT_EQ(frameBeforeInput.nb_frames, 0u);
  EXPECT_FALSE(frameBeforeInput.packetIdentity.IsValid());
  EXPECT_NE(frameBeforeInput.packetIdentity, identityA);

  const AudioPacketIdentity identityB{52, 10};
  DVDAudioFrame frameB{};
  ASSERT_TRUE(SubmitAndReceive(reopenedCodec, identityB, frameB));
  EXPECT_EQ(frameB.packetIdentity, identityB);
  EXPECT_NE(frameB.packetIdentity, identityA);
  EXPECT_EQ(frameB.pts, DVD_NOPTS_VALUE);
#endif
}

TEST(TestDVDAudioCodecFFmpeg, NoOutputLeavesPacketIdentityInvalid)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecFFmpeg codec{*processInfo};
  ASSERT_TRUE(OpenPcmS16Le(codec));

  DVDAudioFrame frame{};
  codec.GetData(frame);

  EXPECT_EQ(frame.nb_frames, 0u);
  EXPECT_FALSE(frame.packetIdentity.IsValid());
#endif
}

TEST(TestDVDAudioCodecFFmpeg, DelayedOutputPreservesPacketIdentity)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecFFmpeg codec{*processInfo};
  CDVDStreamInfo hints = MakeWmaV2Hints();
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  auto encodedPacket = MakeWmaV2SilencePacket();
  constexpr std::array<AudioPacketIdentity, 3> identities{
      AudioPacketIdentity{61, 11}, AudioPacketIdentity{62, 11}, AudioPacketIdentity{63, 11}};

  for (std::size_t packetIndex = 0; packetIndex < identities.size(); ++packetIndex)
  {
    DemuxPacket packet;
    packet.pData = encodedPacket.data();
    packet.iSize = encodedPacket.size();
    packet.pts = DVD_NOPTS_VALUE;
    packet.dts = DVD_NOPTS_VALUE;
    packet.m_packetSequence = identities[packetIndex].packetSequence;
    packet.m_timelineGeneration = identities[packetIndex].timelineGeneration;
    ASSERT_TRUE(codec.AddData(packet)) << "WMA packet submission failed at index " << packetIndex;

    DVDAudioFrame frame{};
    codec.GetData(frame);
    if (packetIndex < 2)
    {
      EXPECT_EQ(frame.nb_frames, 0u) << "WMA decoder emitted before its deterministic delay";
      EXPECT_FALSE(frame.packetIdentity.IsValid())
          << "No-output frame retained identity at packet index " << packetIndex;
      continue;
    }

    ASSERT_GT(frame.nb_frames, 0u) << "WMA decoder produced no frame after three packets";
    EXPECT_EQ(frame.packetIdentity, identities[packetIndex]);
    EXPECT_EQ(frame.pts, DVD_NOPTS_VALUE);
  }
#endif
}

TEST(TestDVDAudioCodecFFmpeg, DrainPreservesDelayedPacketIdentityAndResetClearsState)
{
#if LIBAVCODEC_VERSION_MAJOR < 60
  GTEST_SKIP() << "FFmpeg COPY_OPAQUE is unavailable";
#else
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecFFmpeg codec{*processInfo};
  CDVDStreamInfo hints = MakeWmaV2Hints();
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  auto encodedPacket = MakeWmaV2SilencePacket();
  constexpr std::array<AudioPacketIdentity, 2> identities{
      AudioPacketIdentity{141, 21}, AudioPacketIdentity{142, 21}};
  for (const auto& identity : identities)
  {
    DemuxPacket packet;
    packet.pData = encodedPacket.data();
    packet.iSize = encodedPacket.size();
    packet.pts = DVD_NOPTS_VALUE;
    packet.dts = DVD_NOPTS_VALUE;
    packet.m_packetSequence = identity.packetSequence;
    packet.m_timelineGeneration = identity.timelineGeneration;
    ASSERT_TRUE(codec.AddData(packet));

    DVDAudioFrame noOutput{};
    codec.GetData(noOutput);
    EXPECT_EQ(noOutput.nb_frames, 0u);
    EXPECT_FALSE(noOutput.packetIdentity.IsValid());
  }

  DemuxPacket drainPacket;
  ASSERT_TRUE(codec.AddData(drainPacket));

  DVDAudioFrame drainedOutput{};
  for (unsigned int attempt = 0; attempt < 4 && drainedOutput.nb_frames == 0; ++attempt)
    codec.GetData(drainedOutput);
  ASSERT_GT(drainedOutput.nb_frames, 0u);
  EXPECT_EQ(drainedOutput.packetIdentity, identities.back());

  DVDAudioFrame exhaustedDrain{};
  codec.GetData(exhaustedDrain);
  EXPECT_EQ(exhaustedDrain.nb_frames, 0u);
  EXPECT_FALSE(exhaustedDrain.packetIdentity.IsValid());

  codec.Reset();
  DVDAudioFrame afterReset{};
  codec.GetData(afterReset);
  EXPECT_EQ(afterReset.nb_frames, 0u);
  EXPECT_FALSE(afterReset.packetIdentity.IsValid());
#endif
}

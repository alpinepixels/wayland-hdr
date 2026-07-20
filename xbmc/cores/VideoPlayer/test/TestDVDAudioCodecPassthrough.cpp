/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecPassthrough.h"

#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"

#include <array>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr std::array<uint8_t, 24> EAC3_FRAME_WITH_NEXT_HEADER{
    0x0b, 0x77, 0x00, 0x07, 0x34, 0x58, 0x40, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0b, 0x77, 0x00, 0x07, 0x34, 0x58, 0x40, 0x00};

DemuxPacket MakePacket(const uint8_t* data,
                       int size,
                       const AudioPacketIdentity& identity)
{
  DemuxPacket packet;
  packet.pData = const_cast<uint8_t*>(data);
  packet.iSize = size;
  packet.pts = DVD_NOPTS_VALUE;
  packet.dts = DVD_NOPTS_VALUE;
  packet.m_packetSequence = identity.packetSequence;
  packet.m_timelineGeneration = identity.timelineGeneration;
  return packet;
}

std::array<uint8_t, 16> MakeEac3Frame(uint8_t marker)
{
  auto frame = std::array<uint8_t, 16>{0x0b, 0x77, 0x00, 0x07, 0x34, 0x58, 0x40, 0x00};
  frame[8] = marker;
  return frame;
}

std::array<uint8_t, 40> MakeTrueHdMajorSyncFrame(uint16_t frameTime)
{
  std::array<uint8_t, 40> frame{};
  frame[1] = 20; // 40-byte access unit, encoded as 16-bit words.
  frame[2] = static_cast<uint8_t>(frameTime >> 8);
  frame[3] = static_cast<uint8_t>(frameTime);
  frame[4] = 0xf8;
  frame[5] = 0x72;
  frame[6] = 0x6f;
  frame[7] = 0xba;
  frame[9] = 1; // Two-channel presentation through the fallback channel map.

  AVCRC crcTable[1024];
  EXPECT_EQ(av_crc_init(crcTable, 0, 16, 0x2d, sizeof(crcTable)), 0);
  const uint16_t crc = av_crc(crcTable, 0, frame.data() + 4, 24);
  frame[30] = static_cast<uint8_t>(crc);
  frame[31] = static_cast<uint8_t>(crc >> 8);
  return frame;
}

class CRawPassthroughProcessInfo : public CProcessInfo
{
public:
  bool WantsRawPassthrough() override { return true; }
};
} // unnamed namespace

TEST(TestDVDAudioCodecPassthrough, SplitFramePreservesFirstContributingPacketIdentity)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_EAC3};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr AudioPacketIdentity firstIdentity{71, 13};
  constexpr AudioPacketIdentity secondIdentity{72, 13};
  DemuxPacket firstPacket = MakePacket(EAC3_FRAME_WITH_NEXT_HEADER.data(), 10, firstIdentity);
  ASSERT_TRUE(codec.AddData(firstPacket));

  DVDAudioFrame noOutput{};
  codec.GetData(noOutput);
  EXPECT_EQ(noOutput.nb_frames, 0u);
  EXPECT_FALSE(noOutput.packetIdentity.IsValid());

  DemuxPacket secondPacket =
      MakePacket(EAC3_FRAME_WITH_NEXT_HEADER.data() + 10,
                 static_cast<int>(EAC3_FRAME_WITH_NEXT_HEADER.size()) - 10, secondIdentity);
  ASSERT_TRUE(codec.AddData(secondPacket));

  DVDAudioFrame output{};
  codec.GetData(output);
  ASSERT_GT(output.nb_frames, 0u);
  EXPECT_EQ(output.packetIdentity, firstIdentity);
  EXPECT_EQ(output.pts, DVD_NOPTS_VALUE);
}

TEST(TestDVDAudioCodecPassthrough, UnsupportedRawCapabilityFallsBackToDecodedPcm)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_EAC3;
  hints.samplerate = 48000;

  auto codec = CDVDFactoryCodec::CreateAudioCodec(
      hints, *processInfo, true, true, CAEStreamInfo::STREAM_TYPE_NULL);

  ASSERT_NE(codec, nullptr);
  EXPECT_FALSE(codec->NeedPassthrough());
  EXPECT_EQ(codec->GetName(), "ff-eac3");
}

TEST(TestDVDAudioCodecPassthrough, ResetClearsBufferedPacketIdentity)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_EAC3};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr AudioPacketIdentity abandonedIdentity{81, 14};
  DemuxPacket partialPacket =
      MakePacket(EAC3_FRAME_WITH_NEXT_HEADER.data(), 10, abandonedIdentity);
  ASSERT_TRUE(codec.AddData(partialPacket));
  codec.Reset();

  DVDAudioFrame afterReset{};
  codec.GetData(afterReset);
  EXPECT_EQ(afterReset.nb_frames, 0u);
  EXPECT_FALSE(afterReset.packetIdentity.IsValid());

  constexpr AudioPacketIdentity replacementIdentity{82, 15};
  DemuxPacket replacementPacket = MakePacket(EAC3_FRAME_WITH_NEXT_HEADER.data(),
                                             EAC3_FRAME_WITH_NEXT_HEADER.size(),
                                             replacementIdentity);
  ASSERT_TRUE(codec.AddData(replacementPacket));

  DVDAudioFrame output{};
  codec.GetData(output);
  ASSERT_GT(output.nb_frames, 0u);
  EXPECT_EQ(output.packetIdentity, replacementIdentity);
  EXPECT_NE(output.packetIdentity, abandonedIdentity);
  EXPECT_EQ(output.pts, DVD_NOPTS_VALUE);
}

TEST(TestDVDAudioCodecPassthrough, FrameAtPacketBoundaryUsesFollowingPacketIdentity)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_EAC3};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr std::array<uint8_t, 8> malformedPrefix{};
  constexpr AudioPacketIdentity prefixIdentity{91, 16};
  DemuxPacket prefix = MakePacket(malformedPrefix.data(), malformedPrefix.size(), prefixIdentity);
  ASSERT_TRUE(codec.AddData(prefix));

  constexpr AudioPacketIdentity frameIdentity{92, 16};
  DemuxPacket packet = MakePacket(EAC3_FRAME_WITH_NEXT_HEADER.data(),
                                  EAC3_FRAME_WITH_NEXT_HEADER.size(), frameIdentity);
  ASSERT_TRUE(codec.AddData(packet));

  DVDAudioFrame output{};
  codec.GetData(output);
  ASSERT_GT(output.nb_frames, 0u);
  EXPECT_EQ(output.packetIdentity, frameIdentity);
  EXPECT_NE(output.packetIdentity, prefixIdentity);
}

TEST(TestDVDAudioCodecPassthrough, BacklogOutputIsNotOverwrittenByNewerInput)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_EAC3};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr std::size_t bufferedFrameCount = 3841;
  std::vector<uint8_t> bufferedFrames;
  bufferedFrames.reserve(bufferedFrameCount * 16);
  for (std::size_t index = 0; index < bufferedFrameCount; ++index)
  {
    const auto frame = MakeEac3Frame(static_cast<uint8_t>(index));
    bufferedFrames.insert(bufferedFrames.end(), frame.begin(), frame.end());
  }

  constexpr AudioPacketIdentity olderIdentity{101, 17};
  DemuxPacket olderPacket =
      MakePacket(bufferedFrames.data(), bufferedFrames.size(), olderIdentity);
  ASSERT_TRUE(codec.AddData(olderPacket));

  DVDAudioFrame firstOutput{};
  codec.GetData(firstOutput);
  ASSERT_GT(firstOutput.nb_frames, 0u);
  ASSERT_NE(firstOutput.data[0], nullptr);
  EXPECT_EQ(firstOutput.data[0][8], 0);
  EXPECT_EQ(firstOutput.packetIdentity, olderIdentity);

  std::vector<uint8_t> newerFrames;
  const auto newerFrame = MakeEac3Frame(0xee);
  const auto followingHeader = MakeEac3Frame(0xef);
  newerFrames.insert(newerFrames.end(), newerFrame.begin(), newerFrame.end());
  newerFrames.insert(newerFrames.end(), followingHeader.begin(), followingHeader.begin() + 8);

  constexpr AudioPacketIdentity newerIdentity{102, 17};
  DemuxPacket newerPacket = MakePacket(newerFrames.data(), newerFrames.size(), newerIdentity);
  ASSERT_TRUE(codec.AddData(newerPacket));

  DVDAudioFrame olderBacklogOutput{};
  codec.GetData(olderBacklogOutput);
  ASSERT_GT(olderBacklogOutput.nb_frames, 0u);
  ASSERT_NE(olderBacklogOutput.data[0], nullptr);
  EXPECT_EQ(olderBacklogOutput.data[0][8], 1);
  EXPECT_EQ(olderBacklogOutput.packetIdentity, olderIdentity);

  constexpr std::array<uint8_t, 1> parserProgressByte{};
  constexpr AudioPacketIdentity progressIdentity{103, 17};
  bool foundNewerOutput{false};
  for (std::size_t attempt = 0; attempt < bufferedFrameCount + 8; ++attempt)
  {
    DemuxPacket progressPacket =
        MakePacket(parserProgressByte.data(), parserProgressByte.size(), progressIdentity);
    ASSERT_TRUE(codec.AddData(progressPacket));

    DVDAudioFrame output{};
    codec.GetData(output);
    if (output.nb_frames == 0 || output.packetIdentity != newerIdentity)
      continue;

    ASSERT_NE(output.data[0], nullptr);
    EXPECT_EQ(output.data[0][8], 0xee);
    foundNewerOutput = true;
    break;
  }
  EXPECT_TRUE(foundNewerOutput);
}

TEST(TestDVDAudioCodecPassthrough, MultipleFramesPreservePacketIdentity)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_EAC3};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  std::vector<uint8_t> packetData;
  const auto firstFrame = MakeEac3Frame(0xa1);
  const auto secondFrame = MakeEac3Frame(0xa2);
  const auto followingHeader = MakeEac3Frame(0xa3);
  packetData.insert(packetData.end(), firstFrame.begin(), firstFrame.end());
  packetData.insert(packetData.end(), secondFrame.begin(), secondFrame.end());
  packetData.insert(packetData.end(), followingHeader.begin(), followingHeader.begin() + 8);

  constexpr AudioPacketIdentity identity{111, 18};
  DemuxPacket packet = MakePacket(packetData.data(), packetData.size(), identity);
  ASSERT_TRUE(codec.AddData(packet));

  for (const uint8_t marker : {0xa1, 0xa2})
  {
    DVDAudioFrame output{};
    codec.GetData(output);
    ASSERT_GT(output.nb_frames, 0u);
    ASSERT_NE(output.data[0], nullptr);
    EXPECT_EQ(output.data[0][8], marker);
    EXPECT_EQ(output.packetIdentity, identity);
  }
}

TEST(TestDVDAudioCodecPassthrough, TrueHdRawBurstPreservesFirstContributorIdentity)
{
  CRawPassthroughProcessInfo processInfo;
  CDVDAudioCodecPassthrough codec{processInfo, CAEStreamInfo::STREAM_TYPE_TRUEHD};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr AudioPacketIdentity firstIdentity{121, 19};
  constexpr AudioPacketIdentity laterIdentity{122, 19};
  for (unsigned int index = 0; index < 24; ++index)
  {
    auto accessUnit = MakeTrueHdMajorSyncFrame(static_cast<uint16_t>(index * 40));
    DemuxPacket packet = MakePacket(accessUnit.data(), accessUnit.size(),
                                    index == 0 ? firstIdentity : laterIdentity);
    ASSERT_TRUE(codec.AddData(packet));

    DVDAudioFrame output{};
    codec.GetData(output);
    if (index < 23)
    {
      EXPECT_EQ(output.nb_frames, 0u);
      EXPECT_FALSE(output.packetIdentity.IsValid());
      continue;
    }

    ASSERT_GT(output.nb_frames, 0u);
    EXPECT_EQ(output.packetIdentity, firstIdentity);
  }
}

TEST(TestDVDAudioCodecPassthrough, TrueHdRawBurstPreservesInvalidFirstContributor)
{
  CRawPassthroughProcessInfo processInfo;
  CDVDAudioCodecPassthrough codec{processInfo, CAEStreamInfo::STREAM_TYPE_TRUEHD};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr AudioPacketIdentity laterIdentity{132, 20};
  for (unsigned int index = 0; index < 24; ++index)
  {
    auto accessUnit = MakeTrueHdMajorSyncFrame(static_cast<uint16_t>(index * 40));
    DemuxPacket packet =
        MakePacket(accessUnit.data(), accessUnit.size(), index == 0 ? AudioPacketIdentity{}
                                                                   : laterIdentity);
    ASSERT_TRUE(codec.AddData(packet));

    DVDAudioFrame output{};
    codec.GetData(output);
    if (index < 23)
      continue;

    ASSERT_GT(output.nb_frames, 0u);
    EXPECT_FALSE(output.packetIdentity.IsValid());
    EXPECT_NE(output.packetIdentity, laterIdentity);
  }
}

TEST(TestDVDAudioCodecPassthrough, TrueHdMatBurstPreservesFirstContributorIdentity)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CDVDAudioCodecPassthrough codec{*processInfo, CAEStreamInfo::STREAM_TYPE_TRUEHD};
  CDVDStreamInfo hints;
  CDVDCodecOptions options;
  ASSERT_TRUE(codec.Open(hints, options));

  constexpr AudioPacketIdentity firstIdentity{151, 22};
  constexpr AudioPacketIdentity laterIdentity{152, 22};
  bool emitted{false};
  for (unsigned int index = 0; index < 32 && !emitted; ++index)
  {
    auto accessUnit = MakeTrueHdMajorSyncFrame(static_cast<uint16_t>(index * 40));
    DemuxPacket packet = MakePacket(accessUnit.data(), accessUnit.size(),
                                    index == 0 ? firstIdentity : laterIdentity);
    ASSERT_TRUE(codec.AddData(packet));

    DVDAudioFrame output{};
    codec.GetData(output);
    if (output.nb_frames == 0)
    {
      EXPECT_FALSE(output.packetIdentity.IsValid());
      continue;
    }

    EXPECT_EQ(output.nb_frames, 61440u);
    EXPECT_EQ(output.packetIdentity, firstIdentity);
    emitted = true;
  }
  EXPECT_TRUE(emitted);
}

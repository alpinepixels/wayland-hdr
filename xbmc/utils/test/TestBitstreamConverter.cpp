/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/BitstreamConverter.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

struct NalPacketTest
{
  unsigned int lengthSize;
  std::vector<uint8_t> packet;
  bool valid;
};

class TestBitstreamConverter : public testing::TestWithParam<NalPacketTest>
{
};

TEST_P(TestBitstreamConverter, NalLengthValidation)
{
  const auto& param = GetParam();
  std::array<uint8_t, 7> avcc{1,    100, 0, 31, static_cast<uint8_t>(0xfc | (param.lengthSize - 1)),
                              0xe0, 0};
  CBitstreamConverter converter;
  ASSERT_TRUE(converter.Open(AV_CODEC_ID_H264, avcc.data(), avcc.size(), true));
  ASSERT_TRUE(converter.NeedConvert());

  // No padding: sanitizers should catch any read beyond the supplied packet.
  auto packet = std::make_unique<uint8_t[]>(std::max<size_t>(1, param.packet.size()));
  std::copy(param.packet.begin(), param.packet.end(), packet.get());
  EXPECT_EQ(param.valid, converter.Convert(packet.get(), param.packet.size()));
  if (param.valid)
  {
    const std::vector<uint8_t> expected{0, 0, 0, 1, 0x41};
    ASSERT_EQ(expected.size(), converter.GetConvertSize());
    ASSERT_NE(nullptr, converter.GetConvertBuffer());
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), converter.GetConvertBuffer()));
  }
  else
  {
    EXPECT_EQ(0, converter.GetConvertSize());
    EXPECT_EQ(nullptr, converter.GetConvertBuffer());
  }

  std::vector<uint8_t> nextPacket(param.lengthSize, 0);
  nextPacket.back() = 1;
  nextPacket.push_back(0x41);
  EXPECT_TRUE(converter.Convert(nextPacket.data(), nextPacket.size()));
  EXPECT_EQ(5, converter.GetConvertSize());
}

// clang-format off
const NalPacketTest nalPackets[] = {
    {1, {1, 0x41}, true},
    {2, {0, 1, 0x41}, true},
    {3, {0, 0, 1, 0x41}, true},
    {4, {0, 0, 0, 1, 0x41}, true},
    {4, {}, false},
    {4, {0}, false},
    {4, {0, 0}, false},
    {4, {0, 0, 0}, false},
    {4, {0, 0, 0, 0}, false},
    {4, {0, 0, 0, 1}, false},
    {4, {0, 0, 0, 2, 0x41}, false},
    {4, {0x7f, 0xff, 0xff, 0xff, 0x41}, false},
    {4, {0x80, 0, 0, 0, 0x41}, false},
    {4, {0xff, 0xff, 0xff, 0xff, 0x41}, false},
    {1, {0}, false},
    {1, {2, 0x41}, false},
    {2, {0}, false},
    {2, {0, 0}, false},
    {2, {0xff, 0xff, 0x41}, false},
    {3, {0, 0}, false},
    {3, {0xff, 0xff, 0xff, 0x41}, false},
    // Reject the entire packet even if an earlier NAL was valid.
    {4, {0, 0, 0, 1, 0x41, 0}, false},
    {4, {0, 0, 0, 1, 0x41, 0, 0, 0, 0}, false},
};
// clang-format on

INSTANTIATE_TEST_SUITE_P(NalPackets, TestBitstreamConverter, testing::ValuesIn(nalPackets));

namespace
{
std::vector<uint8_t> RecoveryConfig(AVCodecID codec, unsigned int lengthSize)
{
  if (codec == AV_CODEC_ID_H264)
    return {1, 100, 0, 31, static_cast<uint8_t>(0xfc | (lengthSize - 1)), 0xe0, 0};

  std::vector<uint8_t> config(23, 0);
  config[0] = 1;
  config[21] = static_cast<uint8_t>(lengthSize - 1);
  return config;
}

void AppendRecoveryNal(std::vector<uint8_t>& packet,
                       unsigned int lengthSize,
                       const std::vector<uint8_t>& nal)
{
  for (unsigned int i = lengthSize; i > 0; --i)
    packet.push_back(static_cast<uint8_t>(nal.size() >> (8 * (i - 1))));
  packet.insert(packet.end(), nal.begin(), nal.end());
}

bool RecoveryBoundary(AVCodecID codec,
                      const std::vector<uint8_t>& packet,
                      const std::vector<uint8_t>& config = {})
{
  return CBitstreamConverter::IsRecoveryBoundary(codec, packet.data(), packet.size(), config.data(),
                                                config.size());
}
} // namespace

TEST(TestRecoveryBoundary, LengthPrefixedAllWidthsAndMultipleNals)
{
  for (const auto codec : {AV_CODEC_ID_H264, AV_CODEC_ID_HEVC})
  {
    const bool hevc = codec == AV_CODEC_ID_HEVC;
    for (unsigned int width = 1; width <= 4; ++width)
    {
      const auto config = RecoveryConfig(codec, width);
      std::vector<uint8_t> packet;
      AppendRecoveryNal(packet, width, {static_cast<uint8_t>(hevc ? 0x02 : 0x41), 0x01, 0x55});
      EXPECT_FALSE(RecoveryBoundary(codec, packet, config));
      AppendRecoveryNal(packet, width, {static_cast<uint8_t>(hevc ? 0x26 : 0x65), 0x01, 0x55});
      EXPECT_TRUE(RecoveryBoundary(codec, packet, config));
    }
  }
}

TEST(TestRecoveryBoundary, LengthFieldCannotMasqueradeAsAnnexBRecoveryNal)
{
  // The 0x00000126 length is not a start code followed by an HEVC IDR header.
  const auto config = RecoveryConfig(AV_CODEC_ID_HEVC, 4);
  std::vector<uint8_t> nal(0x126, 0x55);
  nal[0] = 0x02;
  nal[1] = 0x01;
  std::vector<uint8_t> packet;
  AppendRecoveryNal(packet, 4, nal);
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_HEVC, packet, config));
  nal[0] = 0x26;
  packet.clear();
  AppendRecoveryNal(packet, 4, nal);
  EXPECT_TRUE(RecoveryBoundary(AV_CODEC_ID_HEVC, packet, config));
}

TEST(TestRecoveryBoundary, QualifiedPacketDoesNotSearchOpaquePayload)
{
  const auto config = RecoveryConfig(AV_CODEC_ID_H264, 4);
  std::vector<uint8_t> packet;
  AppendRecoveryNal(packet, 4, {0x41, 0, 0, 1, 0x65, 0x55});
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, packet, config));
}

TEST(TestRecoveryBoundary, AnnexBWithAndWithoutConfiguration)
{
  const auto config = RecoveryConfig(AV_CODEC_ID_HEVC, 4);
  for (const auto& extra : {std::vector<uint8_t>{}, config})
  {
    EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_HEVC, {0, 0, 1, 0x02, 0x01, 0x55}, extra));
    for (uint8_t type = 16; type <= 21; ++type)
    {
      EXPECT_TRUE(RecoveryBoundary(AV_CODEC_ID_HEVC,
                                  {0, 0, 0, 0, 1, 0x02, 0x01, 0x55, 0, 0, 1,
                                   static_cast<uint8_t>(type << 1), 0x01, 0x55},
                                  extra));
    }
  }
  EXPECT_TRUE(RecoveryBoundary(AV_CODEC_ID_H264, {0, 0, 1, 0x65, 0x55}));
}

TEST(TestRecoveryBoundary, MalformedLengthsCannotQualifyPartialPacket)
{
  const auto config = RecoveryConfig(AV_CODEC_ID_H264, 4);
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {0, 0, 0, 2, 0x65, 0x55, 0}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {0, 0, 0, 8, 0x41, 0, 0, 1, 0x65}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {0xff, 0xff, 0xff, 0xff, 0x65}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {0, 0, 0, 0}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_HEVC, {1, 0x26}, RecoveryConfig(AV_CODEC_ID_HEVC, 1)));
}

TEST(TestRecoveryBoundary, RecoverySeiAndTruncatedSei)
{
  const auto config = RecoveryConfig(AV_CODEC_ID_H264, 1);
  EXPECT_TRUE(RecoveryBoundary(AV_CODEC_ID_H264, {5, 0x06, 6, 1, 0x80, 0x80}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {1, 0x06}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {2, 0x06, 0xff}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {3, 0x06, 6, 0xff}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {4, 0x06, 6, 8, 0x80}, config));
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_H264, {3, 0x06, 6, 0}, config));
}

TEST(TestRecoveryBoundary, UnsupportedCodecNeverClassifiesNalPayload)
{
  EXPECT_FALSE(RecoveryBoundary(AV_CODEC_ID_AAC, {0, 0, 1, 0x65, 0x55}));
}

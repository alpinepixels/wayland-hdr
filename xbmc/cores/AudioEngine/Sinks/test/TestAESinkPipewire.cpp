/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Sinks/pipewire/AESinkPipewire.h"
#include "cores/AudioEngine/Sinks/pipewire/PipewireStream.h"

#include <gtest/gtest.h>
#include <pipewire/keys.h>

using namespace AE;
using namespace AE::SINK;

TEST(TestAESinkPipewire, RejectsRawInitializationCapabilityWithoutExactStreamType)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;

  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(format, {}, 2));
  EXPECT_FALSE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_AC3}, 2));
  EXPECT_TRUE(CAESinkPipewire::SupportsRawFormat(
      format, {CAEStreamInfo::STREAM_TYPE_EAC3}, 2));
}

TEST(TestAESinkPipewire, HbrRawAdmissionRequiresEightCarrierChannels)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;

  EXPECT_EQ(CAESinkPipewire::RequiredRawCarrierChannels(format.m_streamInfo.m_type), 8U);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_TRUEHD}, 2),
            PipewireRawFormatAdmission::INSUFFICIENT_CARRIER_CHANNELS);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_TRUEHD}, 8),
            PipewireRawFormatAdmission::SUPPORTED);
}

TEST(TestAESinkPipewire, RawCarrierLanesAreRetainedForPipewireBufferGeometry)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  for (unsigned int lane = 0; lane < 8; ++lane)
    format.m_channelLayout += AE_CH_RAW;

  // CAEBitstreamPacker supplies AE_CH_RAW lanes for IEC61937. They have no
  // speaker-position representation, but their count is the exact PipeWire
  // buffer stride/frame-size geometry.
  EXPECT_EQ(CAESinkPipewire::PassthroughCarrierChannelCount(format), 8U);
  EXPECT_EQ(CAESinkPipewire::PassthroughCarrierChannelCount(format) * 2, 16U);
}

TEST(TestAESinkPipewire, NonHbrDtsHdUsesTwoCarrierChannels)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;

  EXPECT_EQ(CAESinkPipewire::RequiredRawCarrierChannels(format.m_streamInfo.m_type), 2U);
  EXPECT_EQ(CAESinkPipewire::EvaluateRawFormatAdmission(
                format, {CAEStreamInfo::STREAM_TYPE_DTSHD}, 2),
            PipewireRawFormatAdmission::SUPPORTED);
}

TEST(TestAESinkPipewire, WritableOnlyAfterActiveNeedsDataPublication)
{
  using KODI::PIPEWIRE::CPipewireStream;

  EXPECT_FALSE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_PAUSED, true));
  EXPECT_FALSE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_STREAMING, false));
  EXPECT_TRUE(CPipewireStream::IsWritableState(true, PW_STREAM_STATE_STREAMING, true));
  EXPECT_FALSE(CPipewireStream::IsWritableState(false, PW_STREAM_STATE_STREAMING, true));
}

TEST(TestAESinkPipewire, RawStreamRequestsExclusiveUnremixedTarget)
{
  using namespace KODI::PIPEWIRE;
  const PipewireStreamPolicy policy{true, "1234"};
  pw_properties* properties = CreatePipewireStreamProperties(policy);

  ASSERT_NE(properties, nullptr);
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_NODE_EXCLUSIVE), "true");
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_STREAM_DONT_REMIX), "true");
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_TARGET_OBJECT), "1234");
  EXPECT_NE(static_cast<int>(GetPipewireStreamFlags(true)) & PW_STREAM_FLAG_EXCLUSIVE, 0);
  pw_properties_free(properties);
}

TEST(TestAESinkPipewire, PcmStreamDoesNotReceivePassthroughPolicy)
{
  using namespace KODI::PIPEWIRE;
  const PipewireStreamPolicy policy{false, "alsa_output.test"};
  pw_properties* properties = CreatePipewireStreamProperties(policy);

  ASSERT_NE(properties, nullptr);
  EXPECT_EQ(pw_properties_get(properties, PW_KEY_NODE_EXCLUSIVE), nullptr);
  EXPECT_EQ(pw_properties_get(properties, PW_KEY_STREAM_DONT_REMIX), nullptr);
  EXPECT_STREQ(pw_properties_get(properties, PW_KEY_TARGET_OBJECT), "alsa_output.test");
  EXPECT_EQ(static_cast<int>(GetPipewireStreamFlags(false)) & PW_STREAM_FLAG_EXCLUSIVE, 0);
  pw_properties_free(properties);
}

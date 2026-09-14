/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/PlayerInfoAudioViewModel.h"

#include <algorithm>

#include <gtest/gtest.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>

using namespace KODI::AUDIO;

namespace
{
const PlayerInfoAudioRow* FindRow(const std::vector<PlayerInfoAudioRow>& rows,
                                  PlayerInfoAudioField field)
{
  const auto it = std::find_if(rows.begin(), rows.end(),
                               [field](const auto& row) { return row.field == field; });
  return it == rows.end() ? nullptr : &*it;
}

const PlayerInfoAudioSectionModel* FindSection(const PlayerInfoAudioViewModel& view,
                                               PlayerInfoAudioSection section)
{
  const auto it =
      std::find_if(view.technical.begin(), view.technical.end(),
                   [section](const auto& candidate) { return candidate.section == section; });
  return it == view.technical.end() ? nullptr : &*it;
}

const PlayerInfoAudioRow* FindTechnicalRow(const PlayerInfoAudioViewModel& view,
                                           PlayerInfoAudioSection section,
                                           PlayerInfoAudioField field)
{
  const auto* model = FindSection(view, section);
  return model ? FindRow(model->rows, field) : nullptr;
}

AudioPresentationInfo Presentation()
{
  AudioPresentationInfo presentation;
  presentation.presentationHeadPtsMs = 100.0;
  return presentation;
}

AudioSourceDescriptor Source()
{
  AudioSourceDescriptor source;
  source.selectedStream = {1, 2};
  source.codec = AV_CODEC_ID_HEVC;
  source.profile = AV_PROFILE_HEVC_MAIN_10;
  source.channels = 2;
  source.channelLayout = AV_CH_FRONT_LEFT | AV_CH_FRONT_RIGHT;
  source.sampleRate = 48000;
  source.bitDepth = 24;
  source.bitrate = 640000;
  return source;
}

AudioOutputDescriptor PcmOutput()
{
  AudioOutputDescriptor output;
  output.route = AudioOutputRoute::PCM;
  output.backend = "backend";
  output.device = "device";
  output.sinkDataFormat = AudioOutputDataFormat::FLOAT;
  output.sinkSampleRate = 48000;
  output.sinkChannelCount = 2;
  output.sinkChannelLayout = AV_CH_FRONT_LEFT | AV_CH_FRONT_RIGHT;
  return output;
}

AudioOutputDescriptor EncodedOutput(AudioOutputRoute route)
{
  AudioOutputDescriptor output;
  output.route = route;
  output.backend = "backend";
  output.device = "device";
  output.sinkDataFormat = AudioOutputDataFormat::RAW;
  output.sinkSampleRate = 192000;
  output.sinkChannelCount = 8;
  output.sinkChannelLayout = AV_CH_LAYOUT_7POINT1;
  output.encodedStreamType = AudioOutputStreamType::TRUEHD;
  output.encodedSampleRate = 48000;
  output.encodedChannelCount = 8;
  return output;
}
} // unnamed namespace

TEST(TestPlayerInfoAudioViewModel, InvalidSnapshotIsEmpty)
{
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{});
  EXPECT_TRUE(view.normalSource.empty());
  EXPECT_TRUE(view.normalOutput.empty());
  EXPECT_TRUE(view.technical.empty());
}

TEST(TestPlayerInfoAudioViewModel, TimingOnlySnapshotIsEmpty)
{
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{Presentation()});
  EXPECT_TRUE(view.normalSource.empty());
  EXPECT_TRUE(view.normalOutput.empty());
  EXPECT_TRUE(view.technical.empty());
}

TEST(TestPlayerInfoAudioViewModel, SourceOnlyPopulatesSource)
{
  auto presentation = Presentation();
  presentation.source = Source();
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_FALSE(view.normalSource.empty());
  EXPECT_TRUE(view.normalOutput.empty());
  ASSERT_NE(FindRow(view.normalSource, PlayerInfoAudioField::FORMAT), nullptr);
  EXPECT_EQ(FindSection(view, PlayerInfoAudioSection::SOURCE) != nullptr, true);
  EXPECT_EQ(FindSection(view, PlayerInfoAudioSection::OUTPUT), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, OutputOnlyPopulatesOutput)
{
  auto presentation = Presentation();
  presentation.output = PcmOutput();
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_TRUE(view.normalSource.empty());
  EXPECT_FALSE(view.normalOutput.empty());
  EXPECT_EQ(FindSection(view, PlayerInfoAudioSection::SOURCE), nullptr);
  EXPECT_NE(FindSection(view, PlayerInfoAudioSection::OUTPUT), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, SourceOptionalsCreateIndependentRows)
{
  auto presentation = Presentation();
  auto source = Source();
  source.profile.reset();
  source.channelLayout.reset();
  source.bitrate.reset();
  presentation.source = source;
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_NE(FindRow(view.normalSource, PlayerInfoAudioField::FORMAT), nullptr);
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::CHANNELS)->value, "2");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::BITRATE), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, SourceUsesReadableLayoutForNormalChannels)
{
  auto presentation = Presentation();
  presentation.source = Source();
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::CHANNELS)->value, "stereo");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::SAMPLE_RATE)->value, "48 kHz");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::BIT_DEPTH)->value, "24-bit");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::BITRATE)->value, "640 kb/s");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::SOURCE, PlayerInfoAudioField::CHANNELS)->value,
      "2");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::SOURCE, PlayerInfoAudioField::CHANNEL_LAYOUT)
          ->value,
      "stereo");
}

TEST(TestPlayerInfoAudioViewModel, PcmUsesSinkFactsAndIgnoresEncodedFacts)
{
  auto presentation = Presentation();
  auto output = PcmOutput();
  output.encodedStreamType = AudioOutputStreamType::TRUEHD;
  output.encodedSampleRate = 192000;
  output.encodedChannelCount = 8;
  presentation.output = output;
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  ASSERT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::FORMAT)->value, "PCM");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::SAMPLE_RATE)->value, "48 kHz");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::ROUTE)->value, "PCM");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::ENCODED_FORMAT),
      nullptr);
}

TEST(TestPlayerInfoAudioViewModel, PcmUsesReadableSinkLayout)
{
  auto presentation = Presentation();
  presentation.output = PcmOutput();
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNELS)->value, "stereo");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::SINK_CHANNELS)
          ->value,
      "2");
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT,
                             PlayerInfoAudioField::SINK_CHANNEL_LAYOUT)
                ->value,
            "stereo");
}

TEST(TestPlayerInfoAudioViewModel, RawUsesEncodedFactsWithoutSinkFallback)
{
  auto presentation = Presentation();
  auto output = EncodedOutput(AudioOutputRoute::RAW);
  output.encodedSampleRate.reset();
  output.encodedChannelCount.reset();
  presentation.output = output;
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::FORMAT)->value, "TrueHD");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::ROUTE)->value, "RAW");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNELS), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::SAMPLE_RATE), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, IecPackedUsesEncodedFactsWithoutSinkLayout)
{
  auto presentation = Presentation();
  presentation.output = EncodedOutput(AudioOutputRoute::IEC_PACKED);
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::FORMAT)->value, "TrueHD");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::ROUTE)->value, "IEC-packed");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNELS)->value, "8");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::SAMPLE_RATE)->value, "48 kHz");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, TechnicalOutputSeparatesSinkAndEncodedFacts)
{
  auto presentation = Presentation();
  presentation.output = EncodedOutput(AudioOutputRoute::RAW);
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::ENCODED_FORMAT)
          ->value,
      "TrueHD");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::SINK_DATA_FORMAT)
          ->value,
      "RAW");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::SINK_SAMPLE_RATE)
          ->value,
      "192000");
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT,
                             PlayerInfoAudioField::SINK_CHANNEL_LAYOUT)
                ->value,
            "7.1");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::BACKEND)->value,
      "backend");
  EXPECT_EQ(
      FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::DEVICE)->value,
      "device");
}

TEST(TestPlayerInfoAudioViewModel, UnknownRouteDoesNotClaimRoute)
{
  auto presentation = Presentation();
  AudioOutputDescriptor output;
  output.sinkDataFormat = AudioOutputDataFormat::UNKNOWN;
  output.sinkSampleRate = 48000;
  output.sinkChannelCount = 2;
  presentation.output = output;
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_TRUE(view.normalOutput.empty());
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoAudioSection::OUTPUT, PlayerInfoAudioField::ROUTE),
            nullptr);
}

TEST(TestPlayerInfoAudioViewModel, ChannelCountDoesNotSynthesizeLayout)
{
  auto presentation = Presentation();
  auto output = PcmOutput();
  output.sinkChannelLayout.reset();
  presentation.output = output;
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNELS)->value, "2");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::CHANNEL_LAYOUT), nullptr);
}

TEST(TestPlayerInfoAudioViewModel, SourceAndOutputRemainIndependent)
{
  auto presentation = Presentation();
  presentation.source = Source();
  presentation.output = EncodedOutput(AudioOutputRoute::IEC_PACKED);
  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_NE(FindSection(view, PlayerInfoAudioSection::SOURCE), nullptr);
  EXPECT_NE(FindSection(view, PlayerInfoAudioSection::OUTPUT), nullptr);
  EXPECT_NE(FindRow(view.normalSource, PlayerInfoAudioField::FORMAT), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoAudioField::FORMAT)->value, "TrueHD");
}

TEST(TestPlayerInfoAudioViewModel, NormalFormatDoesNotDuplicateTrueHdAtmosIdentity)
{
  auto presentation = Presentation();
  auto source = Source();
  source.codec = AV_CODEC_ID_TRUEHD;
  source.profile = AV_PROFILE_TRUEHD_ATMOS;
  presentation.source = source;

  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::FORMAT)->value,
            "Dolby TrueHD + Dolby Atmos");
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoAudioSection::SOURCE, PlayerInfoAudioField::FORMAT)
                ->value,
            "truehd");
}

TEST(TestPlayerInfoAudioViewModel, NormalFormatRetainsDistinctAacProfile)
{
  auto presentation = Presentation();
  auto source = Source();
  source.codec = AV_CODEC_ID_AAC;
  source.profile = AV_PROFILE_AAC_LOW;
  presentation.source = source;

  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::FORMAT)->value, "AAC LC");
}

TEST(TestPlayerInfoAudioViewModel, NormalBitrateUsesDecimalMegabits)
{
  auto presentation = Presentation();
  auto source = Source();
  source.sampleRate = 44100;
  source.bitrate = 4303511;
  presentation.source = source;

  const auto view = BuildPlayerInfoAudioViewModel(PlayerInfoAudioSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::SAMPLE_RATE)->value, "44.1 kHz");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoAudioField::BITRATE)->value, "4.30 Mb/s");
}

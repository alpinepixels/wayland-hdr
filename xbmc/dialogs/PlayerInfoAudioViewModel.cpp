/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayerInfoAudioViewModel.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

#include <array>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

namespace
{
using namespace KODI::AUDIO;

void Add(std::vector<PlayerInfoAudioRow>& rows, PlayerInfoAudioField field, std::string value)
{
  if (!value.empty())
    rows.push_back({field, std::move(value)});
}

void AddSection(std::vector<PlayerInfoAudioSectionModel>& sections,
                PlayerInfoAudioSection section,
                std::vector<PlayerInfoAudioRow> rows)
{
  if (!rows.empty())
    sections.push_back({section, std::move(rows)});
}

std::string CodecName(std::int32_t codec)
{
  const char* name = avcodec_get_name(static_cast<AVCodecID>(codec));
  return name ? name : std::string{};
}

std::string HumanizeCodec(std::string codec)
{
  if (codec == "truehd")
    return "TrueHD";
  if (codec == "ac3")
    return "AC-3";
  if (codec == "eac3")
    return "E-AC-3";
  if (codec == "dts")
    return "DTS";
  if (codec == "aac")
    return "AAC";
  if (codec == "flac")
    return "FLAC";
  if (codec == "alac")
    return "ALAC";
  if (codec == "mp3")
    return "MP3";
  if (codec == "opus")
    return "Opus";
  return codec;
}

bool ContainsCodecIdentity(const std::string& profile, const std::string& codec)
{
  if (codec.empty() || profile.empty())
    return false;

  std::string lowerProfile{profile};
  std::string lowerCodec{codec};
  for (auto& character : lowerProfile)
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  for (auto& character : lowerCodec)
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  return lowerProfile.find(lowerCodec) != std::string::npos;
}

std::string NormalFormat(const std::string& codec, const std::string& profile)
{
  if (codec.empty())
    return profile;
  if (profile.empty() || ContainsCodecIdentity(profile, codec))
    return profile.empty() ? HumanizeCodec(codec) : profile;
  return HumanizeCodec(codec) + " " + profile;
}

std::string SampleRate(std::int64_t rate)
{
  if (rate <= 0)
    return {};

  std::ostringstream value;
  value << std::fixed << std::setprecision(3) << static_cast<double>(rate) / 1000.0;
  auto result = value.str();
  while (!result.empty() && result.back() == '0')
    result.pop_back();
  if (!result.empty() && result.back() == '.')
    result.pop_back();
  return result + " kHz";
}

std::string BitDepth(std::int32_t depth)
{
  return depth > 0 ? std::to_string(depth) + "-bit" : std::string{};
}

std::string Bitrate(std::int64_t bitrate)
{
  if (bitrate <= 0)
    return {};

  std::ostringstream value;
  if (bitrate < 1000)
    return std::to_string(bitrate) + " b/s";
  if (bitrate < 1000000)
  {
    value << std::fixed << std::setprecision(3) << static_cast<double>(bitrate) / 1000.0;
    auto result = value.str();
    while (!result.empty() && result.back() == '0')
      result.pop_back();
    if (!result.empty() && result.back() == '.')
      result.pop_back();
    return result + " kb/s";
  }

  value << std::fixed << std::setprecision(2) << static_cast<double>(bitrate) / 1000000.0;
  return value.str() + " Mb/s";
}

std::string ProfileName(std::int32_t codec, std::int32_t profile)
{
  const char* name = avcodec_profile_name(static_cast<AVCodecID>(codec), profile);
  return name ? name : std::string{};
}

std::string ChannelLayout(std::uint64_t mask)
{
  if (mask == 0)
    return {};

  AVChannelLayout layout{};
  if (av_channel_layout_from_mask(&layout, mask) < 0)
    return {};

  std::array<char, 256> description{};
  const int result = av_channel_layout_describe(&layout, description.data(), description.size());
  av_channel_layout_uninit(&layout);
  return result < 0 ? std::string{} : std::string{description.data()};
}

std::string StreamType(AudioOutputStreamType type)
{
  switch (type)
  {
    case AudioOutputStreamType::AC3:
      return "AC-3";
    case AudioOutputStreamType::EAC3:
      return "E-AC-3";
    case AudioOutputStreamType::TRUEHD:
      return "TrueHD";
    case AudioOutputStreamType::MLP:
      return "MLP";
    case AudioOutputStreamType::DTSHD:
      return "DTS-HD";
    case AudioOutputStreamType::DTSHD_CORE:
      return "DTS-HD Core";
    case AudioOutputStreamType::DTSHD_MA:
      return "DTS-HD MA";
    case AudioOutputStreamType::DTS_512:
      return "DTS (512)";
    case AudioOutputStreamType::DTS_1024:
      return "DTS (1024)";
    case AudioOutputStreamType::DTS_2048:
      return "DTS (2048)";
  }
  return {};
}

std::string Route(AudioOutputRoute route)
{
  switch (route)
  {
    case AudioOutputRoute::PCM:
      return "PCM";
    case AudioOutputRoute::RAW:
      return "RAW";
    case AudioOutputRoute::IEC_PACKED:
      return "IEC-packed";
    case AudioOutputRoute::UNKNOWN:
      return {};
  }
  return {};
}

std::string DataFormat(AudioOutputDataFormat format)
{
  switch (format)
  {
    case AudioOutputDataFormat::U8:
      return "U8";
    case AudioOutputDataFormat::S16BE:
      return "S16BE";
    case AudioOutputDataFormat::S16LE:
      return "S16LE";
    case AudioOutputDataFormat::S16NE:
      return "S16";
    case AudioOutputDataFormat::S32BE:
      return "S32BE";
    case AudioOutputDataFormat::S32LE:
      return "S32LE";
    case AudioOutputDataFormat::S32NE:
      return "S32";
    case AudioOutputDataFormat::S24BE4:
      return "S24BE4";
    case AudioOutputDataFormat::S24LE4:
      return "S24LE4";
    case AudioOutputDataFormat::S24NE4:
      return "S24";
    case AudioOutputDataFormat::S24NE4MSB:
      return "S24 MSB";
    case AudioOutputDataFormat::S24BE3:
      return "S24BE3";
    case AudioOutputDataFormat::S24LE3:
      return "S24LE3";
    case AudioOutputDataFormat::S24NE3:
      return "S24 packed";
    case AudioOutputDataFormat::DOUBLE:
      return "Double";
    case AudioOutputDataFormat::FLOAT:
      return "Float";
    case AudioOutputDataFormat::RAW:
      return "RAW";
    case AudioOutputDataFormat::U8P:
      return "U8 planar";
    case AudioOutputDataFormat::S16NEP:
      return "S16 planar";
    case AudioOutputDataFormat::S32NEP:
      return "S32 planar";
    case AudioOutputDataFormat::S24NE4P:
      return "S24 planar";
    case AudioOutputDataFormat::S24NE4MSBP:
      return "S24 MSB planar";
    case AudioOutputDataFormat::S24NE3P:
      return "S24 packed planar";
    case AudioOutputDataFormat::DOUBLEP:
      return "Double planar";
    case AudioOutputDataFormat::FLOATP:
      return "Float planar";
    case AudioOutputDataFormat::UNKNOWN:
      return {};
  }
  return {};
}

std::string Number(std::int64_t value)
{
  return value <= 0 ? std::string{} : std::to_string(value);
}

void BuildSource(const AudioSourceDescriptor& source, PlayerInfoAudioViewModel& view)
{
  const auto codec = source.codec ? CodecName(*source.codec) : std::string{};
  const auto profile =
      source.codec && source.profile ? ProfileName(*source.codec, *source.profile) : std::string{};
  const auto layout = source.channelLayout ? ChannelLayout(*source.channelLayout) : std::string{};
  Add(view.normalSource, PlayerInfoAudioField::FORMAT,
      NormalFormat(codec, profile));
  Add(view.normalSource, PlayerInfoAudioField::CHANNELS,
      layout.empty() ? (source.channels ? Number(*source.channels) : std::string{}) : layout);
  Add(view.normalSource, PlayerInfoAudioField::SAMPLE_RATE,
      source.sampleRate ? SampleRate(*source.sampleRate) : std::string{});
  Add(view.normalSource, PlayerInfoAudioField::BIT_DEPTH,
      source.bitDepth ? BitDepth(*source.bitDepth) : std::string{});
  Add(view.normalSource, PlayerInfoAudioField::BITRATE,
      source.bitrate ? Bitrate(*source.bitrate) : std::string{});

  std::vector<PlayerInfoAudioRow> technical;
  Add(technical, PlayerInfoAudioField::FORMAT, codec);
  if (source.profile)
    Add(technical, PlayerInfoAudioField::PROFILE,
        profile.empty() ? std::to_string(*source.profile) : profile);
  Add(technical, PlayerInfoAudioField::CHANNELS,
      source.channels ? Number(*source.channels) : std::string{});
  Add(technical, PlayerInfoAudioField::CHANNEL_LAYOUT,
      source.channelLayout ? ChannelLayout(*source.channelLayout) : std::string{});
  Add(technical, PlayerInfoAudioField::SAMPLE_RATE,
      source.sampleRate ? Number(*source.sampleRate) : std::string{});
  Add(technical, PlayerInfoAudioField::BIT_DEPTH,
      source.bitDepth ? Number(*source.bitDepth) : std::string{});
  Add(technical, PlayerInfoAudioField::BITRATE,
      source.bitrate ? Number(*source.bitrate) : std::string{});
  AddSection(view.technical, PlayerInfoAudioSection::SOURCE, std::move(technical));
}

void BuildOutput(const AudioOutputDescriptor& output, PlayerInfoAudioViewModel& view)
{
  const bool encoded =
      output.route == AudioOutputRoute::RAW || output.route == AudioOutputRoute::IEC_PACKED;
  std::vector<PlayerInfoAudioRow> normal;
  std::string format;
  std::string channels;
  std::string sampleRate;
  std::string layout;

  if (output.route == AudioOutputRoute::PCM)
  {
    format = "PCM";
    layout = output.sinkChannelLayout ? ChannelLayout(*output.sinkChannelLayout) : std::string{};
    channels = layout.empty() ? Number(output.sinkChannelCount) : layout;
    sampleRate = SampleRate(output.sinkSampleRate);
  }
  else if (encoded)
  {
    format = output.encodedStreamType ? StreamType(*output.encodedStreamType) : std::string{};
    channels = output.encodedChannelCount ? Number(*output.encodedChannelCount) : std::string{};
    sampleRate = output.encodedSampleRate ? SampleRate(*output.encodedSampleRate) : std::string{};
  }

  Add(normal, PlayerInfoAudioField::FORMAT, format);
  Add(normal, PlayerInfoAudioField::CHANNELS, channels);
  Add(normal, PlayerInfoAudioField::SAMPLE_RATE, sampleRate);
  Add(normal, PlayerInfoAudioField::ROUTE, Route(output.route));
  view.normalOutput = std::move(normal);

  std::vector<PlayerInfoAudioRow> technical;
  Add(technical, PlayerInfoAudioField::ROUTE, Route(output.route));
  if (encoded)
  {
    Add(technical, PlayerInfoAudioField::ENCODED_FORMAT,
        output.encodedStreamType ? StreamType(*output.encodedStreamType) : std::string{});
    Add(technical, PlayerInfoAudioField::SAMPLE_RATE,
        output.encodedSampleRate ? Number(*output.encodedSampleRate) : std::string{});
    Add(technical, PlayerInfoAudioField::CHANNELS,
        output.encodedChannelCount ? Number(*output.encodedChannelCount) : std::string{});
  }
  Add(technical, PlayerInfoAudioField::SINK_DATA_FORMAT, DataFormat(output.sinkDataFormat));
  Add(technical, PlayerInfoAudioField::SINK_SAMPLE_RATE, Number(output.sinkSampleRate));
  Add(technical, PlayerInfoAudioField::SINK_CHANNELS, Number(output.sinkChannelCount));
  Add(technical, PlayerInfoAudioField::SINK_CHANNEL_LAYOUT,
      output.sinkChannelLayout ? ChannelLayout(*output.sinkChannelLayout) : std::string{});
  Add(technical, PlayerInfoAudioField::BACKEND, output.backend);
  Add(technical, PlayerInfoAudioField::DEVICE, output.device);
  AddSection(view.technical, PlayerInfoAudioSection::OUTPUT, std::move(technical));
}
} // unnamed namespace

PlayerInfoAudioViewModel BuildPlayerInfoAudioViewModel(const PlayerInfoAudioSnapshot& snapshot)
{
  PlayerInfoAudioViewModel view;
  if (!snapshot.IsValid())
    return view;

  const auto& presentation = snapshot.Presentation();
  if (presentation.source)
    BuildSource(*presentation.source, view);
  if (presentation.output)
    BuildOutput(*presentation.output, view);
  return view;
}

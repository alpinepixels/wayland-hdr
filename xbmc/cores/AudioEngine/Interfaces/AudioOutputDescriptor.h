/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace KODI::AUDIO
{

enum class AudioOutputRoute : std::uint8_t
{
  UNKNOWN,
  PCM,
  RAW,
  IEC_PACKED,
};

enum class AudioOutputDataFormat : std::uint8_t
{
  UNKNOWN,
  U8,
  S16BE,
  S16LE,
  S16NE,
  S32BE,
  S32LE,
  S32NE,
  S24BE4,
  S24LE4,
  S24NE4,
  S24NE4MSB,
  S24BE3,
  S24LE3,
  S24NE3,
  DOUBLE,
  FLOAT,
  RAW,
  U8P,
  S16NEP,
  S32NEP,
  S24NE4P,
  S24NE4MSBP,
  S24NE3P,
  DOUBLEP,
  FLOATP,
};

enum class AudioOutputStreamType : std::uint8_t
{
  AC3,
  DTS_512,
  DTS_1024,
  DTS_2048,
  DTSHD,
  DTSHD_CORE,
  EAC3,
  MLP,
  TRUEHD,
  DTSHD_MA,
};

struct AudioOutputDescriptor
{
  AudioOutputRoute route{AudioOutputRoute::UNKNOWN};

  std::string backend;
  std::string device;

  AudioOutputDataFormat sinkDataFormat{AudioOutputDataFormat::UNKNOWN};
  std::uint32_t sinkSampleRate{0};
  std::uint32_t sinkChannelCount{0};
  std::optional<std::uint64_t> sinkChannelLayout;

  std::optional<AudioOutputStreamType> encodedStreamType;
  std::optional<std::uint32_t> encodedSampleRate;
  std::optional<std::uint32_t> encodedChannelCount;

  friend bool operator==(const AudioOutputDescriptor&, const AudioOutputDescriptor&) = default;
};

} // namespace KODI::AUDIO

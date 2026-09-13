/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <optional>

namespace KODI::AUDIO
{

struct SelectedStreamIdentity
{
  std::int64_t demuxerId{-1};
  std::int64_t uniqueId{0};

  bool IsValid() const
  {
    return demuxerId >= 0 && uniqueId > 0;
  }

  friend bool operator==(const SelectedStreamIdentity&, const SelectedStreamIdentity&) = default;
};

// Immutable source facts carried across the VideoPlayer/AudioEngine boundary.
struct AudioSourceDescriptor
{
  SelectedStreamIdentity selectedStream{};
  std::optional<std::int32_t> codec;
  std::optional<std::int32_t> profile;
  std::optional<std::int32_t> channels;
  std::optional<std::uint64_t> channelLayout;
  std::optional<std::int32_t> sampleRate;
  std::optional<std::int32_t> bitDepth;
  std::optional<std::int32_t> bitrate;

  bool IsValid() const
  {
    return selectedStream.IsValid() && codec.has_value();
  }

  friend bool operator==(const AudioSourceDescriptor&, const AudioSourceDescriptor&) = default;
};

} // namespace KODI::AUDIO

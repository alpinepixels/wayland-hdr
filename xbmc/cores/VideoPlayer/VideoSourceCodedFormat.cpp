/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoSourceCodedFormat.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <utility>

namespace KODI::VIDEO
{
namespace
{
VideoSourceCodedFact MakeKnown(std::string value, VideoSourceFactOrigin origin)
{
  return {std::move(value), VideoSourceFactAvailability::KNOWN, origin};
}

VideoSourceCodedFact MakeUnresolved(VideoSourceFactOrigin origin)
{
  return {{}, VideoSourceFactAvailability::UNRESOLVED, origin};
}

std::string NormalizeName(std::string_view name)
{
  std::string normalized;
  normalized.reserve(name.size());

  bool pendingSeparator = false;
  for (const unsigned char character : name)
  {
    if (std::isspace(character) || character == '_' || character == '-')
    {
      pendingSeparator = !normalized.empty();
      continue;
    }

    if (pendingSeparator)
    {
      normalized.push_back('-');
      pendingSeparator = false;
    }
    normalized.push_back(static_cast<char>(std::tolower(character)));
  }

  return normalized;
}

std::string H264LevelName(int level)
{
  constexpr std::array<int, 18> levels{10, 12, 13, 20, 21, 22, 30, 31, 32,
                                       40, 41, 42, 50, 51, 52, 60, 61, 62};
  if (std::find(levels.begin(), levels.end(), level) == levels.end())
    return {};

  const int major = level / 10;
  const int minor = level % 10;
  return minor == 0 ? std::to_string(major)
                    : std::to_string(major) + "." + std::to_string(minor);
}

std::string HevcLevelName(int level)
{
  constexpr std::array<std::pair<int, std::string_view>, 14> levels{{
      {30, "1"},   {60, "2"},   {63, "2.1"}, {90, "3"},   {93, "3.1"}, {120, "4"},
      {123, "4.1"}, {126, "4.2"}, {150, "5"}, {153, "5.1"}, {156, "5.2"}, {180, "6"},
      {183, "6.1"}, {186, "6.2"},
  }};

  const auto match = std::find_if(levels.begin(), levels.end(),
                                  [level](const auto& entry) { return entry.first == level; });
  return match == levels.end() ? std::string{} : std::string{match->second};
}

VideoSourceCodedFact NormalizeProfile(AVCodecID codec, int profile)
{
  if (profile == AV_PROFILE_UNKNOWN)
    return {};

  const char* name = avcodec_profile_name(codec, profile);
  if (!name || *name == '\0')
    return MakeUnresolved(VideoSourceFactOrigin::STREAM);

  return MakeKnown(NormalizeName(name), VideoSourceFactOrigin::STREAM);
}

VideoSourceCodedFact NormalizeLevel(AVCodecID codec, int level)
{
  if (level == AV_LEVEL_UNKNOWN)
    return {};

  std::string name;
  switch (codec)
  {
    case AV_CODEC_ID_H264:
      name = H264LevelName(level);
      break;
    case AV_CODEC_ID_HEVC:
      name = HevcLevelName(level);
      break;
    default:
      break;
  }

  return name.empty() ? MakeUnresolved(VideoSourceFactOrigin::STREAM)
                      : MakeKnown(std::move(name), VideoSourceFactOrigin::STREAM);
}

bool HasFormatAlias(std::string_view formatName, std::string_view alias)
{
  size_t begin = 0;
  while (begin <= formatName.size())
  {
    const size_t end = formatName.find(',', begin);
    std::string_view token = formatName.substr(begin, end == std::string_view::npos
                                                         ? std::string_view::npos
                                                         : end - begin);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front())))
      token.remove_prefix(1);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())))
      token.remove_suffix(1);
    if (token == alias)
      return true;
    if (end == std::string_view::npos)
      break;
    begin = end + 1;
  }

  return false;
}

bool HasAnyFormatAlias(std::string_view formatName,
                       const std::array<std::string_view, 8>& aliases)
{
  return std::any_of(aliases.begin(), aliases.end(),
                     [formatName](const auto alias) { return HasFormatAlias(formatName, alias); });
}
} // unnamed namespace

VideoSourceCodedFormat NormalizeVideoSourceCodedFormat(AVCodecID codec, int profile, int level)
{
  VideoSourceCodedFormat result;
  if (codec != AV_CODEC_ID_NONE)
  {
    const char* name = avcodec_get_name(codec);
    if (name && *name != '\0' && std::string_view{name} != "unknown")
      result.codec = MakeKnown(NormalizeName(name), VideoSourceFactOrigin::STREAM);
    else
      result.codec = MakeUnresolved(VideoSourceFactOrigin::STREAM);
  }

  result.profile = NormalizeProfile(codec, profile);
  result.level = NormalizeLevel(codec, level);
  return result;
}

VideoSourceCodedFact NormalizeVideoSourceContainerFormat(std::string_view formatName)
{
  if (formatName.empty())
    return {};

  if (HasFormatAlias(formatName, "matroska"))
    return MakeKnown("matroska-webm", VideoSourceFactOrigin::DEMUXER);

  constexpr std::array<std::string_view, 8> isoAliases{
      "mov", "mp4", "m4a", "3gp", "3g2", "mj2", "ismv", "f4v"};
  if (HasAnyFormatAlias(formatName, isoAliases))
    return MakeKnown("iso-base-media", VideoSourceFactOrigin::DEMUXER);

  if (HasFormatAlias(formatName, "mpegts"))
    return MakeKnown("mpeg-ts", VideoSourceFactOrigin::DEMUXER);
  if (HasFormatAlias(formatName, "avi"))
    return MakeKnown("avi", VideoSourceFactOrigin::DEMUXER);
  if (HasFormatAlias(formatName, "flv"))
    return MakeKnown("flv", VideoSourceFactOrigin::DEMUXER);

  return MakeUnresolved(VideoSourceFactOrigin::DEMUXER);
}

} // namespace KODI::VIDEO

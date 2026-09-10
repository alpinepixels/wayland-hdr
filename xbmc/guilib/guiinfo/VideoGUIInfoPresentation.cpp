/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoGUIInfoPresentation.h"

#include "utils/StringUtils.h"

#include <vector>

namespace KODI::GUILIB::GUIINFO
{
namespace
{
std::string FriendlyCodec(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  const auto value = GetPresentationCodedFactValue(fact);
  if (value.empty())
    return {};

  if (value == "hevc")
    return "HEVC";
  if (value == "h264")
    return "H.264";
  if (value == "av1")
    return "AV1";
  if (value == "vp9")
    return "VP9";
  if (value == "mpeg2video")
    return "MPEG-2";
  return value;
}

std::string FriendlyProfile(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  const auto value = GetPresentationCodedFactValue(fact);
  if (value.empty())
    return {};

  if (value == "main")
    return "Main";
  if (value == "main-10")
    return "Main 10";
  if (value == "high")
    return "High";
  return value;
}

std::string FriendlyContainer(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  const auto value = GetPresentationCodedFactValue(fact);
  if (value.empty())
    return {};

  if (value == "matroska-webm")
    return "MKV/WebM";
  if (value == "iso-base-media")
    return "MP4/MOV";
  if (value == "mpeg-ts")
    return "MPEG-TS";
  if (value == "avi")
    return "AVI";
  if (value == "flv")
    return "FLV";
  return value;
}
} // unnamed namespace

std::string GetPresentationCodedFactValue(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  return fact.availability == KODI::VIDEO::VideoSourceFactAvailability::KNOWN ? fact.value
                                                                                : std::string{};
}

std::string FormatPresentationCodedSource(const KODI::VIDEO::VideoSourceCodedFormat& coded)
{
  std::vector<std::string> codecParts;
  const auto codec = FriendlyCodec(coded.codec);
  const auto profile = FriendlyProfile(coded.profile);
  const auto container = FriendlyContainer(coded.container);

  if (!codec.empty())
    codecParts.emplace_back(codec);
  if (!profile.empty())
    codecParts.emplace_back(profile);

  std::string result = StringUtils::Join(codecParts, " ");
  if (!container.empty())
  {
    if (!result.empty())
      result += " • ";
    result += container;
  }
  return result;
}

} // namespace KODI::GUILIB::GUIINFO

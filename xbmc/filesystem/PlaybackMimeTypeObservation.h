/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <string>

inline constexpr std::size_t MAX_PLAYBACK_MIME_SOURCE_URL = 4096;
inline constexpr std::size_t MAX_PLAYBACK_MIME_USER_AGENT = 1024;
inline constexpr std::size_t MAX_PLAYBACK_MIME_TYPE = 256;

// A successful MIME lookup scoped to one playback preparation. This is deliberately a value
// carried by CPlayerOptions, not a path cache: the exact source and lookup context must still match
// when the player performs its normal MIME setup.
struct CPlaybackMimeTypeObservation
{
  std::string sourceUrl;
  std::string userAgent;
  std::string mimeType;
  bool contentLookup{false};

  void Reset()
  {
    sourceUrl.clear();
    userAgent.clear();
    mimeType.clear();
    contentLookup = false;
  }

  bool IsValid() const
  {
    return !sourceUrl.empty() && sourceUrl.size() <= MAX_PLAYBACK_MIME_SOURCE_URL &&
           userAgent.size() <= MAX_PLAYBACK_MIME_USER_AGENT && !mimeType.empty() &&
           mimeType.size() <= MAX_PLAYBACK_MIME_TYPE;
  }
};

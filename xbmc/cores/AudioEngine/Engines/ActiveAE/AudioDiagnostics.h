/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/log.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

namespace ActiveAE
{

inline bool IsAudioForensicTraceValueEnabled(const char* value)
{
  return value != nullptr && std::strcmp(value, "1") == 0;
}

inline bool IsAudioForensicTraceEnabled()
{
  static std::once_flag once;
  static bool enabled{false};

  std::call_once(once, []
  {
    enabled = IsAudioForensicTraceValueEnabled(
        std::getenv("KODI_AUDIO_FORENSIC_TRACE"));
  });

  return enabled;
}

template<typename... Args>
inline void LogAudioForensic(fmt::format_string<Args...> format, Args&&... args)
{
  if (IsAudioForensicTraceEnabled())
    CLog::Log(LOGDEBUG, format, std::forward<Args>(args)...);
}

} // namespace ActiveAE

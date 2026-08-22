/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - see LICENSES/README.md
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO
{
/*! \brief Diagnostic-only reason for a video lifetime transition. */
enum class VideoLifecycleTransitionReason : uint8_t
{
  OPEN,
  FLUSH,
  SEEK,
  DECODER_RESET,
  FORMAT_CHANGE,
  STREAM_RECONFIGURE,
  OUTPUT_RECONFIGURE,
  SHUTDOWN,
  UNKNOWN,
};

[[nodiscard]] constexpr const char* VideoLifecycleTransitionReasonName(
    VideoLifecycleTransitionReason reason) noexcept
{
  switch (reason)
  {
    case VideoLifecycleTransitionReason::OPEN:
      return "OPEN";
    case VideoLifecycleTransitionReason::FLUSH:
      return "FLUSH";
    case VideoLifecycleTransitionReason::SEEK:
      return "SEEK";
    case VideoLifecycleTransitionReason::DECODER_RESET:
      return "DECODER_RESET";
    case VideoLifecycleTransitionReason::FORMAT_CHANGE:
      return "FORMAT_CHANGE";
    case VideoLifecycleTransitionReason::STREAM_RECONFIGURE:
      return "STREAM_RECONFIGURE";
    case VideoLifecycleTransitionReason::OUTPUT_RECONFIGURE:
      return "OUTPUT_RECONFIGURE";
    case VideoLifecycleTransitionReason::SHUTDOWN:
      return "SHUTDOWN";
    case VideoLifecycleTransitionReason::UNKNOWN:
      return "UNKNOWN";
  }
  return "UNKNOWN";
}
} // namespace KODI::VIDEO

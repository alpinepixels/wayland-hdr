/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::WINDOWING
{

enum class RuntimeOutputDomain
{
  SDR,
  HDR,
};

enum class RuntimeOutputParticipants
{
  GUI_ONLY,
  VIDEO_GUI,
};

enum class RuntimeContentRequirement
{
  NONE,
  SDR,
  HDR,
};

//! Immutable application-level output intent. It describes a desired domain and participants,
//! not a native recipe, physical target, or transition state.
struct RuntimeOutputRequest
{
  uint64_t generation{};
  RuntimeOutputDomain domain{RuntimeOutputDomain::SDR};
  RuntimeOutputParticipants participants{RuntimeOutputParticipants::GUI_ONLY};

  [[nodiscard]] bool IsValid() const noexcept { return generation != 0; }
  friend bool operator==(const RuntimeOutputRequest&, const RuntimeOutputRequest&) = default;
};

} // namespace KODI::WINDOWING

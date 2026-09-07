/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

namespace KODI::WINDOWING
{

//! Identity of one platform presentation-surface instance.
struct PresentationSurfaceIdentity
{
  std::uint64_t generation{0};

  [[nodiscard]] bool IsValid() const { return generation != 0; }
  bool operator==(const PresentationSurfaceIdentity&) const = default;
};

} // namespace KODI::WINDOWING

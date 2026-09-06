/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayOutput.h"

namespace KODI
{
namespace WINDOWING
{

struct PhysicalDisplayModeResolutionProjection
{
  CSizeInt pixelExtent;
  float refreshRate{0.0f};

  bool operator==(const PhysicalDisplayModeResolutionProjection&) const = default;
};

[[nodiscard]] PhysicalDisplayModeResolutionProjection ProjectPhysicalDisplayMode(
    const PhysicalDisplayMode& mode);

} // namespace WINDOWING
} // namespace KODI

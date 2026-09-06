/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Output.h"
#include "windowing/DisplayOutput.h"

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

//! Convert one observed Wayland output into a platform-neutral snapshot.
[[nodiscard]] DisplayOutputSnapshot BuildDisplayOutputSnapshot(const COutput& output);

//! Convert an observed mode without changing its exact milli-Hz refresh value.
[[nodiscard]] PhysicalDisplayMode ConvertDisplayOutputMode(const COutput::Mode& mode,
                                                            bool current,
                                                            bool preferred);

//! Convert exact milli-Hz refresh to the legacy RESOLUTION_INFO representation.
[[nodiscard]] float ConvertDisplayOutputRefreshRate(std::int32_t refreshMilliHz);

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Output.h"

#include <cstddef>
#include <memory>
#include <set>

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

enum class DisplayOutputAuthorityState
{
  UNAVAILABLE,
  AUTHORITATIVE,
  AMBIGUOUS,
};

struct DisplayOutputAuthoritySelection
{
  DisplayOutputAuthorityState state{DisplayOutputAuthorityState::UNAVAILABLE};
  std::shared_ptr<COutput> output;
};

[[nodiscard]] DisplayOutputAuthorityState ClassifyDisplayOutputAuthorityCount(
    std::size_t enteredOutputCount);

[[nodiscard]] DisplayOutputAuthoritySelection SelectObservedDisplayOutput(
    const std::set<std::shared_ptr<COutput>>& enteredOutputs);

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI

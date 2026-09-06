/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplayOutputAuthority.h"

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

DisplayOutputAuthorityState ClassifyDisplayOutputAuthorityCount(std::size_t enteredOutputCount)
{
  if (enteredOutputCount == 0)
    return DisplayOutputAuthorityState::UNAVAILABLE;
  if (enteredOutputCount == 1)
    return DisplayOutputAuthorityState::AUTHORITATIVE;
  return DisplayOutputAuthorityState::AMBIGUOUS;
}

DisplayOutputAuthoritySelection SelectObservedDisplayOutput(
    const std::set<std::shared_ptr<COutput>>& enteredOutputs)
{
  const auto state = ClassifyDisplayOutputAuthorityCount(enteredOutputs.size());
  if (state != DisplayOutputAuthorityState::AUTHORITATIVE)
    return {state, {}};

  return {state, *enteredOutputs.begin()};
}

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI

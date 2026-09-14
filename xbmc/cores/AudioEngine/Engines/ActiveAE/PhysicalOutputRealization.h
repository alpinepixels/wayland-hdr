/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEAudioFormat.h"

#include <cstdint>
#include <string>

namespace ActiveAE
{

struct PhysicalOutputRealization
{
  std::uint64_t incarnation{0};
  std::string backend;
  std::string openedDevice;
  AEAudioFormat format;
};

} // namespace ActiveAE

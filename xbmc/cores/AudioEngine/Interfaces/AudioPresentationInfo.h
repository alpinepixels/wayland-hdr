/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <optional>

#include "cores/AudioEngine/Interfaces/AudioOutputDescriptor.h"
#include "cores/AudioEngine/Interfaces/AudioSourceDescriptor.h"

namespace KODI::AUDIO
{

// Immutable exact-current audio presentation facts. Ownership and
// qualification machinery remain inside the audio engine.
struct AudioPresentationInfo
{
  double presentationHeadPtsMs{0.0};
  std::optional<AudioSourceDescriptor> source;
  std::optional<AudioOutputDescriptor> output;
};

} // namespace KODI::AUDIO

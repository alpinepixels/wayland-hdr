/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AudioPresentationInfo.h"

class PlayerInfoAudioSnapshot
{
public:
  PlayerInfoAudioSnapshot() = default;
  explicit PlayerInfoAudioSnapshot(KODI::AUDIO::AudioPresentationInfo presentation);

  [[nodiscard]] const KODI::AUDIO::AudioPresentationInfo& Presentation() const noexcept;
  [[nodiscard]] bool IsValid() const noexcept;

private:
  KODI::AUDIO::AudioPresentationInfo m_presentation;
  bool m_valid{false};
};

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayerInfoAudioSnapshot.h"

#include <utility>

PlayerInfoAudioSnapshot::PlayerInfoAudioSnapshot(KODI::AUDIO::AudioPresentationInfo presentation)
  : m_presentation(std::move(presentation)),
    m_valid(true)
{
}

const KODI::AUDIO::AudioPresentationInfo& PlayerInfoAudioSnapshot::Presentation() const noexcept
{
  return m_presentation;
}

bool PlayerInfoAudioSnapshot::IsValid() const noexcept
{
  return m_valid;
}

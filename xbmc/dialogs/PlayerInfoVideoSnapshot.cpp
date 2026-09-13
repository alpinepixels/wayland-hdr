/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayerInfoVideoSnapshot.h"

#include <utility>

PlayerInfoVideoSnapshot::PlayerInfoVideoSnapshot(KODI::VIDEO::VideoPresentationInfo presentation)
  : m_presentation(std::move(presentation))
{
}

const KODI::VIDEO::VideoPresentationInfo& PlayerInfoVideoSnapshot::Presentation() const noexcept
{
  return m_presentation;
}

bool PlayerInfoVideoSnapshot::IsValid() const noexcept
{
  return m_presentation.IsValid();
}

bool PlayerInfoVideoSnapshot::IsCurrent() const noexcept
{
  return m_presentation.IsCurrent();
}

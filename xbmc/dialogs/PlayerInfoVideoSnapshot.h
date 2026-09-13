/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoPresentationInfo.h"

class PlayerInfoVideoSnapshot
{
public:
  PlayerInfoVideoSnapshot() = default;
  explicit PlayerInfoVideoSnapshot(KODI::VIDEO::VideoPresentationInfo presentation);

  [[nodiscard]] const KODI::VIDEO::VideoPresentationInfo& Presentation() const noexcept;
  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] bool IsCurrent() const noexcept;

private:
  KODI::VIDEO::VideoPresentationInfo m_presentation;
};

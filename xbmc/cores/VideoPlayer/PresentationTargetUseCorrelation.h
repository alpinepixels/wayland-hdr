/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetIdentity.h"

namespace KODI::VIDEO
{

//! Immutable correlation between one common target lifetime and a consumer use.
struct PresentationTargetUseCorrelation
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;

  [[nodiscard]] bool IsValid() const
  {
    return targetGeneration.IsValid() && targetIdentity.IsValid();
  }

  bool operator==(const PresentationTargetUseCorrelation&) const = default;
};

} // namespace KODI::VIDEO

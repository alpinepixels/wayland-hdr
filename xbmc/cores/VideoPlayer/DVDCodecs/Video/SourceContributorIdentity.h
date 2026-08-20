/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

// Identifies the exact compressed source packet that contributed to a decoded
// image in one demux timeline. It is provenance, not a decoded-picture or
// presentation identity.
struct SourceContributorIdentity
{
  uint64_t packetSequence{0};
  uint64_t timelineGeneration{0};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    return packetSequence != 0 && timelineGeneration != 0;
  }

  constexpr void Reset() noexcept
  {
    packetSequence = 0;
    timelineGeneration = 0;
  }

  friend constexpr bool operator==(const SourceContributorIdentity&,
                                   const SourceContributorIdentity&) = default;
};

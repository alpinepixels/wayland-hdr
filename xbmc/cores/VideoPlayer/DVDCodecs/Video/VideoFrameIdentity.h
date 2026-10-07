/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

struct VideoPictureIdentity
{
  uint32_t epoch{0};
  uint64_t sequence{0};
  uint64_t timelineGeneration{0};

  constexpr bool operator==(const VideoPictureIdentity&) const = default;

  [[nodiscard]] constexpr bool HasDecodedIdentity() const noexcept
  {
    return epoch != 0 && sequence != 0;
  }

  [[nodiscard]] constexpr bool HasTimelineIdentity() const noexcept
  {
    return timelineGeneration != 0;
  }

  [[nodiscard]] constexpr bool IsPresentationAdmissible() const noexcept
  {
    return HasDecodedIdentity() && HasTimelineIdentity();
  }

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    return HasDecodedIdentity();
  }

  void Reset()
  {
    epoch = 0;
    sequence = 0;
    timelineGeneration = 0;
  }
};

// Identifies the lifetime in which a decoded picture may be published.
// Sequence belongs to an exact frame and intentionally is not part of this
// value, so producer lead over the currently presented frame remains valid.
struct VideoSourceLifetimeIdentity
{
  uint32_t epoch{0};
  uint64_t timelineGeneration{0};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    return epoch != 0 && timelineGeneration != 0;
  }

  [[nodiscard]] static constexpr VideoSourceLifetimeIdentity FromPicture(
      const VideoPictureIdentity& picture) noexcept
  {
    return {picture.epoch, picture.timelineGeneration};
  }

  constexpr bool operator==(const VideoSourceLifetimeIdentity&) const = default;
};

inline bool AssignDecodedPictureIdentity(VideoPictureIdentity& identity,
                                         uint32_t currentEpoch,
                                         uint64_t& nextSequence)
{
  if (currentEpoch == 0 || (identity.epoch != 0 && identity.epoch != currentEpoch))
    return false;

  ++nextSequence;
  if (nextSequence == 0)
    ++nextSequence;

  identity.epoch = currentEpoch;
  identity.sequence = nextSequence;
  return true;
}

inline bool AssignDecodedPictureIdentity(VideoPictureIdentity& identity,
                                         uint32_t currentEpoch,
                                         uint64_t currentTimelineGeneration,
                                         uint64_t& nextSequence)
{
  if (currentTimelineGeneration == 0 || (identity.timelineGeneration != 0 &&
                                         identity.timelineGeneration != currentTimelineGeneration))
    return false;

  if (!AssignDecodedPictureIdentity(identity, currentEpoch, nextSequence))
    return false;

  identity.timelineGeneration = currentTimelineGeneration;
  return true;
}

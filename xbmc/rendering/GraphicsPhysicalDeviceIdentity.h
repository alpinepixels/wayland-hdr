/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <limits>

namespace KODI::RENDERING
{

/*!
 * \brief Stable kernel graphics-device identity shared by native domains.
 *
 * The value is normalized from a DRM character-device major/minor pair. It is
 * deliberately independent of API handles, context lifetimes, and device
 * names. Zero is reserved for unavailable or unproven identity.
 */
struct GraphicsPhysicalDeviceIdentity
{
  uint64_t value{};

  constexpr GraphicsPhysicalDeviceIdentity() = default;
  constexpr GraphicsPhysicalDeviceIdentity(uint64_t value) : value(value) {}

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }

  [[nodiscard]] static constexpr GraphicsPhysicalDeviceIdentity FromDrmDeviceNumbers(
      uint64_t major, uint64_t minor)
  {
    if (major > std::numeric_limits<uint32_t>::max() ||
        minor > std::numeric_limits<uint32_t>::max())
      return {};
    return {((major + 1U) << 32U) | (minor + 1U)};
  }

  static const GraphicsPhysicalDeviceIdentity UNKNOWN;

  friend constexpr bool operator==(const GraphicsPhysicalDeviceIdentity&,
                                   const GraphicsPhysicalDeviceIdentity&) = default;
};

inline constexpr GraphicsPhysicalDeviceIdentity GraphicsPhysicalDeviceIdentity::UNKNOWN{};

} // namespace KODI::RENDERING

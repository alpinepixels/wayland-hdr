/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Exact incarnation of one renderer-local slot. */
struct RendererSlotHandle
{
  std::size_t index{};
  uint64_t generation{};

  [[nodiscard]] bool IsValid() const { return generation != 0; }

  [[nodiscard]] bool operator==(const RendererSlotHandle& other) const
  {
    return index == other.index && generation == other.generation;
  }

  [[nodiscard]] bool operator!=(const RendererSlotHandle& other) const { return !(*this == other); }
};

} // namespace KODI::VIDEO::LIBPLACEBO

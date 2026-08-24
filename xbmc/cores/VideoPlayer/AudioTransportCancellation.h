/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once
#include <atomic>
#include <cstdint>

class CAudioTransportCancellation
{
public:
  using Generation = uint64_t;

  [[nodiscard]] Generation Capture() const noexcept
  {
    return m_generation.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool IsCancelled(Generation generation) const noexcept
  {
    return m_generation.load(std::memory_order_acquire) != generation;
  }

  void Cancel() noexcept
  {
    m_generation.fetch_add(1, std::memory_order_acq_rel);
  }

private:
  std::atomic<Generation> m_generation{1};
};

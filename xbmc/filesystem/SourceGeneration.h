/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace XFILE
{

/*! \brief Identity for source work that must not outlive a source generation. */
class CSourceGeneration final
{
  struct State
  {
    std::atomic<uint64_t> value{0};
  };

public:
  class Token
  {
  public:
    Token() = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_state != nullptr; }
    [[nodiscard]] uint64_t Value() const noexcept { return m_value; }
    [[nodiscard]] bool IsCurrent() const noexcept
    {
      return IsValid() && m_state->value.load(std::memory_order_acquire) == m_value;
    }

  private:
    friend class CSourceGeneration;
    Token(std::shared_ptr<State> state, uint64_t value) : m_state(std::move(state)), m_value(value)
    {
    }

    std::shared_ptr<State> m_state;
    uint64_t m_value{0};
  };

  CSourceGeneration() : m_state(std::make_shared<State>()) {}

  [[nodiscard]] Token Advance() noexcept
  {
    auto value = m_state->value.load(std::memory_order_acquire);
    while (true)
    {
      auto next = value + 1;
      if (next == 0)
        next = 1;
      if (m_state->value.compare_exchange_weak(value, next, std::memory_order_acq_rel,
                                               std::memory_order_acquire))
        return Token(m_state, next);
    }
  }

  void Revoke() noexcept
  {
    auto value = m_state->value.load(std::memory_order_acquire);
    while (true)
    {
      auto next = value + 1;
      if (next == 0)
        next = 1;
      if (m_state->value.compare_exchange_weak(value, next, std::memory_order_acq_rel,
                                               std::memory_order_acquire))
        return;
    }
  }

  [[nodiscard]] Token Current() const noexcept
  {
    const auto value = m_state->value.load(std::memory_order_acquire);
    return value == 0 ? Token{} : Token(m_state, value);
  }

  [[nodiscard]] Token FromValue(uint64_t value) const noexcept
  {
    return value == 0 ? Token{} : Token(m_state, value);
  }

private:
  std::shared_ptr<State> m_state;
};

} // namespace XFILE

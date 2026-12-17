/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <thread>

namespace KODI::RENDERING::VULKAN
{
//! Single-holder CPU operation order for one runtime object.
//!
//! The owner's own transactions take it without waiting (TryAcquire) and report BUSY when it is
//! held. A consumer holding a lease into the owner's state takes it with EnterLeaseOperation,
//! which waits for the exact current holder's Release() and never for a time interval. A thread
//! that already holds the order re-enters without acquiring, so a lease operation issued inside
//! the owner's own transaction cannot wait on itself.
//!
//! Waiting is deadlock-free only while no holder waits on another party: the owner's
//! transactions are nonblocking, and a lease operation acquires nothing else while inside.
class VulkanOperationOrderGate final
{
public:
  VulkanOperationOrderGate() = default;
  VulkanOperationOrderGate(const VulkanOperationOrderGate&) = delete;
  VulkanOperationOrderGate& operator=(const VulkanOperationOrderGate&) = delete;

  //! Nonblocking. Fails while held by any thread, including the caller.
  [[nodiscard]] bool TryAcquire() noexcept
  {
    unsigned expected = 0;
    if (!m_state.compare_exchange_strong(expected, HELD, std::memory_order_acquire,
                                         std::memory_order_relaxed))
      return false;
    m_owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    return true;
  }

  //! Returns true when this call acquired the order and must be paired with Release().
  //! Returns false when the calling thread already holds it; nothing is acquired then.
  [[nodiscard]] bool EnterLeaseOperation() noexcept
  {
    if (HeldByCurrentThread())
      return false;
    for (;;)
    {
      unsigned expected = 0;
      if (m_state.compare_exchange_strong(expected, HELD, std::memory_order_acquire,
                                           std::memory_order_relaxed))
        break;
      // Blocks until the held state changes. No timeout. A wake-request bit
      // carries no ownership and does not authorize entry.
      m_state.wait(expected, std::memory_order_relaxed);
    }
    m_owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    return true;
  }

  //! Arm a one-shot release wake for a contested owner operation. True means
  //! the current (or a subsequently acquired) holder owns the notification;
  //! false means no holder remains and the requester must arrange its own wake.
  //! The bit and ownership share one atomic state so release cannot slip
  //! between the held check and registration.
  [[nodiscard]] bool RequestReleaseWake() noexcept
  {
    unsigned state = m_state.load(std::memory_order_acquire);
    while ((state & HELD) != 0)
    {
      if ((state & RELEASE_WAKE) != 0)
        return true;
      if (m_state.compare_exchange_weak(state, state | RELEASE_WAKE,
                                        std::memory_order_acq_rel, std::memory_order_acquire))
        return true;
    }
    return false;
  }

  //! Return true exactly once for an armed owner wake. Notify outside the
  //! operation order; this is CPU progress evidence, never GPU completion.
  bool Release() noexcept
  {
    m_owner.store(std::thread::id{}, std::memory_order_relaxed);
    const auto state = m_state.exchange(0, std::memory_order_acq_rel);
    m_state.notify_all();
    return (state & RELEASE_WAKE) != 0;
  }

  [[nodiscard]] bool IsHeld() const noexcept
  {
    return (m_state.load(std::memory_order_acquire) & HELD) != 0;
  }

  //! Only the holding thread stores its own id, and it clears it before releasing, so a thread
  //! can observe its own id here only while it is the holder.
  [[nodiscard]] bool HeldByCurrentThread() const noexcept
  {
    return IsHeld() && m_owner.load(std::memory_order_relaxed) == std::this_thread::get_id();
  }

private:
  static constexpr unsigned HELD = 1;
  static constexpr unsigned RELEASE_WAKE = 2;
  std::atomic<unsigned> m_state{0};
  std::atomic<std::thread::id> m_owner{};
};
} // namespace KODI::RENDERING::VULKAN

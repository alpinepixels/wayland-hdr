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
    bool expected = false;
    if (!m_active.compare_exchange_strong(expected, true, std::memory_order_acquire,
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
      bool expected = false;
      if (m_active.compare_exchange_weak(expected, true, std::memory_order_acquire,
                                         std::memory_order_relaxed))
        break;
      // Blocks until the current holder's Release() changes the flag. No timeout.
      m_active.wait(true, std::memory_order_relaxed);
    }
    m_owner.store(std::this_thread::get_id(), std::memory_order_relaxed);
    return true;
  }

  void Release() noexcept
  {
    m_owner.store(std::thread::id{}, std::memory_order_relaxed);
    m_active.store(false, std::memory_order_release);
    m_active.notify_all();
  }

  [[nodiscard]] bool IsHeld() const noexcept { return m_active.load(std::memory_order_acquire); }

  //! Only the holding thread stores its own id, and it clears it before releasing, so a thread
  //! can observe its own id here only while it is the holder.
  [[nodiscard]] bool HeldByCurrentThread() const noexcept
  {
    return m_active.load(std::memory_order_acquire) &&
           m_owner.load(std::memory_order_relaxed) == std::this_thread::get_id();
  }

private:
  std::atomic_bool m_active{false};
  std::atomic<std::thread::id> m_owner{};
};
} // namespace KODI::RENDERING::VULKAN

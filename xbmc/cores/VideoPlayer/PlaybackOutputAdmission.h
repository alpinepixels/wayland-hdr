/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <utility>

enum class PlaybackOutputAdmissionState
{
  CLOSED,
  OPEN,
};

/*! \brief Serializes playback shutdown with producer output side effects.
 *
 * CVideoPlayer owns this gate. Open() starts a new playback lifecycle and
 * Close() is its admission boundary. A producer holds an Admission while it
 * performs the final sink or renderer admission operation; consequently,
 * after Close() returns no such operation can still be in flight. Timeline
 * generation checks remain a separate test of which playback work belongs to.
 */
class CPlaybackOutputAdmission
{
public:
  class Admission
  {
  public:
    Admission(Admission&& other) noexcept
      : m_lock(std::move(other.m_lock)), m_owner(std::exchange(other.m_owner, nullptr))
    {
    }

    Admission& operator=(Admission&& other) noexcept
    {
      if (this != &other)
      {
        m_lock = std::move(other.m_lock);
        m_owner = std::exchange(other.m_owner, nullptr);
      }
      return *this;
    }

    explicit operator bool() const noexcept
    {
      return m_owner != nullptr && m_owner->IsOpen();
    }

  private:
    friend class CPlaybackOutputAdmission;
    Admission(std::shared_lock<std::shared_mutex>&& lock,
              const CPlaybackOutputAdmission* owner) noexcept
      : m_lock(std::move(lock)), m_owner(owner)
    {
    }

    std::shared_lock<std::shared_mutex> m_lock;
    const CPlaybackOutputAdmission* m_owner;
  };

  [[nodiscard]] Admission TryAdmit() const
  {
    std::shared_lock lock(m_mutex);
    return {std::move(lock), IsOpen() ? this : nullptr};
  }

  void Open()
  {
    std::unique_lock lifecycleLock(m_lifecycleMutex);
    std::unique_lock lock(m_mutex);
    m_state.store(PlaybackOutputAdmissionState::OPEN, std::memory_order_release);
  }

  void Close(const std::function<void()>& closeFinalBoundary = {})
  {
    std::unique_lock lifecycleLock(m_lifecycleMutex);
    m_state.store(PlaybackOutputAdmissionState::CLOSED, std::memory_order_release);
    if (closeFinalBoundary)
      closeFinalBoundary();

    // Taking the exclusive lock waits for admitted sink/renderer operations.
    std::unique_lock lock(m_mutex);
  }

  [[nodiscard]] bool IsOpen() const noexcept
  {
    return m_state.load(std::memory_order_acquire) == PlaybackOutputAdmissionState::OPEN;
  }

private:
  // Serializes whole Open/Close transactions, including Close's quiescence
  // wait, so a new lifecycle cannot open inside an older lifecycle's close.
  std::mutex m_lifecycleMutex;
  mutable std::shared_mutex m_mutex;
  std::atomic<PlaybackOutputAdmissionState> m_state{PlaybackOutputAdmissionState::CLOSED};
};

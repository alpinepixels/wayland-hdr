/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <spdlog/details/log_msg_buffer.h>
#include <spdlog/sinks/base_sink.h>

namespace KODI::UTILS
{

//! Moves the disk writes of a log sink onto one writer thread.
//!
//! A thread that logs only copies the message into a bounded queue. The writer thread delivers
//! messages to the target sink in order and performs its flushes, so a stalled filesystem
//! delays the log file instead of the thread that logged. Levels, formatting and filtering
//! remain the target's: the target receives exactly the messages it would have received.
//!
//! Durability: Drain() and Stop() return only after every queued message has reached the
//! target and the target has flushed. A critical (fatal) message is delivered before the
//! logging call returns. When the queue is full the logging thread waits for space, so no
//! message is ever dropped. A hard crash can lose messages still queued at that moment.
class CAsyncLogFileSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
  static constexpr std::size_t DEFAULT_CAPACITY = 65536;

  explicit CAsyncLogFileSink(std::shared_ptr<spdlog::sinks::sink> target,
                             std::size_t capacity = DEFAULT_CAPACITY)
    : m_target(std::move(target)), m_capacity(capacity > 0 ? capacity : 1)
  {
    m_writer = std::thread([this] { Run(); });
  }

  ~CAsyncLogFileSink() override { Stop(); }

  CAsyncLogFileSink(const CAsyncLogFileSink&) = delete;
  CAsyncLogFileSink& operator=(const CAsyncLogFileSink&) = delete;

  //! Blocks until everything queued so far has reached the target and the target has flushed.
  void Drain()
  {
    std::unique_lock lock(m_queueMutex);
    if (m_stopped)
      return;
    const uint64_t sequence = EnqueueFlushLocked();
    WaitForCompletionLocked(lock, sequence);
  }

  //! Drains the queue and ends the writer thread. Later messages are delivered synchronously.
  void Stop()
  {
    {
      std::unique_lock lock(m_queueMutex);
      if (m_stopped)
        return;
      const uint64_t sequence = EnqueueFlushLocked();
      WaitForCompletionLocked(lock, sequence);
      m_stopped = true;
    }
    m_queueChanged.notify_all();
    if (m_writer.joinable())
      m_writer.join();
  }

  //! Diagnostic: messages waiting for the writer thread.
  [[nodiscard]] std::size_t QueuedMessages() const
  {
    std::lock_guard lock(m_queueMutex);
    return m_queue.size();
  }

protected:
  void sink_it_(const spdlog::details::log_msg& message) override
  {
    std::unique_lock lock(m_queueMutex);
    if (!m_stopped)
    {
      ++m_waiters;
      m_progress.wait(lock, [this] { return m_stopped || m_queue.size() < m_capacity; });
      --m_waiters;
    }
    if (m_stopped)
    {
      lock.unlock();
      std::lock_guard target(m_targetMutex);
      m_target->log(message);
      if (message.level >= spdlog::level::critical)
        m_target->flush();
      return;
    }

    m_queue.push_back(Entry{spdlog::details::log_msg_buffer(message), false});
    const uint64_t sequence = ++m_submitted;
    m_queueChanged.notify_one();

    // A fatal message is often the last one before the process ends: deliver it now.
    if (message.level >= spdlog::level::critical)
    {
      m_queue.back().flush = true;
      WaitForCompletionLocked(lock, sequence);
    }
  }

  //! Requested after every message (spdlog flush_on), so it must not wait: it marks the newest
  //! queued message to be followed by a target flush, or queues a flush when nothing is queued.
  void flush_() override
  {
    std::lock_guard lock(m_queueMutex);
    if (m_stopped)
    {
      std::lock_guard target(m_targetMutex);
      m_target->flush();
      return;
    }
    if (!m_queue.empty())
      m_queue.back().flush = true;
    else
      static_cast<void>(EnqueueFlushLocked());
  }

  void set_pattern_(const std::string& pattern) override
  {
    std::lock_guard target(m_targetMutex);
    m_target->set_pattern(pattern);
  }

  void set_formatter_(std::unique_ptr<spdlog::formatter> formatter) override
  {
    std::lock_guard target(m_targetMutex);
    m_target->set_formatter(std::move(formatter));
  }

private:
  struct Entry
  {
    std::optional<spdlog::details::log_msg_buffer> message;
    bool flush{false};
  };

  uint64_t EnqueueFlushLocked()
  {
    m_queue.push_back(Entry{std::nullopt, true});
    m_queueChanged.notify_one();
    return ++m_submitted;
  }

  void WaitForCompletionLocked(std::unique_lock<std::mutex>& lock, uint64_t sequence)
  {
    ++m_waiters;
    m_progress.wait(lock, [this, sequence] { return m_completed >= sequence; });
    --m_waiters;
  }

  void Run()
  {
    std::unique_lock lock(m_queueMutex);
    while (true)
    {
      m_queueChanged.wait(lock, [this] { return m_stopped || !m_queue.empty(); });
      if (m_queue.empty())
        return;

      Entry entry = std::move(m_queue.front());
      m_queue.pop_front();
      lock.unlock();
      {
        std::lock_guard target(m_targetMutex);
        try
        {
          if (entry.message)
            m_target->log(*entry.message);
          if (entry.flush)
            m_target->flush();
        }
        catch (...)
        {
          // A failing file must not end the writer: later messages still get their attempt.
        }
      }
      lock.lock();
      ++m_completed;
      if (m_waiters > 0)
        m_progress.notify_all();
    }
  }

  std::shared_ptr<spdlog::sinks::sink> m_target;
  const std::size_t m_capacity;

  std::mutex m_targetMutex;
  mutable std::mutex m_queueMutex;
  std::condition_variable m_queueChanged;
  std::condition_variable m_progress;
  std::deque<Entry> m_queue;
  uint64_t m_submitted{0};
  uint64_t m_completed{0};
  unsigned int m_waiters{0};
  bool m_stopped{false};

  //! Started last, after every member it uses is constructed.
  std::thread m_writer;
};

} // namespace KODI::UTILS

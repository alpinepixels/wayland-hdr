/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/RenderFlushRequest.h"
#include "threads/Event.h"

#include <atomic>
#include <chrono>
#include <cstdint>

class RenderFlushTransaction
{
public:
  RenderFlushTransaction(uint64_t requestId, const RenderFlushRequest& request)
    : m_requestId(requestId),
      m_request(request)
  {
  }

  uint64_t RequestId() const { return m_requestId; }
  const RenderFlushRequest& Request() const { return m_request; }

  bool Wait(std::chrono::milliseconds timeout) { return m_completionEvent.Wait(timeout); }

  bool Complete(bool success)
  {
    bool expected = false;
    if (!m_completed.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
      return false;
    }

    m_success.store(success, std::memory_order_release);
    m_completionEvent.Set();
    return true;
  }

  bool IsComplete() const { return m_completed.load(std::memory_order_acquire); }

  bool Succeeded() const { return m_success.load(std::memory_order_acquire); }

private:
  const uint64_t m_requestId;
  const RenderFlushRequest m_request;
  CEvent m_completionEvent;
  std::atomic_bool m_completed{false};
  std::atomic_bool m_success{false};
};

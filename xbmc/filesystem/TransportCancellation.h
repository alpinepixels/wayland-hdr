/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Event.h"

#include <mutex>

namespace XFILE
{

/*! \brief Shared cancellation authority for an in-flight file operation.
 *
 * Cancel() is sticky until the owner starts a new operation with Reset(). The
 * owner must not reset an authority while an operation using it is still live.
 * Event() is a manual-reset wake signal so all waiters can observe the same
 * cancellation request.
 */
class CTransportCancellation final
{
public:
  void Cancel()
  {
    std::lock_guard lock(m_mutex);
    m_cancelled = true;
    m_event.Set();
  }

  void Reset()
  {
    std::lock_guard lock(m_mutex);
    m_event.Reset();
    m_cancelled = false;
  }

  [[nodiscard]] bool IsCancelled() const
  {
    std::lock_guard lock(m_mutex);
    return m_cancelled;
  }

  CEvent& Event() noexcept { return m_event; }

private:
  mutable std::mutex m_mutex;
  bool m_cancelled{false};
  CEvent m_event{true};
};

} // namespace XFILE

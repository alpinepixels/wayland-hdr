/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/vfs.h"
#include "filesystem/SourceOperation.h"

#include <condition_variable>
#include <mutex>

namespace ADDON
{

/*! \brief Keeps an operation-extension handle alive across cancellation callbacks. */
class CVFSOperationLifetime final
{
public:
  class CancellationLease final
  {
  public:
    CancellationLease() = default;
    CancellationLease(const CancellationLease&) = delete;
    CancellationLease& operator=(const CancellationLease&) = delete;

    CancellationLease(CancellationLease&& other) noexcept : m_owner(other.m_owner)
    {
      other.m_owner = nullptr;
    }

    CancellationLease& operator=(CancellationLease&& other) noexcept
    {
      if (this != &other)
      {
        Release();
        m_owner = other.m_owner;
        other.m_owner = nullptr;
      }
      return *this;
    }

    ~CancellationLease() { Release(); }

    explicit operator bool() const noexcept { return m_owner != nullptr; }

  private:
    friend class CVFSOperationLifetime;
    explicit CancellationLease(CVFSOperationLifetime* owner) : m_owner(owner) {}

    void Release() noexcept
    {
      if (m_owner)
      {
        m_owner->ReleaseCancellation();
        m_owner = nullptr;
      }
    }

    CVFSOperationLifetime* m_owner{nullptr};
  };

  bool BeginOpen(const XFILE::SourceOperationIdentity& operation)
  {
    std::lock_guard lock(m_mutex);
    if (m_operationActive || m_context != nullptr)
      return false;

    m_activeOperation = operation;
    m_activeContext = nullptr;
    m_operationActive = true;
    return true;
  }

  bool BeginFileOperation(const XFILE::SourceOperationIdentity& operation,
                          VFS_FILE_HANDLE& context)
  {
    std::lock_guard lock(m_mutex);
    if (m_operationActive || m_context == nullptr)
      return false;

    context = m_context;
    m_activeOperation = operation;
    m_activeContext = context;
    m_operationActive = true;
    return true;
  }

  bool End(const XFILE::SourceOperationIdentity& operation)
  {
    std::lock_guard lock(m_mutex);
    if (!m_operationActive || !m_activeOperation.Matches(operation))
      return false;

    m_operationActive = false;
    m_activeContext = nullptr;
    m_condition.notify_all();
    return true;
  }

  CancellationLease AcquireCancellation(XFILE::SourceOperationIdentity& operation,
                                         VFS_FILE_HANDLE& context)
  {
    std::lock_guard lock(m_mutex);
    if (!m_operationActive)
      return {};

    operation = m_activeOperation;
    context = m_activeContext;
    ++m_cancellationsInFlight;
    return CancellationLease(this);
  }

  VFS_FILE_HANDLE SetContext(VFS_FILE_HANDLE context)
  {
    std::lock_guard lock(m_mutex);
    m_context = context;
    return m_context;
  }

  VFS_FILE_HANDLE GetContext() const
  {
    std::lock_guard lock(m_mutex);
    return m_context;
  }

  VFS_FILE_HANDLE TakeContext()
  {
    std::unique_lock lock(m_mutex);
    m_condition.wait(lock, [this] {
      return !m_operationActive && m_cancellationsInFlight == 0;
    });

    VFS_FILE_HANDLE context = m_context;
    m_context = nullptr;
    return context;
  }

private:
  void ReleaseCancellation() noexcept
  {
    std::lock_guard lock(m_mutex);
    if (m_cancellationsInFlight != 0)
      --m_cancellationsInFlight;
    m_condition.notify_all();
  }

  mutable std::mutex m_mutex;
  std::condition_variable m_condition;
  VFS_FILE_HANDLE m_context{nullptr};
  XFILE::SourceOperationIdentity m_activeOperation;
  VFS_FILE_HANDLE m_activeContext{nullptr};
  unsigned int m_cancellationsInFlight{0};
  bool m_operationActive{false};
};

} // namespace ADDON

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "RenderSystemTypes.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace KODI::RENDERING
{

class CGraphicsSessionAuthority;

class GraphicsSessionLifetime final
{
public:
  [[nodiscard]] bool IsActive() const noexcept
  {
    return m_active.load(std::memory_order_acquire);
  }

private:
  friend class CGraphicsSessionAuthority;
  void Retire() noexcept { m_active.store(false, std::memory_order_release); }

  std::atomic_bool m_active{true};
};

//! Immutable, copied identity for one successfully committed graphics session.
//!
//! The shared token carries no graphics resource. Retiring the authority invalidates every copy
//! without exposing a pointer to the window system or render system. The optional execution
//! context is populated only by its owner after that context exists; session commitment alone
//! never implies renderer-graph readiness.
class GraphicsSessionIdentity final
{
public:
  GraphicsSessionIdentity() = default;

  [[nodiscard]] RenderBackend Backend() const noexcept { return m_backend; }
  [[nodiscard]] std::string_view WindowSystem() const noexcept { return m_windowSystem; }
  [[nodiscard]] const std::optional<GraphicsExecutionContextIdentity>& ExecutionContext() const
      noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] bool IsActive() const noexcept
  {
    return m_lifetime && m_lifetime->IsActive();
  }
  [[nodiscard]] bool SameSession(const GraphicsSessionIdentity& other) const noexcept
  {
    return m_lifetime && m_lifetime == other.m_lifetime;
  }

private:
  friend class CGraphicsSessionAuthority;
  GraphicsSessionIdentity(RenderBackend backend,
                          std::string windowSystem,
                          std::shared_ptr<const GraphicsSessionLifetime> lifetime,
                          std::optional<GraphicsExecutionContextIdentity> executionContext)
    : m_backend(backend),
      m_windowSystem(std::move(windowSystem)),
      m_lifetime(std::move(lifetime)),
      m_executionContext(std::move(executionContext))
  {
  }

  RenderBackend m_backend{RenderBackend::UNKNOWN};
  std::string m_windowSystem;
  std::shared_ptr<const GraphicsSessionLifetime> m_lifetime;
  std::optional<GraphicsExecutionContextIdentity> m_executionContext;
};

enum class GraphicsSessionCommitStatus
{
  COMMITTED,
  ALREADY_COMMITTED,
  RETIRED,
  INVALID_BACKEND,
  INVALID_WINDOW_SYSTEM,
};

enum class GraphicsSessionContextStatus
{
  ASSOCIATED,
  ALREADY_ASSOCIATED,
  NO_ACTIVE_SESSION,
  STALE_SESSION,
  INVALID_CONTEXT,
  BACKEND_MISMATCH,
  CONTEXT_ALREADY_BOUND,
};

//! Application-owned authority for the immutable active graphics session.
class CGraphicsSessionAuthority final
{
public:
  CGraphicsSessionAuthority() = default;
  ~CGraphicsSessionAuthority();

  CGraphicsSessionAuthority(const CGraphicsSessionAuthority&) = delete;
  CGraphicsSessionAuthority& operator=(const CGraphicsSessionAuthority&) = delete;

  //! Called once by the startup owner after complete renderer initialization and qualification.
  [[nodiscard]] GraphicsSessionCommitStatus Commit(RenderBackend backend,
                                                   std::string windowSystem);
  [[nodiscard]] std::optional<GraphicsSessionIdentity> Snapshot() const;
  [[nodiscard]] bool IsCurrent(const GraphicsSessionIdentity& identity) const;

  //! Associate a later owner-produced context with this session, without changing its backend.
  [[nodiscard]] GraphicsSessionContextStatus AssociateExecutionContext(
      const GraphicsSessionIdentity& session,
      const GraphicsExecutionContextIdentity& context);

  //! Invalidates copied identities before the application tears down graphics resources.
  void Retire() noexcept;

private:
  [[nodiscard]] bool MatchesSessionLocked(const GraphicsSessionIdentity& identity) const noexcept;

  mutable std::mutex m_mutex;
  std::shared_ptr<GraphicsSessionLifetime> m_lifetime;
  std::optional<GraphicsExecutionContextIdentity> m_executionContext;
  RenderBackend m_backend{RenderBackend::UNKNOWN};
  std::string m_windowSystem;
  bool m_committed{false};
  bool m_retired{false};
};

} // namespace KODI::RENDERING

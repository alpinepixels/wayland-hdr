/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "GraphicsSessionAuthority.h"

#include <utility>

namespace KODI::RENDERING
{

CGraphicsSessionAuthority::~CGraphicsSessionAuthority()
{
  Retire();
}

GraphicsSessionCommitStatus CGraphicsSessionAuthority::Commit(RenderBackend backend,
                                                              std::string windowSystem)
{
  std::lock_guard lock(m_mutex);
  if (m_retired)
    return GraphicsSessionCommitStatus::RETIRED;
  if (m_committed)
    return GraphicsSessionCommitStatus::ALREADY_COMMITTED;
  if (backend != RenderBackend::VULKAN && backend != RenderBackend::OPENGL)
    return GraphicsSessionCommitStatus::INVALID_BACKEND;
  if (windowSystem.empty())
    return GraphicsSessionCommitStatus::INVALID_WINDOW_SYSTEM;

  m_lifetime = std::make_shared<GraphicsSessionLifetime>();
  m_backend = backend;
  m_windowSystem = std::move(windowSystem);
  m_committed = true;
  return GraphicsSessionCommitStatus::COMMITTED;
}

std::optional<GraphicsSessionIdentity> CGraphicsSessionAuthority::Snapshot() const
{
  std::lock_guard lock(m_mutex);
  if (!m_committed || m_retired || !m_lifetime || !m_lifetime->IsActive())
    return std::nullopt;

  return GraphicsSessionIdentity(m_backend, m_windowSystem, m_lifetime, m_executionContext);
}

bool CGraphicsSessionAuthority::MatchesSessionLocked(
    const GraphicsSessionIdentity& identity) const noexcept
{
  return m_committed && !m_retired && m_lifetime && m_lifetime->IsActive() &&
         identity.m_lifetime == m_lifetime && identity.m_backend == m_backend &&
         identity.m_windowSystem == m_windowSystem &&
         (!identity.m_executionContext || identity.m_executionContext == m_executionContext);
}

bool CGraphicsSessionAuthority::IsCurrent(const GraphicsSessionIdentity& identity) const
{
  std::lock_guard lock(m_mutex);
  return MatchesSessionLocked(identity);
}

GraphicsSessionContextStatus CGraphicsSessionAuthority::AssociateExecutionContext(
    const GraphicsSessionIdentity& session,
    const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  if (!m_committed || m_retired || !m_lifetime || !m_lifetime->IsActive())
    return GraphicsSessionContextStatus::NO_ACTIVE_SESSION;
  if (!MatchesSessionLocked(session))
    return GraphicsSessionContextStatus::STALE_SESSION;
  if (!context.IsValid())
    return GraphicsSessionContextStatus::INVALID_CONTEXT;

  const auto expectedBackend = m_backend == RenderBackend::VULKAN ? GraphicsBackendType::VULKAN
                                                                  : GraphicsBackendType::OPENGL;
  if (context.backendType != expectedBackend)
    return GraphicsSessionContextStatus::BACKEND_MISMATCH;
  if (m_executionContext)
    return *m_executionContext == context ? GraphicsSessionContextStatus::ALREADY_ASSOCIATED
                                          : GraphicsSessionContextStatus::CONTEXT_ALREADY_BOUND;

  m_executionContext = context;
  return GraphicsSessionContextStatus::ASSOCIATED;
}

void CGraphicsSessionAuthority::Retire() noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_retired)
    return;
  m_retired = true;
  if (m_lifetime)
    m_lifetime->Retire();
}

} // namespace KODI::RENDERING

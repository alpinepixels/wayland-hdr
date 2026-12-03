/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GpuTelemetryStore.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "utils/log.h"

#include <limits>
#include <utility>

namespace KODI::UTILS
{
namespace
{
void NotifyObservedAuthority(bool observed)
{
  if (observed)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}
} // namespace

GpuTelemetryStore& GpuTelemetryStore::GetInstance()
{
  static GpuTelemetryStore store;
  return store;
}

std::optional<GpuTelemetryDeviceAuthority> GpuTelemetryStore::PublishDeviceAuthority(
    const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
    uint64_t ownerIdentity,
    uint64_t executionGeneration)
{
  std::unique_lock lock{m_mutex};
  if (!context.IsValid() || ownerIdentity == 0 || executionGeneration == 0)
    return std::nullopt;

  if (m_authority && m_authority->executionContext == context &&
      m_authority->ownerIdentity == ownerIdentity &&
      m_authority->executionGeneration == executionGeneration)
  {
    return m_authority;
  }

  if (m_nextPublicationGeneration == std::numeric_limits<uint64_t>::max())
  {
    m_snapshot.reset();
    const bool changed = m_authority.has_value();
    m_authority.reset();
    const bool observed = changed && std::exchange(m_guiAuthorityObserved, false);
    lock.unlock();
    NotifyObservedAuthority(observed);
    return std::nullopt;
  }

  m_snapshot.reset();
  ++m_nextPublicationGeneration;
  m_authority = GpuTelemetryDeviceAuthority{context, ownerIdentity, executionGeneration,
                                            m_nextPublicationGeneration};
  CLog::Log(LOGDEBUG,
            "GPU telemetry authority published physicalIdentity={} owner={} executionGeneration={} "
            "authorityGeneration={}",
            context.physicalDevice.value, ownerIdentity, executionGeneration,
            m_nextPublicationGeneration);
  const auto authority = m_authority;
  const bool observed = std::exchange(m_guiAuthorityObserved, false);
  lock.unlock();
  NotifyObservedAuthority(observed);
  return authority;
}

bool GpuTelemetryStore::WithdrawDeviceAuthority(
    const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
    uint64_t ownerIdentity,
    uint64_t executionGeneration)
{
  std::unique_lock lock{m_mutex};
  if (!m_authority || m_authority->executionContext != context ||
      m_authority->ownerIdentity != ownerIdentity ||
      m_authority->executionGeneration != executionGeneration)
  {
    return false;
  }

  m_snapshot.reset();
  m_authority.reset();
  CLog::Log(LOGDEBUG,
            "GPU telemetry authority withdrawn physicalIdentity={} owner={} executionGeneration={}",
            context.physicalDevice.value, ownerIdentity, executionGeneration);
  const bool observed = std::exchange(m_guiAuthorityObserved, false);
  lock.unlock();
  NotifyObservedAuthority(observed);
  return true;
}

std::optional<GpuTelemetryDeviceAuthority> GpuTelemetryStore::GetDeviceAuthority(bool observeGui) const
{
  std::lock_guard lock{m_mutex};
  if (observeGui)
    m_guiAuthorityObserved = true;
  return m_authority;
}

bool GpuTelemetryStore::Publish(GpuTelemetrySnapshot snapshot)
{
  std::lock_guard lock{m_mutex};
  if (!m_authority ||
      !snapshot.IsCurrentFor(m_authority->executionContext,
                             m_authority->publicationGeneration))
    return false;

  m_snapshot = std::make_shared<const GpuTelemetrySnapshot>(std::move(snapshot));
  return true;
}

std::shared_ptr<const GpuTelemetrySnapshot> GpuTelemetryStore::GetSnapshot() const
{
  std::lock_guard lock{m_mutex};
  return m_snapshot;
}

std::shared_ptr<const GpuTelemetrySnapshot> GpuTelemetryStore::GetCurrentSnapshot(
    GpuTelemetrySnapshot::Clock::time_point now,
    GpuTelemetrySnapshot::Clock::duration maximumAge) const
{
  std::lock_guard lock{m_mutex};
  if (!m_authority || !m_snapshot ||
      !m_snapshot->IsCurrentFor(m_authority->executionContext,
                                m_authority->publicationGeneration) ||
      m_snapshot->IsStale(now, maximumAge))
  {
    return {};
  }
  return m_snapshot;
}

} // namespace KODI::UTILS

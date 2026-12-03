/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ResourceTelemetry.h"

#include <limits>
#include <utility>

namespace KODI::UTILS
{

ResourceTelemetryStore& ResourceTelemetryStore::GetInstance()
{
  static ResourceTelemetryStore store;
  return store;
}

bool ResourceTelemetryStore::Publish(ResourceTelemetrySnapshot snapshot)
{
  std::lock_guard lock{m_mutex};
  if (m_publicationGeneration != std::numeric_limits<uint64_t>::max())
    ++m_publicationGeneration;
  snapshot.publicationGeneration = m_publicationGeneration;
  m_snapshot = std::make_shared<const ResourceTelemetrySnapshot>(std::move(snapshot));
  return std::exchange(m_guiSnapshotObserved, false);
}

bool ResourceTelemetryStore::ObserveGuiSnapshot(
    const std::shared_ptr<const ResourceTelemetrySnapshot>& snapshot) const
{
  std::lock_guard lock{m_mutex};
  if (snapshot != m_snapshot)
    return false;
  m_guiSnapshotObserved = true;
  return true;
}

std::shared_ptr<const ResourceTelemetrySnapshot> ResourceTelemetryStore::AcquireGuiSnapshot() const
{
  std::lock_guard lock{m_mutex};
  m_guiSnapshotObserved = true;
  return m_snapshot;
}

std::shared_ptr<const ResourceTelemetrySnapshot> ResourceTelemetryStore::GetSnapshot() const
{
  std::lock_guard lock{m_mutex};
  return m_snapshot;
}

} // namespace KODI::UTILS

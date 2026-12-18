/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayAdaptation.h"

#include <memory>

namespace KODI::WINDOWING
{
//! Single-entry, caller-confined memo of the pure prospective qualification predicate.
//! Only immutable published snapshots may be supplied. Retaining the exact object
//! prevents address reuse from qualifying a different publication. No renderer,
//! playback, mutation or presentation authority is retained here.
class ProspectiveNativeColourQualificationCache
{
public:
  [[nodiscard]] bool Qualifies(
      const PhysicalDisplayAdaptationBackendStatus& backend,
      const std::shared_ptr<const QualifiedPhysicalDisplaySnapshot>& snapshot)
  {
    if (!snapshot)
    {
      m_snapshot.reset();
      m_qualified = false;
      return false;
    }

    if (snapshot != m_snapshot || backend != m_backend)
    {
      m_qualified = CanQualifyProspectiveNativeColour(backend, *snapshot);
      m_snapshot = snapshot;
      m_backend = backend;
    }
    return m_qualified;
  }

private:
  std::shared_ptr<const QualifiedPhysicalDisplaySnapshot> m_snapshot;
  PhysicalDisplayAdaptationBackendStatus m_backend;
  bool m_qualified{};
};
} // namespace KODI::WINDOWING

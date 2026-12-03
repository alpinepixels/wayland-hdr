/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GpuTelemetry.h"

#include <memory>
#include <mutex>
#include <optional>

namespace KODI::UTILS
{

/*! Thread-safe handoff for device authority and immutable telemetry snapshots. */
class GpuTelemetryStore
{
public:
  [[nodiscard]] static GpuTelemetryStore& GetInstance();

  [[nodiscard]] std::optional<GpuTelemetryDeviceAuthority> PublishDeviceAuthority(
      const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
      uint64_t ownerIdentity,
      uint64_t executionGeneration);

  [[nodiscard]] bool WithdrawDeviceAuthority(
      const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
      uint64_t ownerIdentity,
      uint64_t executionGeneration);

  [[nodiscard]] std::optional<GpuTelemetryDeviceAuthority> GetDeviceAuthority(bool observeGui = false) const;

  [[nodiscard]] bool Publish(GpuTelemetrySnapshot snapshot);
  [[nodiscard]] std::shared_ptr<const GpuTelemetrySnapshot> GetSnapshot() const;
  [[nodiscard]] std::shared_ptr<const GpuTelemetrySnapshot> GetCurrentSnapshot(
      GpuTelemetrySnapshot::Clock::time_point now,
      GpuTelemetrySnapshot::Clock::duration maximumAge) const;

private:
  mutable std::mutex m_mutex;
  std::optional<GpuTelemetryDeviceAuthority> m_authority;
  std::shared_ptr<const GpuTelemetrySnapshot> m_snapshot;
  uint64_t m_nextPublicationGeneration{};
  mutable bool m_guiAuthorityObserved{false};
};

} // namespace KODI::UTILS

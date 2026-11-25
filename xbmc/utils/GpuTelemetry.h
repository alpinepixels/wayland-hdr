/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace KODI::UTILS
{

enum class GpuMeasurementState : uint8_t
{
  AVAILABLE,
  UNSUPPORTED,
  TEMPORARILY_UNAVAILABLE,
};

enum class GpuUtilisationSemantics : uint8_t
{
  DEVICE_WIDE,
  BUSIEST_ENGINE,
};

template<typename T>
struct GpuMeasurement
{
  GpuMeasurementState state{GpuMeasurementState::UNSUPPORTED};
  std::optional<T> value;

  [[nodiscard]] bool IsAvailable() const noexcept
  {
    return state == GpuMeasurementState::AVAILABLE && value.has_value();
  }

  [[nodiscard]] static GpuMeasurement Available(T value)
  {
    return {GpuMeasurementState::AVAILABLE, std::move(value)};
  }

  [[nodiscard]] static GpuMeasurement Unsupported() noexcept { return {}; }

  [[nodiscard]] static GpuMeasurement TemporarilyUnavailable() noexcept
  {
    return {GpuMeasurementState::TEMPORARILY_UNAVAILABLE, std::nullopt};
  }
};

/*! A single timestamped set of observations tied to one committed renderer device. */
struct GpuTelemetrySnapshot
{
  using Clock = std::chrono::steady_clock;

  KODI::RENDERING::GraphicsExecutionContextIdentity executionContext;
  uint64_t deviceAuthorityGeneration{};
  Clock::time_point sampledAt{};

  GpuMeasurement<std::string> deviceName;
  GpuMeasurement<double> deviceGpuUtilisationPercent;
  GpuUtilisationSemantics utilisationSemantics{GpuUtilisationSemantics::DEVICE_WIDE};
  // Identifies the complete native engine set observed by BUSIEST_ENGINE metrics.
  // A changed identity starts a new statistical segment.
  std::optional<uint64_t> utilisationCoverageIdentity;
  GpuMeasurement<double> kodiGraphicsUtilisationPercent;
  GpuMeasurement<double> kodiVideoEngineUtilisationPercent;
  GpuMeasurement<uint64_t> vramUsedBytes;
  GpuMeasurement<uint64_t> vramTotalBytes;
  GpuMeasurement<double> vramUtilisationPercent;
  GpuMeasurement<double> temperatureCelsius;
  GpuMeasurement<double> powerWatts;
  GpuMeasurement<uint64_t> graphicsClockHertz;
  GpuMeasurement<uint64_t> memoryClockHertz;

  [[nodiscard]] bool IsCurrentFor(const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
                                  uint64_t authorityGeneration) const noexcept
  {
    return sampledAt != Clock::time_point{} && executionContext.IsValid() &&
           executionContext == context && deviceAuthorityGeneration != 0 &&
           deviceAuthorityGeneration == authorityGeneration;
  }

  [[nodiscard]] bool IsStale(Clock::time_point now, Clock::duration maximumAge) const noexcept
  {
    return sampledAt == Clock::time_point{} || now < sampledAt || now - sampledAt > maximumAge;
  }
};

/*! Exact committed renderer authority accepted by the telemetry store. */
struct GpuTelemetryDeviceAuthority
{
  KODI::RENDERING::GraphicsExecutionContextIdentity executionContext;
  uint64_t ownerIdentity{};
  uint64_t executionGeneration{};
  uint64_t publicationGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContext.IsValid() && ownerIdentity != 0 && executionGeneration != 0 &&
           publicationGeneration != 0;
  }

  friend bool operator==(const GpuTelemetryDeviceAuthority&,
                         const GpuTelemetryDeviceAuthority&) = default;
};

} // namespace KODI::UTILS

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <cstdint>
#include <optional>
#include <string>

namespace KODI::VIDEO
{

enum class RendererCapabilitySupport
{
  UNKNOWN,
  SUPPORTED,
  UNSUPPORTED,
};

struct RendererDeviceIdentity
{
  std::optional<std::string> name;
  std::optional<std::string> vendor;
  std::optional<std::string> driverName;
  std::optional<std::string> driverVersion;

  friend bool operator==(const RendererDeviceIdentity&, const RendererDeviceIdentity&) = default;
};

struct RendererCapabilityGeneration
{
  uint64_t value{0};

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }

  friend bool operator==(const RendererCapabilityGeneration&,
                         const RendererCapabilityGeneration&) = default;
};

struct RendererProcessingCapabilities
{
  RendererCapabilitySupport peakDetection{RendererCapabilitySupport::UNKNOWN};

  friend bool operator==(const RendererProcessingCapabilities&,
                         const RendererProcessingCapabilities&) = default;
};

struct RendererCapabilitySnapshot
{
  KODI::RENDERING::GraphicsBackendType backend{
      KODI::RENDERING::GraphicsBackendType::UNKNOWN};
  RendererDeviceIdentity device;
  RendererProcessingCapabilities processing;
  std::optional<RendererCapabilityGeneration> generation;
};

[[nodiscard]] inline bool SameRendererCapabilityPayload(
    const RendererCapabilitySnapshot& left,
    const RendererCapabilitySnapshot& right) noexcept
{
  return left.backend == right.backend && left.device == right.device &&
         left.processing == right.processing;
}

struct RendererOperationQualification
{
  RendererCapabilitySupport support{RendererCapabilitySupport::UNKNOWN};
  std::optional<RendererCapabilityGeneration> generation;

  friend bool operator==(const RendererOperationQualification&,
                         const RendererOperationQualification&) = default;
};

} // namespace KODI::VIDEO

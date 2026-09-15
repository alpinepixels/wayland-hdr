/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <cstdint>

namespace KODI::RENDERING
{

enum class GraphicsBackendType
{
  UNKNOWN,
  OPENGL,
  VULKAN,
};

struct GraphicsExecutionContextIdentity
{
  GraphicsBackendType backendType{GraphicsBackendType::UNKNOWN};
  GraphicsPhysicalDeviceIdentity physicalDevice{GraphicsPhysicalDeviceIdentity::UNKNOWN};
  uint64_t contextGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return backendType != GraphicsBackendType::UNKNOWN && physicalDevice.IsValid() &&
           contextGeneration != 0;
  }

  [[nodiscard]] bool operator==(const GraphicsExecutionContextIdentity& other) const
  {
    return backendType == other.backendType && physicalDevice == other.physicalDevice &&
           contextGeneration == other.contextGeneration;
  }

  [[nodiscard]] bool operator!=(const GraphicsExecutionContextIdentity& other) const
  {
    return !(*this == other);
  }
};

struct GraphicsExecutionContextObservation
{
  GraphicsExecutionContextIdentity identity;
  bool available{false};

  [[nodiscard]] bool IsAvailable() const { return available && identity.IsValid(); }

  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& expected) const
  {
    return IsAvailable() && identity == expected;
  }
};

class IGraphicsExecutionContextObserver
{
public:
  virtual ~IGraphicsExecutionContextObserver() = default;
  [[nodiscard]] virtual GraphicsExecutionContextObservation Observe() const = 0;
};

} // namespace KODI::RENDERING

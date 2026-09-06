/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend kind for one graphics execution context lifetime. */
enum class GraphicsBackendType
{
  UNKNOWN,
  OPENGL,
};

using GraphicsPhysicalDeviceIdentity = KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

/*!\brief Exact backend-neutral identity for one graphics execution lifetime. */
struct GraphicsExecutionContextIdentity
{
  GraphicsBackendType backendType{GraphicsBackendType::UNKNOWN};
  GraphicsPhysicalDeviceIdentity physicalDevice{GraphicsPhysicalDeviceIdentity::UNKNOWN};
  uint64_t contextGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return backendType != GraphicsBackendType::UNKNOWN && contextGeneration != 0;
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

} // namespace KODI::VIDEO::LIBPLACEBO

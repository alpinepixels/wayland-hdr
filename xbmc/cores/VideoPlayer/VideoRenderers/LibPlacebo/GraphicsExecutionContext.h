/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend kind for one graphics execution context lifetime. */
enum class GraphicsBackendType
{
  UNKNOWN,
  OPENGL,
};

/*!\brief Deliberately opaque physical-device identity.
 *
 * No stable physical-device identity is available for the initial OpenGL
 * provider. UNKNOWN is therefore explicit and must not be replaced with an
 * inferred GL/EGL handle. A later backend may extend this value type only when
 * it can publish a stable externally-owned device identity.
 */
enum class GraphicsPhysicalDeviceIdentity
{
  UNKNOWN,
};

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

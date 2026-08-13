/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Opaque backend-neutral format selected by the target provider. */
struct LibplaceboRenderTargetFormat
{
  uint32_t value{};

  [[nodiscard]] bool IsValid() const { return value != 0; }
};

/*!\brief Exact replacement lifetime of one backend-neutral render target. */
struct LibplaceboRenderTargetIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && targetGeneration != 0;
  }

  [[nodiscard]] bool operator==(const LibplaceboRenderTargetIdentity& other) const
  {
    return executionContext == other.executionContext && targetGeneration == other.targetGeneration;
  }

  [[nodiscard]] bool operator!=(const LibplaceboRenderTargetIdentity& other) const
  {
    return !(*this == other);
  }
};

struct LibplaceboRenderTargetDescriptor
{
  LibplaceboRenderTargetIdentity identity;
  uint32_t width{};
  uint32_t height{};
  LibplaceboRenderTargetFormat format;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return identity.IsValid() && width != 0 && height != 0 && format.IsValid();
  }
};

enum class LibplaceboRenderTargetAdmission
{
  ACCEPTED,
  INVALID_DESCRIPTOR,
  UNSUPPORTED_CONTEXT,
  STALE_CONTEXT,
  UNAVAILABLE,
};

/*!\brief Backend-neutral target-provider admission boundary.
 *
 * Allocation and binding are intentionally deferred to S05. A provider will
 * later own any FBO/image implementation and expose libplacebo target facts
 * without making CLibplaceboRenderCore depend on those backend objects.
 */
class ILibplaceboRenderTargetProvider
{
public:
  virtual ~ILibplaceboRenderTargetProvider() = default;

  [[nodiscard]] virtual LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetDescriptor& descriptor) const = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

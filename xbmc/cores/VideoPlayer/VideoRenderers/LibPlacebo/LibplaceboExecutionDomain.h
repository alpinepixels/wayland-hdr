/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend execution-affinity model, independent from any API handle. */
enum class LibplaceboExecutionDomainKind
{
  UNKNOWN,
  CONTEXT_AFFINE,
  EXPLICIT_DEVICE_QUEUE,
};

/*!\brief Externally-published execution-domain lifetime.
 *
 * The shared renderer requests work through this value; it never assumes that
 * a GPU operation means an OpenGL context is current on the calling thread.
 * Its generation is issued for the backend-service bundle and is independent
 * of GraphicsExecutionContextIdentity::contextGeneration.
 */
struct LibplaceboExecutionDomain
{
  LibplaceboExecutionDomainKind kind{LibplaceboExecutionDomainKind::UNKNOWN};
  uint64_t generation{};

  [[nodiscard]] bool IsValid() const
  {
    return kind != LibplaceboExecutionDomainKind::UNKNOWN && generation != 0;
  }

  [[nodiscard]] bool operator==(const LibplaceboExecutionDomain& other) const
  {
    return kind == other.kind && generation == other.generation;
  }

  [[nodiscard]] bool operator!=(const LibplaceboExecutionDomain& other) const
  {
    return !(*this == other);
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO

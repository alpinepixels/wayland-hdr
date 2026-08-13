/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

#include <libplacebo/renderer.h>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Borrowed backend facts required to create a libplacebo renderer.
 *
 * The backend owns the log and GPU. contextGeneration identifies the exact
 * backend/context lifetime that published them.
 */
struct LibplaceboBackendSnapshot
{
  pl_log log{};
  pl_gpu gpu{};
  uint64_t contextGeneration{};
  bool ready{false};

  [[nodiscard]] bool IsReady() const
  {
    return ready && log != nullptr && gpu != nullptr && contextGeneration != 0;
  }
};

/*!\brief Backend-neutral source of borrowed libplacebo backend facts. */
class ILibplaceboBackend
{
public:
  virtual ~ILibplaceboBackend() = default;

  [[nodiscard]] virtual LibplaceboBackendSnapshot Snapshot() const = 0;
  virtual void Shutdown() = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO

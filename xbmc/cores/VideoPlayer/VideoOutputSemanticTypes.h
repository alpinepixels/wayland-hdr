/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <atomic>
#include <optional>

namespace KODI::VIDEO
{

// Opaque provenance shared across output-coordinator and backend candidate boundaries.
// The backend may carry this value but does not own coordinator policy.
struct OutputCoordinatorLifetimeIdentity
{
  uint64_t value{0};
  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const OutputCoordinatorLifetimeIdentity&) const = default;
};

struct OutputTransitionCorrelation
{
  OutputCoordinatorLifetimeIdentity coordinatorLifetimeIdentity;
  uint64_t transitionGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return coordinatorLifetimeIdentity.IsValid() && transitionGeneration != 0;
  }
  bool operator==(const OutputTransitionCorrelation&) const = default;
};

// Backend owner provenance used to associate one concrete persistent resource lifetime with
// coordinator-owned tokens. This is not a resource token and is not a semantic/runtime generation.
struct OutputOwnerInstanceIdentity
{
  uint64_t value{0};
  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const OutputOwnerInstanceIdentity&) const = default;
};

[[nodiscard]] inline std::optional<OutputOwnerInstanceIdentity>
AllocateOutputOwnerInstanceIdentity() noexcept
{
  static std::atomic<uint64_t> next{1};
  uint64_t value = next.load(std::memory_order_relaxed);
  while (value != 0)
  {
    const uint64_t successor = value == UINT64_MAX ? 0 : value + 1;
    if (next.compare_exchange_weak(value, successor, std::memory_order_relaxed))
      return OutputOwnerInstanceIdentity{value};
  }
  return std::nullopt;
}

enum class OutputSurfaceEncoding
{
  SDR,
  PQ,
  HLG,
};

enum class OutputColorPrimaries
{
  BT709,
  BT2020,
};

enum class OutputColorTransfer
{
  SDR,
  PQ,
  HLG,
};

} // namespace KODI::VIDEO

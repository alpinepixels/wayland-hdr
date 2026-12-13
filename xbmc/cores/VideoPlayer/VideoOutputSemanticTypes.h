/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <atomic>
#include <cmath>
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
  auto operator<=>(const OutputOwnerInstanceIdentity&) const = default;
};

// Opaque coordinator-owned identity for one currently authoritative set of physical output
// resources. It is independent of transition, runtime, presentation, and resource generations.
struct OutputActiveOwnerIdentity
{
  uint64_t value{0};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  friend bool operator==(const OutputActiveOwnerIdentity&,
                         const OutputActiveOwnerIdentity&) = default;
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

// Kodi's normalized linear HDR working space follows libplacebo PL_HDR_NORM:
// one component unit is PL_COLOR_SDR_WHITE (203 nits). This is a fixed unit
// definition, not the variable GUI/reference white carried by output policy.
struct HdrLinearWorkingScale final
{
  static constexpr float NITS_PER_UNIT = 203.0F;

  [[nodiscard]] static constexpr float ToNits(float workingComponent) noexcept
  {
    return workingComponent * NITS_PER_UNIT;
  }

  [[nodiscard]] static constexpr float NitsToWorkingUnits(float nits) noexcept
  {
    return nits / NITS_PER_UNIT;
  }
};

// Native linear HDR uses a normalized BT.2020 container, not the working
// domain's 203 nits/unit. A primary-volume maximum of 10000 nits allows
// the entire existing HDR signal interval without extended target volume.
// Reference white is independent of the encoded unit (203/10000).
struct HdrLinearOutputScale final
{
  static constexpr uint32_t MAXIMUM_NITS = 10000;
  static constexpr uint32_t REFERENCE_WHITE_NITS = 203;
  static_assert(REFERENCE_WHITE_NITS == HdrLinearWorkingScale::NITS_PER_UNIT);

  [[nodiscard]] static constexpr float FromWorkingUnits(float component) noexcept
  {
    return HdrLinearWorkingScale::ToNits(component) / MAXIMUM_NITS;
  }
  [[nodiscard]] static constexpr float ToNits(float component) noexcept
  {
    return component * MAXIMUM_NITS;
  }
};

// Provenance for a system-neutral request that is being carried toward output
// realization. This is policy identity only; it is not a physical output or
// presentation generation.
struct OutputPolicyGenerationIdentity
{
  uint64_t authorityIdentity{0};
  uint64_t generation{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return authorityIdentity != 0 && generation != 0;
  }
  friend bool operator==(const OutputPolicyGenerationIdentity&,
                         const OutputPolicyGenerationIdentity&) = default;
};

// Partial, system-neutral output intent. Unknown colour-space/reference-white
// facts remain absent until an authority actually supplies them. This is not
// evidence that any physical output path can realize the request.
struct OutputRealizationIntent
{
  OutputPolicyGenerationIdentity policy;
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  // Target/output primaries are independent of transfer and retain their
  // domain explicitly while the intent crosses runtime boundaries.
  std::optional<OutputColorPrimaries> outputPrimaries;
  std::optional<float> referenceWhiteNits;

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool validTransfer = transfer == OutputColorTransfer::SDR ||
                               transfer == OutputColorTransfer::PQ ||
                               transfer == OutputColorTransfer::HLG;
    const bool validPrimaries = !outputPrimaries ||
                                *outputPrimaries == OutputColorPrimaries::BT709 ||
                                *outputPrimaries == OutputColorPrimaries::BT2020;
    return policy.IsValid() && validTransfer && validPrimaries &&
           (!referenceWhiteNits ||
            (std::isfinite(*referenceWhiteNits) && *referenceWhiteNits > 0.0F));
  }
  friend bool operator==(const OutputRealizationIntent&, const OutputRealizationIntent&) = default;
};

} // namespace KODI::VIDEO

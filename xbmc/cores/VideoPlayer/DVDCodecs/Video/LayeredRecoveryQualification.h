/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "SourceContributorIdentity.h"

#include <cstdint>

/*! \brief Authoritative random-access qualification for one filtered layer AU.
 *
 * This is packet/decoder provenance, not a presentation policy or a source
 * association key. It may retire a post-reset primary only while the
 * secondary decoder is unresolved or is in its typed CRA-leading phase.
 */
enum class LayeredRecoveryQualification : uint8_t
{
  UNKNOWN,
  NOT_RECOVERY_ELIGIBLE,
  RECOVERY_ELIGIBLE,
};

/*! \brief Secondary-layer random-access state for one decoder lifetime.
 *
 * CRA does not establish the same immediate post-reset output guarantee as
 * IDR. FFmpeg may legitimately suppress following RASL pictures, so the
 * codec stays in CRA_LEADING_PICTURES until an exact decoded non-leading
 * picture proves it has passed that leading-picture region.
 */
enum class LayeredRecoveryState : uint8_t
{
  UNRESOLVED,
  CRA_LEADING_PICTURES,
  CONVERGED,
};

[[nodiscard]] constexpr const char* LayeredRecoveryStateName(
    LayeredRecoveryState state) noexcept
{
  switch (state)
  {
    case LayeredRecoveryState::UNRESOLVED:
      return "UNRESOLVED";
    case LayeredRecoveryState::CRA_LEADING_PICTURES:
      return "CRA_LEADING_PICTURES";
    case LayeredRecoveryState::CONVERGED:
      return "CONVERGED";
  }
  return "UNRESOLVED";
}

// HEVC table 7-1 VCL NAL types. These classify the value transported in the
// FFmpeg packet-side-data contract; they are not a source association key.
[[nodiscard]] constexpr bool IsHevcIdrVcl(uint8_t nalType) noexcept
{
  return nalType == 19 || nalType == 20; // IDR_W_RADL / IDR_N_LP
}

[[nodiscard]] constexpr bool IsHevcCraVcl(uint8_t nalType) noexcept
{
  return nalType == 21; // CRA_NUT
}

[[nodiscard]] constexpr bool IsHevcRaslVcl(uint8_t nalType) noexcept
{
  return nalType == 8 || nalType == 9; // RASL_N / RASL_R
}

[[nodiscard]] constexpr bool IsHevcPostCraNonLeadingVcl(uint8_t nalType) noexcept
{
  // TRAIL, TSA, and STSA pictures are non-leading. RADL and RASL are leading
  // picture classes and intentionally cannot complete the CRA recovery phase.
  return nalType <= 5;
}

[[nodiscard]] constexpr const char* LayeredRecoveryQualificationName(
    LayeredRecoveryQualification qualification) noexcept
{
  switch (qualification)
  {
    case LayeredRecoveryQualification::UNKNOWN:
      return "UNKNOWN";
    case LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE:
      return "NOT_RECOVERY_ELIGIBLE";
    case LayeredRecoveryQualification::RECOVERY_ELIGIBLE:
      return "RECOVERY_ELIGIBLE";
  }
  return "UNKNOWN";
}

/*! \brief Immutable local transport of a filtered-layer recovery fact. */
struct LayeredRecoveryFact
{
  SourceContributorIdentity identity;
  uint32_t decoderEpoch{0};
  LayeredRecoveryQualification qualification{LayeredRecoveryQualification::UNKNOWN};
  uint8_t firstVclNalType{0xff};

  [[nodiscard]] constexpr bool IsValidFor(const SourceContributorIdentity& contributor,
                                          uint32_t epoch) const noexcept
  {
    return identity.IsValid() && identity == contributor && decoderEpoch == epoch;
  }
};

[[nodiscard]] constexpr LayeredRecoveryState AdvanceLayeredRecoveryState(
    LayeredRecoveryState state,
    const LayeredRecoveryFact& fact) noexcept
{
  if (state == LayeredRecoveryState::CONVERGED)
    return state;

  // Only an independently recoverable IDR provides an immediate reset point.
  if (IsHevcIdrVcl(fact.firstVclNalType) &&
      fact.qualification == LayeredRecoveryQualification::RECOVERY_ELIGIBLE)
  {
    return LayeredRecoveryState::CONVERGED;
  }

  // A decoded CRA is presentable but may be followed by unavailable RASL.
  if (IsHevcCraVcl(fact.firstVclNalType))
    return LayeredRecoveryState::CRA_LEADING_PICTURES;

  // Only an exact decoded non-leading picture proves a usable steady decode
  // state. This also preserves ordinary start-of-stream behavior when it is
  // the first exact output. RADL/RASL never advance the state.
  if (IsHevcPostCraNonLeadingVcl(fact.firstVclNalType))
  {
    return LayeredRecoveryState::CONVERGED;
  }

  return state;
}

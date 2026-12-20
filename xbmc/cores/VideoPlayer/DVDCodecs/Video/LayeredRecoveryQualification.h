/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "SourceContributorIdentity.h"

#include <cstddef>
#include <cstdint>
#include <span>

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

// Stock FFmpeg does not export layer-specific recovery side data. Inspect only the
// already split enhancement access unit, using the splitter's output framing.
// Never infer enhancement random access from the packed packet's keyframe flag.
[[nodiscard]] inline LayeredRecoveryFact ClassifyFilteredHevcRecovery(
    SourceContributorIdentity identity,
    uint32_t decoderEpoch,
    std::span<const uint8_t> bytes,
    unsigned int nalLengthSize) noexcept
{
  LayeredRecoveryFact fact{identity, decoderEpoch, LayeredRecoveryQualification::UNKNOWN, 0xff};
  if (nalLengthSize > 4 || bytes.empty())
    return fact;

  uint8_t firstVcl = 0xff;
  const auto inspect = [&firstVcl](std::span<const uint8_t> nal) {
    if (nal.size() < 2 || (nal[0] & 0x80) != 0 || (nal[1] & 7) == 0)
      return false;
    const uint8_t type = (nal[0] >> 1) & 0x3f;
    if (type <= 31)
    {
      if (nal.size() < 3)
        return false;
      if (firstVcl == 0xff)
        firstVcl = type;
    }
    return true;
  };

  if (nalLengthSize != 0)
  {
    while (!bytes.empty())
    {
      if (bytes.size() < nalLengthSize)
        return fact;
      uint32_t length = 0;
      for (unsigned int i = 0; i < nalLengthSize; ++i)
        length = (length << 8) | bytes[i];
      bytes = bytes.subspan(nalLengthSize);
      if (length > bytes.size() || !inspect(bytes.first(length)))
        return fact;
      bytes = bytes.subspan(length);
    }
  }
  else
  {
    // Search for Annex B start codes without treating a partial final prefix as
    // a NAL. A four-byte prefix is a zero byte followed by the three-byte code.
    const auto findStart = [](std::span<const uint8_t> data) {
      for (std::size_t i = 0; i + 2 < data.size(); ++i)
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
          return i;
      return data.size();
    };
    const std::size_t initial = findStart(bytes);
    if (initial == bytes.size())
      return fact;
    for (std::size_t i = 0; i < initial; ++i)
      if (bytes[i] != 0)
        return fact;
    bytes = bytes.subspan(initial + 3);
    for (;;)
    {
      const std::size_t next = findStart(bytes);
      auto nal = bytes.first(next);
      while (!nal.empty() && nal.back() == 0)
        nal = nal.first(nal.size() - 1);
      if (!inspect(nal))
        return fact;
      if (next == bytes.size())
        break;
      bytes = bytes.subspan(next + 3);
    }
  }

  fact.firstVclNalType = firstVcl;
  // Match the existing recovery contract for non-IRAP VCL. Without the
  // splitter's EL-configuration witness, even an IDR remains UNKNOWN; exact
  // decoded output and the existing CRA/non-leading state transitions still
  // govern recovery. Malformed/no-VCL input never authorizes a retirement.
  if (firstVcl < 16)
    fact.qualification = LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE;
  return fact;
}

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

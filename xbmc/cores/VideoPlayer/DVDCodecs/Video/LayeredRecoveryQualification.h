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
#include <optional>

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

// HEVC table 7-1 VCL NAL types. These classify the first VCL NAL of a filtered
// enhancement-layer access unit; they are not a source association key.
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

/*! \brief NAL length size declared by an HEVC decoder configuration record.
 *
 * This is the rule FFmpeg's dovi_split filter applies to its output
 * configuration. A record shorter than 23 bytes, or one that is not an hvcC
 * record, means the filtered packets are Annex B, reported as 0.
 */
[[nodiscard]] constexpr int HevcConfigurationNalLengthSize(const uint8_t* data,
                                                           size_t size) noexcept
{
  if (!data || size < 23 || data[0] != 1)
    return 0;
  return (data[21] & 0x03) + 1;
}

/*! \brief Header of the first VCL NAL unit in one HEVC access unit. */
struct HevcFirstVcl
{
  uint8_t nalType{0xff};
  uint8_t layerId{0xff};
};

/*! \brief Find the first VCL NAL unit of an HEVC access unit.
 *
 * \param nalLengthSize Length-prefix size of the payload, or 0 for Annex B.
 * \return The first NAL unit whose type is in the VCL range (0-31), or no
 *         value if the payload holds no complete VCL NAL unit or its length
 *         prefixes are malformed.
 */
[[nodiscard]] inline std::optional<HevcFirstVcl> FindFirstHevcVcl(const uint8_t* data,
                                                                  size_t size,
                                                                  int nalLengthSize) noexcept
{
  if (!data || nalLengthSize < 0 || nalLengthSize > 4)
    return std::nullopt;

  const auto isStartCode = [](const uint8_t* at, const uint8_t* end) noexcept
  {
    return end - at >= 3 && at[0] == 0 && at[1] == 0 &&
           (at[2] == 1 || (end - at >= 4 && at[2] == 0 && at[3] == 1));
  };

  const uint8_t* cursor = data;
  const uint8_t* const end = data + size;
  while (cursor < end)
  {
    size_t payloadSize = 0;
    if (nalLengthSize > 0)
    {
      if (static_cast<size_t>(end - cursor) < static_cast<size_t>(nalLengthSize))
        return std::nullopt;
      for (int index = 0; index < nalLengthSize; ++index)
        payloadSize = (payloadSize << 8) | cursor[index];
      cursor += nalLengthSize;
      if (static_cast<size_t>(end - cursor) < payloadSize)
        return std::nullopt;
    }
    else
    {
      while (cursor < end && !isStartCode(cursor, end))
        ++cursor;
      if (cursor == end)
        return std::nullopt;
      cursor += cursor[2] == 1 ? 3 : 4;
      const uint8_t* next = cursor;
      while (next < end && !isStartCode(next, end))
        ++next;
      payloadSize = static_cast<size_t>(next - cursor);
    }

    if (payloadSize >= 2)
    {
      const uint8_t nalType = (cursor[0] >> 1) & 0x3f;
      if (nalType <= 31)
      {
        return HevcFirstVcl{nalType,
                            static_cast<uint8_t>(((cursor[0] & 0x01) << 5) |
                                                 ((cursor[1] >> 3) & 0x1f))};
      }
    }
    cursor += payloadSize;
  }
  return std::nullopt;
}

/*! \brief Random-access qualification of one filtered enhancement-layer AU.
 *
 * Only an IDR can restart the enhancement decoder by itself, and only when
 * the stream carried the enhancement layer's own decoder configuration. VCL
 * types below BLA are never random-access points. CRA, BLA, reserved IRAP
 * types and an AU without a VCL NAL unit stay UNKNOWN, because classifying
 * them needs more than this one access unit.
 *
 * \param firstVclNalType First VCL NAL type of the AU, or 0xff for none.
 * \param configurationUsable Whether the enhancement decoder was opened with
 *        the stream's enhancement-layer configuration record.
 */
[[nodiscard]] constexpr LayeredRecoveryQualification ClassifyEnhancementLayerRecovery(
    uint8_t firstVclNalType, bool configurationUsable) noexcept
{
  if (firstVclNalType > 31)
    return LayeredRecoveryQualification::UNKNOWN;
  if (IsHevcIdrVcl(firstVclNalType))
    return configurationUsable ? LayeredRecoveryQualification::RECOVERY_ELIGIBLE
                               : LayeredRecoveryQualification::UNKNOWN;
  if (firstVclNalType < 16) // below BLA_W_LP
    return LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE;
  return LayeredRecoveryQualification::UNKNOWN;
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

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
 * configuration. A non-hvcC record means Annex B (0). An incomplete hvcC record
 * provides no framing authority (-1).
 */
[[nodiscard]] constexpr int HevcConfigurationNalLengthSize(const uint8_t* data,
                                                           size_t size) noexcept
{
  if (!data || size == 0 || data[0] != 1)
    return 0;
  if (size < 23)
    return -1;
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
 *         value if the payload holds no complete VCL NAL unit or the access
 *         unit has malformed framing or NAL headers.
 */
[[nodiscard]] inline std::optional<HevcFirstVcl> FindFirstHevcVcl(const uint8_t* data,
                                                                  size_t size,
                                                                  int nalLengthSize) noexcept
{
  if (!data || size == 0 || nalLengthSize < 0 || nalLengthSize > 4)
    return std::nullopt;

  std::span<const uint8_t> bytes{data, size};
  std::optional<HevcFirstVcl> firstVcl;
  const auto inspect = [&firstVcl](std::span<const uint8_t> nal)
  {
    if (nal.size() < 2 || (nal[0] & 0x80) != 0 || (nal[1] & 7) == 0)
      return false;
    const uint8_t type = (nal[0] >> 1) & 0x3f;
    if (type <= 31)
    {
      if (nal.size() < 3)
        return false;
      if (!firstVcl)
        firstVcl = HevcFirstVcl{type, static_cast<uint8_t>(((nal[0] & 1) << 5) |
                                                         ((nal[1] >> 3) & 0x1f))};
    }
    return true;
  };

  // Validate the entire access unit before returning its first VCL witness.
  if (nalLengthSize != 0)
  {
    while (!bytes.empty())
    {
      if (bytes.size() < static_cast<size_t>(nalLengthSize))
        return std::nullopt;
      uint32_t length = 0;
      for (int i = 0; i < nalLengthSize; ++i)
        length = (length << 8) | bytes[i];
      bytes = bytes.subspan(nalLengthSize);
      if (length > bytes.size() || !inspect(bytes.first(length)))
        return std::nullopt;
      bytes = bytes.subspan(length);
    }
  }
  else
  {
    const auto findStart = [](std::span<const uint8_t> data)
    {
      for (size_t i = 0; i + 2 < data.size(); ++i)
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
          return i;
      return data.size();
    };
    const size_t initial = findStart(bytes);
    if (initial == bytes.size())
      return std::nullopt;
    for (size_t i = 0; i < initial; ++i)
      if (bytes[i] != 0)
        return std::nullopt;
    bytes = bytes.subspan(initial + 3);
    for (;;)
    {
      const size_t next = findStart(bytes);
      auto nal = bytes.first(next);
      while (!nal.empty() && nal.back() == 0)
        nal = nal.first(nal.size() - 1);
      if (!inspect(nal))
        return std::nullopt;
      if (next == bytes.size())
        break;
      bytes = bytes.subspan(next + 3);
    }
  }
  return firstVcl;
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

// Stock FFmpeg supplies the split enhancement AU, not a layer-recovery flag.
[[nodiscard]] inline LayeredRecoveryFact ClassifyFilteredHevcRecovery(
    SourceContributorIdentity identity,
    uint32_t decoderEpoch,
    std::span<const uint8_t> bytes,
    int nalLengthSize,
    bool configurationUsable) noexcept
{
  LayeredRecoveryFact fact{identity, decoderEpoch, LayeredRecoveryQualification::UNKNOWN, 0xff};
  if (const auto firstVcl = FindFirstHevcVcl(bytes.data(), bytes.size(), nalLengthSize))
  {
    fact.firstVclNalType = firstVcl->nalType;
    fact.qualification = ClassifyEnhancementLayerRecovery(firstVcl->nalType, configurationUsable);
  }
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

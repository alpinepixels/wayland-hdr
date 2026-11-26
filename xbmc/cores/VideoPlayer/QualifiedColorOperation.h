/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace KODI::VIDEO
{

/*!
 * \brief Every qualified colour-processing operation Kodi defines.
 *
 * This is the catalogue: the single description of what qualified colour processing exists.
 * A request is classified into exactly one entry (ClassifyQualifiedColorOperation, next to the
 * shared S06/S081-S084 contracts it is built from). Each executor declares the entries it runs as
 * a QualifiedColorOperationSet; admission, renderer capabilities and policy grants all derive from
 * that set instead of restating it.
 *
 * DIRECT presentation is not a colour-processing operation and is not catalogued here.
 */
enum class QualifiedColorOperationKind : uint8_t
{
  SDR_PROCESSED, //!< S06: SDR through the colour processor to SDR.
  SDR_TO_PQ_REFERENCE_WHITE, //!< SDR mapped to PQ at the GUI reference white.
  HDR10_TO_SDR, //!< S081: explicit HDR10-to-SDR tone map.
  HDR10_TO_PQ, //!< S081: HDR10 adapted to the display peak on PQ, with or without peak detection.
  HDR10_COMPATIBLE_BASE_TO_SDR, //!< S081: Dolby Vision HDR10-compatible base, tone mapped to SDR.
  HDR10_PLUS_TO_SDR, //!< S082
  HDR10_PLUS_TO_PQ, //!< S082
  HLG_TO_SDR, //!< S082, including a Dolby Vision HLG-compatible base.
  HLG_TO_PQ, //!< S082, including a Dolby Vision HLG-compatible base.
  DOLBY_VISION_RESHAPE_TO_SDR, //!< S083
  DOLBY_VISION_RESHAPE_TO_PQ, //!< S083
  DOLBY_VISION_FEL_TO_SDR, //!< S084
  DOLBY_VISION_FEL_TO_PQ, //!< S084
  COUNT,
};

inline constexpr std::size_t QUALIFIED_COLOR_OPERATION_KIND_COUNT =
    static_cast<std::size_t>(QualifiedColorOperationKind::COUNT);

//! One classified operation: its kind plus the modifiers that change what the executor must run.
struct QualifiedColorOperation
{
  QualifiedColorOperationKind kind{QualifiedColorOperationKind::COUNT};
  //! Temporal source-peak detection is part of this operation.
  bool peakDetection{false};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    return kind != QualifiedColorOperationKind::COUNT;
  }
  constexpr bool operator==(const QualifiedColorOperation&) const = default;
};

//! The operations one executor admits. A value type: executors publish it, policy reads it.
class QualifiedColorOperationSet
{
public:
  constexpr QualifiedColorOperationSet& Add(QualifiedColorOperation operation) noexcept
  {
    if (operation.IsValid())
      m_bits |= Bit(operation);
    return *this;
  }
  constexpr QualifiedColorOperationSet& Add(QualifiedColorOperationKind kind,
                                            bool peakDetection = false) noexcept
  {
    return Add(QualifiedColorOperation{kind, peakDetection});
  }
  [[nodiscard]] constexpr bool Contains(QualifiedColorOperation operation) const noexcept
  {
    return operation.IsValid() && (m_bits & Bit(operation)) != 0;
  }
  //! The kind is admitted in at least one modifier combination.
  [[nodiscard]] constexpr bool ContainsKind(QualifiedColorOperationKind kind) const noexcept
  {
    return Contains({kind, false}) || Contains({kind, true});
  }
  //! Some admitted operation includes peak detection.
  [[nodiscard]] constexpr bool AdmitsPeakDetection() const noexcept
  {
    // Odd bits are the peak-detection variants.
    return (m_bits & PEAK_DETECTION_BITS) != 0;
  }
  [[nodiscard]] constexpr bool IsEmpty() const noexcept { return m_bits == 0; }
  constexpr bool operator==(const QualifiedColorOperationSet&) const = default;

private:
  static_assert(QUALIFIED_COLOR_OPERATION_KIND_COUNT * 2 <= 32, "operation mask overflow");
  static constexpr uint32_t PEAK_DETECTION_BITS = 0xAAAAAAAAU;

  [[nodiscard]] static constexpr uint32_t Bit(QualifiedColorOperation operation) noexcept
  {
    return uint32_t{1} << (static_cast<uint32_t>(operation.kind) * 2 +
                           (operation.peakDetection ? 1U : 0U));
  }

  uint32_t m_bits{0};
};

} // namespace KODI::VIDEO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <chrono>
#include <cmath>
#include <optional>

namespace KODI::VIDEO
{

//! Owner observation only: neither a frame lease nor a presentation permit.
struct VideoPresentationReleaseHold
{
  VideoPictureIdentity source;
  std::chrono::steady_clock::time_point target;

  [[nodiscard]] bool Protects(const VideoPictureIdentity& current,
                              std::chrono::steady_clock::time_point now) const noexcept
  {
    return source.IsPresentationAdmissible() && source == current && now < target;
  }
};

// Timing errors separated by an integer period are the same display phase.
class CircularPhaseAccumulator
{
public:
  void Reset(double period = 0.0)
  {
    m_sin = 0.0;
    m_cos = 0.0;
    m_samples = 0;
    m_period = period;
  }

  void Add(double error, double period)
  {
    if (!std::isfinite(error) || !std::isfinite(period) || period <= 0.0)
      return;
    if (m_period != period)
      Reset(period);

    const double phase = std::remainder(error, period);
    constexpr double TWO_PI = 6.283185307179586476925286766559;
    const double angle = TWO_PI * phase / period;
    m_sin += std::sin(angle);
    m_cos += std::cos(angle);
    ++m_samples;
  }

  [[nodiscard]] std::optional<double> Mean() const
  {
    if (m_samples == 0 || m_period <= 0.0 || std::hypot(m_sin, m_cos) < 1e-12)
      return std::nullopt;
    constexpr double TWO_PI = 6.283185307179586476925286766559;
    return std::atan2(m_sin, m_cos) * m_period / TWO_PI;
  }

  void ClearSamples() { Reset(m_period); }
  [[nodiscard]] int Samples() const { return m_samples; }
  [[nodiscard]] double Period() const { return m_period; }

private:
  double m_sin{0.0};
  double m_cos{0.0};
  int m_samples{0};
  double m_period{0.0};
};

//! Fraction of a refresh period, either side of a cadence boundary, inside which the established
//! side is held. It must exceed the media clock's pass-to-pass jitter.
inline constexpr double CADENCE_HOLD_MARGIN_PERIODS{0.25};

struct CadencePhaseHold
{
  //! +1: the next frame is due at the earlier refresh, -1: at the later one.
  int side{1};
  //! Phase of the selection error against the refresh grid, in (-period/2, period/2].
  double phase{0.0};
  //! Offset to add to the selection time so the decision stays on side.
  double offset{0.0};
};

// When the display refresh is not an exact multiple of the content frame rate, the next frame's
// phase against the refresh grid drifts slowly. Each time it crosses zero the cadence must change
// once (one frame shown for an extra refresh). Media clock jitter makes the raw decision flip
// back and forth while the phase is near zero. Hold the established side until the phase is
// clearly past the boundary, so each crossing changes cadence exactly once.
// establishedSide 0 means no history: the observed side is taken as is.
[[nodiscard]] inline std::optional<CadencePhaseHold> HoldCadencePhase(int establishedSide,
                                                                      double error,
                                                                      double period,
                                                                      double margin)
{
  if (!std::isfinite(error) || !std::isfinite(period) || period <= 0.0 ||
      !std::isfinite(margin) || margin <= 0.0 || margin >= period / 2.0)
    return std::nullopt;

  CadencePhaseHold hold;
  hold.phase = std::remainder(error, period);
  // Selection presents when the selection time is strictly past the boundary.
  const int observedSide = hold.phase > 0.0 ? 1 : -1;
  if (establishedSide == 0 || std::abs(hold.phase) > margin)
  {
    hold.side = observedSide;
    return hold;
  }

  hold.side = establishedSide < 0 ? -1 : 1;
  if (hold.side != observedSide)
    hold.offset = static_cast<double>(hold.side) * margin - hold.phase;
  return hold;
}

} // namespace KODI::VIDEO

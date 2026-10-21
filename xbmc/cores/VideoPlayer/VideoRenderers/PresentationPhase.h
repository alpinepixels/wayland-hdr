/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cmath>
#include <optional>

namespace KODI::VIDEO
{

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

} // namespace KODI::VIDEO

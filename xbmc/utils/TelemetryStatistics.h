/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>

namespace KODI::UTILS
{

template<typename T, typename Clock = std::chrono::steady_clock>
struct TelemetryObservedValue
{
  T value{};
  typename Clock::time_point sampledAt{};
};

template<typename T, typename Clock = std::chrono::steady_clock>
struct TelemetryStatisticsSnapshot
{
  using Duration = typename Clock::duration;

  std::optional<TelemetryObservedValue<T, Clock>> current;
  std::optional<TelemetryObservedValue<T, Clock>> minimum;
  std::optional<TelemetryObservedValue<T, Clock>> maximum;
  std::optional<long double> average;
  uint64_t validSampleCount{};
  Duration observedDuration{};

  [[nodiscard]] bool HasHistory() const noexcept
  {
    return validSampleCount != 0 && minimum.has_value() && maximum.has_value() && average;
  }
};

// The current value is inclusive at maximumAge. Observe the first clock tick
// on which its value can change, without scheduling already-expired samples.
template<typename T, typename Clock>
[[nodiscard]] std::optional<typename Clock::time_point> TelemetryCurrentTransitionDeadline(
    const TelemetryStatisticsSnapshot<T, Clock>& stat,
    typename Clock::time_point now,
    typename Clock::duration maximumAge)
{
  using Duration = typename Clock::duration;
  using TimePoint = typename Clock::time_point;
  if (!stat.current || maximumAge < Duration::zero())
    return std::nullopt;
  const auto sampledAt = stat.current->sampledAt;
  if (now < sampledAt)
    return sampledAt;
  if (maximumAge == Duration::max() ||
      sampledAt > TimePoint::max() - maximumAge - Duration{1})
    return std::nullopt;
  const auto expiresAt = sampledAt + maximumAge + Duration{1};
  if (now >= expiresAt)
    return std::nullopt;
  return expiresAt;
}

/*! Constant-memory accumulator. Unweighted gauges use an arithmetic sample mean.
 *  Interval-derived values should use AddTimeWeighted; their mean is weighted by the
 *  duration represented by each observation. Current validity expires independently
 *  from retained min/max/average history.
 */
template<typename T, typename Clock = std::chrono::steady_clock>
class TelemetryStatisticsAccumulator
{
  static_assert(std::is_arithmetic_v<T>);

public:
  using Duration = typename Clock::duration;
  using TimePoint = typename Clock::time_point;

  [[nodiscard]] bool AddSample(T value, TimePoint sampledAt)
  {
    return Add(value, sampledAt, 1.0L, Duration::zero());
  }

  [[nodiscard]] bool AddTimeWeighted(T value, TimePoint sampledAt, Duration representedDuration)
  {
    if (representedDuration <= Duration::zero())
      return false;
    return Add(value, sampledAt, std::chrono::duration<long double>(representedDuration).count(),
               representedDuration);
  }

  [[nodiscard]] bool SetCurrentOnly(T value, TimePoint sampledAt)
  {
    if (!IsValid(value) || sampledAt == TimePoint{} ||
        (m_current && sampledAt < m_current->sampledAt))
      return false;
    m_current = TelemetryObservedValue<T, Clock>{value, sampledAt};
    return true;
  }

  void InvalidateCurrent() noexcept { m_current.reset(); }

  void Reset() noexcept
  {
    m_current.reset();
    m_minimum.reset();
    m_maximum.reset();
    m_lastAccumulatedAt.reset();
    m_averageWeight = 0.0L;
    m_average = 0.0L;
    m_sampleCount = 0;
    m_observedDuration = Duration::zero();
  }

  [[nodiscard]] TelemetryStatisticsSnapshot<T, Clock> Snapshot(TimePoint now,
                                                                 Duration maximumAge) const
  {
    TelemetryStatisticsSnapshot<T, Clock> result;
    if (m_current && maximumAge >= Duration::zero() && now >= m_current->sampledAt &&
        now - m_current->sampledAt <= maximumAge)
      result.current = m_current;
    result.minimum = m_minimum;
    result.maximum = m_maximum;
    if (m_sampleCount != 0)
      result.average = m_average;
    result.validSampleCount = m_sampleCount;
    result.observedDuration = m_observedDuration;
    return result;
  }

private:
  [[nodiscard]] static bool IsValid(T value) noexcept
  {
    if constexpr (std::is_floating_point_v<T>)
      return std::isfinite(value);
    return true;
  }

  [[nodiscard]] bool Add(T value, TimePoint sampledAt, long double weight, Duration duration)
  {
    if (!IsValid(value) || !std::isfinite(weight) || weight <= 0.0L ||
        sampledAt == TimePoint{} || (m_lastAccumulatedAt && sampledAt <= *m_lastAccumulatedAt))
    {
      return false;
    }

    const TelemetryObservedValue<T, Clock> observation{value, sampledAt};
    m_current = observation;
    if (!m_minimum || value < m_minimum->value)
      m_minimum = observation;
    if (!m_maximum || value > m_maximum->value)
      m_maximum = observation;

    const long double totalWeight = m_averageWeight + weight;
    const long double valueAsLongDouble = static_cast<long double>(value);
    if (m_averageWeight == 0.0L)
      m_average = valueAsLongDouble;
    else
    {
      const long double priorFraction = m_averageWeight / totalWeight;
      const long double sampleFraction = weight / totalWeight;
      m_average = m_average * priorFraction + valueAsLongDouble * sampleFraction;
    }
    m_averageWeight = totalWeight;

    if (m_sampleCount != std::numeric_limits<uint64_t>::max())
      ++m_sampleCount;
    if (duration > Duration::zero())
    {
      const auto remaining = Duration::max() - m_observedDuration;
      m_observedDuration += duration > remaining ? remaining : duration;
    }
    m_lastAccumulatedAt = sampledAt;
    return true;
  }

  std::optional<TelemetryObservedValue<T, Clock>> m_current;
  std::optional<TelemetryObservedValue<T, Clock>> m_minimum;
  std::optional<TelemetryObservedValue<T, Clock>> m_maximum;
  std::optional<TimePoint> m_lastAccumulatedAt;
  long double m_averageWeight{};
  long double m_average{};
  uint64_t m_sampleCount{};
  Duration m_observedDuration{};
};

} // namespace KODI::UTILS

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::UTILS
{

//! Distribution of one class of nanosecond measurements over a reporting window.
struct RefreshPassBudgetSummary
{
  std::size_t count{0};
  int64_t p50Ns{0};
  int64_t p95Ns{0};
  int64_t maxNs{0};
};

//! Bounded sample set for once-per-window percentile summaries of render-loop pass costs.
//! Diagnostic only: it records what happened and grants nothing. Samples beyond the bound are
//! counted and folded into the maximum, so a window can never grow without limit.
class CRefreshPassBudgetSamples
{
public:
  static constexpr std::size_t DEFAULT_CAPACITY = 4096;

  explicit CRefreshPassBudgetSamples(std::size_t capacity = DEFAULT_CAPACITY)
    : m_capacity(capacity)
  {
    m_samples.reserve(capacity);
  }

  void Add(int64_t ns)
  {
    if (ns < 0)
      return;
    ++m_count;
    m_max = std::max(m_max, ns);
    if (m_samples.size() < m_capacity)
      m_samples.push_back(ns);
  }

  [[nodiscard]] std::size_t Count() const { return m_count; }

  //! Percentiles use the retained samples; count and maximum cover every sample.
  [[nodiscard]] RefreshPassBudgetSummary Summarise() const
  {
    RefreshPassBudgetSummary summary;
    summary.count = m_count;
    summary.maxNs = m_max;
    if (m_samples.empty())
      return summary;
    std::vector<int64_t> sorted(m_samples);
    std::sort(sorted.begin(), sorted.end());
    const auto at = [&sorted](std::size_t percent) {
      const std::size_t index = (sorted.size() - 1) * percent / 100;
      return sorted[index];
    };
    summary.p50Ns = at(50);
    summary.p95Ns = at(95);
    return summary;
  }

  void Clear()
  {
    m_samples.clear();
    m_count = 0;
    m_max = 0;
  }

private:
  std::size_t m_capacity;
  std::vector<int64_t> m_samples;
  std::size_t m_count{0};
  int64_t m_max{0};
};

} // namespace KODI::UTILS

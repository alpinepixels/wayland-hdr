#pragma once

#include "utils/log.h"
#include "utils/FlightRecorder.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>

namespace KODI::UTILS
{
class RenderEligibilityProbe
{
public:
  bool Check(bool passed, const char* reason)
  {
    if (!passed)
      m_reason = reason;
    return passed;
  }

  bool Check(bool passed, const char* reason, FlightGuiRetentionPredicate predicate)
  {
    return Check(passed, reason, static_cast<uint8_t>(predicate));
  }

  bool Check(bool passed, const char* reason, FlightProducerWaitPredicate predicate)
  {
    return Check(passed, reason, static_cast<uint8_t>(predicate));
  }

  bool Check(bool passed, const char* reason, uint8_t predicate)
  {
    const auto bit = uint64_t{1} << predicate;
    m_evaluatedMask |= bit;
    if (passed)
      m_passedMask |= bit;
    else if (m_firstFailedPredicate == 0xff)
      m_firstFailedPredicate = predicate;
    return Check(passed, reason);
  }

  const char* Reason() const { return m_reason; }
  uint64_t EvaluatedMask() const { return m_evaluatedMask; }
  uint64_t PassedMask() const { return m_passedMask; }
  uint8_t FirstFailedPredicate() const { return m_firstFailedPredicate; }

private:
  const char* m_reason{"eligible"};
  uint64_t m_evaluatedMask{0};
  uint64_t m_passedMask{0};
  uint8_t m_firstFailedPredicate{0xff};
};

class RenderEligibilityCounters
{
public:
  explicit RenderEligibilityCounters(const char* site) : m_site(site) {}

  void Record(const char* reason)
  {
    static const bool enabled = []
    {
      const char* value = std::getenv("KODI_GUI_ELIGIBILITY_DIAGNOSTICS");
      return value && value[0] == '1' && value[1] == '\0';
    }();

    if (!enabled)
      return;

    ++m_counts[reason];
    const auto now = std::chrono::steady_clock::now();

    if (now - m_lastSummary < std::chrono::seconds(1))
      return;

    std::string summary;
    uint64_t total = 0;
    for (const auto& [label, count] : m_counts)
    {
      summary += std::string(label) + "=" + std::to_string(count) + " ";
      total += count;
    }

    CLog::Log(LOGINFO, "G5-ELIGIBILITY {} total={} {}", m_site, total, summary);

    m_counts.clear();
    m_lastSummary = now;
  }

private:
  const char* m_site;
  std::map<std::string_view, uint64_t> m_counts;
  std::chrono::steady_clock::time_point m_lastSummary{
      std::chrono::steady_clock::now()};
};
} // namespace KODI::UTILS

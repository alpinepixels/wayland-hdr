#pragma once

#include "ColorManager.h"

#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class CurrentOutputObservationChange
{
  NONE,
  AVAILABLE,
  CHANGED,
  REVOKED,
};

struct CurrentOutputObservationConsumption
{
  CurrentOutputObservationChange change{CurrentOutputObservationChange::NONE};
  std::optional<WaylandCurrentOutputImageDescriptionObservation> observation;
};

// This class is diagnostic-only. It holds no presentation or HDR policy authority.
// Query generations are intentionally excluded from semantic comparison.
class CCurrentOutputObservationConsumer
{
public:
  [[nodiscard]] CurrentOutputObservationConsumption Consume(
      const WaylandCurrentOutputCapabilityQuerySnapshot& query,
      const std::optional<WaylandCurrentOutputImageDescriptionObservation>& observation)
  {
    if (observation &&
        query.status == WaylandCurrentOutputCapabilityQueryStatus::READY &&
        observation->outputGlobalName == query.outputGlobalName &&
        observation->outputLifetimeGeneration == query.outputLifetimeGeneration &&
        observation->queryGeneration == query.queryGeneration)
    {
      const auto& next = *observation;
      if (m_last)
      {
        const bool sameIdentity =
            m_last->outputGlobalName == next.outputGlobalName &&
            m_last->outputLifetimeGeneration == next.outputLifetimeGeneration;

        const auto& a = m_last->facts;
        const auto& b = next.facts;

        const bool sameFacts =
            a.icc == b.icc &&
            a.namedTransfer == b.namedTransfer &&
            a.transfer == b.transfer &&
            a.namedPrimaries == b.namedPrimaries &&
            a.primaries == b.primaries &&
            a.hasLuminances == b.hasLuminances &&
            a.minLuminanceTimes10000 == b.minLuminanceTimes10000 &&
            a.maxLuminance == b.maxLuminance &&
            a.referenceLuminance == b.referenceLuminance &&
            a.hasTargetLuminance == b.hasTargetLuminance &&
            a.targetMinimumLuminanceTimes10000 ==
                b.targetMinimumLuminanceTimes10000 &&
            a.targetMaximumLuminance == b.targetMaximumLuminance &&
            a.powerTransfer == b.powerTransfer &&
            a.powerTimes10000 == b.powerTimes10000;

        if (sameIdentity && sameFacts)
          return {};
      }

      const auto change = m_last ? CurrentOutputObservationChange::CHANGED
                                 : CurrentOutputObservationChange::AVAILABLE;
      m_last = next;
      return {change, next};
    }

    // A requery is not evidence of output loss.
    if (query.status == WaylandCurrentOutputCapabilityQueryStatus::QUERYING)
      return {};

    // FAILED and ABSENT revoke a previously delivered observation, but never
    // generate repeated revocations on subsequent owner iterations.
    if (query.status == WaylandCurrentOutputCapabilityQueryStatus::FAILED ||
        query.status == WaylandCurrentOutputCapabilityQueryStatus::ABSENT)
    {
      if (m_last)
      {
        m_last.reset();
        return {CurrentOutputObservationChange::REVOKED, std::nullopt};
      }
    }

    return {};
  }

private:
  std::optional<WaylandCurrentOutputImageDescriptionObservation> m_last;
};

} // namespace KODI::WINDOWING::WAYLAND

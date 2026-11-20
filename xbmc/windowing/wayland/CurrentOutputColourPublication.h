#pragma once

#include "CurrentOutputColourClassifier.h"
#include "CurrentOutputObservationConsumer.h"

#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

// Current means that a completed image-description observation is held for the
// presently queried output lifetime and query. It is NOT presentation authority.
enum class CurrentOutputColourFreshness
{
  NO_OBSERVATION,
  CURRENT,
  REFRESHING,
  PREVIOUS_OUTPUT
};

struct CurrentOutputColourPublicationSnapshot
{
  CurrentOutputColourClassificationResult result{
      CurrentOutputColourClassification::NO_OBSERVATION,
      CurrentOutputColourReason::NO_OBSERVATION};
  CurrentOutputColourFreshness freshness{CurrentOutputColourFreshness::NO_OBSERVATION};
  CurrentOutputColourEvidenceProfile profile{CurrentOutputColourEvidenceProfile::UNQUALIFIED};
  std::optional<WaylandCurrentOutputImageDescriptionObservation> observation{};
  uint64_t semanticGeneration{0};
};

// Owner-thread-only, read-only publication. Does not subscribe to Wayland,
// refresh policy, change output identity, or take presentation authority.
//
// Consume() is authoritative for semantic observation changes, including facts
// that this classifier does not interpret (such as target luminance). Query
// status remains authoritative for freshness. The completed observation is
// additionally passed to prove that an equivalent READY requery completed;
// it must match the query identity. A B1 NONE result is not by itself a READY.
class CCurrentOutputColourPublication
{
public:
  [[nodiscard]] const CurrentOutputColourPublicationSnapshot& GetSnapshot() const noexcept
  {
    return m_snapshot;
  }

  [[nodiscard]] CurrentOutputColourPublicationSnapshot Update(
      const WaylandCurrentOutputCapabilityQuerySnapshot& query,
      const std::optional<WaylandCurrentOutputImageDescriptionObservation>& completed,
      const CurrentOutputObservationConsumption& consumed,
      CurrentOutputColourEvidenceProfile profile) noexcept
  {
    using Q = WaylandCurrentOutputCapabilityQueryStatus;
    using Change = CurrentOutputObservationChange;
    using Fresh = CurrentOutputColourFreshness;

    const bool matchingCompleted =
        query.status == Q::READY && completed && query.outputGlobalName != 0 &&
        query.outputLifetimeGeneration != 0 && query.queryGeneration != 0 &&
        completed->outputGlobalName == query.outputGlobalName &&
        completed->outputLifetimeGeneration == query.outputLifetimeGeneration &&
        completed->queryGeneration == query.queryGeneration;

    // Explicit failure or removal takes precedence over any stale B1 delivery.
    if (query.status == Q::FAILED || query.status == Q::ABSENT)
    {
      if (m_snapshot.freshness != Fresh::NO_OBSERVATION ||
          m_snapshot.observation.has_value())
      {
        ++m_snapshot.semanticGeneration;
      }
      m_snapshot.result = {CurrentOutputColourClassification::NO_OBSERVATION,
                           CurrentOutputColourReason::NO_OBSERVATION};
      m_snapshot.observation.reset();
      m_snapshot.freshness = Fresh::NO_OBSERVATION;
      m_snapshot.profile = profile;
      return m_snapshot;
    }

    // Preserve history but never label a retired output as CURRENT.
    const auto markPreviousOutput = [&]()
    {
      if (!m_snapshot.observation)
        return;
      const bool sameOutput =
          m_snapshot.observation->outputGlobalName == query.outputGlobalName &&
          m_snapshot.observation->outputLifetimeGeneration ==
              query.outputLifetimeGeneration;
      if (!sameOutput && m_snapshot.freshness != Fresh::PREVIOUS_OUTPUT)
      {
        ++m_snapshot.semanticGeneration;
        m_snapshot.freshness = Fresh::PREVIOUS_OUTPUT;
      }
    };

    // A positive B1 delivery must itself be valid; never trust a stale event.
    const bool positive = consumed.change == Change::AVAILABLE ||
                          consumed.change == Change::CHANGED;
    if (positive && (!matchingCompleted || !consumed.observation ||
                     consumed.observation->outputGlobalName != query.outputGlobalName ||
                     consumed.observation->outputLifetimeGeneration !=
                         query.outputLifetimeGeneration ||
                     consumed.observation->queryGeneration != query.queryGeneration))
    {
      markPreviousOutput();
      return m_snapshot;
    }

    if (query.status == Q::QUERYING)
    {
      if (m_snapshot.observation)
      {
        const bool sameOutput =
            m_snapshot.observation->outputGlobalName == query.outputGlobalName &&
            m_snapshot.observation->outputLifetimeGeneration ==
                query.outputLifetimeGeneration;
        const auto next = sameOutput ? Fresh::REFRESHING : Fresh::PREVIOUS_OUTPUT;
        if (next != m_snapshot.freshness && next == Fresh::PREVIOUS_OUTPUT)
          ++m_snapshot.semanticGeneration;
        m_snapshot.freshness = next;
      }
      // Do not reclassify uncompleted facts or apply profile changes yet.
      return m_snapshot;
    }

    if (!matchingCompleted)
    {
      markPreviousOutput();
      return m_snapshot;
    }

    const bool sameOutput =
        m_snapshot.observation &&
        m_snapshot.observation->outputGlobalName == query.outputGlobalName &&
        m_snapshot.observation->outputLifetimeGeneration ==
            query.outputLifetimeGeneration;

    if (positive)
    {
      const bool changed = !sameOutput || consumed.change == Change::CHANGED ||
                           m_snapshot.profile != profile ||
                           m_snapshot.freshness == Fresh::NO_OBSERVATION;
      if (changed)
        ++m_snapshot.semanticGeneration;
      m_snapshot.observation = *completed;
      m_snapshot.profile = profile;
      m_snapshot.result = ClassifyCurrentOutputColour(completed->facts, profile);
      m_snapshot.freshness = Fresh::CURRENT;
      return m_snapshot;
    }

    // For B1 NONE + READY: B1 deduplicated an equivalent requery.
    // Only the already known output is refreshed, with no semantic increment.
    // A first observation must arrive as B1 AVAILABLE.
    if (consumed.change == Change::NONE && sameOutput)
    {
      if (m_snapshot.profile != profile)
      {
        ++m_snapshot.semanticGeneration;
        m_snapshot.result = ClassifyCurrentOutputColour(completed->facts, profile);
      }
      m_snapshot.observation = *completed; // latest query identity, same B1 facts
      m_snapshot.profile = profile;
      m_snapshot.freshness = Fresh::CURRENT;
    }
    else if (consumed.change == Change::NONE && !sameOutput)
    {
      // READY for a different lifetime is not evidence for the old output.
      markPreviousOutput();
    }
    return m_snapshot;
  }

private:
  CurrentOutputColourPublicationSnapshot m_snapshot;
};

} // namespace KODI::WINDOWING::WAYLAND

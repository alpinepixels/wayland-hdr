#pragma once

#include "KWinOutputObservation.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

struct KWinQualifiedPhysicalMode
{
  std::uint64_t nativeModeIdentity{};
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  bool current{};

  bool operator==(const KWinQualifiedPhysicalMode&) const = default;
};

// A value-only, read-only catalogue tied to the exact Kodi presentation surface,
// wl_output global, and completed KWin device lifetime. Refresh remains integer
// mHz and native mode identities are scoped to deviceLifetime.
struct KWinQualifiedPhysicalModeCatalogue
{
  std::uint64_t catalogueGeneration{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
  std::uint64_t selectedOutputGeneration{};
  std::uint64_t resolverPublicationGeneration{};
  std::uint64_t deviceLifetime{};
  std::uint64_t deviceCompletedGeneration{};
  std::uint64_t currentModeIdentity{};
  std::string connectorName;
  std::string uuid;
  std::string edidDigest;
  bool replicationSourceKnown{};
  std::string replicationSourceUuid;
  std::vector<KWinQualifiedPhysicalMode> modes;
};

enum class KWinPhysicalModeCatalogueUpdate
{
  UNAVAILABLE,
  PUBLISHED,
  REPLACED,
  UNCHANGED,
  INVALIDATED,
  GENERATION_EXHAUSTED
};

[[nodiscard]] inline std::optional<KWinQualifiedPhysicalModeCatalogue>
BuildKWinQualifiedPhysicalModeCatalogue(const KWinSelectedOutputObservation& observation)
{
  if ((observation.status != KWinOutputObservationStatus::CURRENT &&
       observation.status != KWinOutputObservationStatus::MODE_MISMATCH) ||
      !observation.device ||
      observation.publicationGeneration == 0 || observation.selectedOutputGeneration == 0 ||
      observation.presentationSurfaceGeneration == 0 || observation.waylandOutputGlobal == 0)
    return std::nullopt;

  const auto& device = *observation.device;
  if (!device.complete || !device.modeCatalogueComplete || device.deviceLifetime == 0 ||
      device.completedGeneration == 0 || device.currentModeIdentity == 0 ||
      device.connectorName.empty() || device.uuid.empty() || device.edidDigest.empty() ||
      device.width <= 0 || device.height <= 0 || device.refreshMilliHz <= 0 ||
      device.availableModes.empty())
    return std::nullopt;

  KWinQualifiedPhysicalModeCatalogue result;
  result.presentationSurfaceGeneration = observation.presentationSurfaceGeneration;
  result.waylandOutputGlobal = observation.waylandOutputGlobal;
  result.selectedOutputGeneration = observation.selectedOutputGeneration;
  result.resolverPublicationGeneration = observation.publicationGeneration;
  result.deviceLifetime = device.deviceLifetime;
  result.deviceCompletedGeneration = device.completedGeneration;
  result.currentModeIdentity = device.currentModeIdentity;
  result.connectorName = device.connectorName;
  result.uuid = device.uuid;
  result.edidDigest = device.edidDigest;
  result.replicationSourceKnown = device.replicationSourceKnown;
  result.replicationSourceUuid = device.replicationSourceUuid;

  std::vector<std::uint64_t> identities;
  identities.reserve(device.availableModes.size());
  std::size_t currentMatches = 0;
  result.modes.reserve(device.availableModes.size());
  for (const auto& mode : device.availableModes)
  {
    if (mode.nativeModeIdentity == 0 || mode.width <= 0 || mode.height <= 0 ||
        mode.refreshMilliHz <= 0 ||
        std::find(identities.begin(), identities.end(), mode.nativeModeIdentity) !=
            identities.end())
      return std::nullopt;

    identities.push_back(mode.nativeModeIdentity);
    const bool current = mode.nativeModeIdentity == device.currentModeIdentity;
    if (current)
    {
      ++currentMatches;
      if (mode.width != device.width || mode.height != device.height ||
          mode.refreshMilliHz != device.refreshMilliHz)
        return std::nullopt;
    }
    result.modes.push_back(
        {mode.nativeModeIdentity, mode.width, mode.height, mode.refreshMilliHz, current});
  }

  if (currentMatches != 1)
    return std::nullopt;
  return result;
}

class CKWinPhysicalModeCataloguePublisher
{
public:
  [[nodiscard]] KWinPhysicalModeCatalogueUpdate Update(
      const KWinSelectedOutputObservation& observation)
  {
    if (m_current && MatchesCurrent(*m_current, observation))
    {
      m_current->selectedOutputGeneration = observation.selectedOutputGeneration;
      m_current->resolverPublicationGeneration = observation.publicationGeneration;
      m_current->deviceCompletedGeneration = observation.device->completedGeneration;
      return KWinPhysicalModeCatalogueUpdate::UNCHANGED;
    }

    auto next = BuildKWinQualifiedPhysicalModeCatalogue(observation);
    if (!next)
    {
      if (!m_current)
        return KWinPhysicalModeCatalogueUpdate::UNAVAILABLE;
      m_current.reset();
      return KWinPhysicalModeCatalogueUpdate::INVALIDATED;
    }

    const bool hadCurrent = m_current.has_value();
    const bool samePayload = hadCurrent && SameCataloguePayload(*m_current, *next);
    if (samePayload)
    {
      // Refresh source generations without publishing a new logical catalogue.
      m_current->selectedOutputGeneration = next->selectedOutputGeneration;
      m_current->resolverPublicationGeneration = next->resolverPublicationGeneration;
      m_current->deviceCompletedGeneration = next->deviceCompletedGeneration;
      m_current->currentModeIdentity = next->currentModeIdentity;
      for (auto& mode : m_current->modes)
        mode.current = mode.nativeModeIdentity == next->currentModeIdentity;
      return KWinPhysicalModeCatalogueUpdate::UNCHANGED;
    }

    if (m_nextGeneration == std::numeric_limits<std::uint64_t>::max())
    {
      m_current.reset();
      return KWinPhysicalModeCatalogueUpdate::GENERATION_EXHAUSTED;
    }

    next->catalogueGeneration = ++m_nextGeneration;
    m_current = std::move(next);
    return hadCurrent ? KWinPhysicalModeCatalogueUpdate::REPLACED
                      : KWinPhysicalModeCatalogueUpdate::PUBLISHED;
  }

  [[nodiscard]] const std::optional<KWinQualifiedPhysicalModeCatalogue>& Get() const
  {
    return m_current;
  }

  [[nodiscard]] bool Invalidate() noexcept
  {
    const bool hadCatalogue = m_current.has_value();
    m_current.reset();
    return hadCatalogue;
  }

private:
  // The existing catalogue has already passed full structural validation. Reuse it
  // only if every source fact used by the builder still matches (including current mode).
  static bool MatchesCurrent(const KWinQualifiedPhysicalModeCatalogue& current,
                             const KWinSelectedOutputObservation& observation)
  {
    if ((observation.status != KWinOutputObservationStatus::CURRENT &&
         observation.status != KWinOutputObservationStatus::MODE_MISMATCH) ||
        !observation.device || observation.publicationGeneration == 0 ||
        observation.selectedOutputGeneration == 0 ||
        observation.presentationSurfaceGeneration != current.presentationSurfaceGeneration ||
        observation.waylandOutputGlobal != current.waylandOutputGlobal)
      return false;
    const auto& device = *observation.device;
    if (!device.complete || !device.modeCatalogueComplete || device.completedGeneration == 0 ||
        device.deviceLifetime != current.deviceLifetime ||
        device.currentModeIdentity != current.currentModeIdentity ||
        device.connectorName != current.connectorName || device.uuid != current.uuid ||
        device.edidDigest != current.edidDigest ||
        device.replicationSourceKnown != current.replicationSourceKnown ||
        device.replicationSourceUuid != current.replicationSourceUuid ||
        device.availableModes.size() != current.modes.size())
      return false;
    for (std::size_t i = 0; i < current.modes.size(); ++i)
    {
      const auto& mode = current.modes[i];
      const auto& source = device.availableModes[i];
      if (mode.nativeModeIdentity != source.nativeModeIdentity || mode.width != source.width ||
          mode.height != source.height || mode.refreshMilliHz != source.refreshMilliHz ||
          (mode.current && (mode.width != device.width || mode.height != device.height ||
                            mode.refreshMilliHz != device.refreshMilliHz)))
        return false;
    }
    return true;
  }

  static bool SameCataloguePayload(const KWinQualifiedPhysicalModeCatalogue& a,
                                   const KWinQualifiedPhysicalModeCatalogue& b)
  {
    if (a.presentationSurfaceGeneration != b.presentationSurfaceGeneration ||
        a.waylandOutputGlobal != b.waylandOutputGlobal ||
        a.deviceLifetime != b.deviceLifetime || a.connectorName != b.connectorName ||
        a.uuid != b.uuid || a.edidDigest != b.edidDigest ||
        a.replicationSourceKnown != b.replicationSourceKnown ||
        a.replicationSourceUuid != b.replicationSourceUuid || a.modes.size() != b.modes.size())
      return false;

    // Catalogue identity describes the exact output association and supported
    // native mode inventory. Current mode and observation generations are
    // refreshed independently, so a successful mode transaction does not make
    // every other exact mode request stale.
    for (std::size_t i = 0; i < a.modes.size(); ++i)
    {
      const auto& left = a.modes[i];
      const auto& right = b.modes[i];
      if (left.nativeModeIdentity != right.nativeModeIdentity || left.width != right.width ||
          left.height != right.height || left.refreshMilliHz != right.refreshMilliHz)
        return false;
    }
    return true;
  }

  std::uint64_t m_nextGeneration{};
  std::optional<KWinQualifiedPhysicalModeCatalogue> m_current;
};

} // namespace KODI::WINDOWING::WAYLAND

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
  if (observation.status != KWinOutputObservationStatus::CURRENT || !observation.device ||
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
      next->catalogueGeneration = m_current->catalogueGeneration;
      m_current = std::move(next);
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
  static bool SameCataloguePayload(const KWinQualifiedPhysicalModeCatalogue& a,
                                   const KWinQualifiedPhysicalModeCatalogue& b)
  {
    return a.presentationSurfaceGeneration == b.presentationSurfaceGeneration &&
           a.waylandOutputGlobal == b.waylandOutputGlobal && a.deviceLifetime == b.deviceLifetime &&
           a.currentModeIdentity == b.currentModeIdentity && a.connectorName == b.connectorName &&
           a.uuid == b.uuid && a.edidDigest == b.edidDigest && a.modes == b.modes;
  }

  std::uint64_t m_nextGeneration{};
  std::optional<KWinQualifiedPhysicalModeCatalogue> m_current;
};

} // namespace KODI::WINDOWING::WAYLAND

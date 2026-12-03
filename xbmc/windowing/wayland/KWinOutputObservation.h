#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
// Read-only KDE output-device evidence. A caller may construct this only after
// kde_output_device_v2.done. The protocol layer must revoke it on removal or
// registry rebinding; a connector name alone is never an identity.
struct KWinOutputModeEvidence
{
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  // Observer-assigned identity of this exact native mode proxy, scoped to
  // deviceLifetime. It is not a Kodi resolution index or a numeric mode key.
  std::uint64_t nativeModeIdentity{};
};

// Value-only snapshot. No Wayland proxies escape the observer.
struct KWinOutputDeviceEvidence
{
  std::string connectorName;
  std::string uuid;
  std::string edidDigest;
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  bool hdrEnabled{};
  std::uint64_t deviceLifetime{};
  std::uint64_t completedGeneration{};
  bool complete{};
  std::vector<KWinOutputModeEvidence> availableModes{};
  bool modeCatalogueComplete{false};
  std::uint64_t currentModeIdentity{};
  // KWin replication (mirror) relationship. Unknown replication state is
  // still usable for read-only discovery, but cannot authorize a mode change.
  bool replicationSourceKnown{};
  std::string replicationSourceUuid{};
  //! Monotonic time at which the protocol owner's complete `done` batch was observed.
  std::chrono::steady_clock::time_point completedAt{};
  // Optional facts from this same completed device batch. Missing is not false.
  // hdrEnabled above is already mandatory for a complete R69 observation.
  std::optional<bool> hdrSupported{};
  std::optional<bool> wcgSupported{};
  std::optional<bool> wcgEnabled{};
};

// Independent canonical selection projection. Do not use KDE device order to
// choose Kodi's output: this comes from Kodi's existing DisplayOutputSnapshot.
struct KWinSelectedOutputEvidence
{
  std::string connectorName;
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  std::uint64_t selectedOutputGeneration{};
  bool authoritative{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
};

enum class KWinOutputObservationStatus
{
  UNAVAILABLE,
  AMBIGUOUS,
  INCOMPLETE,
  MODE_MISMATCH,
  CURRENT
};

struct KWinSelectedOutputObservation
{
  KWinOutputObservationStatus status{KWinOutputObservationStatus::UNAVAILABLE};
  std::optional<KWinOutputDeviceEvidence> device;
  std::uint64_t publicationGeneration{};
  std::uint64_t selectedOutputGeneration{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
};

// A pure, fail-closed resolver, not an HDR qualification or output controller.
// Input is a stable value copy taken at one owner-thread consumption boundary.
class CKWinOutputObservationResolver
{
public:
  [[nodiscard]] const KWinSelectedOutputObservation& Resolve(
      const KWinSelectedOutputEvidence& selected,
      const std::vector<KWinOutputDeviceEvidence>& devices)
  {
    KWinSelectedOutputObservation next;
    const KWinOutputDeviceEvidence* completed = nullptr;
    next.selectedOutputGeneration = selected.selectedOutputGeneration;
    next.presentationSurfaceGeneration = selected.presentationSurfaceGeneration;
    next.waylandOutputGlobal = selected.waylandOutputGlobal;

    if (selected.authoritative && !selected.connectorName.empty() &&
        selected.selectedOutputGeneration != 0 &&
        selected.presentationSurfaceGeneration != 0 &&
        selected.waylandOutputGlobal != 0)
    {
      const KWinOutputDeviceEvidence* candidate = nullptr;
      bool multiple = false;
      for (const auto& device : devices)
      {
        if (device.connectorName != selected.connectorName)
          continue;
        if (candidate != nullptr)
        {
          multiple = true;
          break;
        }
        candidate = &device;
      }

      if (multiple)
        next.status = KWinOutputObservationStatus::AMBIGUOUS;
      else if (candidate == nullptr)
        next.status = KWinOutputObservationStatus::UNAVAILABLE;
      else if (!candidate->complete || candidate->completedGeneration == 0 ||
               candidate->deviceLifetime == 0 || candidate->uuid.empty() ||
               candidate->edidDigest.empty() || candidate->width <= 0 ||
               candidate->height <= 0 || candidate->refreshMilliHz <= 0)
        next.status = KWinOutputObservationStatus::INCOMPLETE;
      else if (candidate->width != selected.width ||
               candidate->height != selected.height ||
               candidate->refreshMilliHz != selected.refreshMilliHz)
      {
        next.status = KWinOutputObservationStatus::MODE_MISMATCH;
        // Preserve the completed physical device snapshot for inventory and
        // transaction reconciliation. Policy submission still requires CURRENT.
        completed = candidate;
      }
      else
      {
        next.status = KWinOutputObservationStatus::CURRENT;
        completed = candidate;
      }
    }

    if (!SamePayload(next, completed, m_current))
    {
      // Do not wrap a publication generation and accidentally revalidate an old
      // observation. A zero generation is reserved for uninitialized state.
      if (m_current.publicationGeneration == std::numeric_limits<std::uint64_t>::max())
      {
        m_current.status = KWinOutputObservationStatus::UNAVAILABLE;
        m_current.device.reset();
        return m_current;
      }
      next.publicationGeneration = m_current.publicationGeneration + 1;
      if (completed)
        next.device = *completed;
    }
    else
      return m_current;

    m_current = std::move(next);
    return m_current;
  }

  [[nodiscard]] const KWinSelectedOutputObservation& Get() const { return m_current; }

private:
  static bool SameDevice(const KWinOutputDeviceEvidence* a,
                         const std::optional<KWinOutputDeviceEvidence>& b)
  {
    if ((a != nullptr) != b.has_value())
      return false;
    if (!a)
      return true;
    if (a->modeCatalogueComplete != b->modeCatalogueComplete ||
        a->availableModes.size() != b->availableModes.size() ||
        a->currentModeIdentity != b->currentModeIdentity ||
        a->replicationSourceKnown != b->replicationSourceKnown ||
        a->replicationSourceUuid != b->replicationSourceUuid)
      return false;

    for (std::size_t i = 0; i < a->availableModes.size(); ++i)
    {
      const auto& left = a->availableModes[i];
      const auto& right = b->availableModes[i];

      if (left.width != right.width || left.height != right.height ||
          left.refreshMilliHz != right.refreshMilliHz ||
          left.nativeModeIdentity != right.nativeModeIdentity)
        return false;
    }

    return a->connectorName == b->connectorName && a->uuid == b->uuid &&
           a->edidDigest == b->edidDigest && a->width == b->width &&
           a->height == b->height && a->refreshMilliHz == b->refreshMilliHz &&
           a->hdrEnabled == b->hdrEnabled && a->deviceLifetime == b->deviceLifetime &&
           a->completedGeneration == b->completedGeneration &&
           a->completedAt == b->completedAt &&
           a->hdrSupported == b->hdrSupported && a->wcgSupported == b->wcgSupported &&
           a->wcgEnabled == b->wcgEnabled;
  }
  static bool SamePayload(const KWinSelectedOutputObservation& a,
                          const KWinOutputDeviceEvidence* completed,
                          const KWinSelectedOutputObservation& b)
  {
    return a.status == b.status &&
           a.selectedOutputGeneration == b.selectedOutputGeneration &&
           a.presentationSurfaceGeneration == b.presentationSurfaceGeneration &&
           a.waylandOutputGlobal == b.waylandOutputGlobal &&
           SameDevice(completed, b.device);
  }
  KWinSelectedOutputObservation m_current;
};
} // namespace KODI::WINDOWING::WAYLAND

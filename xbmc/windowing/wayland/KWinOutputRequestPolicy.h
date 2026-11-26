#pragma once

#include "KWinOutputObservation.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

struct KWinPolicyMode
{
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  std::uint64_t nativeModeIdentity{};
};

struct KWinPolicyModeCatalogue
{
  std::string uuid;
  std::string edidDigest;
  std::uint64_t deviceLifetime{};
  std::uint64_t completedGeneration{};
  bool complete{};
  std::vector<KWinPolicyMode> modes;
  std::uint64_t catalogueGeneration{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
  std::uint64_t currentModeIdentity{};
};

struct KWinOutputRequest
{
  std::string expectedUuid;
  std::uint64_t expectedDeviceLifetime{};
  std::uint64_t expectedSelectedGeneration{};
  bool changeMode{};
  KWinPolicyMode targetMode;
  bool changeHdr{};
  bool targetHdr{};
  std::string expectedEdidDigest;
  std::uint64_t expectedDeviceGeneration{};
  std::uint64_t expectedPublicationGeneration{};
  std::uint64_t expectedCatalogueGeneration{};
  std::uint64_t expectedPresentationSurfaceGeneration{};
  std::uint32_t expectedWaylandOutputGlobal{};
  std::optional<bool> targetWcg{};
  bool requireColourWitness{};

  [[nodiscard]] bool RequiresColourWitness() const noexcept
  {
    return requireColourWitness || changeHdr || targetWcg.has_value();
  }
};

enum class KWinOutputRequestDecision
{
  NO_CHANGE_REQUIRED,
  PROPOSED,
  UNSUPPORTED,
  NOT_READY,
  BUSY,
  IDENTITY_MISMATCH,
  AMBIGUOUS_MODE
};

struct KWinOutputRequestResult
{
  KWinOutputRequestDecision decision{
      KWinOutputRequestDecision::NOT_READY};
  const char* reason{"uninitialized"};
  bool changeMode{};
  bool changeHdr{};
  KWinPolicyMode mode;
  bool hdrEnabled{};
  std::optional<bool> targetWcg{}; // Actual mutation only.
  bool requireColourWitness{};
};

class CKWinOutputRequestPolicy
{
public:
  // Pure value-only policy. No Wayland proxies or compositor requests.
  [[nodiscard]] static KWinOutputRequestResult Resolve(
      const KWinSelectedOutputObservation& observation,
      const KWinPolicyModeCatalogue& catalogue,
      const KWinOutputRequest& request,
      bool hdrControlSupported,
      bool transactionPending,
      bool wcgControlSupported = false)
  {
    using D = KWinOutputRequestDecision;

    const auto reject = [](D decision, const char* reason) {
      KWinOutputRequestResult result;
      result.decision = decision;
      result.reason = reason;
      return result;
    };

    const bool colourAware = request.RequiresColourWitness();
    const bool configurationRequested = request.changeMode || colourAware;

    if (transactionPending)
      return reject(D::BUSY, "physical-output transaction pending");

    if (observation.status != KWinOutputObservationStatus::CURRENT ||
        !observation.device ||
        observation.publicationGeneration == 0 ||
        observation.selectedOutputGeneration == 0 ||
        (configurationRequested && (observation.presentationSurfaceGeneration == 0 ||
                                observation.waylandOutputGlobal == 0)))
      return reject(D::NOT_READY, "no qualified current observation");

    const auto& device = *observation.device;

    if (!device.complete || device.completedGeneration == 0 ||
        device.deviceLifetime == 0 || device.uuid.empty() ||
        device.edidDigest.empty() || device.width <= 0 ||
        device.height <= 0 || device.refreshMilliHz <= 0)
      return reject(D::NOT_READY, "incomplete physical-output evidence");

    if (request.expectedUuid.empty() ||
        request.expectedEdidDigest.empty() ||
        request.expectedDeviceLifetime == 0 ||
        request.expectedSelectedGeneration == 0 ||
        request.expectedDeviceGeneration == 0 ||
        request.expectedPublicationGeneration == 0 ||
        (configurationRequested && (request.expectedPresentationSurfaceGeneration == 0 ||
                                request.expectedWaylandOutputGlobal == 0)))
      return reject(D::NOT_READY, "request identity not established");

    if (request.expectedDeviceGeneration !=
            device.completedGeneration ||
        request.expectedPublicationGeneration !=
            observation.publicationGeneration)
      return reject(D::NOT_READY,
                    "request based on stale completed observation");

    if (request.expectedUuid != device.uuid ||
        request.expectedEdidDigest != device.edidDigest ||
        request.expectedDeviceLifetime != device.deviceLifetime ||
        request.expectedSelectedGeneration !=
            observation.selectedOutputGeneration ||
        (configurationRequested &&
         (request.expectedPresentationSurfaceGeneration !=
              observation.presentationSurfaceGeneration ||
          request.expectedWaylandOutputGlobal != observation.waylandOutputGlobal)))
      return reject(D::IDENTITY_MISMATCH,
                    "selected physical-output identity changed");

    const KWinPolicyMode current{device.width, device.height, device.refreshMilliHz,
                                 device.currentModeIdentity};

    const auto same = [](const KWinPolicyMode& a,
                         const KWinPolicyMode& b) {
      return a.width == b.width &&
             a.height == b.height &&
             a.refreshMilliHz == b.refreshMilliHz;
    };

    if (request.changeMode &&
        (request.targetMode.width <= 0 ||
         request.targetMode.height <= 0 ||
         request.targetMode.refreshMilliHz <= 0))
      return reject(D::UNSUPPORTED, "invalid target mode");

    if (request.changeMode && request.targetMode.nativeModeIdentity == 0)
      return reject(D::NOT_READY, "exact native mode identity missing");

    const bool modeChange = request.changeMode &&
                            (!same(current, request.targetMode) ||
                             current.nativeModeIdentity != request.targetMode.nativeModeIdentity);

    if (configurationRequested &&
        (request.expectedCatalogueGeneration == 0 || !catalogue.complete ||
         catalogue.catalogueGeneration != request.expectedCatalogueGeneration ||
         catalogue.presentationSurfaceGeneration != observation.presentationSurfaceGeneration ||
         catalogue.waylandOutputGlobal != observation.waylandOutputGlobal ||
         catalogue.deviceLifetime != device.deviceLifetime))
      return reject(D::NOT_READY,
                    "qualified physical mode catalogue changed");

    const bool hdrChange =
        request.changeHdr && device.hdrEnabled != request.targetHdr;

    if (colourAware && !device.wcgEnabled)
      return reject(D::NOT_READY, "complete colour baseline unavailable");

    const bool wcgChange = request.targetWcg && device.wcgEnabled != request.targetWcg;

    if ((modeChange || colourAware) &&
        (catalogue.completedGeneration == 0 || catalogue.uuid != device.uuid ||
         catalogue.edidDigest != device.edidDigest ||
         catalogue.completedGeneration != device.completedGeneration ||
         catalogue.currentModeIdentity != device.currentModeIdentity))
      return reject(D::NOT_READY, "mode catalogue does not match current evidence");

    if (colourAware)
    {
      if (!device.modeCatalogueComplete || !device.replicationSourceKnown ||
          !device.replicationSourceUuid.empty() || current.nativeModeIdentity == 0)
        return reject(D::NOT_READY, "colour configuration authority unavailable");

      unsigned currentMatches = 0;
      for (const auto& mode : catalogue.modes)
      {
        if (mode.nativeModeIdentity == current.nativeModeIdentity)
        {
          if (!same(mode, current))
            return reject(D::NOT_READY, "current native mode witness changed");
          ++currentMatches;
        }
      }
      if (currentMatches != 1)
        return reject(D::NOT_READY, "exact current native mode witness unavailable");
    }

    if (!modeChange && !hdrChange && !wcgChange)
      return reject(D::NO_CHANGE_REQUIRED, "requested state already observed");

    if (hdrChange && (!hdrControlSupported || device.hdrSupported == std::optional{false}))
      return reject(D::UNSUPPORTED, "HDR control capability not established");
    if (hdrChange && !device.hdrSupported)
      return reject(D::NOT_READY, "HDR capability unknown");
    if (wcgChange && (!wcgControlSupported || device.wcgSupported == std::optional{false}))
      return reject(D::UNSUPPORTED, "WCG control capability not established");
    if (wcgChange && !device.wcgSupported)
      return reject(D::NOT_READY, "WCG capability unknown");

    if (modeChange)
    {
      unsigned int matches = 0;
      for (const auto& mode : catalogue.modes)
      {
        if (mode.nativeModeIdentity == request.targetMode.nativeModeIdentity &&
            same(mode, request.targetMode))
          ++matches;
      }
      if (matches == 0)
        return reject(D::UNSUPPORTED, "target mode not advertised by selected device");
      if (matches != 1)
        return reject(D::AMBIGUOUS_MODE, "multiple advertised modes match target");
    }

    KWinOutputRequestResult result;
    result.decision = D::PROPOSED;
    result.reason = "policy proposal only; no request submitted";
    result.changeMode = modeChange;
    result.changeHdr = hdrChange;
    result.mode = modeChange ? request.targetMode : current;
    result.hdrEnabled =
        hdrChange ? request.targetHdr : device.hdrEnabled;
    result.targetWcg = wcgChange ? request.targetWcg : std::nullopt;
    result.requireColourWitness = colourAware;
    return result;
  }
};

} // namespace KODI::WINDOWING::WAYLAND

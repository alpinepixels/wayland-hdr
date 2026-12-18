#pragma once

#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"

#include <cmath>
#include <limits>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
// Stage 2D-C1: a fresh Gamescope candidate may be passed into the
// *preparation* half of a different runtime only after the platform owner has
// rebound the candidate to that runtime and the current exact surface.
// This gate is deliberately independent of PREPARING/ACTIVE/PRESENTED status.
// It does not permit CommitPresentation, promotion or frame submission.
enum class VulkanGamescopePqHandoffCheck
{
  READY_FOR_PREPARATION,
  INVALID_TARGET,
  STALE_CANDIDATE,
  NOT_PQ_POLICY,
  METADATA_UNAVAILABLE,
};

[[nodiscard]] inline VulkanGamescopePqHandoffCheck CheckGamescopePqPreparationHandoff(
    const VulkanGamescopePqAuthorityCandidate& candidate,
    const VulkanWaylandSurfaceSnapshot& currentSurface,
    const VulkanGamescopePqTargetIdentity& runtimeTarget,
    bool pqOutputPolicy,
    bool staticMetadataStructurallyValid) noexcept
{
  if (!runtimeTarget.IsValid())
    return VulkanGamescopePqHandoffCheck::INVALID_TARGET;
  if (!candidate.IsValid() ||
      !IsVulkanGamescopePqAuthorityCandidateCurrent(
          candidate, currentSurface, runtimeTarget, candidate.control))
    return VulkanGamescopePqHandoffCheck::STALE_CANDIDATE;
  if (!pqOutputPolicy)
    return VulkanGamescopePqHandoffCheck::NOT_PQ_POLICY;
  if (!staticMetadataStructurallyValid)
    return VulkanGamescopePqHandoffCheck::METADATA_UNAVAILABLE;
  return VulkanGamescopePqHandoffCheck::READY_FOR_PREPARATION;
}

// Captured on the owner thread before the runtime can be published to VideoPlayer.
// The video thread reads this value-only snapshot; it must not inspect mutable
// WaylandTarget preparation state directly while the owner can revalidate it.
struct VulkanGamescopePqPreparedVideoSignal
{
  VulkanGamescopePqAuthorityCandidate authority;
  VulkanWaylandSurfaceSnapshot surface;
  VulkanWaylandPresentationRepresentation representation;
};

// Video-output signal preflight is not the WSI commit. The prepared authority
// must belong to this exact runtime and surface, and its named PQ representation
// must still match. The committing owner re-reads the *live* report separately;
// this check never asserts that the successor has presented.
enum class VulkanGamescopePqVideoSignalCheck
{
  READY,
  STALE_AUTHORITY,
  STALE_REPRESENTATION,
};

[[nodiscard]] inline VulkanGamescopePqVideoSignalCheck CheckGamescopePqVideoSignalPreparation(
    const VulkanGamescopePqAuthorityCandidate& prepared,
    const VulkanWaylandSurfaceSnapshot& surface,
    const VulkanGamescopePqTargetIdentity& runtimeTarget,
    const std::optional<VulkanWaylandPresentationRepresentation>& representation) noexcept
{
  if (!prepared.IsValid() || !runtimeTarget.IsValid() ||
      !IsVulkanGamescopePqAuthorityCandidateCurrent(
          prepared, surface, runtimeTarget, prepared.control))
    return VulkanGamescopePqVideoSignalCheck::STALE_AUTHORITY;
  if (!representation || !representation->IsValid() ||
      representation->signal.wsiColorAuthority !=
          VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ ||
      representation->signal.signal != VulkanWaylandPresentationSignal::PQ ||
      representation->format != prepared.transport.format ||
      representation->colorSpace != prepared.transport.colorSpace ||
      ValidateVulkanWaylandPqRepresentationCurrentness(*representation, surface) !=
          VulkanWaylandPqRepresentationCurrentness::CURRENT)
    return VulkanGamescopePqVideoSignalCheck::STALE_REPRESENTATION;
  return VulkanGamescopePqVideoSignalCheck::READY;
}

// A final native-commit gate, not a source of output authority. The live
// candidate is obtained again from the Wayland owner, after the first SDR
// presentation has established Gamescope's synthetic output association.
enum class VulkanGamescopePqActivationCheck
{
  READY,
  STALE_AUTHORITY,
  STALE_REPRESENTATION,
  HDR_METADATA_EXTENSION_UNAVAILABLE,
  HDR_METADATA_DISPATCH_UNAVAILABLE,
  INVALID_HDR_METADATA,
};

[[nodiscard]] inline bool IsValidGamescopeHdrMetadata(const VkHdrMetadataEXT& metadata) noexcept
{
  const auto validXy = [](VkXYColorEXT xy) noexcept
  {
    return std::isfinite(xy.x) && std::isfinite(xy.y) && xy.x > 0.0F &&
           xy.y > 0.0F && xy.x <= 1.0F && xy.y <= 1.0F && xy.x + xy.y <= 1.0F;
  };
  return metadata.sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT &&
         metadata.pNext == nullptr && validXy(metadata.displayPrimaryRed) &&
         validXy(metadata.displayPrimaryGreen) && validXy(metadata.displayPrimaryBlue) &&
         validXy(metadata.whitePoint) && std::isfinite(metadata.maxLuminance) &&
         std::isfinite(metadata.minLuminance) &&
         std::isfinite(metadata.maxContentLightLevel) &&
         std::isfinite(metadata.maxFrameAverageLightLevel) &&
         metadata.maxLuminance > 0.0F && metadata.maxLuminance <= 10000.0F &&
         metadata.minLuminance >= 0.0F &&
         metadata.minLuminance < metadata.maxLuminance &&
         metadata.maxContentLightLevel > 0.0F &&
         metadata.maxContentLightLevel <= 10000.0F &&
         metadata.maxFrameAverageLightLevel > 0.0F &&
         metadata.maxFrameAverageLightLevel <= metadata.maxContentLightLevel;
}

// Stage 2D-C2: translate the *already qualified output-signal* HDR metadata,
// not source stream metadata or compositor defaults. No fabricated mastering
// display and no guessed brightness values: missing or incoherent fields fail
// closed before Vulkan swapchain creation is attempted.
[[nodiscard]] inline std::optional<VkHdrMetadataEXT> ConvertGamescopePqOutputMetadata(
    const KODI::VIDEO::VideoStaticHdrMetadata& source) noexcept
{
  if (!source.IsStructurallyValid() || !source.masteringDisplay ||
      !source.masteringDisplay->primaries || !source.masteringDisplay->luminance ||
      !source.contentLight)
    return std::nullopt;

  const auto fraction = [](const KODI::VIDEO::VideoColorRational& value) noexcept -> float {
    if (value.denominator == 0)
      return std::numeric_limits<float>::quiet_NaN();
    return static_cast<float>(static_cast<double>(value.numerator) /
                              static_cast<double>(value.denominator));
  };
  const auto xy = [&](const auto& chromaticity) noexcept -> VkXYColorEXT {
    return {fraction(chromaticity.x), fraction(chromaticity.y)};
  };
  const auto& primaries = *source.masteringDisplay->primaries;
  const auto& luminance = *source.masteringDisplay->luminance;
  VkHdrMetadataEXT metadata{};
  metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
  metadata.displayPrimaryRed = xy(primaries.red);
  metadata.displayPrimaryGreen = xy(primaries.green);
  metadata.displayPrimaryBlue = xy(primaries.blue);
  metadata.whitePoint = xy(primaries.whitePoint);
  metadata.maxLuminance = fraction(luminance.maximum);
  metadata.minLuminance = fraction(luminance.minimum);
  metadata.maxContentLightLevel = static_cast<float>(source.contentLight->maxCll);
  metadata.maxFrameAverageLightLevel = static_cast<float>(source.contentLight->maxFall);
  if (!IsValidGamescopeHdrMetadata(metadata))
    return std::nullopt;
  return metadata;
}

// This is policy evidence, not swapchain or presentation permission. Every identity is
// sealed at the same owner-side output-resolution boundary as the Gamescope WSI witness.
struct VulkanGamescopePqSignalCertificate
{
  VulkanGamescopePqAuthorityCandidate authority;
  uint64_t outputPolicyAuthorityIdentity{};
  uint64_t outputPolicyGeneration{};
  KODI::VIDEO::VideoOutputSignalMetadata signal;

  [[nodiscard]] bool IsValid() const noexcept
  {
    using namespace KODI::VIDEO;
    if (!authority.IsValid() || outputPolicyAuthorityIdentity == 0 || outputPolicyGeneration == 0)
      return false;
    if (signal.decision == OutputStaticMetadataDecision::OMIT)
      return signal.equivalence == OutputMetadataEquivalence::NOT_PROVEN &&
             !signal.staticMetadata.masteringDisplay && !signal.staticMetadata.contentLight;
    if (signal.decision != OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE ||
        signal.equivalence == OutputMetadataEquivalence::NOT_PROVEN)
      return false;
    return ConvertGamescopePqOutputMetadata(signal.staticMetadata).has_value();
  }

  [[nodiscard]] bool Matches(const VulkanGamescopePqAuthorityCandidate& expectedAuthority,
                             uint64_t expectedPolicyIdentity,
                             uint64_t expectedPolicyGeneration) const noexcept
  {
    return IsValid() && authority == expectedAuthority &&
           outputPolicyAuthorityIdentity == expectedPolicyIdentity &&
           outputPolicyGeneration == expectedPolicyGeneration;
  }
};

[[nodiscard]] inline VulkanGamescopePqActivationCheck CheckGamescopePqActivation(
    const VulkanGamescopePqAuthorityCandidate& prepared,
    const VulkanGamescopePqAuthorityCandidate& live,
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface,
    bool hdrMetadataExtensionEnabled,
    bool hdrMetadataFunctionAvailable,
    const VkHdrMetadataEXT& metadata) noexcept
{
  if (!prepared.IsValid() || !live.IsValid() || prepared != live ||
      !IsVulkanGamescopePqAuthorityCandidateCurrent(
          prepared, currentSurface, live.target, live.control))
    return VulkanGamescopePqActivationCheck::STALE_AUTHORITY;
  if (!representation.IsValid() ||
      representation.signal.wsiColorAuthority !=
          VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ ||
      representation.signal.signal != VulkanWaylandPresentationSignal::PQ ||
      representation.format != prepared.transport.format ||
      representation.colorSpace != prepared.transport.colorSpace ||
      ValidateVulkanWaylandPqRepresentationCurrentness(representation, currentSurface) !=
          VulkanWaylandPqRepresentationCurrentness::CURRENT)
    return VulkanGamescopePqActivationCheck::STALE_REPRESENTATION;
  if (!hdrMetadataExtensionEnabled)
    return VulkanGamescopePqActivationCheck::HDR_METADATA_EXTENSION_UNAVAILABLE;
  if (!hdrMetadataFunctionAvailable)
    return VulkanGamescopePqActivationCheck::HDR_METADATA_DISPATCH_UNAVAILABLE;
  if (!IsValidGamescopeHdrMetadata(metadata))
    return VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA;
  return VulkanGamescopePqActivationCheck::READY;
}

// B1b: OMIT is an explicit sealed policy, not a missing VkHdrMetadataEXT pointer.
// The two policy branches share the same exact Gamescope authority and named
// HDR10/ST2084 representation checks. This is precommit, never PRESENTED proof.
[[nodiscard]] inline VulkanGamescopePqActivationCheck CheckGamescopePqCertifiedActivation(
    const VulkanGamescopePqAuthorityCandidate& prepared,
    const VulkanGamescopePqAuthorityCandidate& live,
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface,
    bool hdrMetadataExtensionEnabled,
    bool hdrMetadataFunctionAvailable,
    const VulkanGamescopePqSignalCertificate& certificate) noexcept
{
  if (!certificate.IsValid())
    return VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA;
  if (!prepared.IsValid() || !live.IsValid() || prepared != live ||
      certificate.authority != prepared ||
      !IsVulkanGamescopePqAuthorityCandidateCurrent(
          prepared, currentSurface, live.target, live.control))
    return VulkanGamescopePqActivationCheck::STALE_AUTHORITY;
  if (!representation.IsValid() ||
      representation.signal.wsiColorAuthority !=
          VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ ||
      representation.signal.signal != VulkanWaylandPresentationSignal::PQ ||
      representation.format != prepared.transport.format ||
      representation.colorSpace != prepared.transport.colorSpace ||
      ValidateVulkanWaylandPqRepresentationCurrentness(representation, currentSurface) !=
          VulkanWaylandPqRepresentationCurrentness::CURRENT)
    return VulkanGamescopePqActivationCheck::STALE_REPRESENTATION;
  if (certificate.signal.decision == KODI::VIDEO::OutputStaticMetadataDecision::OMIT)
    return VulkanGamescopePqActivationCheck::READY;
  const auto metadata = ConvertGamescopePqOutputMetadata(certificate.signal.staticMetadata);
  if (!metadata)
    return VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA;
  return CheckGamescopePqActivation(prepared, live, representation, currentSurface,
                                   hdrMetadataExtensionEnabled, hdrMetadataFunctionAvailable,
                                   *metadata);
}
} // namespace KODI::RENDERING::VULKAN

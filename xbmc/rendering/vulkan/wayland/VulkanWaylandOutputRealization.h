#pragma once

#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/wayland/VulkanWaylandPresentationFormat.h"
#include "rendering/vulkan/VulkanWaylandSurfaceFacts.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
struct VulkanWaylandSurfaceFactsNativeApi
{
  PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR getCapabilities{
      vkGetPhysicalDeviceSurfaceCapabilitiesKHR};
  PFN_vkGetPhysicalDeviceSurfaceFormatsKHR getFormats{vkGetPhysicalDeviceSurfaceFormatsKHR};
};

enum class VulkanWaylandOutputRealizationStatus
{
  VALID,
  INVALID_CONTRACT,
  SURFACE_FACTS_INVALID,
  PASS_THROUGH_UNAVAILABLE,
  NO_COMPATIBLE_FORMAT,
  UNSUPPORTED_OUTPUT_ENCODING,
  UNSUPPORTED_CHANNEL_DEPTH,
  HLG_NUMERICAL_POLICY_UNRESOLVED,
  PQ_ALTERNATE_FORMAT_UNQUALIFIED,
  PQ_PACKED10_UNAVAILABLE,
  TRANSFER_DESTINATION_UNSUPPORTED,
  STALE_SURFACE,
  //! The WSI owns colour signalling (no pass-through, named HDR colour spaces offered). Kodi's
  //! activation requires its own image description, so this route fails closed for now.
  WSI_COLOR_MANAGED_UNQUALIFIED,
  GAMESCOPE_AUTHORITY_UNQUALIFIED,
  GAMESCOPE_PQ_TRANSPORT_STALE,
};

enum class VulkanWaylandStoragePrecision
{
  UNORM8,
  PACKED_UNORM10,
  FLOAT16,
};

enum class VulkanWaylandTransferOwner
{
  O1B2_EXPLICIT,
};

enum class VulkanWaylandRangeOwner
{
  O1B2_EXPLICIT,
};

enum class VulkanWaylandQuantisationOwner
{
  VULKAN_UNORM_ATTACHMENT,
  VULKAN_FLOAT_ATTACHMENT,
};

enum class VulkanWaylandDitherPolicy
{
  REQUIRED_OR_ELIGIBLE,
  NONE,
};

enum class VulkanWaylandSemanticAuthority
{
  KODI_WAYLAND_IMAGE_DESCRIPTION,
  GAMESCOPE_WSI_HDR10,
};

//! Whether VK_EXT_swapchain_colorspace was enabled on the instance that queried the surface.
//! UNKNOWN keeps the historical pass-through-only qualification.
enum class VulkanSwapchainColorSpaceExtension
{
  UNKNOWN,
  ABSENT,
  ENABLED,
};

struct VulkanWaylandSurfaceSnapshot
{
  uint64_t generation{0};
  VkSurfaceCapabilitiesKHR capabilities{};
  std::vector<VkSurfaceFormatKHR> formats;
  VulkanSwapchainColorSpaceExtension colorSpaceExtension{
      VulkanSwapchainColorSpaceExtension::UNKNOWN};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return generation != 0 && !formats.empty();
  }
};

// A surface-local observation of an explicit Vulkan HDR10/PQ transport, not an output
// authorization. This is deliberately independent of the ordinary Wayland colour-description
// route: Gamescope's WSI may advertise PASS_THROUGH alongside its HDR10 pair. The caller must
// still qualify the compositor's output authority, HDR metadata and activation lifecycle.
enum class VulkanWaylandNamedPqTransportStatus
{
  VALID,
  INVALID_SURFACE_FACTS,
  COLORSPACE_EXTENSION_UNAVAILABLE,
  HDR10_PAIR_UNAVAILABLE,
  TRANSFER_DESTINATION_UNSUPPORTED,
  OPAQUE_COMPOSITE_UNSUPPORTED,
};

struct VulkanWaylandNamedPqTransportObservation
{
  VulkanWaylandNamedPqTransportStatus status{
      VulkanWaylandNamedPqTransportStatus::INVALID_SURFACE_FACTS};
  uint64_t surfaceGeneration{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanWaylandNamedPqTransportStatus::VALID && surfaceGeneration != 0 &&
           format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
           colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
  }

  friend bool operator==(const VulkanWaylandNamedPqTransportObservation&,
                         const VulkanWaylandNamedPqTransportObservation&) = default;
};

//! Observe only the exact surface's named PQ pair and prerequisites. Unlike the default
//! PASS_THROUGH colour-authority resolver, this probe does not choose an output owner or
//! authorize a presentation; it can support a later WSI-owned HDR route.
[[nodiscard]] VulkanWaylandNamedPqTransportObservation ObserveVulkanWaylandNamedPqTransport(
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

//! Re-querying, format withdrawal, HDR revocation or a changed surface generation invalidates
//! the original observation. The calling runtime still owns the complete activation contract.
[[nodiscard]] bool IsVulkanWaylandNamedPqTransportCurrent(
    const VulkanWaylandNamedPqTransportObservation& observed,
    const VulkanWaylandSurfaceSnapshot& current) noexcept;


// A source-verified Gamescope HDR control report. The platform adapter must derive
// these facts from gamescope_control.active_display_info (version >= 2), not environment
// variables, the presence of a registry global alone, or a Vulkan extension name. Every
// delivered report advances displayInfoGeneration, including HDR disable/re-enable.
struct VulkanGamescopeHdrControlSnapshot
{
  uint64_t connectionGeneration{};
  uint32_t globalName{};
  uint64_t bindingGeneration{};
  uint64_t displayInfoGeneration{};
  uint64_t outputGeneration{};
  bool bound{};
  bool displayInfoReceived{};
  bool hdrSupported{};
  bool waylandColorAuthorityKnown{};
  bool waylandColorAuthorityAvailable{};

  [[nodiscard]] bool IsLive() const noexcept
  {
    return connectionGeneration != 0 && globalName != 0 && bindingGeneration != 0 &&
           displayInfoGeneration != 0 && outputGeneration != 0 && bound &&
           displayInfoReceived;
  }

  friend bool operator==(const VulkanGamescopeHdrControlSnapshot&,
                         const VulkanGamescopeHdrControlSnapshot&) = default;
};

//! Identifies the *same* Wayland connection, output, drawable, runtime candidate and Vulkan
//! execution context that would own the swapchain. Values must be supplied by their live
//! owners; a guessed or uninitialised identity is never authoritative.
struct VulkanGamescopePqTargetIdentity
{
  uint64_t connectionGeneration{};
  uint64_t outputGeneration{};
  uint64_t surfaceIdentity{};
  uint64_t drawableGeneration{};
  uint64_t runtimeCandidate{};
  uint64_t runtimeGeneration{};
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return connectionGeneration != 0 && outputGeneration != 0 && surfaceIdentity != 0 &&
           drawableGeneration != 0 && runtimeCandidate != 0 && runtimeGeneration != 0 &&
           executionContext.IsValid();
  }

  friend bool operator==(const VulkanGamescopePqTargetIdentity&,
                         const VulkanGamescopePqTargetIdentity&) = default;
};

enum class VulkanGamescopePqAuthorityStatus
{
  QUALIFIED_CANDIDATE,
  INVALID_TARGET_IDENTITY,
  CONTROL_NOT_BOUND,
  CONTROL_REPORT_UNAVAILABLE,
  CONTROL_CONNECTION_MISMATCH,
  CONTROL_OUTPUT_MISMATCH,
  HDR_NOT_SUPPORTED,
  WAYLAND_COLOR_AUTHORITY_UNDETERMINED,
  WAYLAND_COLOR_AUTHORITY_PREFERRED,
  NAMED_PQ_TRANSPORT_UNAVAILABLE,
};

//! A provenance-gated candidate for the WSI-owned output route: both the live
//! compositor report and the exact surface's Vulkan HDR10 PQ transport must agree. This
//! snapshot DOES NOT activate a swapchain, submit metadata, or authorize a video frame.
struct VulkanGamescopePqAuthorityCandidate
{
  VulkanGamescopePqTargetIdentity target;
  VulkanGamescopeHdrControlSnapshot control;
  VulkanWaylandNamedPqTransportObservation transport;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return target.IsValid() && control.IsLive() && control.hdrSupported &&
           control.waylandColorAuthorityKnown && !control.waylandColorAuthorityAvailable &&
           target.connectionGeneration == control.connectionGeneration &&
           target.outputGeneration == control.outputGeneration && transport.IsValid();
  }

  friend bool operator==(const VulkanGamescopePqAuthorityCandidate&,
                         const VulkanGamescopePqAuthorityCandidate&) = default;
};

struct VulkanGamescopePqAuthorityDecision
{
  VulkanGamescopePqAuthorityStatus status{
      VulkanGamescopePqAuthorityStatus::INVALID_TARGET_IDENTITY};
  std::optional<VulkanGamescopePqAuthorityCandidate> candidate;

  [[nodiscard]] bool Qualified() const noexcept
  {
    return status == VulkanGamescopePqAuthorityStatus::QUALIFIED_CANDIDATE &&
           candidate && candidate->IsValid();
  }
};

//! The standard KWin / Wayland image-description authority remains the preferred path.
//! Gamescope's private protocol alone and Vulkan's HDR10 surface pair alone both fail closed.
[[nodiscard]] VulkanGamescopePqAuthorityDecision ResolveVulkanGamescopePqAuthorityCandidate(
    const VulkanWaylandSurfaceSnapshot& surface,
    const VulkanGamescopePqTargetIdentity& target,
    const VulkanGamescopeHdrControlSnapshot& control) noexcept;

//! Requires an exactly current compositor event, connection/output/drawable/runtime owner,
//! execution context and surface generation; any revocation requires a new candidate.
[[nodiscard]] bool IsVulkanGamescopePqAuthorityCandidateCurrent(
    const VulkanGamescopePqAuthorityCandidate& candidate,
    const VulkanWaylandSurfaceSnapshot& currentSurface,
    const VulkanGamescopePqTargetIdentity& currentTarget,
    const VulkanGamescopeHdrControlSnapshot& currentControl) noexcept;

struct VulkanWaylandOutputRealization
{
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};
  VulkanWaylandStoragePrecision storagePrecision{VulkanWaylandStoragePrecision::UNORM8};
  uint8_t channelDepth{0};
  KODI::VIDEO::OutputSurfaceEncoding surfaceEncoding{
      KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries primaries{KODI::VIDEO::OutputColorPrimaries::BT709};
  KODI::VIDEO::OutputColorTransfer transfer{KODI::VIDEO::OutputColorTransfer::SDR};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  float sdrReferenceWhiteNits{0.0F};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  KODI::VIDEO::HdrOutputLuminanceSource luminanceSource{
      KODI::VIDEO::HdrOutputLuminanceSource::NONE};
  GraphicsExecutionContextIdentity executionContext;
  KODI::VIDEO::VideoOutputContractGenerations generations;
  VulkanWaylandTransferOwner transferOwner{VulkanWaylandTransferOwner::O1B2_EXPLICIT};
  VulkanWaylandRangeOwner rangeOwner{VulkanWaylandRangeOwner::O1B2_EXPLICIT};
  VulkanWaylandQuantisationOwner quantisationOwner{
      VulkanWaylandQuantisationOwner::VULKAN_UNORM_ATTACHMENT};
  VulkanWaylandDitherPolicy ditherPolicy{
      VulkanWaylandDitherPolicy::REQUIRED_OR_ELIGIBLE};
  VulkanWaylandSemanticAuthority semanticAuthority{
      VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION};
  VulkanWaylandWsiColorAuthority wsiColorAuthority{
      VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE};
  bool explicitTransfer{true};
  bool explicitRange{true};
  bool opaqueAlpha{true};
  VulkanSdrPixelTransfer sdrPixelTransfer{VulkanSdrPixelTransfer::BT1886};
  //! Physical storage of a logical PQ realization; PQ for every non-HDR realization.
  VulkanHdrPixelTransfer hdrPixelTransfer{VulkanHdrPixelTransfer::PQ};

  //! Storage/transfer match, not authorization to attach a linear image description.
  [[nodiscard]] bool IsLinearSdrStorage() const noexcept
  {
    return sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR &&
           format == VK_FORMAT_R16G16B16A16_SFLOAT && channelDepth == 16 &&
           storagePrecision == VulkanWaylandStoragePrecision::FLOAT16 &&
           surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
           transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
           range == KODI::VIDEO::OutputColorRange::FULL && opaqueAlpha &&
           wsiColorAuthority == VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE &&
           colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT &&
           semanticAuthority == VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION &&
           quantisationOwner == VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT &&
           ditherPolicy == VulkanWaylandDitherPolicy::NONE &&
           hdrPixelTransfer == VulkanHdrPixelTransfer::PQ;
  }

  [[nodiscard]] bool IsLinearHdrStorage() const noexcept
  {
    return format == VK_FORMAT_R16G16B16A16_SFLOAT && channelDepth == 16 &&
           storagePrecision == VulkanWaylandStoragePrecision::FLOAT16 &&
           surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
           primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           range == KODI::VIDEO::OutputColorRange::FULL && opaqueAlpha &&
           wsiColorAuthority == VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE &&
           colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT &&
           semanticAuthority == VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION &&
           quantisationOwner == VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT &&
           ditherPolicy == VulkanWaylandDitherPolicy::NONE &&
           sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886 &&
           hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR;
  }

  friend bool operator==(const VulkanWaylandOutputRealization&,
                         const VulkanWaylandOutputRealization&) = default;
};

struct VulkanWaylandOutputRealizationResult
{
  VulkanWaylandOutputRealizationStatus status{
      VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT};
  std::optional<VulkanWaylandOutputRealization> realization;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanWaylandOutputRealizationStatus::VALID && realization.has_value();
  }
};

enum class VulkanWaylandWsiColorAuthorityStatus
{
  RESOLVED,
  //! No pass-through, and no capability set that establishes another authority.
  PASS_THROUGH_UNAVAILABLE,
  //! Reported colour spaces contradict the recorded extension state.
  INCONSISTENT_SURFACE_FACTS,
};

struct VulkanWaylandWsiColorAuthorityResolution
{
  VulkanWaylandWsiColorAuthorityStatus status{
      VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE};
  std::optional<VulkanWaylandWsiColorAuthority> authority;
};

//! Pure: select the surface's colour authority from observed WSI capability. One authority is
//! resolved per surface snapshot, so SDR and PQ realizations on the same surface always agree.
[[nodiscard]] VulkanWaylandWsiColorAuthorityResolution ResolveVulkanWaylandWsiColorAuthority(
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

enum class VulkanWaylandPqRepresentationCurrentness
{
  CURRENT,
  INVALID_REPRESENTATION,
  FORMAT_PAIR_DISAPPEARED,
  TRANSFER_DESTINATION_UNSUPPORTED,
  OPAQUE_COMPOSITE_UNSUPPORTED,
  EXTENT_CHANGED,
  IMAGE_COUNT_CHANGED,
  WSI_COLOR_AUTHORITY_CHANGED,
};

[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandOutputRealization(
    const VulkanOutputTransformContract& contract,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

//! Resolve the format-only portion for the already-qualified internal PQ contract.
//! It selects only A2B10G10R10 paired with the surface's Kodi-owned colour authority and never
//! attaches it.
[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandPqOutputRealization(
    KODI::VIDEO::OutputColorRange range,
    uint8_t channelDepth,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

//! Resolve only the exact physical FP16/PASS_THROUGH pairing for a native HDR
//! candidate. This is a format observation, not authorization to create a
//! swapchain or attach an image description. The runtime must independently
//! own a matching linear BT.2020 description before presentation.
[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandLinearHdrOutputRealization(
    KODI::VIDEO::OutputColorRange range,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

//! Choose the *named* Gamescope HDR10 PQ format only after the Stage 2C.1
//! candidate is proven against the current exact surface and execution context.
//! This does not activate a WSI swapchain or confer physical presentation rights.
//! It deliberately never falls back to an ordinary PASS_THROUGH PQ pair.
[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandGamescopePqOutputRealization(
    KODI::VIDEO::OutputColorRange range,
    uint8_t channelDepth,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface,
    const VulkanGamescopePqAuthorityCandidate& authority) noexcept;

[[nodiscard]] VulkanWaylandPresentationFormatContract MakeVulkanWaylandPresentationFormatContract(
    const VulkanWaylandOutputRealization& realization) noexcept;

[[nodiscard]] VulkanWaylandPqRepresentationCurrentness
ValidateVulkanWaylandPqRepresentationCurrentness(
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface) noexcept;
} // namespace KODI::RENDERING::VULKAN

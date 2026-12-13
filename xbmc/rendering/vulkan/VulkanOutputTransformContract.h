#pragma once

#include "VulkanCompositionTargetPool.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "cores/VideoPlayer/PresentationTargetUseCorrelation.h"
#include "windowing/RuntimeOutputRequest.h"

#include <optional>

namespace KODI::VIDEO
{
struct OutputEnvironmentSnapshot;
}

namespace KODI::RENDERING::VULKAN
{
struct VulkanRuntimePqOutputContract;
struct VulkanLogicalCompositionPreparation;

//! Exact source-preparation identity for an SDR VIDEO_GUI candidate. It grants no execution or
//! presentation authority; it binds candidate-owned output facts to their validated source intent.
struct VulkanNativeSdrVideoPreparationIdentity
{
  ::VideoPictureIdentity source;
  uint64_t intentGeneration{};
  KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy;
  KODI::VIDEO::PresentationTargetGeneration presentationGeneration;
  KODI::VIDEO::PresentationTargetIdentity presentationIdentity;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return source.IsPresentationAdmissible() && intentGeneration != 0 &&
           outputPolicy.IsValid() && presentationGeneration.IsValid() &&
           presentationIdentity.IsValid();
  }
  // Candidate preparation still requires its original source lifetime. Once the
  // exact target is physically active, a newly admitted timeline can use the
  // same immutable output contract. The caller must independently validate the
  // current work ticket and source lifetime; this is not a frame authorization.
  [[nodiscard]] bool MatchesJoinedSource(
      const ::VideoPictureIdentity& currentSource,
      const KODI::VIDEO::OutputPolicyGenerationIdentity& currentPolicy,
      const KODI::VIDEO::PresentationTargetUseCorrelation& ticketTarget,
      const std::optional<KODI::VIDEO::PresentationTargetUseCorrelation>& activeTarget)
      const noexcept
  {
    if (!IsValid() || !currentSource.IsPresentationAdmissible() ||
        outputPolicy != currentPolicy || !ticketTarget.IsValid() ||
        ticketTarget.targetGeneration != presentationGeneration ||
        ticketTarget.targetIdentity != presentationIdentity)
      return false;
    if (source.epoch == currentSource.epoch &&
        source.timelineGeneration == currentSource.timelineGeneration)
      return source.sequence <= currentSource.sequence;
    return activeTarget == std::optional{ticketTarget} &&
           currentSource.timelineGeneration > source.timelineGeneration &&
           currentSource.epoch >= source.epoch;
  }
  friend bool operator==(const VulkanNativeSdrVideoPreparationIdentity&,
                         const VulkanNativeSdrVideoPreparationIdentity&) = default;
};

struct VulkanOutputTransformInput
{
  VulkanCompositionTargetIdentity target;
  GraphicsExecutionContextIdentity executionContext;
  VkExtent2D extent{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool referenceWhiteIsSdr{false};
  bool premultipliedAlpha{false};
};

//! Colour-input semantics for a fused composition/output pass. This deliberately carries no
//! Vulkan image, target generation, layout, or lease identity. The video and GUI inputs each
//! retain their own exact resource identities and read leases in the frame transaction.
struct VulkanLogicalCompositionContract
{
  GraphicsExecutionContextIdentity executionContext;
  VkExtent2D extent{};
  VkFormat inputFormat{VK_FORMAT_UNDEFINED};
  VulkanCompositionWorkingMode workingMode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool referenceWhiteIsSdr{false};
  bool premultipliedAlpha{false};

  [[nodiscard]] bool IsValid() const noexcept;
  friend bool operator==(const VulkanLogicalCompositionContract&,
                         const VulkanLogicalCompositionContract&) noexcept;
};

//! Physical SDR sample transfer, independent of the logical SDR output policy.
//! LINEAR is reference-white-relative BT.709, not an HDR or scRGB declaration.
enum class VulkanSdrPixelTransfer : uint8_t
{
  BT1886,
  LINEAR,
};

struct VulkanOutputTransformContract
{
  //! Present only for the legacy sampled-composition output path. Fused execution leaves this
  //! invalid and supplies logicalComposition instead; it must never synthesize an image identity.
  VulkanCompositionTargetIdentity inputTarget;
  GraphicsExecutionContextIdentity inputExecutionContext;
  VkExtent2D inputExtent{};
  VkFormat inputFormat{VK_FORMAT_UNDEFINED};
  VkImageLayout inputLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCompositionWorkingMode inputMode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool inputReferenceWhiteIsSdr{false};
  bool inputPremultipliedAlpha{false};
  std::optional<VulkanLogicalCompositionContract> logicalComposition;
  KODI::VIDEO::OutputSurfaceEncoding surfaceEncoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries primaries{KODI::VIDEO::OutputColorPrimaries::BT709};
  KODI::VIDEO::OutputColorTransfer transfer{KODI::VIDEO::OutputColorTransfer::SDR};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  uint8_t channelDepth{};
  KODI::VIDEO::OutputEncoding encoding{KODI::VIDEO::OutputEncoding::INVALID};
  uint32_t outputWidth{};
  uint32_t outputHeight{};
  KODI::VIDEO::VideoRenderTargetFormat targetFormat{
      KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  KODI::VIDEO::HdrOutputLuminanceSource luminanceSource{
      KODI::VIDEO::HdrOutputLuminanceSource::NONE};
  float sdrReferenceWhiteNits{};
  // Video-output adapter/policy provenance is route-specific. GUI-only output
  // transforms have no VideoOutputContractGenerations and leave this absent.
  std::optional<KODI::VIDEO::VideoOutputContractGenerations> videoProvenance;
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;
  std::optional<VulkanNativeSdrVideoPreparationIdentity> nativeSdrVideoPreparation;
  VulkanSdrPixelTransfer sdrPixelTransfer{VulkanSdrPixelTransfer::BT1886};
  // Native PQ output belongs to the runtime output policy, not the per-frame
  // video adapter contract. Its processing luminance is carried by the request.
  std::optional<KODI::VIDEO::OutputPolicyGenerationIdentity> nativePqPolicy;

  [[nodiscard]] bool MatchesSdrOutputFormat(VkFormat format) const noexcept;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] bool HasValidVideoProvenance() const noexcept;
  friend bool operator==(const VulkanOutputTransformContract&,
                         const VulkanOutputTransformContract&) noexcept = default;
};

//! Exact comparison shared by preparation, joined producer and adoption.
[[nodiscard]] bool SameOutputTransform(const VulkanOutputTransformContract& left,
                                       const VulkanOutputTransformContract& right) noexcept;

enum class VulkanOutputTransformResolveStatus
{
  VALID,
  INVALID_COMPOSITION_TARGET,
  INVALID_OUTPUT_CONTRACT,
  INVALID_GENERATIONS,
  EXECUTION_MISMATCH,
  EXTENT_MISMATCH,
  WORKING_MODE_MISMATCH,
  REFERENCE_WHITE_UNQUALIFIED,
  UNSUPPORTED_OUTPUT_ENCODING,
  UNSUPPORTED_TARGET_FORMAT,
};

struct VulkanOutputTransformResolveResult
{
  VulkanOutputTransformResolveStatus status{
      VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT};
  std::optional<VulkanOutputTransformContract> contract;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanOutputTransformResolveStatus::VALID && contract.has_value();
  }
};

[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::VideoOutputContractBuildResult& output) noexcept;

//! Builds the common video output contract from exact logical composition facts for fused
//! execution. No physical composition target or intermediate image is required.
[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::VideoOutputContractBuildResult& output) noexcept;

//! Builds the pixel/execution contract for the candidate-owned GUI-only PQ path.
//! Video provenance is intentionally absent; candidate, composition, PQ target,
//! and immutable output-environment facts remain independently authoritative.
[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanGuiOnlyPqOutputTransformContract(
    const VulkanRuntimePqOutputContract& output,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment) noexcept;

//! Builds a GUI-only SDR transform from exact candidate composition and environment facts.
//! It deliberately carries no video adapter generations.
[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanGuiOnlySdrOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request) noexcept;

[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanGuiOnlySdrOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request) noexcept;

//! Builds an SDR output transform from immutable candidate facts for a native VIDEO_GUI
//! successor. Source preparation, output policy and nominated PTA target remain exactly bound.
[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanNativeSdrVideoOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanNativeSdrVideoPreparationIdentity& preparation) noexcept;

[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanNativeSdrVideoOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanNativeSdrVideoPreparationIdentity& preparation) noexcept;

//! Removes only the physical intermediate binding from an already-qualified output contract.
//! The output colour policy and all output generations/metadata remain unchanged.
[[nodiscard]] std::optional<VulkanOutputTransformContract>
BindOutputTransformToLogicalComposition(
    const VulkanOutputTransformContract& output,
    const VulkanLogicalCompositionContract& composition) noexcept;
} // namespace KODI::RENDERING::VULKAN

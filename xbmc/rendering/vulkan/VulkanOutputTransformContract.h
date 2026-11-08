#pragma once

#include "VulkanCompositionTargetPool.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "windowing/RuntimeOutputRequest.h"

#include <optional>

namespace KODI::VIDEO
{
struct OutputEnvironmentSnapshot;
}

namespace KODI::RENDERING::VULKAN
{
struct VulkanRuntimePqOutputContract;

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

struct VulkanOutputTransformContract
{
  VulkanCompositionTargetIdentity inputTarget;
  GraphicsExecutionContextIdentity inputExecutionContext;
  VkExtent2D inputExtent{};
  VkFormat inputFormat{VK_FORMAT_UNDEFINED};
  VkImageLayout inputLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCompositionWorkingMode inputMode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool inputReferenceWhiteIsSdr{false};
  bool inputPremultipliedAlpha{false};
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

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] bool HasValidVideoProvenance() const noexcept;
  friend bool operator==(const VulkanOutputTransformContract&,
                         const VulkanOutputTransformContract&) noexcept = default;
};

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

//! Builds an SDR output transform from immutable candidate facts for a native VIDEO_GUI
//! successor. Source preparation, output policy and nominated PTA target remain exactly bound.
[[nodiscard]] VulkanOutputTransformResolveResult ResolveVulkanNativeSdrVideoOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanNativeSdrVideoPreparationIdentity& preparation) noexcept;
} // namespace KODI::RENDERING::VULKAN

#pragma once

#include "VulkanRuntimeBundle.h"
#include "VulkanRuntimeWaylandTarget.h"
#include "VulkanNativeOutputPolicy.h"

#include <cstdint>
#include <functional>
#include <optional>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
//! Native calls beneath canonical native-runtime construction. Semantic policy stays in Recipe.
struct VulkanNativeRuntimeApis
{
  VulkanWaylandSurfaceNativeApi surface{};
  VulkanWaylandSurfaceFactsNativeApi surfaceFacts{};
  VulkanWaylandSwapchainNativeApi swapchain{};
  VulkanDescriptorNativeApi descriptors{};
  VulkanWaylandPresentationNativeApi presentation{};
  VulkanSdrOutputNativeApi output{};
};

//! All facts required to construct one native runtime generation.  This is an
//! admission-time value object; frame and media state deliberately do not
//! belong here.
struct VulkanNativeRuntimeAdmissionFacts
{
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> outputTransitionCorrelation;
  VulkanNativeOutputPolicySnapshot outputPolicy;
  KODI::VIDEO::OutputEnvironmentSnapshot outputEnvironment;
  VulkanRuntimeFoundationInput foundation;

  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VulkanOutputTransformContract outputContract;
  uint64_t presentationGeneration{};

  VkExtent2D guiExtent{};
  uint64_t guiTargetGeneration{};
  uint64_t guiPoolGeneration{};
  std::size_t guiDescriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi guiPipelineApi{};
  VulkanOwnedImageNativeApi guiImageApi{};
  VulkanOffscreenNativeApi guiOffscreenApi{};
  VulkanGuiOffscreenDrawNativeApi guiDrawApi{};

  VulkanLibplaceboProducerBundleRequest videoRequest{};

  uint64_t compositionPoolGeneration{};
  VulkanGraphicsPipelineNativeApi compositionPipelineApi{};
  VulkanOwnedImageNativeApi compositionImageApi{};
  VulkanOffscreenNativeApi compositionOffscreenApi{};
  VulkanCompositionNativeApi compositionApi{};

  VulkanGraphicsPipelineNativeApi outputPipelineApi{};
  VulkanOwnedImageNativeApi outputImageApi{};
  VulkanOffscreenNativeApi outputOffscreenApi{};

};

//! Stable owner-side inputs for rebuilding a runtime against a fresh
//! Wayland drawable snapshot. Per-snapshot geometry, drawable generation,
//! output contract, and extents deliberately do not belong here.
struct VulkanNativeRuntimeRecipe
{
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> outputTransitionCorrelation;
  VulkanNativeOutputPolicySnapshot outputPolicy;
  KODI::VIDEO::OutputEnvironmentSnapshot outputEnvironment;
  VulkanRuntimeFoundationInput foundation;
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  uint64_t guiTargetGeneration{};
  uint64_t guiPoolGeneration{};
  std::size_t guiDescriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi guiPipelineApi{};
  VulkanOwnedImageNativeApi guiImageApi{};
  VulkanOffscreenNativeApi guiOffscreenApi{};
  VulkanGuiOffscreenDrawNativeApi guiDrawApi{};
  std::optional<VulkanLibplaceboProducerBundleRequest> videoRequest;
  uint64_t compositionPoolGeneration{};
  VulkanGraphicsPipelineNativeApi compositionPipelineApi{};
  VulkanOwnedImageNativeApi compositionImageApi{};
  VulkanOffscreenNativeApi compositionOffscreenApi{};
  VulkanCompositionNativeApi compositionApi{};
  VulkanGraphicsPipelineNativeApi outputPipelineApi{};
  VulkanOwnedImageNativeApi outputImageApi{};
  VulkanOffscreenNativeApi outputOffscreenApi{};
};

//! Geometry and Wayland surface facts refreshed for each runtime generation.
struct VulkanNativeRuntimeSnapshot
{
  wl_display* display{};
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VkExtent2D guiExtent{};
  std::optional<GraphicsPhysicalDeviceIdentity> physicalDeviceIdentity;
  KODI::VIDEO::OutputEnvironmentIdentity outputEnvironmentIdentity;
};

[[nodiscard]] std::optional<VulkanRuntimeRealizationKey> MakeVulkanRuntimeRealizationKey(
    const VulkanNativeRuntimeSnapshot& snapshot,
    GraphicsPhysicalDeviceIdentity fallbackPhysicalDevice =
        GraphicsPhysicalDeviceIdentity::UNKNOWN) noexcept;

enum class VulkanNativeRuntimeBuilderStatus
{
  SUCCESS,
  INVALID_ADMISSION_FACTS,
  FOUNDATION_FAILED,
  WAYLAND_TARGET_FAILED,
  GUI_GRAPH_FAILED,
  VIDEO_GRAPH_FAILED,
  COMPOSITION_GRAPH_FAILED,
  OUTPUT_INTENT_UNSUPPORTED,
  OUTPUT_GRAPH_FAILED,
  PQ_GRAPH_FAILED,
  OUTPUT_RESOLUTION_FAILED,
  PRESENTATION_GRAPH_FAILED,
  BUNDLE_FAILED,
};

struct VulkanNativeRuntimeBuilderResult
{
  VulkanNativeRuntimeBuilderStatus status{
      VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS};
  std::unique_ptr<VulkanRuntimeBundle> bundle;
  VulkanRuntimeWaylandTargetStatus waylandTargetStatus{
      VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  VulkanRuntimeOutputRealizationResult outputRealization;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanNativeRuntimeBuilderStatus::SUCCESS && bundle != nullptr;
  }
};

//! Failure-atomic construction of the complete native runtime graph.
class VulkanNativeRuntimeBuilder final
{
public:
  using OutputResolver = std::function<std::optional<VulkanRuntimeBundle::OutputRealizationInput>(
      VulkanRuntimeBundle&, const VulkanNativeRuntimeSnapshot&)>;

  [[nodiscard]] static VulkanNativeRuntimeBuilderResult CreateCore(
      const VulkanNativeRuntimeAdmissionFacts& facts,
      const VulkanNativeRuntimeApis& apis = {},
      std::shared_ptr<VulkanRuntimeFoundation> foundationDomain = {},
      std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain = {});
  //! The canonical complete-runtime transaction. It constructs the core and optional
  //! video graph, resolves output against candidate-owned composition state, realizes
  //! output/presentation, validates readiness, and returns only an unpublished bundle.
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult CreateFromRecipe(
      const VulkanNativeRuntimeRecipe& recipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      OutputResolver resolveOutput,
      const VulkanNativeRuntimeApis& apis = {},
      VulkanRuntimeBundle* predecessor = nullptr);
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult Create(
      const VulkanNativeRuntimeAdmissionFacts& facts);
};
} // namespace KODI::RENDERING::VULKAN

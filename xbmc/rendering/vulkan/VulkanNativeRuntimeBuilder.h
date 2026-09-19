#pragma once

#include "VulkanRuntimeBundle.h"
#include "VulkanRuntimeWaylandTarget.h"

#include <cstdint>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
//! All facts required to construct one native runtime generation.  This is an
//! admission-time value object; frame and media state deliberately do not
//! belong here.
struct VulkanNativeRuntimeAdmissionFacts
{
  VulkanRuntimeFoundationInput foundation;

  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VulkanOutputTransformContract outputContract;
  uint64_t presentationGeneration{};
  uint64_t swapchainGeneration{};
  VkSwapchainKHR oldSwapchain{};

  VkExtent2D guiExtent{};
  uint64_t guiTargetGeneration{};
  uint64_t guiPoolGeneration{};
  std::size_t guiDescriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi guiPipelineApi{};
  VulkanOwnedImageNativeApi guiImageApi{};
  VulkanOffscreenNativeApi guiOffscreenApi{};

  VulkanLibplaceboProducerBundleRequest videoRequest{};

  uint64_t compositionPoolGeneration{};
  VulkanGraphicsPipelineNativeApi compositionPipelineApi{};
  VulkanOwnedImageNativeApi compositionImageApi{};
  VulkanOffscreenNativeApi compositionOffscreenApi{};
  VulkanCompositionNativeApi compositionApi{};

  uint64_t outputPoolGeneration{};
  VulkanGraphicsPipelineNativeApi outputPipelineApi{};
  VulkanOwnedImageNativeApi outputImageApi{};
  VulkanOffscreenNativeApi outputOffscreenApi{};

  VulkanQueueCoordinate presentQueue{};
};

enum class VulkanNativeRuntimeBuilderStatus
{
  SUCCESS,
  INVALID_ADMISSION_FACTS,
  FOUNDATION_FAILED,
  WAYLAND_TARGET_FAILED,
  GUI_GRAPH_FAILED,
  VIDEO_GRAPH_FAILED,
  COMPOSITION_GRAPH_FAILED,
  OUTPUT_GRAPH_FAILED,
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

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanNativeRuntimeBuilderStatus::SUCCESS && bundle != nullptr;
  }
};

//! Failure-atomic construction of the complete native runtime graph.
class VulkanNativeRuntimeBuilder final
{
public:
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult CreateCore(
      const VulkanNativeRuntimeAdmissionFacts& facts);
  [[nodiscard]] static VulkanNativeRuntimeBuilderResult Create(
      const VulkanNativeRuntimeAdmissionFacts& facts);
};
} // namespace KODI::RENDERING::VULKAN

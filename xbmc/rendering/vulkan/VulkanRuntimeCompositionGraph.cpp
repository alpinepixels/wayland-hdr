#include "VulkanRuntimeCompositionGraph.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiWorkingTargetContract.h"

#include "utils/log.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
const char* ImageStatusName(VulkanOwnedImageCreateStatus status) noexcept
{
  switch (status)
  {
    case VulkanOwnedImageCreateStatus::SUCCESS: return "SUCCESS";
    case VulkanOwnedImageCreateStatus::INVALID_EXECUTION_DOMAIN:
      return "INVALID_EXECUTION_DOMAIN";
    case VulkanOwnedImageCreateStatus::INVALID_REQUEST: return "INVALID_REQUEST";
    case VulkanOwnedImageCreateStatus::FORMAT_NOT_SUPPORTED: return "FORMAT_NOT_SUPPORTED";
    case VulkanOwnedImageCreateStatus::EXTENT_NOT_SUPPORTED: return "EXTENT_NOT_SUPPORTED";
    case VulkanOwnedImageCreateStatus::SAMPLE_COUNT_NOT_SUPPORTED:
      return "SAMPLE_COUNT_NOT_SUPPORTED";
    case VulkanOwnedImageCreateStatus::IMAGE_FORMAT_QUERY_FAILED:
      return "IMAGE_FORMAT_QUERY_FAILED";
    case VulkanOwnedImageCreateStatus::IMAGE_CREATION_FAILED: return "IMAGE_CREATION_FAILED";
    case VulkanOwnedImageCreateStatus::INVALID_MEMORY_REQUIREMENTS:
      return "INVALID_MEMORY_REQUIREMENTS";
    case VulkanOwnedImageCreateStatus::NO_COMPATIBLE_MEMORY_TYPE:
      return "NO_COMPATIBLE_MEMORY_TYPE";
    case VulkanOwnedImageCreateStatus::MEMORY_ALLOCATION_FAILED:
      return "MEMORY_ALLOCATION_FAILED";
    case VulkanOwnedImageCreateStatus::MEMORY_BIND_FAILED: return "MEMORY_BIND_FAILED";
    case VulkanOwnedImageCreateStatus::IMAGE_VIEW_CREATION_FAILED:
      return "IMAGE_VIEW_CREATION_FAILED";
  }
  return "UNKNOWN";
}
} // namespace

VulkanCompositionWorkingDomainResult ResolveVulkanCompositionWorkingDomain(
    const KODI::VIDEO::OutputRealizationIntent& intent) noexcept
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::VIDEO::OutputColorTransfer;
  if (!intent.IsValid() || !intent.outputPrimaries)
    return {VulkanCompositionWorkingDomainStatus::INVALID_INTENT, {}};

  VulkanCompositionWorkingMode mode;
  if (intent.transfer == OutputColorTransfer::SDR &&
      *intent.outputPrimaries == OutputColorPrimaries::BT709)
    mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  else if (intent.transfer == OutputColorTransfer::PQ &&
           *intent.outputPrimaries == OutputColorPrimaries::BT2020)
    mode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  else
    return {VulkanCompositionWorkingDomainStatus::UNSUPPORTED_TRANSFER_PRIMARIES_PAIR, {}};

  return {VulkanCompositionWorkingDomainStatus::SELECTED,
          {mode, intent.policy}};
}

VulkanRuntimeCompositionGraph::~VulkanRuntimeCompositionGraph()
{
  m_preparationExecutor.reset();
  m_executor.reset();
  m_pipeline.reset();
  m_guiOnlyPipeline.reset();
  m_videoOnlyPipeline.reset();
  // Close reuse before the completion authority's owner can go away. Pools without
  // outstanding leases are destroyed here, while the device is still alive.
  m_descriptorRecycler.reset();
  m_guiOnlyDescriptorRecycler.reset();
  m_videoOnlyDescriptorRecycler.reset();
  if (m_foundation && m_foundation->Device().Get())
  {
    if (m_descriptorLayout != VK_NULL_HANDLE)
      m_descriptorApi.destroyDescriptorSetLayout(m_foundation->Device().Get(), m_descriptorLayout, nullptr);
    if (m_guiOnlyDescriptorLayout != VK_NULL_HANDLE)
      m_descriptorApi.destroyDescriptorSetLayout(m_foundation->Device().Get(), m_guiOnlyDescriptorLayout,
                                   nullptr);
    if (m_videoOnlyDescriptorLayout != VK_NULL_HANDLE)
      m_descriptorApi.destroyDescriptorSetLayout(m_foundation->Device().Get(),
                                                  m_videoOnlyDescriptorLayout, nullptr);
  }
}

std::pair<VulkanRuntimeCompositionGraphStatus, std::unique_ptr<VulkanRuntimeCompositionGraph>>
VulkanRuntimeCompositionGraph::Create(const VulkanRuntimeCompositionGraphInput& input)
{
  if (!input.workingDomain.IsValid())
    return {VulkanRuntimeCompositionGraphStatus::INVALID_INPUT, nullptr};

  const bool hasDevice = input.foundation.HasDevice();
  const GraphicsExecutionContextIdentity execution =
      hasDevice ? input.foundation.Device().ExecutionContext() : GraphicsExecutionContextIdentity{};
  CLog::Log(LOGINFO,
            "VULKAN_COMPOSITION_GRAPH stage=BEGIN extent={}x{} pool_generation={} "
            "execution_generation={} device_valid={} gui_valid={}",
            input.extent.width, input.extent.height, input.poolGeneration,
            execution.contextGeneration,
            hasDevice && input.foundation.Device().Get() != VK_NULL_HANDLE, input.gui != nullptr);
  if (!input.gui || input.extent.width == 0 || input.extent.height == 0 || input.poolGeneration == 0 ||
      input.targetCount == 0 || input.targetCount > 2 ||
      input.foundation.Device().Get() == VK_NULL_HANDLE)
  {
    CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=INPUT status=INVALID_INPUT(1)");
    return {VulkanRuntimeCompositionGraphStatus::INVALID_INPUT, nullptr};
  }
  CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=VIDEO_GUI_PIPELINE_BEGIN");
  auto pipeline = CreateVulkanCompositionPipeline(input.foundation.Device(),
      VulkanCompositionMode::VIDEO_GUI, input.pipelineApi, input.descriptorApi);
  if (!pipeline.pipeline)
  {
    CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=VIDEO_GUI_PIPELINE status=PIPELINE_FAILED(2)");
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  }
  CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=GUI_ONLY_PIPELINE_BEGIN");
  auto guiOnlyPipeline = CreateVulkanCompositionPipeline(
      input.foundation.Device(), VulkanCompositionMode::GUI_ONLY, input.pipelineApi,
      input.descriptorApi);
  if (!guiOnlyPipeline.pipeline)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(), pipeline.descriptorLayout, nullptr);
    CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=GUI_ONLY_PIPELINE status=PIPELINE_FAILED(2)");
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  }
  CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=VIDEO_ONLY_PIPELINE_BEGIN");
  auto videoOnlyPipeline = CreateVulkanCompositionPipeline(
      input.foundation.Device(), VulkanCompositionMode::VIDEO_ONLY, input.pipelineApi,
      input.descriptorApi);
  if (!videoOnlyPipeline.pipeline)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                    pipeline.descriptorLayout, nullptr);
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                    guiOnlyPipeline.descriptorLayout, nullptr);
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  }
  CLog::Log(LOGINFO,
            "VULKAN_COMPOSITION_GRAPH stage=TARGET_IMAGE_CREATE_BEGIN extent={}x{} format={} "
            "usage={} device_valid={} physical_device_valid={} execution_generation={}",
            input.extent.width, input.extent.height,
            static_cast<int>(VulkanGuiWorkingTargetContract::FORMAT),
            static_cast<uint32_t>(VulkanGuiWorkingTargetContract::USAGE),
            hasDevice && input.foundation.Device().Get() != VK_NULL_HANDLE,
            hasDevice && input.foundation.Device().PhysicalDevice() != VK_NULL_HANDLE,
            execution.contextGeneration);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.reserve(input.targetCount);
  for (std::size_t index = 0; index < input.targetCount; ++index)
  {
    auto image = CreateVulkanOwnedImage(
        input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
        {input.foundation.Device().ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
         input.extent, VulkanGuiWorkingTargetContract::USAGE});
    if (!image.image)
    {
      input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                       pipeline.descriptorLayout, nullptr);
      input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                       guiOnlyPipeline.descriptorLayout, nullptr);
      input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(),
                                                       videoOnlyPipeline.descriptorLayout, nullptr);
      CLog::Log(LOGERROR,
                "VULKAN_COMPOSITION_GRAPH stage=TARGET_IMAGE_CREATE status={}({}) "
                "native_result={} targetIndex={} targetCount={} extent={}x{}",
                ImageStatusName(image.status), static_cast<int>(image.status),
                static_cast<int>(image.nativeResult), index, input.targetCount,
                input.extent.width, input.extent.height);
      return {VulkanRuntimeCompositionGraphStatus::TARGET_FAILED, nullptr};
    }
    targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), input.foundation.Commands(), input.foundation.Completion(),
        input.foundation.Device().ExecutionContext(), input.offscreenApi));
  }
  auto targetPool = std::make_unique<VulkanCompositionTargetPool>(
      std::move(targets), input.foundation.Completion(), input.foundation.Device().ExecutionContext(),
      input.extent, input.workingDomain.mode, input.poolGeneration);
  CLog::Log(LOGINFO,
            "VULKAN_COMPOSITION_GRAPH stage=COMPLETE status=SUCCESS(0) "
            "extent={}x{} pool_generation={} execution_generation={}",
            input.extent.width, input.extent.height, input.poolGeneration, execution.contextGeneration);
  return {VulkanRuntimeCompositionGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeCompositionGraph>(new VulkanRuntimeCompositionGraph(
              input.foundation, std::move(targetPool), input.gui->Targets(),
              std::move(pipeline.pipeline), std::move(guiOnlyPipeline.pipeline),
              std::move(videoOnlyPipeline.pipeline), pipeline.descriptorLayout,
              guiOnlyPipeline.descriptorLayout, videoOnlyPipeline.descriptorLayout,
              input.compositionApi,
              input.descriptorApi,
              input.foundation.Device().ExecutionContext(), input.workingDomain))};
}

std::unique_ptr<VulkanCompositionDescriptorSet>
VulkanRuntimeCompositionGraph::CreateDescriptorSet(
    const VulkanCompositionDescriptorImages& images) const noexcept
{
  const auto layout = images.mode == VulkanCompositionMode::GUI_ONLY
                          ? m_guiOnlyDescriptorLayout
                      : images.mode == VulkanCompositionMode::VIDEO_ONLY
                          ? m_videoOnlyDescriptorLayout
                          : m_descriptorLayout;
  auto* recycler = images.mode == VulkanCompositionMode::GUI_ONLY
                       ? m_guiOnlyDescriptorRecycler.get()
                   : images.mode == VulkanCompositionMode::VIDEO_ONLY
                       ? m_videoOnlyDescriptorRecycler.get()
                       : m_descriptorRecycler.get();
  const char* rejectionReason = nullptr;
  if (!m_foundation)
    rejectionReason = "FOUNDATION_MISSING";
  else if (!m_pipeline)
    rejectionReason = "PIPELINE_MISSING";
  else if (layout == VK_NULL_HANDLE)
    rejectionReason = "DESCRIPTOR_LAYOUT_MISSING";
  else if (!recycler || !recycler->IsValid() || recycler->Layout() != layout)
    rejectionReason = "DESCRIPTOR_RECYCLER_MISSING";
  else if (images.mode != VulkanCompositionMode::VIDEO_ONLY &&
           images.guiImageView == VK_NULL_HANDLE)
    rejectionReason = "GUI_IMAGE_VIEW_MISSING";
  else if (IsVideoCompositionMode(images.mode) &&
           images.videoImageView == VK_NULL_HANDLE)
    rejectionReason = "VIDEO_IMAGE_VIEW_MISSING";
  else if (IsVideoCompositionMode(images.mode) &&
           images.videoLayout == VK_IMAGE_LAYOUT_UNDEFINED)
    rejectionReason = "VIDEO_LAYOUT_UNDEFINED";
  else if (images.mode != VulkanCompositionMode::VIDEO_ONLY &&
           images.guiLayout == VK_IMAGE_LAYOUT_UNDEFINED)
    rejectionReason = "GUI_LAYOUT_UNDEFINED";

  if (rejectionReason)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_DESCRIPTOR_REJECT reason={} mode={} "
              "foundation={} pipeline={} descriptorLayout={} guiImageView={} guiLayout={} "
              "videoImageView={} videoLayout={}",
              rejectionReason, static_cast<int>(images.mode), m_foundation != nullptr,
              m_pipeline != nullptr, layout != VK_NULL_HANDLE,
              images.guiImageView != VK_NULL_HANDLE, static_cast<int>(images.guiLayout),
              images.videoImageView != VK_NULL_HANDLE, static_cast<int>(images.videoLayout));
    return nullptr;
  }
  auto result = CreateVulkanCompositionDescriptorSet(
      m_foundation->Device(), *recycler, images, m_descriptorApi);
  return std::move(result.descriptorSet);
}
} // namespace KODI::RENDERING::VULKAN

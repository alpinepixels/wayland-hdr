#include "VulkanRuntimeCompositionGraph.h"

#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

namespace KODI::RENDERING::VULKAN
{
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
  const VulkanLogicalCompositionPreparation preparation{
      execution, input.extent, input.workingDomain, input.poolGeneration};
  const auto* completion = input.foundation.CompletionIfPresent();
  if (!input.gui || !hasDevice || !preparation.IsValid() ||
      input.foundation.Device().Get() == VK_NULL_HANDLE || !completion ||
      completion->ExecutionContext() != execution)
  {
    CLog::Log(LOGINFO, "VULKAN_COMPOSITION_GRAPH stage=INPUT status=INVALID_INPUT(1)");
    return {VulkanRuntimeCompositionGraphStatus::INVALID_INPUT, nullptr};
  }
  // Native composition owns only the logical contract and mode-specific descriptor layouts.
  // The standalone reference rendering primitives are not a runtime construction strategy.
  const auto createLayout = [&](VulkanCompositionMode mode)
  {
    return CreateVulkanCompositionDescriptorLayout(input.foundation.Device(), mode,
                                                   input.descriptorApi);
  };
  const auto layout = createLayout(VulkanCompositionMode::VIDEO_GUI);
  if (layout == VK_NULL_HANDLE)
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  const auto guiOnlyLayout = createLayout(VulkanCompositionMode::GUI_ONLY);
  if (guiOnlyLayout == VK_NULL_HANDLE)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(), layout, nullptr);
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  }
  const auto videoOnlyLayout = createLayout(VulkanCompositionMode::VIDEO_ONLY);
  if (videoOnlyLayout == VK_NULL_HANDLE)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(), layout, nullptr);
    input.descriptorApi.destroyDescriptorSetLayout(input.foundation.Device().Get(), guiOnlyLayout,
                                                   nullptr);
    return {VulkanRuntimeCompositionGraphStatus::PIPELINE_FAILED, nullptr};
  }
  CLog::Log(LOGINFO,
            "VULKAN_COMPOSITION_GRAPH stage=COMPLETE status=SUCCESS(0) "
            "extent={}x{} pool_generation={} execution_generation={}",
            input.extent.width, input.extent.height, input.poolGeneration, execution.contextGeneration);
  return {VulkanRuntimeCompositionGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeCompositionGraph>(new VulkanRuntimeCompositionGraph(
              input.foundation, input.gui->Targets(),
              layout, guiOnlyLayout, videoOnlyLayout,
              input.descriptorApi,
              preparation))};
}

void VulkanRuntimeCompositionGraph::ContainDescriptorAfterIssue(
    std::unique_ptr<VulkanCompositionDescriptorSet> descriptor,
    const VulkanGpuCompletionDependency& completion) noexcept
{
  if (!descriptor)
    return;
  if (!m_foundation)
  {
    descriptor->AbandonForDeviceTeardown();
    return;
  }
  auto& authority = m_foundation->Completion();
  auto& retirement = m_foundation->Retirement();
  const auto& token = completion.Token();
  if (completion.IsValid() && token.executionContext == authority.ExecutionContext() &&
      token.queue == authority.QueueCoordinate() && token.semaphore == authority.Semaphore())
    static_cast<void>(retirement.Retire(token, std::move(descriptor)));
  else
    static_cast<void>(retirement.RetainWithoutCompletion(std::move(descriptor)));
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
  if (!m_foundation || !m_foundation->HasDevice())
    rejectionReason = "FOUNDATION_MISSING";
  else if (!m_preparation.IsValid() ||
           m_foundation->Device().ExecutionContext() != m_preparation.executionContext ||
           !m_foundation->CompletionIfPresent() ||
           m_foundation->CompletionIfPresent()->ExecutionContext() != m_preparation.executionContext)
    rejectionReason = "EXECUTION_CONTEXT_MISMATCH";
  else if (!IsVideoCompositionMode(images.mode) && !HasGuiCompositionInput(images.mode))
    rejectionReason = "COMPOSITION_MODE_INVALID";
  else if (layout == VK_NULL_HANDLE)
    rejectionReason = "DESCRIPTOR_LAYOUT_MISSING";
  else if (!recycler || !recycler->IsValid() || recycler->Layout() != layout ||
           recycler->Device() != m_foundation->Device().Get())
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
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_DESCRIPTOR_REJECT reason={} mode={} "
        "foundation={} descriptorLayout={} guiImageView={} guiLayout={} "
        "videoImageView={} videoLayout={}",
        rejectionReason, static_cast<int>(images.mode), m_foundation != nullptr,
        layout != VK_NULL_HANDLE, images.guiImageView != VK_NULL_HANDLE,
        static_cast<int>(images.guiLayout), images.videoImageView != VK_NULL_HANDLE,
        static_cast<int>(images.videoLayout));
    return nullptr;
  }
  auto result = CreateVulkanCompositionDescriptorSet(
      m_foundation->Device(), *recycler, images, m_descriptorApi);
  return std::move(result.descriptorSet);
}
} // namespace KODI::RENDERING::VULKAN

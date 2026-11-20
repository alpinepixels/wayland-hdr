#pragma once

#include "VulkanCompositionFrameExecutor.h"
#include "VulkanCompositionPipeline.h"
#include "VulkanDescriptorSetRecycler.h"
#include "VulkanRuntimeFoundation.h"
#include "VulkanRuntimeGuiGraph.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <memory>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeCompositionGraphStatus { SUCCESS, INVALID_INPUT, PIPELINE_FAILED, TARGET_FAILED };

struct VulkanCompositionWorkingDomain
{
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  KODI::VIDEO::OutputPolicyGenerationIdentity policy;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return policy.IsValid() &&
           (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
            mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  }
  friend bool operator==(const VulkanCompositionWorkingDomain&,
                         const VulkanCompositionWorkingDomain&) = default;
};

enum class VulkanCompositionWorkingDomainStatus
{
  SELECTED,
  INVALID_INTENT,
  UNSUPPORTED_TRANSFER_PRIMARIES_PAIR,
};

struct VulkanCompositionWorkingDomainResult
{
  VulkanCompositionWorkingDomainStatus status{
      VulkanCompositionWorkingDomainStatus::INVALID_INTENT};
  VulkanCompositionWorkingDomain domain;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanCompositionWorkingDomainStatus::SELECTED && domain.IsValid();
  }
};

[[nodiscard]] VulkanCompositionWorkingDomainResult ResolveVulkanCompositionWorkingDomain(
    const KODI::VIDEO::OutputRealizationIntent& intent) noexcept;

struct VulkanRuntimeCompositionGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeGuiGraph* gui{};
  VkExtent2D extent{};
  uint64_t poolGeneration{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanCompositionNativeApi compositionApi{};
  VulkanDescriptorNativeApi descriptorApi{};
  VulkanCompositionWorkingDomain workingDomain;
  std::size_t targetCount{1};
};

class VulkanRuntimeCompositionGraph final
{
public:
  VulkanRuntimeCompositionGraph(const VulkanRuntimeCompositionGraph&) = delete;
  VulkanRuntimeCompositionGraph& operator=(const VulkanRuntimeCompositionGraph&) = delete;
  ~VulkanRuntimeCompositionGraph();

  [[nodiscard]] static std::pair<VulkanRuntimeCompositionGraphStatus,
                                 std::unique_ptr<VulkanRuntimeCompositionGraph>>
  Create(const VulkanRuntimeCompositionGraphInput& input);
  [[nodiscard]] VulkanCompositionFrameExecutor& Executor() noexcept { return *m_executor; }
  [[nodiscard]] const VulkanCompositionFrameExecutor& Executor() const noexcept
  {
    return *m_executor;
  }
  //! One bounded queued-source composition lane. It shares the same command,
  //! completion, GUI and target authorities; it does not publish video or PQ output.
  [[nodiscard]] VulkanCompositionFrameExecutor& PreparationExecutor() noexcept
  {
    return *m_preparationExecutor;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_executor)
      m_executor->SetCommandOrigin(origin);
    if (m_preparationExecutor)
      m_preparationExecutor->SetCommandOrigin(origin);
    if (m_targets)
      m_targets->SetCommandOrigin(origin);
  }
  [[nodiscard]] VulkanCompositionTargetPool& Targets() noexcept { return *m_targets; }
  [[nodiscard]] const VulkanCompositionTargetPool& Targets() const noexcept { return *m_targets; }
  [[nodiscard]] std::optional<VulkanCompositionTargetPreparation>
  ObserveTargetPreparation() const noexcept
  {
    return m_targets ? m_targets->ObservePreparation() : std::nullopt;
  }
  [[nodiscard]] VulkanCompletedVideoTargetPublication& Publication() noexcept { return m_publication; }
  [[nodiscard]] std::unique_ptr<VulkanCompositionDescriptorSet> CreateDescriptorSet(
      const VulkanCompositionDescriptorImages& images) const noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] VulkanCompletionAuthority& CompletionAuthority() const noexcept
  {
    return m_foundation->Completion();
  }
  [[nodiscard]] const VulkanCompositionWorkingDomain& WorkingDomain() const noexcept
  {
    return m_workingDomain;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_targets->HasOutstandingOwnership() || m_publication.Current().has_value() ||
           (m_executor && (m_executor->HasOutputLease() || m_executor->HasCompletedResult())) ||
           (m_preparationExecutor && (m_preparationExecutor->HasOutputLease() ||
                                      m_preparationExecutor->HasCompletedResult()));
  }

private:
  VulkanRuntimeCompositionGraph(VulkanRuntimeFoundation& foundation,
                                std::unique_ptr<VulkanCompositionTargetPool> targets,
                                VulkanGuiTargetPool& guiPool,
                                std::unique_ptr<VulkanGraphicsPipeline> pipeline,
                                std::unique_ptr<VulkanGraphicsPipeline> guiOnlyPipeline,
                                std::unique_ptr<VulkanGraphicsPipeline> videoOnlyPipeline,
                                VkDescriptorSetLayout descriptorLayout,
                                VkDescriptorSetLayout guiOnlyDescriptorLayout,
                                VkDescriptorSetLayout videoOnlyDescriptorLayout,
                                VulkanCompositionNativeApi compositionApi,
                                VulkanDescriptorNativeApi descriptorApi,
                                GraphicsExecutionContextIdentity identity,
                                VulkanCompositionWorkingDomain workingDomain) noexcept
    : m_foundation(&foundation),
      m_targets(std::move(targets)),
      m_guiPool(&guiPool),
      m_pipeline(std::move(pipeline)),
      m_guiOnlyPipeline(std::move(guiOnlyPipeline)),
      m_videoOnlyPipeline(std::move(videoOnlyPipeline)),
      m_descriptorLayout(descriptorLayout),
      m_guiOnlyDescriptorLayout(guiOnlyDescriptorLayout),
      m_videoOnlyDescriptorLayout(videoOnlyDescriptorLayout),
      m_descriptorApi(descriptorApi),
      m_identity(identity),
      m_workingDomain(workingDomain)
  {
    m_executor = std::make_unique<VulkanCompositionFrameExecutor>(
        *m_guiPool, *m_targets, foundation.Commands(), foundation.Completion(),
        *m_pipeline, m_guiOnlyPipeline.get(), identity, compositionApi);
    m_preparationExecutor = std::make_unique<VulkanCompositionFrameExecutor>(
        *m_guiPool, *m_targets, foundation.Commands(), foundation.Completion(),
        *m_pipeline, m_guiOnlyPipeline.get(), identity, compositionApi);
    m_executor->SetVideoOnlyPipeline(m_videoOnlyPipeline.get());
    m_preparationExecutor->SetVideoOnlyPipeline(m_videoOnlyPipeline.get());
    // Graph-lifetime descriptor recycling. Reuse is gated only by this graph's completion
    // authority; a replaced graph (device, runtime or renderer generation change) closes its
    // recyclers and outstanding sets drain with their holders.
    const auto makeRecycler = [&](VkDescriptorSetLayout layout, VulkanCompositionMode mode)
    {
      return std::make_unique<VulkanDescriptorSetRecycler>(
          foundation.Device().Get(), layout, &foundation.Completion(),
          VulkanDescriptorSetRecyclerConfig{VulkanCompositionDescriptorSamplersPerSet(mode),
                                            DESCRIPTOR_SETS_PER_CHUNK, DESCRIPTOR_MAX_CHUNKS},
          descriptorApi);
    };
    m_descriptorRecycler = makeRecycler(m_descriptorLayout, VulkanCompositionMode::VIDEO_GUI);
    m_guiOnlyDescriptorRecycler =
        makeRecycler(m_guiOnlyDescriptorLayout, VulkanCompositionMode::GUI_ONLY);
    m_videoOnlyDescriptorRecycler =
        makeRecycler(m_videoOnlyDescriptorLayout, VulkanCompositionMode::VIDEO_ONLY);
  }
  static constexpr uint32_t DESCRIPTOR_SETS_PER_CHUNK = 8;
  static constexpr uint32_t DESCRIPTOR_MAX_CHUNKS = 8;
  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanCompositionTargetPool> m_targets;
  VulkanGuiTargetPool* m_guiPool{};
  std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
  std::unique_ptr<VulkanGraphicsPipeline> m_guiOnlyPipeline;
  std::unique_ptr<VulkanGraphicsPipeline> m_videoOnlyPipeline;
  VkDescriptorSetLayout m_descriptorLayout{};
  VkDescriptorSetLayout m_guiOnlyDescriptorLayout{};
  VkDescriptorSetLayout m_videoOnlyDescriptorLayout{};
  VulkanDescriptorNativeApi m_descriptorApi;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_descriptorRecycler;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_guiOnlyDescriptorRecycler;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_videoOnlyDescriptorRecycler;
  VulkanCompletedVideoTargetPublication m_publication;
  std::unique_ptr<VulkanCompositionFrameExecutor> m_executor;
  std::unique_ptr<VulkanCompositionFrameExecutor> m_preparationExecutor;
  GraphicsExecutionContextIdentity m_identity;
  VulkanCompositionWorkingDomain m_workingDomain;
};
} // namespace KODI::RENDERING::VULKAN

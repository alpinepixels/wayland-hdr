#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanSdrOutputExecutor.h"
#include "VulkanRuntimeSdrOutputDescriptor.h"
#include "VulkanDescriptorNativeApi.h"
#include "VulkanWaylandOutputRealization.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeSdrOutputGraphStatus { SUCCESS, INVALID_INPUT, PIPELINE_FAILED, TARGET_FAILED };
struct VulkanRuntimeSdrOutputGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeCompositionGraph& composition;
  VulkanWaylandOutputRealization realization;
  VkExtent2D extent{};
  uint64_t poolGeneration{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanSdrOutputNativeApi outputApi{};
  VulkanDescriptorNativeApi descriptorApi{};
  std::size_t targetCount{1};
};
class VulkanRuntimeSdrOutputGraph final
{
public:
  VulkanRuntimeSdrOutputGraph(const VulkanRuntimeSdrOutputGraph&) = delete;
  VulkanRuntimeSdrOutputGraph& operator=(const VulkanRuntimeSdrOutputGraph&) = delete;
  ~VulkanRuntimeSdrOutputGraph();
  [[nodiscard]] static std::pair<VulkanRuntimeSdrOutputGraphStatus,
                                 std::unique_ptr<VulkanRuntimeSdrOutputGraph>>
  Create(const VulkanRuntimeSdrOutputGraphInput& input);
  [[nodiscard]] VulkanSdrOutputExecutor& Executor() noexcept { return *m_executor; }
  [[nodiscard]] const VulkanSdrOutputExecutor& Executor() const noexcept { return *m_executor; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_executor)
      m_executor->SetCommandOrigin(origin);
    if (m_targets)
      m_targets->SetCommandOrigin(origin);
  }
  [[nodiscard]] VulkanOutputTargetPool& Targets() noexcept { return *m_targets; }
  [[nodiscard]] const VulkanOutputTargetPool& Targets() const noexcept { return *m_targets; }
  [[nodiscard]] VulkanCompletedSdrOutputPublication& Publication() noexcept { return m_publication; }
  [[nodiscard]] const VulkanCompletedSdrOutputPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const VulkanWaylandOutputRealization& Realization() const noexcept { return m_realization; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_targets->HasOutstandingOwnership() || m_publication.Current().has_value();
  }
  [[nodiscard]] std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> CreateDescriptorSet(
      VkImageView imageView, VkImageLayout imageLayout, uint64_t sourceGeneration) const noexcept;
private:
  VulkanRuntimeSdrOutputGraph(VulkanRuntimeFoundation& foundation,
                              VulkanRuntimeCompositionGraph& composition,
                              std::unique_ptr<VulkanOutputTargetPool> targets,
                              std::unique_ptr<VulkanGraphicsPipeline> pipeline,
                              VkDescriptorSetLayout descriptorLayout,
                              VulkanWaylandOutputRealization realization,
                              VulkanSdrOutputNativeApi outputApi,
                              VulkanDescriptorNativeApi descriptorApi,
                              GraphicsExecutionContextIdentity identity) noexcept
    : m_foundation(&foundation), m_composition(&composition), m_targets(std::move(targets)),
      m_pipeline(std::move(pipeline)),
      m_descriptorLayout(descriptorLayout),
      m_descriptorApi(descriptorApi),
      m_realization(std::move(realization)),
      m_identity(identity)
  {
    m_executor = std::make_unique<VulkanSdrOutputExecutor>(
        composition.Targets(), *m_targets, foundation.Commands(), foundation.Completion(),
        *m_pipeline, identity, outputApi);
    m_descriptorRecycler = std::make_unique<VulkanDescriptorSetRecycler>(
        foundation.Device().Get(), descriptorLayout, &foundation.Completion(),
        VulkanDescriptorSetRecyclerConfig{1, 4, 4}, descriptorApi);
  }
  VulkanRuntimeFoundation* m_foundation{};
  VulkanRuntimeCompositionGraph* m_composition{};
  std::unique_ptr<VulkanOutputTargetPool> m_targets;
  std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
  VkDescriptorSetLayout m_descriptorLayout{};
  VulkanSdrOutputNativeApi m_api;
  VulkanDescriptorNativeApi m_descriptorApi;
  //! Graph-lifetime output descriptors; reuse is gated by the foundation completion authority.
  std::unique_ptr<VulkanDescriptorSetRecycler> m_descriptorRecycler;
  VulkanWaylandOutputRealization m_realization;
  VulkanCompletedSdrOutputPublication m_publication;
  std::unique_ptr<VulkanSdrOutputExecutor> m_executor;
  GraphicsExecutionContextIdentity m_identity;
};
} // namespace KODI::RENDERING::VULKAN

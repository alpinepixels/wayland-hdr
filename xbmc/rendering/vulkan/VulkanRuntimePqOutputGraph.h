#pragma once

#include "VulkanPqOutputExecutor.h"
#include "VulkanRuntimePqOutputDescriptor.h"
#include "VulkanCompositionFrameExecutor.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimePqOutputGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  PIPELINE_FAILED,
  TARGET_FAILED,
};

enum class VulkanRuntimePqOutputProgressStatus
{
  SUBMITTED,
  PENDING,
  COMPLETE,
  NO_TARGET,
  PUBLICATION_OCCUPIED,
  INVALID_INPUT,
  EXECUTION_FAILED,
};

struct VulkanRuntimePqOutputGraphInput
{
  VulkanDevice& device;
  VulkanCommandPool& commands;
  VulkanCompletionAuthority& completion;
  VulkanCompositionTargetPool& sourceTargets;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  uint64_t runtimeGeneration{};
  VkExtent2D extent{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  uint64_t poolGeneration{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanPqOutputNativeApi outputApi{};
  VulkanDescriptorNativeApi descriptorApi{};
};

class VulkanRuntimePqOutputGraph final
{
public:
  VulkanRuntimePqOutputGraph(const VulkanRuntimePqOutputGraph&) = delete;
  VulkanRuntimePqOutputGraph& operator=(const VulkanRuntimePqOutputGraph&) = delete;
  ~VulkanRuntimePqOutputGraph();

  [[nodiscard]] static std::pair<VulkanRuntimePqOutputGraphStatus,
                                 std::unique_ptr<VulkanRuntimePqOutputGraph>>
  Create(const VulkanRuntimePqOutputGraphInput& input);

  [[nodiscard]] VulkanPqOutputExecutor& Executor() noexcept { return *m_executor; }
  [[nodiscard]] VulkanOutputTargetPool& Targets() noexcept { return *m_targets; }
  [[nodiscard]] const VulkanOutputTargetPool& Targets() const noexcept { return *m_targets; }
  [[nodiscard]] const VulkanCompletedPqOutputPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] VulkanCompletedPqOutputPublication& Publication() noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] KODI::VIDEO::OutputOwnerInstanceIdentity CandidateIdentity() const noexcept
  {
    return m_candidate;
  }
  [[nodiscard]] uint64_t RuntimeGeneration() const noexcept { return m_runtimeGeneration; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_targets ? m_targets->Format()
                                                                    : VK_FORMAT_UNDEFINED; }
  [[nodiscard]] VkExtent2D Extent() const noexcept
  {
    return m_targets ? m_targets->Extent() : VkExtent2D{};
  }
  [[nodiscard]] bool CanAcceptComposition() const noexcept;
  [[nodiscard]] VulkanRuntimePqOutputProgressStatus ExecuteComposition(
      VulkanCompletedCompositionTarget source,
      const VulkanOutputTransformContract& transform,
      uint64_t outputTransformGeneration) noexcept;
  [[nodiscard]] VulkanRuntimePqOutputProgressStatus Reconcile() noexcept;
  //! Retire only an exact, completed GUI-only PQ output that is blocking a retained VIDEO_GUI
  //! composition. The caller proves the retained frame identity before invoking this method.
  [[nodiscard]] bool RetireCompletedGuiOnlyOutputForVideoComposition() noexcept;
  [[nodiscard]] std::unique_ptr<VulkanRuntimePqOutputDescriptor> CreateDescriptor(
      const VulkanCompositionTargetView& source) const noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return (m_targets && m_targets->HasOutstandingOwnership()) ||
           m_executor->HasOutputLease() || m_executor->HasCompletedResult() ||
           m_publication.HasCurrent();
  }

private:
  VulkanRuntimePqOutputGraph(VulkanDevice& device,
                             VulkanCommandPool& commands,
                             VulkanCompletionAuthority& completion,
                             VulkanCompositionTargetPool& sourceTargets,
                             std::unique_ptr<VulkanOutputTargetPool> targets,
                             std::unique_ptr<VulkanGraphicsPipeline> pipeline,
                             VkDescriptorSetLayout descriptorLayout,
                             VulkanPqOutputNativeApi outputApi,
                             VulkanDescriptorNativeApi descriptorApi,
                             GraphicsExecutionContextIdentity identity,
                             KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
                             uint64_t runtimeGeneration) noexcept;

  VulkanDevice* m_device{};
  VulkanCommandPool* m_commands{};
  VulkanCompletionAuthority* m_completion{};
  VulkanCompositionTargetPool* m_sourceTargets{};
  std::unique_ptr<VulkanOutputTargetPool> m_targets;
  std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
  VkDescriptorSetLayout m_descriptorLayout{};
  VulkanPqOutputNativeApi m_outputApi;
  VulkanDescriptorNativeApi m_descriptorApi;
  std::unique_ptr<VulkanPqOutputExecutor> m_executor;
  std::unique_ptr<VulkanRuntimePqOutputDescriptor> m_sourceDescriptor;
  VulkanCompletedPqOutputPublication m_publication;
  GraphicsExecutionContextIdentity m_identity;
  KODI::VIDEO::OutputOwnerInstanceIdentity m_candidate;
  uint64_t m_runtimeGeneration{};
};
} // namespace KODI::RENDERING::VULKAN

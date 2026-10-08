#include "VulkanRuntimePqOutputGraph.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool IsPackedTenBit(VkFormat format) noexcept
{
  return format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
}
} // namespace

VulkanRuntimePqOutputGraph::VulkanRuntimePqOutputGraph(
    VulkanDevice& device,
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
    uint64_t runtimeGeneration) noexcept
  : m_device(&device),
    m_commands(&commands),
    m_completion(&completion),
    m_sourceTargets(&sourceTargets),
    m_targets(std::move(targets)),
    m_pipeline(std::move(pipeline)),
    m_descriptorLayout(descriptorLayout),
    m_outputApi(outputApi),
    m_descriptorApi(descriptorApi),
    m_identity(identity),
    m_candidate(candidate),
    m_runtimeGeneration(runtimeGeneration)
{
  m_executor = std::make_unique<VulkanPqOutputExecutor>(
      sourceTargets, *m_targets, commands, completion, *m_pipeline,
      identity, candidate, runtimeGeneration, outputApi);
}

VulkanRuntimePqOutputGraph::~VulkanRuntimePqOutputGraph()
{
  m_executor.reset();
  m_pipeline.reset();
  if (m_descriptorLayout != VK_NULL_HANDLE && m_device && m_device->Get())
    m_descriptorApi.destroyDescriptorSetLayout(m_device->Get(), m_descriptorLayout,
                                               nullptr);
}

std::pair<VulkanRuntimePqOutputGraphStatus, std::unique_ptr<VulkanRuntimePqOutputGraph>>
VulkanRuntimePqOutputGraph::Create(const VulkanRuntimePqOutputGraphInput& input)
{
  const auto identity = input.device.ExecutionContext();
  const auto sourceExtent = input.sourceTargets.Extent();
  if (input.device.Get() == VK_NULL_HANDLE || !input.candidate.IsValid() ||
      input.runtimeGeneration == 0 || !input.sourceTargets.ObservePreparation() ||
      input.sourceTargets.ExecutionContext() != identity ||
      input.sourceTargets.Mode() != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      input.sourceTargets.CompletionAuthority() != &input.completion ||
      input.extent.width == 0 || input.extent.height == 0 || input.extent.width != sourceExtent.width ||
      input.extent.height != sourceExtent.height || input.poolGeneration == 0 ||
      !IsPackedTenBit(input.format))
    return {VulkanRuntimePqOutputGraphStatus::INVALID_INPUT, nullptr};

  auto pipeline = CreateVulkanPqOutputPipeline(input.device, input.format,
                                               input.pipelineApi, input.descriptorApi);
  if (!pipeline.pipeline)
    return {VulkanRuntimePqOutputGraphStatus::PIPELINE_FAILED, nullptr};
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.device.PhysicalDevice(), input.device.Get(),
      {identity, input.format, input.extent,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
           VK_IMAGE_USAGE_SAMPLED_BIT});
  if (!image.image)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.device.Get(),
                                                   pipeline.descriptorLayout, nullptr);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), input.commands, input.completion, identity,
      input.offscreenApi));
  auto targetPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(targets), input.completion, identity, input.extent, input.format,
      input.poolGeneration);
  if (!targetPool->IsValid())
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.device.Get(),
                                                   pipeline.descriptorLayout, nullptr);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  return {VulkanRuntimePqOutputGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePqOutputGraph>(new VulkanRuntimePqOutputGraph(
              input.device, input.commands, input.completion, input.sourceTargets,
              std::move(targetPool),
              std::move(pipeline.pipeline), pipeline.descriptorLayout, input.outputApi,
              input.descriptorApi, identity, input.candidate, input.runtimeGeneration))};
}

std::unique_ptr<VulkanRuntimePqOutputDescriptor> VulkanRuntimePqOutputGraph::CreateDescriptor(
    const VulkanCompositionTargetView& source) const noexcept
{
  if (!m_device || !m_pipeline || m_descriptorLayout == VK_NULL_HANDLE ||
      source.identity.executionContext != m_identity ||
      source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return nullptr;
  return VulkanRuntimePqOutputDescriptor::Create(*m_device, m_descriptorLayout,
                                                 source, m_descriptorApi);
}

bool VulkanRuntimePqOutputGraph::CanAcceptComposition() const noexcept
{
  return m_executor && m_targets && m_executor->State() == VulkanPqOutputExecutorStatus::COMPLETE &&
         !m_executor->HasOutputLease() && !m_executor->HasCompletedResult() &&
         !m_publication.HasCurrent() && m_targets->HasFreeTarget();
}

VulkanRuntimePqOutputProgressStatus VulkanRuntimePqOutputGraph::ExecuteComposition(
    VulkanCompletedCompositionTarget source,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration) noexcept
{
  if (!CanAcceptComposition())
    return m_publication.HasCurrent() ? VulkanRuntimePqOutputProgressStatus::PUBLICATION_OCCUPIED
                                      : VulkanRuntimePqOutputProgressStatus::NO_TARGET;
  if (!source.IsValid() || source.view.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      !transform.IsValid() || transform.inputTarget != source.view.identity ||
      transform.inputMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      transform.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      transform.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      transform.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020 ||
      transform.channelDepth != 10 || outputTransformGeneration == 0)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  VulkanPqOutputRequest request{std::move(source.lease), source.view, source.signalEnvelope,
                               transform, outputTransformGeneration, descriptor->Binding(),
                               source.videoSourceIdentity};
  const auto status = m_executor->Execute(std::move(request));
  if (status != VulkanPqOutputExecutorStatus::SUCCESS)
  {
    if (m_executor->State() == VulkanPqOutputExecutorStatus::PENDING ||
        m_executor->State() == VulkanPqOutputExecutorStatus::CONTAINED ||
        m_executor->HasOutputLease())
      m_sourceDescriptor = std::move(descriptor);
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }
  m_sourceDescriptor = std::move(descriptor);
  return VulkanRuntimePqOutputProgressStatus::SUBMITTED;
}

VulkanRuntimePqOutputProgressStatus VulkanRuntimePqOutputGraph::Reconcile() noexcept
{
  if (!m_executor)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  const auto status = m_executor->Reconcile();
  if (status == VulkanPqOutputExecutorStatus::PENDING)
    return VulkanRuntimePqOutputProgressStatus::PENDING;
  if (status != VulkanPqOutputExecutorStatus::COMPLETE)
  {
    if (status != VulkanPqOutputExecutorStatus::CONTAINED &&
        !m_executor->HasOutputLease())
      m_sourceDescriptor.reset();
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }

  auto completed = m_executor->TakeCompleted();
  if (!completed || !completed->IsValid() || completed->candidate != m_candidate ||
      completed->runtimeGeneration != m_runtimeGeneration ||
      !m_publication.Publish(std::move(*completed)))
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  m_sourceDescriptor.reset();
  return VulkanRuntimePqOutputProgressStatus::COMPLETE;
}

bool VulkanRuntimePqOutputGraph::RetireCompletedGuiOnlyOutputForVideoComposition() noexcept
{
  const auto* const current = m_publication.Current()
                                  ? &*m_publication.Current()
                                  : nullptr;
  if (!current || !current->IsValid() || current->videoSourceIdentity ||
      current->candidate != m_candidate || current->runtimeGeneration != m_runtimeGeneration ||
      current->executionContext != m_identity)
    return false;

  auto obsolete = m_publication.Take();
  if (!obsolete || obsolete->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
  {
    if (obsolete)
      static_cast<void>(m_publication.Publish(std::move(*obsolete)));
    return false;
  }
  return true;
}
} // namespace KODI::RENDERING::VULKAN

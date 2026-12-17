#include "VulkanRuntimeSdrOutputGraph.h"

#include "VulkanOutputNumericalPolicy.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeSdrOutputGraph::~VulkanRuntimeSdrOutputGraph()
{
  m_fusedPreparationExecutor.reset();
  for (auto& executor : m_fusedExecutors)
    executor.reset();
  if (m_foundation)
    DestroyVulkanFusedOutputPipelineSet(m_foundation->Device(), m_fusedPipelines, m_descriptorApi);
}

std::pair<VulkanRuntimeSdrOutputGraphStatus, std::unique_ptr<VulkanRuntimeSdrOutputGraph>>
VulkanRuntimeSdrOutputGraph::Create(const VulkanRuntimeSdrOutputGraphInput& input)
{
  if (input.extent.width == 0 || input.extent.height == 0 || input.poolGeneration == 0 ||
      input.targetCount == 0 || input.targetCount > 3 ||
      input.realization.format == VK_FORMAT_UNDEFINED ||
      input.realization.executionContext != input.foundation.Device().ExecutionContext())
    return {VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT, nullptr};
  const bool linear = input.realization.IsLinearSdrStorage();
  if (!linear && (input.realization.sdrPixelTransfer != VulkanSdrPixelTransfer::BT1886 ||
                  !IsVulkanSdrOutputTargetFormat(input.realization.format)))
    return {VulkanRuntimeSdrOutputGraphStatus::PIPELINE_FAILED, nullptr};
  const auto encoding = linear ? VulkanFusedOutputEncoding::SDR_LINEAR
                               : VulkanFusedOutputEncoding::SDR_BT1886;
  VulkanFusedOutputPipelineSet fusedPipelines;
  if (!CreateVulkanFusedOutputPipelineSet(input.foundation.Device(), input.realization.format,
                                          encoding,
                                          fusedPipelines, input.pipelineApi,
                                          input.descriptorApi))
  {
    return {VulkanRuntimeSdrOutputGraphStatus::PIPELINE_FAILED, nullptr};
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.reserve(input.targetCount);
  for (std::size_t index = 0; index < input.targetCount; ++index)
  {
    auto image = CreateVulkanOwnedImage(
        input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
        {input.foundation.Device().ExecutionContext(), input.realization.format, input.extent,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_SAMPLED_BIT});
    if (!image.image)
    {
      DestroyVulkanFusedOutputPipelineSet(input.foundation.Device(), fusedPipelines,
                                          input.descriptorApi);
      return {VulkanRuntimeSdrOutputGraphStatus::TARGET_FAILED, nullptr};
    }
    targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), input.foundation.Commands(), input.foundation.Completion(),
        input.foundation.Device().ExecutionContext(), input.offscreenApi));
  }
  auto targetPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(targets), input.foundation.Completion(), input.foundation.Device().ExecutionContext(),
      input.extent, input.realization.format, input.poolGeneration);
  if (!targetPool || !targetPool->IsValid())
  {
    DestroyVulkanFusedOutputPipelineSet(input.foundation.Device(), fusedPipelines,
                                        input.descriptorApi);
    return {VulkanRuntimeSdrOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  return {VulkanRuntimeSdrOutputGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeSdrOutputGraph>(new VulkanRuntimeSdrOutputGraph(
              input.foundation, input.composition, std::move(targetPool), input.realization,
              input.descriptorApi, std::move(fusedPipelines),
              input.fusedOutputApi,
              input.foundation.Device().ExecutionContext()))};
}

std::optional<VulkanCompletedSdrOutput> VulkanRuntimeSdrOutputGraph::WrapFusedOutput(
    VulkanCompletedFusedOutput&& output) const noexcept
{
  if (m_realization.IsLinearSdrStorage() &&
      (output.lease.Owner() != m_targets.get() ||
       !m_targets->IsExactHandleCurrent(output.view.handle) ||
       output.view.format != m_targets->Format()))
    return std::nullopt;
  return WrapFusedOutput(std::move(output), m_identity, &m_realization);
}

std::optional<VulkanCompletedSdrOutput> VulkanRuntimeSdrOutputGraph::WrapFusedOutput(
    VulkanCompletedFusedOutput&& output, const GraphicsExecutionContextIdentity& identity,
    const VulkanWaylandOutputRealization* realization) noexcept
{
  if (!output.IsValid() || !output.transform.MatchesSdrOutputFormat(output.view.format) ||
      output.view.handle.executionContext != identity || !output.logicalComposition.IsValid())
    return std::nullopt;
  const bool linear = output.transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR;
  // The legacy conversion cannot authorize linear output. The graph must supply
  // its exact negotiated storage and luminance; this still grants no WSI permit.
  if (linear && (!realization || !realization->IsLinearSdrStorage() ||
                 realization->executionContext != identity ||
                 realization->format != output.view.format ||
                 realization->sdrReferenceWhiteNits != output.transform.sdrReferenceWhiteNits))
    return std::nullopt;
  if (!linear && realization && realization->sdrPixelTransfer != VulkanSdrPixelTransfer::BT1886)
    return std::nullopt;
  VulkanCompletedSdrOutput wrapped{std::move(output.lease), output.view, {},
                                   output.videoSourceIdentity, identity,
                                   output.outputTransformGeneration,
                                   output.realizationGeneration, output.completion,
                                   output.guiContentIdentity, output.workTicket,
                                   output.fieldOutputOperation, output.logicalComposition};
  wrapped.logicalComposition = output.logicalComposition;
  wrapped.joinedProducer = std::move(output.joinedProducer);
  wrapped.sdrPixelTransfer = output.transform.sdrPixelTransfer;
  wrapped.linearReferenceWhiteNits = linear ? output.transform.sdrReferenceWhiteNits : 0.0F;
  return wrapped.IsValid() ? std::optional{std::move(wrapped)} : std::nullopt;
}

VulkanFusedOutputProgressStatus VulkanRuntimeSdrOutputGraph::ReconcileFused() noexcept
{
  return ReconcileFused(0);
}

VulkanFusedOutputProgressStatus VulkanRuntimeSdrOutputGraph::ReconcileFused(
    std::size_t lane) noexcept
{
  const auto execution = ReconcileFusedExecution(lane);
  return execution == VulkanFusedOutputProgressStatus::COMPLETE
             ? PublishCompletedFused(lane)
             : execution;
}

VulkanFusedOutputProgressStatus VulkanRuntimeSdrOutputGraph::ReconcileFusedExecution(
    std::size_t lane) noexcept
{
  m_lastFusedReconcileFailureForDiagnostics = "NONE";
  auto* const executor = FusedExecutor(lane);
  if (!executor)
  {
    m_lastFusedReconcileFailureForDiagnostics = "EXECUTOR_UNAVAILABLE";
    return VulkanFusedOutputProgressStatus::INVALID_INPUT;
  }
  const auto status = executor->Reconcile();
  if (status == VulkanFusedOutputExecutorStatus::PENDING)
    return VulkanFusedOutputProgressStatus::PENDING;
  if (status != VulkanFusedOutputExecutorStatus::COMPLETE)
  {
    m_lastFusedReconcileFailureForDiagnostics = "EXECUTOR_NOT_COMPLETE";
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  if (!executor->HasCompletedResult())
  {
    m_lastFusedReconcileFailureForDiagnostics = "COMPLETED_RESULT_ABSENT";
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  return VulkanFusedOutputProgressStatus::COMPLETE;
}

VulkanFusedOutputProgressStatus VulkanRuntimeSdrOutputGraph::PublishCompletedFused(
    std::size_t lane) noexcept
{
  auto* const executor = FusedExecutor(lane);
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::COMPLETE ||
      !executor->HasCompletedResult())
    return VulkanFusedOutputProgressStatus::INVALID_INPUT;
  if (m_publication.Current() || m_publication.ReaderCount() != 0)
    return VulkanFusedOutputProgressStatus::PUBLICATION_OCCUPIED;
  auto completed = executor->TakeCompleted();
  if (!completed)
  {
    m_lastFusedReconcileFailureForDiagnostics = "COMPLETED_RESULT_TAKE_FAILED";
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  if (const auto* const failure = completed->ValidationFailure())
  {
    m_lastFusedReconcileFailureForDiagnostics = failure;
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  auto wrapped = WrapFusedOutput(std::move(*completed));
  if (!wrapped)
  {
    m_lastFusedReconcileFailureForDiagnostics = "SDR_WRAPPED_OUTPUT_INVALID";
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  if (!m_publication.Publish(std::move(*wrapped)))
  {
    if (wrapped->lease.IsValid())
      static_cast<void>(wrapped->lease.RetireComplete());
    m_lastFusedReconcileFailureForDiagnostics = "SDR_PUBLICATION_REJECTED";
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  return VulkanFusedOutputProgressStatus::COMPLETE;
}

std::optional<std::size_t> VulkanRuntimeSdrOutputGraph::AvailableNormalLane() const noexcept
{
  for (std::size_t lane = 0; lane < m_fusedExecutors.size(); ++lane)
  {
    const auto& executor = m_fusedExecutors[lane];
    if (executor && executor->State() == VulkanFusedOutputExecutorStatus::IDLE &&
        !executor->HasPendingCompletionToken() && !executor->HasOutputLease() &&
        !executor->HasCompletedResult() && !executor->HasGuiLease() &&
        !executor->HasVideoLease() && !executor->HasRecording())
      return lane;
  }
  return std::nullopt;
}

bool VulkanRuntimeSdrOutputGraph::HasNormalOutputLease() const noexcept
{
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(), [](const auto& executor) {
    return executor && executor->HasOutputLease();
  });
}

bool VulkanRuntimeSdrOutputGraph::HasNormalCompletedResult() const noexcept
{
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(), [](const auto& executor) {
    return executor && executor->HasCompletedResult();
  });
}

VulkanFusedOutputExecutorStatus VulkanRuntimeSdrOutputGraph::NormalExecutorState() const noexcept
{
  for (const auto& executor : m_fusedExecutors)
  {
    if (executor && (executor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
                     executor->HasPendingCompletionToken() || executor->HasOutputLease() ||
                     executor->HasCompletedResult() || executor->HasGuiLease() ||
                     executor->HasVideoLease()))
      return executor->State();
  }
  return VulkanFusedOutputExecutorStatus::IDLE;
}

bool VulkanRuntimeSdrOutputGraph::OwnsPendingFrameCompletion(
    const VulkanCompletionToken& token) const noexcept
{
  if (!token.IsValid())
    return false;
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(),
                     [&token](const auto& executor) {
                       return executor && executor->State() ==
                                                  VulkanFusedOutputExecutorStatus::PENDING &&
                              executor->CompletionToken() == token;
                     });
}

VulkanFusedOutputExecutorStatus VulkanRuntimeSdrOutputGraph::ExecuteFused(
    VulkanFusedOutputRequest request, std::size_t& lane) noexcept
{
  const auto available = AvailableNormalLane();
  if (!available)
    return VulkanFusedOutputExecutorStatus::OUTPUT_UNAVAILABLE;
  lane = *available;
  auto* const executor = FusedExecutor(lane);
  return executor ? executor->Execute(std::move(request))
                  : VulkanFusedOutputExecutorStatus::INVALID_INPUT;
}
} // namespace KODI::RENDERING::VULKAN

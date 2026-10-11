#include "VulkanRuntimePqPresentationGraph.h"

#include "utils/log.h"
#include "utils/FlightRecorder.h"

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimePqPresentationGraph::VulkanRuntimePqPresentationGraph(
    VulkanRuntimeFoundation& foundation,
    VulkanRuntimeWaylandTarget& wayland,
    VulkanRuntimePqOutputGraph& output,
    VulkanWaylandPresentationNativeApi api,
    GraphicsExecutionContextIdentity identity) noexcept
  : m_foundation(&foundation),
    m_wayland(&wayland),
    m_output(&output),
    m_api(api),
    m_identity(identity)
{
}

std::pair<VulkanRuntimePqPresentationGraphStatus,
          std::unique_ptr<VulkanRuntimePqPresentationGraph>>
VulkanRuntimePqPresentationGraph::Create(const VulkanRuntimePqPresentationGraphInput& input)
{
  if (!input.foundation.HasDevice() || !input.wayland.IsCoreReady() ||
      input.foundation.Device().PresentFamily() == UINT32_MAX ||
      !input.foundation.Device().QueueAuthority().Contains(
          {input.foundation.Device().PresentFamily(), 0}))
    return {VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT, nullptr};

  const auto identity = input.foundation.Device().ExecutionContext();
  const auto& realization = input.wayland.Realization();
  const auto& representation = input.wayland.PreparedPqPresentationRepresentation();
  if (input.output.ExecutionContext() != identity ||
      !input.output.CandidateIdentity().IsValid() || input.output.RuntimeGeneration() == 0 ||
      input.output.Format() != VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
      realization.executionContext != identity ||
      realization.format != VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
      realization.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      realization.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      realization.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      realization.channelDepth != 10 || !representation || !representation->IsValid() ||
      representation->format != VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
      representation->extent.width != input.output.Extent().width ||
      representation->extent.height != input.output.Extent().height ||
      representation->signal.signal != VulkanWaylandPresentationSignal::PQ)
    return {VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT, nullptr};

  return {VulkanRuntimePqPresentationGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePqPresentationGraph>(
              new VulkanRuntimePqPresentationGraph(input.foundation, input.wayland,
                                                   input.output, input.presentationApi, identity))};
}

bool VulkanRuntimePqPresentationGraph::CanPresent() const noexcept
{
  if (!m_foundation || !m_wayland || !m_output || !m_wayland->Target().IsReady())
    return false;
  const auto* output = ReadyOutput();
  if (!output)
    return false;
  const auto* swapchain = m_wayland->Target().Swapchain();
  const auto* lifecycle = m_wayland->Target().Lifecycle();
  return swapchain && lifecycle && swapchain->IsValid() &&
         swapchain->ExecutionContext() == m_identity &&
         IsVulkanPqPresentationCompatible(*output, m_wayland->Realization(), *swapchain);
}

const VulkanCompletedPqOutput* VulkanRuntimePqPresentationGraph::ReadyOutput() const noexcept
{
  const VulkanCompletedPqOutput* output{};
  int reason{};
  bool available{};
  if (m_executor)
  {
    if (m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE ||
        m_executor->IsWaitingForPresentRelease())
      reason = m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE ? 1 : 2;
    else
    {
      output = m_executor->CompletedSource();
      available = output != nullptr;
    }
  }
  else if (m_output && m_output->Publication().Current())
  {
    output = &*m_output->Publication().Current();
    available = true;
  }
  else
    reason = 3;

  if (reason == 0 && !available)
    reason = 4;
  if (reason == 0 && !output->IsValid())
    reason = 5;
  if (reason == 0 && (!m_output || output->candidate != m_output->CandidateIdentity()))
    reason = 6;
  if (reason == 0 && (!m_output || output->runtimeGeneration != m_output->RuntimeGeneration()))
    reason = 7;
  if (reason == 0 && output->executionContext != m_identity)
    reason = 8;
  if (reason == 0 && (!m_wayland || !m_wayland->Target().IsReady()))
    reason = 9;
  if (reason == 0)
  {
    const auto* swapchain = m_wayland->Target().Swapchain();
    if (!swapchain)
      reason = 10;
    else if (!IsVulkanPqPresentationCompatible(*output, m_wayland->Realization(), *swapchain))
      reason = 11;
  }

  ReadyOutputDiagnosticState state;
  state.reason = reason;
  state.owner = output ? output->candidate.value : (m_output ? m_output->CandidateIdentity().value : 0);
  state.runtimeGeneration = output ? output->runtimeGeneration : (m_output ? m_output->RuntimeGeneration() : 0);
  if (output && output->videoSourceIdentity)
  {
    state.frameEpoch = output->videoSourceIdentity->epoch;
    state.frameSequence = output->videoSourceIdentity->sequence;
    state.frameTimeline = output->videoSourceIdentity->timelineGeneration;
  }
  state.targetGeneration = output ? output->view.handle.targetGeneration : 0;
  if (state != m_lastReadyOutputDiagnostic)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        reason == 0 ? KODI::UTILS::FlightEvent::SELECT : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(reason == 0), 207,
        {state.frameEpoch, state.frameSequence, state.frameTimeline,
         output ? output->view.handle.poolGeneration : 0,
         output ? output->view.handle.slot : 0,
         output ? output->view.handle.slotGeneration : 0, state.targetGeneration,
         state.owner, state.runtimeGeneration, m_identity.contextGeneration,
         static_cast<uint64_t>(reason), m_executor ? static_cast<uint64_t>(m_executor->State()) : 0});
    static constexpr const char* reasons[]{"READY", "PRESENTATION_EXECUTOR_INCOMPLETE",
                                            "PRESENT_RELEASE_PENDING", "OUTPUT_NOT_PUBLISHED",
                                            "COMPLETED_SOURCE_ABSENT", "OUTPUT_INVALID",
                                            "CANDIDATE_OWNER_MISMATCH", "RUNTIME_GENERATION_MISMATCH",
                                            "EXECUTION_CONTEXT_MISMATCH", "WAYLAND_TARGET_NOT_READY",
                                            "SWAPCHAIN_ABSENT", "PRESENTATION_CONTRACT_MISMATCH"};
    CLog::Log(LOGINFO,
      "PQ_READY_OUTPUT result={} qualification={} candidate={} runtimeGeneration={} "
              "frame={}:{}:{} targetGeneration={} executorState={} releasePending={}",
              available ? "AVAILABLE" : "BLOCKED", reasons[reason], state.owner,
              state.runtimeGeneration, state.frameEpoch, state.frameSequence, state.frameTimeline,
              state.targetGeneration, m_executor ? static_cast<int>(m_executor->State()) : -1,
              m_executor && m_executor->IsWaitingForPresentRelease());
    m_lastReadyOutputDiagnostic = state;
  }
  return available ? output : nullptr;
}

VulkanRuntimePqPresentationGraphStatus
VulkanRuntimePqPresentationGraph::PresentCompletedOutput(uint32_t semaphoreIndex,
                                                          uint64_t timeoutNanoseconds,
                                                          std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
                                                          KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks) noexcept
{
  if (!m_foundation || !m_wayland || !m_output || m_identity !=
          m_foundation->Device().ExecutionContext())
    return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
  if (!m_wayland->Target().IsReady())
    return VulkanRuntimePqPresentationGraphStatus::TARGET_NOT_READY;

  if (!m_executor)
  {
    const auto& published = m_output->Publication().Current();
    if (published && published->videoSourceIdentity && !permit)
      return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
    auto output = m_output->Publication().Take();
    if (!output)
      return VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::SELECT, 1, 206,
        {output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
         output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
         output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration : 0,
         output->view.handle.poolGeneration, output->view.handle.slot,
         output->view.handle.slotGeneration, output->view.handle.targetGeneration,
         output->candidate.value, output->runtimeGeneration,
         output->executionContext.contextGeneration, output->completion.timelineValue,
         output->outputTransformGeneration});
    auto* swapchain = m_wayland->Target().Swapchain();
    auto* lifecycle = m_wayland->Target().Lifecycle();
    if (!swapchain || !lifecycle)
      return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
    m_executor = std::make_unique<VulkanPqWaylandPresentationExecutor>(
        std::move(*output), m_wayland->Realization(), *swapchain, *lifecycle,
        m_foundation->Commands(), m_foundation->Completion(),
        m_foundation->Device().QueueAuthority(),
        VulkanQueueCoordinate{m_foundation->Device().PresentFamily(), 0}, m_identity,
        m_output->CandidateIdentity(), m_output->RuntimeGeneration(), m_api,
        std::move(permit), permitCallbacks);
    m_executor->SetCommandOrigin(m_commandOrigin);
  }

  if (m_executor->State() == VulkanWaylandPresentationStatus::PENDING)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;

  const auto result = m_executor->Execute(semaphoreIndex, timeoutNanoseconds);
  if (result == VulkanWaylandPresentationStatus::SUCCESS ||
      result == VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL)
    return VulkanRuntimePqPresentationGraphStatus::SUBMITTED;
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
      result == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  return VulkanRuntimePqPresentationGraphStatus::FAILED;
}

VulkanRuntimePqPresentationGraphStatus VulkanRuntimePqPresentationGraph::Reconcile() noexcept
{
  if (!m_executor)
    return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
  if (m_executor->IsWaitingForPresentRelease())
  {
    const auto status = m_executor->Reconcile();
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  }
  if (m_executor->State() != VulkanWaylandPresentationStatus::PENDING &&
      m_executor->State() != VulkanWaylandPresentationStatus::CONTAINED)
    return VulkanRuntimePqPresentationGraphStatus::FAILED;

  const auto status = m_executor->Reconcile();
  if (status == VulkanWaylandPresentationStatus::PENDING ||
      status == VulkanWaylandPresentationStatus::CONTAINED)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  if (status == VulkanWaylandPresentationStatus::COMPLETE)
  {
    m_executor.reset();
    return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
  }
  return VulkanRuntimePqPresentationGraphStatus::FAILED;
}

bool VulkanRuntimePqPresentationGraph::HasOutstandingOwnership() const noexcept
{
  return m_executor != nullptr;
}

bool VulkanRuntimePqPresentationGraph::IsPending() const noexcept
{
  return m_executor && (m_executor->State() == VulkanWaylandPresentationStatus::PENDING ||
                        m_executor->State() == VulkanWaylandPresentationStatus::CONTAINED ||
                        m_executor->IsWaitingForPresentRelease());
}
} // namespace KODI::RENDERING::VULKAN

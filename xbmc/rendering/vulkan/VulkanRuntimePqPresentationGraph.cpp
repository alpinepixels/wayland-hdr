#include "VulkanRuntimePqPresentationGraph.h"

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
  if (m_executor)
  {
    if (m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE ||
        m_executor->IsWaitingForPresentRelease())
      return nullptr;
    return m_executor->CompletedSource();
  }
  return m_output && m_output->Publication().Current()
             ? &*m_output->Publication().Current()
             : nullptr;
}

VulkanRuntimePqPresentationGraphStatus
VulkanRuntimePqPresentationGraph::PresentCompletedOutput(uint32_t semaphoreIndex,
                                                          uint64_t timeoutNanoseconds) noexcept
{
  if (!m_foundation || !m_wayland || !m_output || m_identity !=
          m_foundation->Device().ExecutionContext())
    return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
  if (!m_wayland->Target().IsReady())
    return VulkanRuntimePqPresentationGraphStatus::TARGET_NOT_READY;

  if (!m_executor)
  {
    auto output = m_output->Publication().Take();
    if (!output)
      return VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT;
    auto* swapchain = m_wayland->Target().Swapchain();
    auto* lifecycle = m_wayland->Target().Lifecycle();
    if (!swapchain || !lifecycle)
      return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
    m_executor = std::make_unique<VulkanPqWaylandPresentationExecutor>(
        std::move(*output), m_wayland->Realization(), *swapchain, *lifecycle,
        m_foundation->Commands(), m_foundation->Completion(),
        m_foundation->Device().QueueAuthority(),
        VulkanQueueCoordinate{m_foundation->Device().PresentFamily(), 0}, m_identity,
        m_output->CandidateIdentity(), m_output->RuntimeGeneration(), m_api);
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

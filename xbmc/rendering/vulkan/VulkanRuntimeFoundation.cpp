#include "VulkanRuntimeFoundation.h"

#include "utils/log.h"

#include <string>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeFoundation::~VulkanRuntimeFoundation()
{
  const bool safeNormalDestruction =
      (!m_commands || m_commands->IsQuiescent()) &&
      (!m_retirement || m_retirement->PendingCount() == 0);
  const bool observerStopped = !m_completionObserver ||
      m_completionObserver->Stop(m_terminalTeardownAuthorized || safeNormalDestruction);
  if (observerStopped && (m_terminalTeardownAuthorized || safeNormalDestruction))
    return;
  if (!observerStopped)
  {
    CLog::Log(LOGERROR,
              "VulkanRuntimeFoundation: completion observer cancellation failed; "
              "retaining native wait references");
    static_cast<void>(m_completionObserver.release());
  }

  CLog::Log(LOGERROR,
            "VulkanRuntimeFoundation: refusing destruction without exact completion or "
            "terminal device authority; Vulkan ownership is retained/leaked");
  static_cast<void>(m_retirement.release());
  static_cast<void>(m_commands.release());
  static_cast<void>(m_completion.release());
  static_cast<void>(m_device.release());
  static_cast<void>(m_instance.release());
}

VulkanCompletionObserver* VulkanRuntimeFoundation::ObserveAcceptedCompletion(
    const VulkanGpuCompletionDependency& dependency, VulkanCompletionObserver::Notify notify) noexcept
{
  const auto& token = dependency.Token();
  if (!m_completion || !dependency.IsValid() || token.semaphore != m_completion->Semaphore() ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate())
    return nullptr;
  if (!m_completionObserver)
  {
    try
    {
      m_completionObserver = std::make_unique<VulkanCompletionObserver>(
          m_completion->Device(), VulkanCompletionObserver::Api{});
    }
    catch (...)
    {
      return nullptr;
    }
    if (!m_completionObserver->Start())
    {
      m_completionObserver.reset();
      return nullptr;
    }
  }
  return m_completionObserver->Register(token, std::move(notify)) ? m_completionObserver.get()
                                                                : nullptr;
}

void VulkanRuntimeFoundation::CancelCompletionObservation() noexcept
{
  if (m_completionObserver)
    static_cast<void>(m_completionObserver->Cancel());
}

std::pair<VulkanRuntimeFoundationStatus, std::unique_ptr<VulkanRuntimeFoundation>>
VulkanRuntimeFoundation::Create(const VulkanRuntimeFoundationInput& input)
{
  if (input.display == nullptr || input.commandCapacity == 0)
    return {VulkanRuntimeFoundationStatus::INVALID_INPUT, nullptr};

  auto backend = CreateVulkanBackendFoundation(input.instanceApi, input.expectedIdentity,
                                               input.placement);
  if (!backend.Succeeded())
  {
    CLog::Log(LOGERROR,
              "VulkanRuntimeFoundation: instance status={} selection status={} diagnostic={}",
              static_cast<int>(backend.status), static_cast<int>(backend.deviceSelection.status),
              backend.diagnostic);
    return {VulkanRuntimeFoundationStatus::INSTANCE_FAILED, nullptr};
  }
  CLog::Log(LOGINFO,
            "VulkanRuntimeFoundation: render device=\"{}\" vendor=0x{:04x} identity={} "
            "placement={} required={} selection status={}",
            backend.deviceSelection.selected->deviceName,
            backend.deviceSelection.selected->vendorId,
            backend.deviceSelection.selected->canonicalIdentity.value,
            VulkanDevicePlacementName(input.placement),
            input.expectedIdentity ? std::to_string(input.expectedIdentity->value) : "none",
            static_cast<int>(backend.deviceSelection.status));

  // Publish the usable GPUs this session found, for the rendering-GPU setting.
  std::vector<GraphicsRenderDeviceInfo> inventory;
  for (const auto& candidate : backend.candidates)
  {
    if (!candidate.IsProven())
      continue;
    GraphicsRenderDeviceInfo info;
    info.model = {candidate.vendorId, candidate.deviceId};
    info.name = candidate.deviceName;
    info.kind = candidate.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
                    ? GraphicsRenderDeviceKind::INTEGRATED
                : candidate.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                    ? GraphicsRenderDeviceKind::DISCRETE
                    : GraphicsRenderDeviceKind::OTHER;
    info.drivesDisplay =
        input.compositorIdentity && candidate.canonicalIdentity == *input.compositorIdentity;
    info.inUse = candidate.canonicalIdentity ==
                 backend.deviceSelection.selected->canonicalIdentity;
    inventory.push_back(std::move(info));
  }
  CGraphicsRenderDeviceInventory::Publish(std::move(inventory));

  const auto identity = GraphicsExecutionContextIdentity{
      GraphicsBackendType::VULKAN, backend.deviceSelection.selected->canonicalIdentity, 0};
  auto device = CreateVulkanDevice(input.deviceApi, *backend.deviceSelection.selected,
                                   input.display, identity, backend.instance->Get(),
                                   backend.instance->SurfaceMaintenance1Enabled());
  if (!device.device)
  {
    CLog::Log(LOGERROR, "VulkanRuntimeFoundation: device status={} diagnostic={}",
              static_cast<int>(device.status), device.diagnostic);
    return {VulkanRuntimeFoundationStatus::DEVICE_FAILED, nullptr};
  }

  auto result = std::unique_ptr<VulkanRuntimeFoundation>(new VulkanRuntimeFoundation);
  result->m_instance = std::move(backend.instance);
  result->m_device = std::move(device.device);
  result->m_completion = std::make_unique<VulkanCompletionAuthority>(
      result->m_device->Get(), result->m_device->QueueAuthority(),
      result->m_device->ExecutionContext(),
      VulkanQueueCoordinate{result->m_device->GraphicsFamily(), 0},
      result->m_device->TimelineSemaphoreMaxValueDifference(), input.completionApi);
  if (result->m_completion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
  {
    CLog::Log(LOGERROR, "VulkanRuntimeFoundation: completion initialization failed");
    return {VulkanRuntimeFoundationStatus::COMPLETION_FAILED, nullptr};
  }

  result->m_commands = std::make_unique<VulkanCommandPool>(
      result->m_device->Get(), result->m_device->QueueAuthority(),
      result->m_device->ExecutionContext(),
      VulkanQueueCoordinate{result->m_device->GraphicsFamily(), 0}, input.commandCapacity,
      input.commandApi);
  if (result->m_commands->Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  {
    CLog::Log(LOGERROR, "VulkanRuntimeFoundation: command-pool initialization failed");
    return {VulkanRuntimeFoundationStatus::COMMAND_POOL_FAILED, nullptr};
  }

  result->m_retirement = std::make_unique<VulkanDeferredRetirement>(*result->m_completion);

  return {VulkanRuntimeFoundationStatus::SUCCESS, std::move(result)};
}

bool VulkanRuntimeFoundation::ConsumeTerminalTeardownAuthority(
    VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!PrepareRetirementForTerminalTeardown(authority) || m_terminalTeardownAuthorized || !m_device ||
      authority.Device() != m_device->Get() ||
      authority.ExecutionContext() != m_device->ExecutionContext() ||
      !m_device->QueueAuthority().IsClosedForTerminalTeardown() ||
      (m_commands && !m_commands->CanConsumeTerminalAuthority(authority)) ||
      (m_completion &&
       (m_completion->Device() != authority.Device() ||
        m_completion->ExecutionContext() != authority.ExecutionContext())) ||
      (m_retirement && !m_retirement->CanDestroyAfterTerminalAuthority(authority)))
    return false;

  // PrepareRetirementForTerminalTeardown must have resolved every deferred child.
  if (m_retirement && m_retirement->PendingCount() != 0)
    return false;
  if (m_commands)
    m_commands->DestroyAfterTerminalAuthority();
  authority.Consume();
  m_terminalTeardownAuthorized = true;
  return true;
}

bool VulkanRuntimeFoundation::PrepareRetirementForTerminalTeardown(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (m_terminalTeardownAuthorized || !authority.IsValid() || !m_device ||
      authority.Device() != m_device->Get() ||
      authority.ExecutionContext() != m_device->ExecutionContext() ||
      !m_device->QueueAuthority().IsClosedForTerminalTeardown() ||
      (m_commands && !m_commands->CanConsumeTerminalAuthority(authority)) ||
      (m_completion &&
       (m_completion->Device() != authority.Device() ||
        m_completion->ExecutionContext() != authority.ExecutionContext())) ||
      (m_retirement && !m_retirement->CanDestroyAfterTerminalAuthority(authority)))
    return false;

  if (m_retirement)
  {
    if (!m_retirement->PrepareForTerminalTeardown(authority))
      return false;
  }
  return true;
}

VulkanRuntimeFoundationShutdownProgress
VulkanRuntimeFoundation::ProgressShutdownCommands() noexcept
{
  using Progress = VulkanRuntimeFoundationShutdownProgress;
  if (!m_commands || !m_completion || !m_device)
    return Progress::FAILED;

  bool resolvedAny = false;
  for (;;)
  {
    const auto observation = m_commands->ObserveShutdown();
    if (observation.status == VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE)
      return Progress::TERMINAL_AUTHORITY_REQUIRED;
    if (observation.obligations.empty())
      break;

    bool resolvedThisPass = false;
    for (const auto& obligation : observation.obligations)
    {
      const auto status = m_commands->ResolveShutdownObligation(obligation, UINT64_MAX);
      switch (status)
      {
        case VulkanCommandShutdownResolveStatus::RESOLVED:
          resolvedAny = true;
          resolvedThisPass = true;
          break;
        case VulkanCommandShutdownResolveStatus::PENDING:
          return Progress::PENDING;
        case VulkanCommandShutdownResolveStatus::WAIT_FAILED:
        case VulkanCommandShutdownResolveStatus::QUERY_FAILED:
        case VulkanCommandShutdownResolveStatus::DEVICE_LOST:
        case VulkanCommandShutdownResolveStatus::COMPLETION_EVIDENCE_UNAVAILABLE:
        case VulkanCommandShutdownResolveStatus::RESET_FAILED:
        case VulkanCommandShutdownResolveStatus::TERMINAL_FAILURE:
          return Progress::TERMINAL_AUTHORITY_REQUIRED;
        case VulkanCommandShutdownResolveStatus::STALE_OBLIGATION:
        case VulkanCommandShutdownResolveStatus::INVALID_OBLIGATION:
        case VulkanCommandShutdownResolveStatus::WRONG_EXECUTION_DOMAIN:
          return Progress::FAILED;
      }
    }
    if (!resolvedThisPass)
      return Progress::FAILED;
  }

  if (m_retirement)
  {
    m_retirement->Poll();
    if (m_retirement->PendingCount() != 0)
      return Progress::TERMINAL_AUTHORITY_REQUIRED;
  }
  if (!m_commands->IsQuiescent())
    return Progress::FAILED;
  return resolvedAny ? Progress::PROGRESSED : Progress::QUIESCENT;
}
} // namespace KODI::RENDERING::VULKAN

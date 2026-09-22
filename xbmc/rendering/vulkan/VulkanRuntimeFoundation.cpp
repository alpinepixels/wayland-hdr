#include "VulkanRuntimeFoundation.h"

#include "utils/log.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
std::pair<VulkanRuntimeFoundationStatus, std::unique_ptr<VulkanRuntimeFoundation>>
VulkanRuntimeFoundation::Create(const VulkanRuntimeFoundationInput& input)
{
  if (input.display == nullptr || input.commandCapacity == 0)
    return {VulkanRuntimeFoundationStatus::INVALID_INPUT, nullptr};

  auto backend = CreateVulkanBackendFoundation(input.instanceApi, input.expectedIdentity);
  if (!backend.Succeeded())
  {
    CLog::Log(LOGERROR,
              "VulkanRuntimeFoundation: instance status={} selection status={} diagnostic={}",
              static_cast<int>(backend.status), static_cast<int>(backend.deviceSelection.status),
              backend.diagnostic);
    return {VulkanRuntimeFoundationStatus::INSTANCE_FAILED, nullptr};
  }

  const auto identity = GraphicsExecutionContextIdentity{
      GraphicsBackendType::VULKAN, backend.deviceSelection.selected->canonicalIdentity, 0};
  auto device = CreateVulkanDevice(input.deviceApi, *backend.deviceSelection.selected,
                                   input.display, identity, backend.instance->Get());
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

void VulkanRuntimeFoundation::AbandonForDeviceTeardown() noexcept
{
  if (m_commands)
    m_commands->AbandonForDeviceTeardown();
}
} // namespace KODI::RENDERING::VULKAN

#include "VulkanRuntimeFoundation.h"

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
    return {VulkanRuntimeFoundationStatus::INSTANCE_FAILED, nullptr};

  const auto identity = GraphicsExecutionContextIdentity{
      GraphicsBackendType::VULKAN, backend.deviceSelection.selected->canonicalIdentity, 0};
  auto device = CreateVulkanDevice(input.deviceApi, *backend.deviceSelection.selected,
                                   input.display, identity, backend.instance->Get());
  if (!device.device)
    return {VulkanRuntimeFoundationStatus::DEVICE_FAILED, nullptr};

  auto result = std::unique_ptr<VulkanRuntimeFoundation>(new VulkanRuntimeFoundation);
  result->m_instance = std::move(backend.instance);
  result->m_device = std::move(device.device);
  result->m_completion = std::make_unique<VulkanCompletionAuthority>(
      result->m_device->Get(), result->m_device->QueueAuthority(),
      result->m_device->ExecutionContext(),
      VulkanQueueCoordinate{result->m_device->GraphicsFamily(), 0},
      result->m_device->TimelineSemaphoreMaxValueDifference(), input.completionApi);
  if (result->m_completion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
    return {VulkanRuntimeFoundationStatus::COMPLETION_FAILED, nullptr};

  result->m_commands = std::make_unique<VulkanCommandPool>(
      result->m_device->Get(), result->m_device->QueueAuthority(),
      result->m_device->ExecutionContext(),
      VulkanQueueCoordinate{result->m_device->GraphicsFamily(), 0}, input.commandCapacity,
      input.commandApi);
  if (result->m_commands->Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
    return {VulkanRuntimeFoundationStatus::COMMAND_POOL_FAILED, nullptr};

  return {VulkanRuntimeFoundationStatus::SUCCESS, std::move(result)};
}
} // namespace KODI::RENDERING::VULKAN

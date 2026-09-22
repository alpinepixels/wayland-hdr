#pragma once

#include "VulkanCommandPool.h"
#include "VulkanCompletionAuthority.h"
#include "VulkanDevice.h"
#include "VulkanDeferredRetirement.h"
#include "VulkanInstance.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>

struct wl_display;

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeFoundationStatus
{
  SUCCESS,
  INVALID_INPUT,
  INSTANCE_FAILED,
  DEVICE_FAILED,
  COMPLETION_FAILED,
  COMMAND_POOL_FAILED,
};

struct VulkanRuntimeFoundationInput
{
  VulkanNativeApi instanceApi;
  VulkanDeviceNativeApi deviceApi;
  std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity;
  wl_display* display{};
  std::size_t commandCapacity{32};
  VulkanCompletionApi completionApi;
  VulkanCommandNativeApi commandApi;
};

class VulkanRuntimeFoundation final
{
public:
  VulkanRuntimeFoundation() = default;
  VulkanRuntimeFoundation(const VulkanRuntimeFoundation&) = delete;
  VulkanRuntimeFoundation& operator=(const VulkanRuntimeFoundation&) = delete;
  VulkanRuntimeFoundation(VulkanRuntimeFoundation&&) noexcept = default;
  VulkanRuntimeFoundation& operator=(VulkanRuntimeFoundation&&) noexcept = default;
  ~VulkanRuntimeFoundation() = default;

  [[nodiscard]] static std::pair<VulkanRuntimeFoundationStatus,
                                 std::unique_ptr<VulkanRuntimeFoundation>>
  Create(const VulkanRuntimeFoundationInput& input);

  [[nodiscard]] VulkanInstance& Instance() noexcept { return *m_instance; }
  [[nodiscard]] const VulkanInstance& Instance() const noexcept { return *m_instance; }
  [[nodiscard]] bool HasDevice() const noexcept { return m_device != nullptr; }
  [[nodiscard]] VulkanDevice& Device() noexcept { return *m_device; }
  [[nodiscard]] const VulkanDevice& Device() const noexcept { return *m_device; }
  [[nodiscard]] VulkanCompletionAuthority& Completion() noexcept { return *m_completion; }
  [[nodiscard]] const VulkanCompletionAuthority& Completion() const noexcept
  {
    return *m_completion;
  }
  [[nodiscard]] VulkanCommandPool& Commands() noexcept { return *m_commands; }
  [[nodiscard]] const VulkanCommandPool& Commands() const noexcept { return *m_commands; }
  [[nodiscard]] bool IsQuiescent() const noexcept
  {
    return m_commands != nullptr && m_commands->IsQuiescent();
  }
  // Terminal device teardown only. Ordinary runtime retirement must quiesce first.
  void AbandonForDeviceTeardown() noexcept;
  [[nodiscard]] VulkanDeferredRetirement& Retirement() noexcept { return *m_retirement; }
  [[nodiscard]] const VulkanDeferredRetirement& Retirement() const noexcept
  {
    return *m_retirement;
  }

private:
  std::unique_ptr<VulkanInstance> m_instance;
  std::unique_ptr<VulkanDevice> m_device;
  std::unique_ptr<VulkanCompletionAuthority> m_completion;
  std::unique_ptr<VulkanCommandPool> m_commands;
  std::unique_ptr<VulkanDeferredRetirement> m_retirement;
};
} // namespace KODI::RENDERING::VULKAN

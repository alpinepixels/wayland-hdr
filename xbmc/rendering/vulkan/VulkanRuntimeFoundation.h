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

enum class VulkanRuntimeFoundationShutdownProgress
{
  QUIESCENT,
  PROGRESSED,
  PENDING,
  TERMINAL_AUTHORITY_REQUIRED,
  FAILED,
};

struct VulkanRuntimeFoundationInput
{
  VulkanNativeApi instanceApi;
  VulkanDeviceNativeApi deviceApi;
  std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity;
  VulkanDevicePlacement placement{VulkanDevicePlacement::FOLLOW_COMPOSITOR};
  //! The GPU the compositor reported for this window, for reporting which GPU drives the display.
  std::optional<GraphicsPhysicalDeviceIdentity> compositorIdentity;
  wl_display* display{};
  std::size_t commandCapacity{32};
  VulkanCompletionApi completionApi;
  VulkanCommandNativeApi commandApi;
};

class VulkanBackendLeaseTestAccess;

class VulkanRuntimeFoundation final
{
public:
  VulkanRuntimeFoundation() = default;
  VulkanRuntimeFoundation(const VulkanRuntimeFoundation&) = delete;
  VulkanRuntimeFoundation& operator=(const VulkanRuntimeFoundation&) = delete;
  VulkanRuntimeFoundation(VulkanRuntimeFoundation&&) = delete;
  VulkanRuntimeFoundation& operator=(VulkanRuntimeFoundation&&) = delete;
  ~VulkanRuntimeFoundation();

  [[nodiscard]] static std::pair<VulkanRuntimeFoundationStatus,
                                 std::unique_ptr<VulkanRuntimeFoundation>>
  Create(const VulkanRuntimeFoundationInput& input);

  [[nodiscard]] VulkanInstance& Instance() noexcept { return *m_instance; }
  [[nodiscard]] const VulkanInstance& Instance() const noexcept { return *m_instance; }
  [[nodiscard]] bool HasInstance() const noexcept { return m_instance != nullptr; }
  [[nodiscard]] bool HasDevice() const noexcept { return m_device != nullptr; }
  [[nodiscard]] VulkanDevice& Device() noexcept { return *m_device; }
  [[nodiscard]] const VulkanDevice& Device() const noexcept { return *m_device; }
  [[nodiscard]] VulkanCompletionAuthority& Completion() noexcept { return *m_completion; }
  [[nodiscard]] const VulkanCompletionAuthority& Completion() const noexcept
  {
    return *m_completion;
  }
  [[nodiscard]] const VulkanCompletionAuthority* CompletionIfPresent() const noexcept
  {
    return m_completion.get();
  }
  //! Only the owner may register an accepted token from this foundation.
  [[nodiscard]] VulkanCompletionObserver* ObserveAcceptedCompletion(
      const VulkanGpuCompletionDependency& dependency, VulkanCompletionObserver::Notify notify) noexcept;
  void CancelCompletionObservation() noexcept;
  //! The accepted token the observer is armed for and has not yet reported, if any.
  [[nodiscard]] std::optional<VulkanCompletionToken> AwaitedCompletion() const noexcept
  {
    return m_completionObserver ? m_completionObserver->AwaitedToken() : std::nullopt;
  }
  [[nodiscard]] VulkanCommandPool& Commands() noexcept { return *m_commands; }
  [[nodiscard]] const VulkanCommandPool& Commands() const noexcept { return *m_commands; }
  [[nodiscard]] bool IsQuiescent() const noexcept
  {
    return m_commands != nullptr && m_commands->IsQuiescent();
  }
  [[nodiscard]] VulkanCommandShutdownObservation ObserveShutdown() const
  {
    if (m_commands)
      return m_commands->ObserveShutdown();
    VulkanCommandShutdownObservation observation;
    observation.status = VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE;
    observation.commandPoolAvailable = false;
    return observation;
  }
  //! Block only on exact submitted completion tokens; never turns failed evidence into FREE.
  [[nodiscard]] VulkanRuntimeFoundationShutdownProgress
  ProgressShutdownCommands() noexcept;
  // Consumes only device-owner evidence. Ordinary runtime retirement must
  // quiesce through exact command completion instead.
  [[nodiscard]] bool ConsumeTerminalTeardownAuthority(
      VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  //! Drain/contain deferred children before a runtime graph destroys their native parents.
  //! The authority remains unconsumed for the final command-pool/device teardown.
  [[nodiscard]] bool PrepareRetirementForTerminalTeardown(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  [[nodiscard]] VulkanDeferredRetirement& Retirement() noexcept { return *m_retirement; }
  [[nodiscard]] const VulkanDeferredRetirement& Retirement() const noexcept
  {
    return *m_retirement;
  }

private:
  friend class VulkanRuntimeFoundationTestAccess;
  friend class VulkanBackendLeaseTestAccess;

  std::unique_ptr<VulkanInstance> m_instance;
  std::unique_ptr<VulkanDevice> m_device;
  std::unique_ptr<VulkanCompletionAuthority> m_completion;
  std::unique_ptr<VulkanCommandPool> m_commands;
  std::unique_ptr<VulkanDeferredRetirement> m_retirement;
  std::unique_ptr<VulkanCompletionObserver> m_completionObserver;
  bool m_terminalTeardownAuthorized{};
};
} // namespace KODI::RENDERING::VULKAN

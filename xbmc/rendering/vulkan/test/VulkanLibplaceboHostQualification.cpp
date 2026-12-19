#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"

#include <chrono>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

namespace
{
using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

constexpr GraphicsPhysicalDeviceIdentity ExpectedIdentity =
    GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);

std::string IdentityText(GraphicsPhysicalDeviceIdentity identity)
{
  if (!identity.IsValid())
    return "invalid";
  return std::to_string(static_cast<uint32_t>(identity.value >> 32U) - 1U) + ':' +
         std::to_string(static_cast<uint32_t>(identity.value) - 1U);
}

std::string_view InstanceStatus(VulkanInstanceStatus status)
{
  switch (status)
  {
    case VulkanInstanceStatus::SUCCESS:
      return "SUCCESS";
    case VulkanInstanceStatus::INSTANCE_EXTENSION_MISSING:
      return "INSTANCE_EXTENSION_MISSING";
    case VulkanInstanceStatus::INSTANCE_CREATION_FAILED:
      return "INSTANCE_CREATION_FAILED";
    case VulkanInstanceStatus::API_VERSION_UNSUPPORTED:
      return "API_VERSION_UNSUPPORTED";
  }
  return "UNKNOWN";
}

std::string_view DeviceSelectionStatus(VulkanDeviceSelectionStatus status)
{
  switch (status)
  {
    case VulkanDeviceSelectionStatus::SUCCESS_EXPECTED_MATCH:
      return "SUCCESS_EXPECTED_MATCH";
    case VulkanDeviceSelectionStatus::SUCCESS_SINGLE_PROVEN_DEVICE:
      return "SUCCESS_SINGLE_PROVEN_DEVICE";
    case VulkanDeviceSelectionStatus::SUCCESS_OFFLOAD_FIRST_PROVEN:
      return "SUCCESS_OFFLOAD_FIRST_PROVEN";
    case VulkanDeviceSelectionStatus::NO_PHYSICAL_DEVICES:
      return "NO_PHYSICAL_DEVICES";
    case VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_INVALID:
      return "EXPECTED_IDENTITY_INVALID";
    case VulkanDeviceSelectionStatus::EXPECTED_IDENTITY_NOT_FOUND:
      return "EXPECTED_IDENTITY_NOT_FOUND";
    case VulkanDeviceSelectionStatus::NO_PROVEN_DRM_IDENTITY:
      return "NO_PROVEN_DRM_IDENTITY";
    case VulkanDeviceSelectionStatus::AMBIGUOUS_PROVEN_DEVICES:
      return "AMBIGUOUS_PROVEN_DEVICES";
  }
  return "UNKNOWN";
}

std::string_view DeviceStatus(VulkanDeviceStatus status)
{
  switch (status)
  {
    case VulkanDeviceStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT:
      return "SUCCESS_COMBINED_GRAPHICS_PRESENT";
    case VulkanDeviceStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT:
      return "SUCCESS_SPLIT_GRAPHICS_PRESENT";
    case VulkanDeviceStatus::INVALID_PHYSICAL_DEVICE_INPUT:
      return "INVALID_PHYSICAL_DEVICE_INPUT";
    case VulkanDeviceStatus::NO_GRAPHICS_QUEUE:
      return "NO_GRAPHICS_QUEUE";
    case VulkanDeviceStatus::NO_WAYLAND_PRESENT_QUEUE:
      return "NO_WAYLAND_PRESENT_QUEUE";
    case VulkanDeviceStatus::PHYSICAL_DEVICE_API_VERSION_UNSUPPORTED:
      return "PHYSICAL_DEVICE_API_VERSION_UNSUPPORTED";
    case VulkanDeviceStatus::REQUIRED_DEVICE_EXTENSION_MISSING:
      return "REQUIRED_DEVICE_EXTENSION_MISSING";
    case VulkanDeviceStatus::REQUIRED_DEVICE_FEATURE_MISSING:
      return "REQUIRED_DEVICE_FEATURE_MISSING";
    case VulkanDeviceStatus::DYNAMIC_RENDERING_EXTENSION_MISSING:
      return "DYNAMIC_RENDERING_EXTENSION_MISSING";
    case VulkanDeviceStatus::DYNAMIC_RENDERING_FEATURE_MISSING:
      return "DYNAMIC_RENDERING_FEATURE_MISSING";
    case VulkanDeviceStatus::DYNAMIC_RENDERING_FUNCTION_MISSING:
      return "DYNAMIC_RENDERING_FUNCTION_MISSING";
    case VulkanDeviceStatus::DEVICE_CREATION_FAILED:
      return "DEVICE_CREATION_FAILED";
    case VulkanDeviceStatus::QUEUE_ACQUISITION_FAILED:
      return "QUEUE_ACQUISITION_FAILED";
  }
  return "UNKNOWN";
}

std::string_view BackendStatus(VulkanLibplaceboBackendStatus status)
{
  switch (status)
  {
    case VulkanLibplaceboBackendStatus::SUCCESS:
      return "SUCCESS";
    case VulkanLibplaceboBackendStatus::INVALID_INSTANCE_OR_DEVICE:
      return "INVALID_INSTANCE_OR_DEVICE";
    case VulkanLibplaceboBackendStatus::INVALID_EXECUTION_IDENTITY:
      return "INVALID_EXECUTION_IDENTITY";
    case VulkanLibplaceboBackendStatus::GRAPHICS_QUEUE_NOT_REGISTERED:
      return "GRAPHICS_QUEUE_NOT_REGISTERED";
    case VulkanLibplaceboBackendStatus::IMPORT_PARAMETER_CONTRACT_INVALID:
      return "IMPORT_PARAMETER_CONTRACT_INVALID";
    case VulkanLibplaceboBackendStatus::LIBPLACEBO_IMPORT_FAILED:
      return "LIBPLACEBO_IMPORT_FAILED";
    case VulkanLibplaceboBackendStatus::LIBPLACEBO_GPU_MISSING:
      return "LIBPLACEBO_GPU_MISSING";
  }
  return "UNKNOWN";
}

int Fail(std::string_view stage, std::string_view classification, std::string_view diagnostic)
{
  std::cerr << "stage=" << stage << " classified_result=" << classification
            << " diagnostic=" << diagnostic << '\n';
  return 1;
}
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (display == nullptr)
    return Fail("wayland_connect", "WAYLAND_DISPLAY_CONNECTION_FAILED",
                "wl_display_connect returned null");

  int exitCode = 0;
  std::cout << "Wayland connected: yes\n";
  {
    const auto expected = ExpectedIdentity;
    auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), expected);
    if (!foundation.instance || !foundation.deviceSelection.Succeeded())
    {
      if (foundation.instance && !foundation.deviceSelection.Succeeded())
        exitCode =
            Fail("physical_device_selection",
                 DeviceSelectionStatus(foundation.deviceSelection.status), foundation.diagnostic);
      else
        exitCode =
            Fail("vulkan_instance", InstanceStatus(foundation.status), foundation.diagnostic);
    }
    else
    {
      const auto& selected = *foundation.deviceSelection.selected;
      std::cout << "Expected DRM identity: " << IdentityText(expected) << '\n'
                << "Selected DRM identity: " << IdentityText(selected.canonicalIdentity) << '\n'
                << "Selected physical device: " << selected.deviceName << '\n'
                << "Vulkan instance ready: yes\n"
                << "Vulkan API version: " << VK_VERSION_MAJOR(foundation.apiVersion) << '.'
                << VK_VERSION_MINOR(foundation.apiVersion) << '\n';

      VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                      vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                      SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
                                      vkGetPhysicalDeviceFeatures2,
                                      vkGetPhysicalDeviceProperties2,
                                      vkCreateDevice,
                                      vkDestroyDevice,
                                      vkGetDeviceQueue};
      auto deviceResult = CreateVulkanDevice(
          deviceApi, selected, display,
          {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, foundation.instance->Get());
      if (!deviceResult.device)
      {
        exitCode =
            Fail("vulkan_device", DeviceStatus(deviceResult.status), deviceResult.diagnostic);
      }
      else
      {
        auto& device = *deviceResult.device;
        std::cout << "Graphics family: " << device.GraphicsFamily() << '\n'
                  << "Present family: " << device.PresentFamily() << '\n'
                  << "Graphics/present alias: "
                  << (device.GraphicsFamily() == device.PresentFamily() ? "yes" : "no") << '\n'
                  << "Execution backend: VULKAN\n"
                  << "Execution identity: "
                  << IdentityText(device.ExecutionContext().physicalDevice) << '\n'
                  << "Execution generation: " << device.ExecutionContext().contextGeneration << '\n'
                  << "Direct DMA-BUF import capability: "
                  << (device.Capabilities().DirectDmaBufImportCapable() ? "yes" : "no") << '\n'
                  << "Enabled device extensions:\n";
        for (const auto& extension : device.EnabledDeviceExtensions())
          std::cout << "  " << extension << '\n';
        std::cout << "Queue authority ready: "
                  << (device.QueueAuthority().Contains({device.GraphicsFamily(), 0}) &&
                              device.QueueAuthority().Contains({device.PresentFamily(), 0}) &&
                              device.QueueAuthority().CallbackContext() != nullptr
                          ? "yes"
                          : "no")
                  << '\n';

        const auto identity = device.ExecutionContext();
        auto backendResult = CreateVulkanLibplaceboBackend(device);
        if (!backendResult.Succeeded())
        {
          exitCode = Fail("libplacebo_import", BackendStatus(backendResult.status),
                          backendResult.diagnostic);
        }
        else
        {
          const bool identityExact = backendResult.backend->ExecutionContext() == identity;
          std::cout << "libplacebo import success: yes\n"
                    << "pl_gpu non-null: "
                    << (backendResult.backend->Gpu() != nullptr ? "yes" : "no") << '\n'
                    << "Identity exact-match: " << (identityExact ? "yes" : "no") << '\n';
          if (!identityExact)
            exitCode = Fail("identity_validation", "IDENTITY_MISMATCH",
                            "backend identity differs from VulkanDevice identity");

          if (exitCode == 0)
          {
            VulkanCompletionAuthority completionAuthority(
                device.Get(), device.QueueAuthority(), identity, {device.GraphicsFamily(), 0},
                device.TimelineSemaphoreMaxValueDifference());
            if (completionAuthority.Initialize() != VulkanCompletionCreateStatus::SUCCESS)
            {
              exitCode = Fail("completion_authority", "COMPLETION_AUTHORITY_INIT_FAILED",
                              "timeline semaphore authority initialization failed");
            }
            else
            {
              std::cout << "Completion authority ready: yes\n";
              pl_gpu_flush(backendResult.backend->Gpu());
              std::cout << "pl_gpu_flush issued: yes\n";
              VulkanCompletionToken token;
              if (completionAuthority.IssueMarker(token) != VulkanCompletionIssueStatus::SUCCESS)
              {
                exitCode = Fail("completion_marker", "COMPLETION_MARKER_FAILED",
                                "timeline marker submission failed");
              }
              else
              {
                std::cout << "Completion marker issued: yes\n"
                          << "Completion marker value: " << token.timelineValue << '\n';
                constexpr unsigned int maxPolls = 2000;
                unsigned int pollCount = 0;
                auto pollStatus = VulkanCompletionPollStatus::PENDING;
                for (; pollCount < maxPolls; ++pollCount)
                {
                  pollStatus = completionAuthority.Poll(token);
                  if (pollStatus != VulkanCompletionPollStatus::PENDING)
                    break;
                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                std::cout << "Completion poll count: " << (pollCount + 1) << '\n'
                          << "Completion terminal: "
                          << (pollStatus == VulkanCompletionPollStatus::COMPLETE ? "COMPLETE"
                                                                                 : "NO")
                          << '\n'
                          << "Completion wait/idle fallback: no\n";
                if (pollStatus != VulkanCompletionPollStatus::COMPLETE)
                  exitCode = Fail("completion_poll", "COMPLETION_NOT_TERMINAL",
                                  "bounded nonblocking poll did not observe completion");
              }
            }
          }
        }
      }
    }
  }
  wl_display_disconnect(display);
  if (exitCode == 0)
    std::cout << "Teardown success: yes\n";
  return exitCode;
}

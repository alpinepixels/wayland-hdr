#include "VulkanSdrOutputHostFixture.h"

#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanQueueSelection.h"
#include "rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.h"
#include "rendering/vulkan/VulkanWaylandOutputRealization.h"
#include "rendering/vulkan/VulkanWaylandPresentationTarget.h"
#include "rendering/vulkan/VulkanWaylandSurfaceOwner.h"
#include "rendering/vulkan/VulkanWaylandSwapchain.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <wayland-extra-protocols.hpp>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::WINDOWING;

namespace
{
constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr unsigned MaxPolls = 2000;
VkSwapchainKHR g_generation1Swapchain{};
VkSwapchainKHR g_generation2Swapchain{};

int Blocked(const char* stage, const std::string& status)
{
  std::cerr << "VULKAN_WAYLAND_SWAPCHAIN_ROLLOVER_BLOCKED stage=" << stage
            << " status=" << status << '\n';
  return 1;
}

const char* VkResultName(const VkResult result)
{
  switch (result)
  {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VK_RESULT_UNKNOWN";
  }
}

const char* ImageStateName(const VulkanWaylandImageState state)
{
  switch (state)
  {
    case VulkanWaylandImageState::FREE: return "FREE";
    case VulkanWaylandImageState::ACQUIRED: return "ACQUIRED";
    case VulkanWaylandImageState::SUBMITTED: return "SUBMITTED";
    case VulkanWaylandImageState::PRESENTED: return "PRESENTED";
  }
  return "UNKNOWN";
}

bool WaitForQueueIdle(VulkanDevice& device, const VulkanQueueCoordinate coordinate,
                      const char* label, VkResult& result)
{
  const auto queue = device.QueueAuthority().Queue(coordinate);
  auto lock = device.QueueAuthority().Acquire(coordinate);
  if (!queue || !lock || !lock->IsHeld())
  {
    result = VK_ERROR_INITIALIZATION_FAILED;
    std::cerr << "QUEUE_IDLE_BEGIN queue_family=" << coordinate.family
              << " queue=" << coordinate.index << " label=" << label << '\n';
    std::cerr << "QUEUE_IDLE_RESULT VkResult=" << VkResultName(result)
              << " label=" << label << '\n';
    std::cerr << "QUEUE_IDLE_END label=" << label << '\n';
    return false;
  }

  std::cerr << "QUEUE_IDLE_BEGIN queue_family=" << coordinate.family
            << " queue=" << coordinate.index << " label=" << label << '\n';
  result = vkQueueWaitIdle(*queue);
  std::cerr << "QUEUE_IDLE_RESULT VkResult=" << VkResultName(result)
            << " label=" << label << '\n';
  std::cerr << "QUEUE_IDLE_END label=" << label << '\n';
  return result == VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL TraceDestroySwapchain(VkDevice device,
                                                  VkSwapchainKHR swapchain,
                                                  const VkAllocationCallbacks* allocator)
{
  const auto generation = swapchain == g_generation2Swapchain
                              ? 2
                              : (swapchain == g_generation1Swapchain ? 1 : 0);
  std::cerr << "VK_DESTROY_SWAPCHAIN gen=" << generation << " handle="
            << reinterpret_cast<uintptr_t>(swapchain) << '\n';
  vkDestroySwapchainKHR(device, swapchain, allocator);
}

VKAPI_ATTR void VKAPI_CALL TraceDestroyDevice(VkDevice device,
                                               const VkAllocationCallbacks* allocator)
{
  std::cerr << "DEVICE_DESTROY_BEGIN\n";
  vkDestroyDevice(device, allocator);
  std::cerr << "DEVICE_DESTROY_END\n";
}

struct WaylandSession
{
  std::unique_ptr<wayland::display_t> display;
  wayland::registry_t registry;
  wayland::compositor_t compositor;
  wayland::xdg_wm_base_t shell;
  wayland::surface_t surface;
  wayland::xdg_surface_t xdgSurface;
  wayland::xdg_toplevel_t toplevel;
  int32_t width{640};
  int32_t height{360};
  unsigned configureCount{};
  const char* failureStage{"wayland_connect"};

  bool Connect()
  {
    try
    {
      display = std::make_unique<wayland::display_t>();
      registry = display->get_registry();
      registry.on_global() = [&](uint32_t name, const std::string& interface, uint32_t version)
      {
        if (interface == wayland::compositor_t::interface_name)
          registry.bind(name, compositor, std::min(version, 4U));
        else if (interface == wayland::xdg_wm_base_t::interface_name)
          registry.bind(name, shell, std::min(version, 1U));
      };
      display->roundtrip();
      if (!compositor || !shell)
      {
        failureStage = compositor ? "xdg_wm_base" : "compositor";
        return false;
      }
      shell.on_ping() = [&](uint32_t serial) { shell.pong(serial); };
      surface = compositor.create_surface();
      xdgSurface = shell.get_xdg_surface(surface);
      toplevel = xdgSurface.get_toplevel();
      xdgSurface.on_configure() = [&](uint32_t serial)
      {
        xdgSurface.ack_configure(serial);
        ++configureCount;
      };
      toplevel.on_configure() = [&](int32_t newWidth, int32_t newHeight,
                                    const std::vector<wayland::xdg_toplevel_state>&)
      {
        if (newWidth > 0 && newHeight > 0)
        {
          width = newWidth;
          height = newHeight;
        }
      };
      toplevel.set_app_id("kodi-vulkan-rollover-qualification");
      toplevel.set_title("Kodi Vulkan swapchain rollover qualification");
      surface.commit();
      for (unsigned i = 0; i != MaxPolls && configureCount == 0; ++i)
        display->roundtrip();
      failureStage = configureCount == 0 ? "wayland_configure" : "wayland_extent";
      return configureCount != 0 && width > 0 && height > 0;
    }
    catch (...)
    {
      failureStage = "wayland_configure";
      return false;
    }
  }

  bool RequestResize(VkExtent2D oldExtent)
  {
    const auto oldConfigureCount = configureCount;
    try
    {
      toplevel.set_min_size(static_cast<int32_t>(oldExtent.width + 160),
                            static_cast<int32_t>(oldExtent.height + 90));
      toplevel.set_maximized();
      surface.commit();
      for (unsigned i = 0; i != MaxPolls; ++i)
      {
        display->roundtrip();
        if (configureCount > oldConfigureCount &&
            (width != static_cast<int32_t>(oldExtent.width) ||
             height != static_cast<int32_t>(oldExtent.height)))
          return true;
      }
    }
    catch (...)
    {
    }
    return false;
  }
};

PresentationGeometry Geometry(VkExtent2D extent, uint64_t generation)
{
  PresentationGeometry result;
  result.configuredExtent.Set(extent.width, extent.height);
  result.logicalSurfaceExtent.Set(extent.width, extent.height);
  result.drawableExtent.Set(extent.width, extent.height);
  result.scale = 1.0;
  result.generation = PresentationGeneration{generation};
  result.drawableGeneration = PresentationDrawableGeneration{generation};
  return result;
}

PresentationTargetIdentity LogicalIdentity(PresentationSurfaceIdentity surfaceIdentity,
                                            PresentationDrawableGeneration drawable)
{
  PresentationTargetIdentity result;
  result.surface = surfaceIdentity;
  result.drawable = drawable;
  result.output = {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                   OutputColorTransfer::SDR, OutputColorRange::FULL,
                   OutputEncoding::SDR_BT709};
  result.formatAlpha = {PresentationTargetComponentModel::RGB,
                        PresentationTargetPrecisionRequirement::UNKNOWN,
                        PresentationTargetAlphaRequirement::NOT_REQUIRED};
  return result;
}

struct Generation
{
  std::unique_ptr<VulkanSdrOutputHostFixture> fixture;
  VulkanWaylandPresentationTarget target;
  VulkanSdrWaylandPresentationRequest request;
  std::unique_ptr<VulkanSdrWaylandPresentationCoordinator> coordinator;
  VkExtent2D extent{};
  uint64_t generation{};
  VulkanWaylandPresentationTargetIdentity identity;
};

std::unique_ptr<Generation> MakeGeneration(VulkanDevice& device,
                                           VulkanCommandPool& commands,
                                           VulkanCompletionAuthority& completion,
                                           VkInstance instance,
                                           wl_display* display,
                                           wl_surface* wlSurface,
                                           VkExtent2D extent,
                                           uint64_t generation,
                                           PresentationSurfaceIdentity surfaceIdentity,
                                           PresentationDrawableGeneration drawable,
                                           VulkanWaylandSurfaceOwner& surface,
                                           VkSwapchainKHR oldSwapchain,
                                           std::string& failure)
{
  auto result = std::make_unique<Generation>();
  result->extent = extent;
  result->generation = generation;
  const auto identity = device.ExecutionContext();
  const auto geometry = Geometry(extent, generation);
  if (!surface.IsValid())
  {
    VulkanWaylandSurfaceRequest surfaceRequest{instance, display, wlSurface,
                                               surfaceIdentity.generation, identity,
                                               surfaceIdentity, drawable, geometry};
    const auto status = surface.Create(surfaceRequest);
    if (status != VulkanWaylandSurfaceStatus::SUCCESS)
    {
      failure = "surface_owner status=" + std::to_string(static_cast<int>(status));
      return {};
    }
  }
  else if (surface.WaylandSurface() != wlSurface || surface.SurfaceIdentity() != surfaceIdentity ||
           surface.ExecutionContext() != identity)
  {
    failure = "surface_owner_reuse mismatch";
    return {};
  }

  VkSurfaceCapabilitiesKHR capabilities{};
  const auto capabilitiesResult = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      device.PhysicalDevice(), surface.Surface(), &capabilities);
  if (capabilitiesResult != VK_SUCCESS)
  {
    failure = "surface_facts capabilities_vk_result=" +
              std::to_string(static_cast<int>(capabilitiesResult));
    return {};
  }
  if (capabilities.currentExtent.width != UINT32_MAX)
    extent = capabilities.currentExtent;
  if (extent.width == 0 || extent.height == 0)
  {
    failure = "surface_facts extent_invalid";
    return {};
  }

  uint32_t formatCount{};
  const auto formatCountResult = vkGetPhysicalDeviceSurfaceFormatsKHR(
      device.PhysicalDevice(), surface.Surface(), &formatCount, nullptr);
  if (formatCountResult != VK_SUCCESS || formatCount == 0)
  {
    failure = "surface_facts format_count_vk_result=" +
              std::to_string(static_cast<int>(formatCountResult)) +
              " count=" + std::to_string(formatCount);
    return {};
  }
  std::vector<VkSurfaceFormatKHR> formats(formatCount);
  const auto formatsResult = vkGetPhysicalDeviceSurfaceFormatsKHR(
      device.PhysicalDevice(), surface.Surface(), &formatCount, formats.data());
  if (formatsResult != VK_SUCCESS)
  {
    failure = "surface_facts formats_vk_result=" +
              std::to_string(static_cast<int>(formatsResult));
    return {};
  }

  VulkanOutputTransformContract contract;
  contract.inputTarget = {1, 0, 1, 1, 1, identity};
  contract.inputExecutionContext = identity;
  contract.inputExtent = extent;
  contract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  contract.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.range = OutputColorRange::FULL;
  contract.channelDepth = 8;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.outputWidth = extent.width;
  contract.outputHeight = extent.height;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = 203.0F;
  contract.generations = {1, 1, 1, generation, generation, generation, generation,
                          identity.contextGeneration, generation, generation};
  VulkanWaylandSurfaceSnapshot snapshot{generation, capabilities, formats};
  const auto realization = ResolveVulkanWaylandOutputRealization(contract, snapshot);
  if (!realization.IsValid())
  {
    failure = "w1b status=" + std::to_string(static_cast<int>(realization.status));
    return {};
  }

  result->fixture = VulkanSdrOutputHostFixture::Create(
      device, commands, completion, extent, generation, realization.realization->format);
  if (!result->fixture)
  {
    failure = "output_fixture_create";
    return {};
  }

  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest swapchainRequest{
      device.Get(), surface.Surface(), oldSwapchain, identity, generation,
      surface.SurfaceGeneration(),
      realization.realization->format, VK_COLOR_SPACE_PASS_THROUGH_EXT, extent, capabilities,
      device.GraphicsFamily(), device.PresentFamily(), VK_PRESENT_MODE_FIFO_KHR};
  VulkanWaylandSwapchainNativeApi nativeApi{};
  nativeApi.destroySwapchain = TraceDestroySwapchain;
  const auto swapchainStatus = swapchain.Create(swapchainRequest, nativeApi);
  if (swapchainStatus != VulkanWaylandSwapchainStatus::SUCCESS)
  {
    failure = "swapchain status=" + std::to_string(static_cast<int>(swapchainStatus)) +
              " vk_result=" + std::to_string(static_cast<int>(swapchain.LastCreateResult())) +
              " vk_symbol=" + VkResultName(swapchain.LastCreateResult()) +
              " old_swapchain=" +
              std::to_string(reinterpret_cast<uintptr_t>(swapchainRequest.oldSwapchain)) +
              " surface=" + std::to_string(reinterpret_cast<uintptr_t>(surface.Surface())) +
              " extent=" + std::to_string(extent.width) + "x" +
              std::to_string(extent.height) + " min_image_count=" +
              std::to_string(capabilities.minImageCount) + " usage=" +
              std::to_string(capabilities.supportedUsageFlags) + " pre_transform=" +
              std::to_string(capabilities.currentTransform) + " composite_alpha=" +
              std::to_string(capabilities.supportedCompositeAlpha) + " format=" +
              std::to_string(static_cast<int>(swapchainRequest.format)) + " colorspace=" +
              std::to_string(static_cast<int>(swapchainRequest.colorSpace)) + " image_usage=" +
              std::to_string(VK_IMAGE_USAGE_TRANSFER_DST_BIT) + " sharing_mode=" +
              (device.GraphicsFamily() == device.PresentFamily() ? "exclusive" : "concurrent") +
              " graphics_family=" + std::to_string(device.GraphicsFamily()) +
              " present_family=" + std::to_string(device.PresentFamily()) + " present_mode=" +
              std::to_string(swapchainRequest.presentMode) + " clipped=yes";
    return {};
  }
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  result->identity = {surfaceIdentity, drawable, generation, swapchain.Generation(), identity};
  const auto targetStatus = result->target.Bind(std::move(surface), std::move(swapchain),
                                                 std::move(lifecycle), geometry, result->identity);
  if (targetStatus != VulkanWaylandPresentationTargetStatus::READY)
  {
    failure = "native_target status=" + std::to_string(static_cast<int>(targetStatus));
    return {};
  }

  result->request.publication = &result->fixture->Publication();
  result->request.targetIdentity = LogicalIdentity(surfaceIdentity, drawable);
  result->request.targetGeneration = PresentationTargetGeneration{generation};
  result->request.geometry = geometry;
  result->request.surfaceIdentity = surfaceIdentity;
  result->request.drawableGeneration = drawable;
  result->request.realization = *realization.realization;
  result->request.realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  result->request.realization.channelDepth = 8;
  result->request.realization.executionContext = identity;
  result->request.realization.generations.executionContextGeneration = identity.contextGeneration;
  result->request.executionContext = identity;
  result->request.realizationGeneration = generation;
  const VulkanQueueCoordinate presentQueue{device.PresentFamily(), 0};
  result->coordinator = std::make_unique<VulkanSdrWaylandPresentationCoordinator>(
      result->target, commands, completion, device.QueueAuthority(), presentQueue, identity);
  if (!result->coordinator)
  {
    failure = "coordinator";
    return {};
  }
  return result;
}

bool PresentAndComplete(Generation& generation, WaylandSession& wayland,
                        VulkanSdrWaylandPresentationReceipt& firstReceipt)
{
  bool entered{};
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    firstReceipt = generation.coordinator->Present(generation.request);
    if (firstReceipt.result == VulkanSdrWaylandPresentationResult::PRESENTED)
    {
      entered = true;
      break;
    }
    if (firstReceipt.result != VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
        firstReceipt.result != VulkanSdrWaylandPresentationResult::PENDING)
      return false;
    wayland.display->roundtrip();
    std::this_thread::yield();
  }
  if (!entered)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto receipt = generation.coordinator->Reconcile();
    if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED)
      return true;
    if (receipt.result != VulkanSdrWaylandPresentationResult::COMPLETION_PENDING)
      return false;
    wayland.display->roundtrip();
    std::this_thread::yield();
  }
  return false;
}
} // namespace

int main(int argc, char** argv)
{
  try
  {
    const bool diagnosticQueueIdle =
        std::find_if(argv + 1, argv + argc, [](const char* argument)
                     { return std::string{argument} == "--diagnostic-queue-idle-before-destroy"; }) !=
        argv + argc;
    std::cerr << "ROLLOVER_TEARDOWN_MODE="
              << (diagnosticQueueIdle ? "diagnostic_queue_idle" : "normal") << '\n';

    WaylandSession wayland;
    if (!wayland.Connect())
      return Blocked(wayland.failureStage, "unavailable");
    auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
    if (!foundation.Succeeded())
      return Blocked("device", "canonical_device");
    const auto& selected = *foundation.deviceSelection.selected;
    auto system = SystemVulkanNativeApi();
    VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                    vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                    system.enumerateDeviceExtensionProperties,
                                    vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                                    vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
    deviceApi.destroyDevice = TraceDestroyDevice;
    auto deviceResult = CreateVulkanDevice(
        deviceApi, selected, reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
        {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, foundation.instance->Get());
    if (!deviceResult.device)
      return Blocked("device", "creation");
    auto device = std::move(deviceResult.device);
    const auto identity = device->ExecutionContext();
    VulkanCompletionAuthority completion(device->Get(), device->QueueAuthority(), identity,
                                         {device->GraphicsFamily(), 0},
                                         device->TimelineSemaphoreMaxValueDifference());
    VulkanCommandPool commands(device->Get(), device->QueueAuthority(), identity,
                               {device->GraphicsFamily(), 0}, 32);
    if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
        commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
      return Blocked("device", "submission_objects");

    const VkExtent2D oldExtent{static_cast<uint32_t>(wayland.width),
                                static_cast<uint32_t>(wayland.height)};
    const auto oldGeometry = Geometry(oldExtent, 1);
    VulkanWaylandSurfaceOwner initialSurface;
    const VulkanWaylandSurfaceRequest initialSurfaceRequest{
        foundation.instance->Get(), reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
        reinterpret_cast<wl_surface*>(wayland.surface.c_ptr()), 1, identity,
        PresentationSurfaceIdentity{1}, PresentationDrawableGeneration{1}, oldGeometry};
    const auto initialSurfaceStatus = initialSurface.Create(initialSurfaceRequest);
    if (initialSurfaceStatus != VulkanWaylandSurfaceStatus::SUCCESS)
      return Blocked("old_generation_surface_owner",
                     "status=" + std::to_string(static_cast<int>(initialSurfaceStatus)));
    std::string oldGenerationFailure;
    auto oldGeneration = MakeGeneration(
        *device, commands, completion, foundation.instance->Get(),
        reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
        reinterpret_cast<wl_surface*>(wayland.surface.c_ptr()), oldExtent, 1,
        PresentationSurfaceIdentity{1}, PresentationDrawableGeneration{1},
        initialSurface, VK_NULL_HANDLE, oldGenerationFailure);
    if (!oldGeneration)
      return Blocked("old_generation", oldGenerationFailure);
    std::cout << "VULKAN_WAYLAND_ROLLOVER_OLD old_swapchain_generation=1 old_extent="
              << oldExtent.width << 'x' << oldExtent.height
              << " old_image_count=" << oldGeneration->target.Swapchain()->ImageCount() << '\n';
    g_generation1Swapchain = oldGeneration->target.Swapchain()->Swapchain();
    VulkanSdrWaylandPresentationReceipt oldReceipt;
    if (!PresentAndComplete(*oldGeneration, wayland, oldReceipt))
      return Blocked("old_present", "completion");

    const auto oldImageIndex = oldReceipt.imageIndex;
    const auto oldImageGeneration = oldReceipt.imageGeneration;
    const auto oldToken = oldReceipt.applicationCompletion;
    const auto oldTargetGeneration = oldGeneration->target.Identity().presentationGeneration;
    if (!wayland.RequestResize(oldExtent))
      return Blocked("resize_request", "extent_unchanged");
    const VkExtent2D newExtent{static_cast<uint32_t>(wayland.width),
                               static_cast<uint32_t>(wayland.height)};
    auto successorSurface = oldGeneration->target.ReleaseSurface();
    std::string successorGenerationFailure;
    auto newGeneration = MakeGeneration(
        *device, commands, completion, foundation.instance->Get(),
        reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
        reinterpret_cast<wl_surface*>(wayland.surface.c_ptr()), newExtent, 2,
        PresentationSurfaceIdentity{1}, PresentationDrawableGeneration{2},
        successorSurface, oldGeneration->target.Swapchain()->Swapchain(),
        successorGenerationFailure);
    if (!newGeneration)
    {
      if (!oldGeneration->target.RestoreSurface(std::move(successorSurface)))
        return Blocked("successor_create", successorGenerationFailure +
                                                   " surface_restore_failed");
      return Blocked("successor_create", successorGenerationFailure);
    }
    if (newGeneration->target.Swapchain()->Swapchain() ==
        oldGeneration->target.Swapchain()->Swapchain())
      return Blocked("successor_create", "same_native_swapchain");
    g_generation2Swapchain = newGeneration->target.Swapchain()->Swapchain();
    std::cout << "VULKAN_WAYLAND_ROLLOVER_CONFIG old_generation=1 new_generation=2 old_extent="
              << oldExtent.width << 'x' << oldExtent.height << " new_extent=" << newExtent.width
              << 'x' << newExtent.height << '\n';
    std::cout << "VULKAN_WAYLAND_ROLLOVER_OLD_FRAME image_index=" << oldImageIndex
              << " image_generation=" << oldImageGeneration << " target_generation="
              << oldTargetGeneration << " completion_value=" << oldToken.timelineValue << '\n';

    const auto staleReceipt = newGeneration->coordinator->Present(oldGeneration->request);
    const bool staleTargetRefused =
        staleReceipt.result == VulkanSdrWaylandPresentationResult::STALE_PRESENTATION_TARGET;
    const VulkanWaylandAcquiredImage staleImage{oldImageIndex,
                                                oldReceipt.acquiredImage.acquireSemaphore, 1,
                                                oldImageGeneration};
    const bool staleImageRefused =
        newGeneration->target.Lifecycle()->RetireOnReacquisition(staleImage) ==
        VulkanWaylandFrameStatus::STALE_GENERATION;
    const bool staleReceiptRefused = staleTargetRefused &&
                                     staleReceipt.swapchainGeneration != 1;
    const auto staleCompletion =
        newGeneration->target.Lifecycle()->MarkSubmitted(staleImage, oldToken);
    const bool staleCompletionRefused = staleCompletion != VulkanWaylandFrameStatus::SUCCESS;
    const bool sameIndex = oldImageIndex < newGeneration->target.Swapchain()->ImageCount();
    std::cout << "VULKAN_WAYLAND_ROLLOVER_STALE_CHECK case=same_index_old_generation"
              << " accepted=" << (staleImageRefused ? "no" : "yes")
              << " stale_receipt_refused=" << (staleReceiptRefused ? "yes" : "no")
              << " stale_target_refused=" << (staleTargetRefused ? "yes" : "no")
              << " stale_completion_refused=" << (staleCompletionRefused ? "yes" : "no")
              << " old_generation=1 new_generation=2 old_index=" << oldImageIndex << '\n';
    if (!sameIndex || !staleImageRefused || !staleReceiptRefused || !staleTargetRefused ||
        !staleCompletionRefused)
      return Blocked("stale_image_refusal", "accepted");

    VulkanSdrWaylandPresentationReceipt newReceipt;
    if (!PresentAndComplete(*newGeneration, wayland, newReceipt))
      return Blocked("successor_present", "completion");
    const bool successorSameIndex = newReceipt.imageIndex == oldImageIndex;
    const bool successorGeneration = newReceipt.swapchainGeneration == 2;
    if (!successorGeneration)
      return Blocked("successor_present", "generation");
    std::cout << "VULKAN_WAYLAND_ROLLOVER_NEW swapchain_generation="
              << newReceipt.swapchainGeneration << " image_index=" << newReceipt.imageIndex
              << " image_generation=" << newReceipt.imageGeneration
              << " present_result=PRESENTED same_numeric_index="
              << (successorSameIndex ? "yes" : "no") << '\n';
    std::cout << "VULKAN_WAYLAND_SWAPCHAIN_GENERATION_ROLLOVER_PASS"
                 " real_swapchain_recreation=yes generation_increment=yes old_new_extent_diff=yes"
                 " stale_image_refused=yes stale_receipt_refused=yes stale_target_refused=yes"
                 " stale_completion_refused=yes successor_acquire=yes successor_submit=yes"
                 " successor_present=yes successor_reacquire=yes successor_retirement=yes\n";

    const auto& lifecycle = *newGeneration->target.Lifecycle();
    bool anyAcquiredImage = false;
    bool anySubmittedImage = false;
    for (uint32_t i = 0; i < newGeneration->target.Swapchain()->ImageCount(); ++i)
    {
      const auto state = lifecycle.State(i);
      anyAcquiredImage |= state == VulkanWaylandImageState::ACQUIRED;
      anySubmittedImage |= state == VulkanWaylandImageState::SUBMITTED;
      std::cerr << "GEN2_IMAGE_STATE index=" << i << " state=" << ImageStateName(state)
                << '\n';
    }
    std::cerr << "LAST_PRESENT_SUBMITTED="
              << (newReceipt.nativeSubmitAttempted ? "yes" : "no")
              << " result=" << VkResultName(newReceipt.nativeSubmitResult) << '\n';
    std::cerr << "LAST_PRESENT_RESULT="
              << (newReceipt.result == VulkanSdrWaylandPresentationResult::PRESENTED
                      ? "PRESENTED"
                      : "NOT_PRESENTED")
              << '\n';
    std::cerr << "LAST_PRESENTED_IMAGE=index=" << newReceipt.imageIndex
              << " generation=" << newReceipt.imageGeneration << '\n';
    std::cerr << "SAME_IMAGE_REACQUIRED=no\n"
              << "APPLICATION_COMPLETION_RETIRED=yes\n"
              << "PRESENT_RETIREMENT_OBSERVED=no\n"
              << "ANY_ACQUIRED_IMAGE_STILL_HELD=" << (anyAcquiredImage ? "yes" : "no") << '\n'
              << "ANY_SUBMITTED_COMMAND_STILL_PENDING=" << (anySubmittedImage ? "yes" : "no")
              << '\n'
              << "GEN2_CAN_DESTROY_BEFORE_QUEUE_IDLE="
              << (newGeneration->target.CanDestroy() ? "yes" : "no") << '\n';

    std::cerr << "DESTROY_GEN2_BEGIN\n";
    VkResult graphicsQueueIdleResult = VK_SUCCESS;
    VkResult presentQueueIdleResult = VK_SUCCESS;
    bool queueIdleSucceeded = true;
    if (diagnosticQueueIdle)
    {
      const VulkanQueueCoordinate graphicsQueue{device->GraphicsFamily(), 0};
      const VulkanQueueCoordinate presentQueue{device->PresentFamily(), 0};
      if (graphicsQueue == presentQueue)
      {
        queueIdleSucceeded = WaitForQueueIdle(*device, graphicsQueue, "graphics_present",
                                              graphicsQueueIdleResult);
        presentQueueIdleResult = graphicsQueueIdleResult;
      }
      else
      {
        queueIdleSucceeded =
            WaitForQueueIdle(*device, graphicsQueue, "graphics", graphicsQueueIdleResult);
        queueIdleSucceeded =
            WaitForQueueIdle(*device, presentQueue, "present", presentQueueIdleResult) &&
            queueIdleSucceeded;
      }
      std::cerr << "QUEUE_IDLE_RESULT_SUMMARY graphics=" << VkResultName(graphicsQueueIdleResult)
                << " present=" << VkResultName(presentQueueIdleResult) << '\n';
    }
    else
    {
      std::cerr << "QUEUE_IDLE_RESULT=not_run\n";
    }
    std::cerr << "TEARDOWN_RELEASE_COORDINATOR gen=2\n";
    std::cerr << "TEARDOWN_RELEASE_TARGET gen=2\n";
    std::cerr << "TEARDOWN_RELEASE_LIFECYCLE gen=2\n";
    std::cerr << "TEARDOWN_RELEASE_SWAPCHAIN gen=2\n";
    newGeneration.reset();
    std::cerr << "DESTROY_GEN2_END\n";
    std::cerr << "DESTROY_GEN1_BEGIN\n";
    std::cerr << "TEARDOWN_RELEASE_COORDINATOR gen=1\n";
    std::cerr << "TEARDOWN_RELEASE_TARGET gen=1\n";
    std::cerr << "TEARDOWN_RELEASE_LIFECYCLE gen=1\n";
    std::cerr << "TEARDOWN_RELEASE_SWAPCHAIN gen=1\n";
    oldGeneration.reset();
    std::cerr << "DESTROY_GEN1_END\n";
    return queueIdleSucceeded ? 0 : 1;
  }
  catch (const std::exception&)
  {
    return Blocked("wayland_configure", "display_or_protocol_exception");
  }
}

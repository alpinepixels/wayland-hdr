#include "VulkanSdrOutputHostFixture.h"

#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanQueueSelection.h"
#include "rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.h"
#include "rendering/vulkan/VulkanWaylandOutputRealization.h"
#include "rendering/vulkan/VulkanWaylandFrameLifecycle.h"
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
constexpr uint64_t SurfaceGeneration = 1;
constexpr uint64_t DrawableGeneration = 1;
constexpr uint64_t TargetGeneration = 1;
constexpr uint64_t SwapchainGeneration = 1;
constexpr unsigned MaxPolls = 2000;

int Blocked(const char* stage, const char* status)
{
  std::cerr << "VULKAN_WAYLAND_PRESENTATION_HOST_BLOCKED stage=" << stage
            << " status=" << status << '\n';
  return 1;
}

const char* ResultName(const VulkanSdrWaylandPresentationResult result)
{
  switch (result)
  {
    case VulkanSdrWaylandPresentationResult::PRESENTED:
      return "PRESENTED";
    case VulkanSdrWaylandPresentationResult::PENDING:
      return "PENDING";
    case VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE:
      return "PENDING_NO_IMAGE";
    case VulkanSdrWaylandPresentationResult::SUBOPTIMAL:
      return "SUBOPTIMAL";
    case VulkanSdrWaylandPresentationResult::OUT_OF_DATE:
      return "OUT_OF_DATE";
    case VulkanSdrWaylandPresentationResult::SURFACE_LOST:
      return "SURFACE_LOST";
    case VulkanSdrWaylandPresentationResult::DEVICE_LOST:
      return "DEVICE_LOST";
    case VulkanSdrWaylandPresentationResult::STALE_SOURCE:
      return "STALE_SOURCE";
    case VulkanSdrWaylandPresentationResult::STALE_PRESENTATION_TARGET:
      return "STALE_PRESENTATION_TARGET";
    case VulkanSdrWaylandPresentationResult::INVALID_REQUEST:
      return "INVALID_REQUEST";
    case VulkanSdrWaylandPresentationResult::SUBMISSION_FAILED:
      return "SUBMISSION_FAILED";
    case VulkanSdrWaylandPresentationResult::PRESENT_FAILED:
      return "PRESENT_FAILED";
    case VulkanSdrWaylandPresentationResult::COMPLETION_PENDING:
      return "COMPLETION_PENDING";
    case VulkanSdrWaylandPresentationResult::COMPLETION_FAILED:
      return "COMPLETION_FAILED";
  }
  return "UNKNOWN";
}

const char* ExecutorStatusName(const VulkanWaylandPresentationStatus status)
{
  switch (status)
  {
    case VulkanWaylandPresentationStatus::SUCCESS:
      return "SUCCESS";
    case VulkanWaylandPresentationStatus::PENDING:
      return "PENDING";
    case VulkanWaylandPresentationStatus::COMPLETE:
      return "COMPLETE";
    case VulkanWaylandPresentationStatus::INVALID_INPUT:
      return "INVALID_INPUT";
    case VulkanWaylandPresentationStatus::ACQUIRE_FAILED:
      return "ACQUIRE_FAILED";
    case VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED:
      return "COMMAND_BEGIN_FAILED";
    case VulkanWaylandPresentationStatus::COMMAND_END_FAILED:
      return "COMMAND_END_FAILED";
    case VulkanWaylandPresentationStatus::SUBMIT_FAILED:
      return "SUBMIT_FAILED";
    case VulkanWaylandPresentationStatus::PRESENT_FAILED:
      return "PRESENT_FAILED";
    case VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY:
      return "ACQUIRE_NOT_READY";
    case VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT:
      return "ACQUIRE_TIMEOUT";
    case VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL:
      return "ACQUIRE_SUBOPTIMAL";
    case VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE:
      return "ACQUIRE_OUT_OF_DATE";
    case VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST:
      return "ACQUIRE_SURFACE_LOST";
    case VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST:
      return "ACQUIRE_DEVICE_LOST";
    case VulkanWaylandPresentationStatus::CONTAINED:
      return "CONTAINED";
    case VulkanWaylandPresentationStatus::COMPLETION_FAILED:
      return "COMPLETION_FAILED";
  }
  return "UNKNOWN";
}

const char* InvalidInputName(const VulkanWaylandPresentationInvalidInput reason)
{
  switch (reason)
  {
    case VulkanWaylandPresentationInvalidInput::NONE:
      return "none";
    case VulkanWaylandPresentationInvalidInput::STATE:
      return "state";
    case VulkanWaylandPresentationInvalidInput::MISSING_PUBLICATION:
      return "missing_publication";
    case VulkanWaylandPresentationInvalidInput::MISSING_SWAPCHAIN:
      return "missing_swapchain";
    case VulkanWaylandPresentationInvalidInput::MISSING_LIFECYCLE:
      return "missing_lifecycle";
    case VulkanWaylandPresentationInvalidInput::MISSING_COMMAND_POOL:
      return "missing_command_pool";
    case VulkanWaylandPresentationInvalidInput::MISSING_COMPLETION:
      return "missing_completion";
    case VulkanWaylandPresentationInvalidInput::MISSING_QUEUE_AUTHORITY:
      return "missing_queue_authority";
    case VulkanWaylandPresentationInvalidInput::EXECUTION_IDENTITY:
      return "execution_identity";
    case VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT:
      return "swapchain_format";
    case VulkanWaylandPresentationInvalidInput::SWAPCHAIN_EXTENT:
      return "swapchain_extent";
    case VulkanWaylandPresentationInvalidInput::API_PIPELINE_BARRIER:
      return "api_pipeline_barrier";
    case VulkanWaylandPresentationInvalidInput::API_COPY_IMAGE:
      return "api_copy_image";
    case VulkanWaylandPresentationInvalidInput::ACQUIRED_IMAGE:
      return "acquired_image";
    case VulkanWaylandPresentationInvalidInput::SOURCE_READ:
      return "source_read";
    case VulkanWaylandPresentationInvalidInput::SOURCE_VIEW_INVALID:
      return "source_view_invalid";
    case VulkanWaylandPresentationInvalidInput::SOURCE_FORMAT:
      return "source_format";
    case VulkanWaylandPresentationInvalidInput::SOURCE_EXTENT:
      return "source_extent";
    case VulkanWaylandPresentationInvalidInput::SOURCE_LAYOUT:
      return "source_layout";
    case VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY:
      return "source_execution_identity";
    case VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD:
      return "acquired_record";
    case VulkanWaylandPresentationInvalidInput::BARRIER_INTENT:
      return "barrier_intent";
  }
  return "unknown";
}

int BlockedReceipt(const VulkanSdrWaylandPresentationReceipt& receipt)
{
  std::cerr << "VULKAN_WAYLAND_PRESENTATION_HOST_BLOCKED stage=present result="
            << ResultName(receipt.result) << " result_value="
            << static_cast<int>(receipt.result)
            << " publication_generation=" << receipt.publicationGeneration
            << " target_generation=" << receipt.targetGeneration.value
            << " swapchain_generation=" << receipt.swapchainGeneration
            << " image_index=" << receipt.imageIndex
            << " image_generation=" << receipt.imageGeneration
            << " completion_value=" << receipt.applicationCompletion.timelineValue
            << " completion_valid=" << (receipt.applicationCompletion.IsValid() ? "yes" : "no")
            << " executor_status="
            << (receipt.executorStatusValid ? ExecutorStatusName(receipt.executorStatus) : "none")
            << " executor_status_value="
            << (receipt.executorStatusValid ? static_cast<int>(receipt.executorStatus) : -1)
            << " executor_invalid_input="
            << InvalidInputName(receipt.executorInvalidInput)
            << " executor_invalid_input_value="
            << static_cast<int>(receipt.executorInvalidInput)
            << " acquired_index=" << receipt.acquiredImage.index
            << " acquired_swapchain_generation=" << receipt.acquiredImage.swapchainGeneration
            << " acquired_image_generation=" << receipt.acquiredImage.imageGeneration
            << " acquire_semaphore_valid="
            << (receipt.acquiredImage.acquireSemaphore != VK_NULL_HANDLE ? "yes" : "no")
            << " render_finished_semaphore_valid="
            << (receipt.renderFinishedSemaphore != VK_NULL_HANDLE ? "yes" : "no")
            << " command_buffer_valid="
            << (receipt.commandBuffer != VK_NULL_HANDLE ? "yes" : "no")
            << " native_submit_attempted=" << (receipt.nativeSubmitAttempted ? "yes" : "no")
            << " native_submit_result=" << static_cast<int>(receipt.nativeSubmitResult)
            << " successor_requested=" << (receipt.successorRequested ? "yes" : "no") << '\n';
  return 1;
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
  uint32_t configureSerial{};
  int32_t width{640};
  int32_t height{360};
  bool configured{};
  bool configureAcked{};
  bool toplevelConfigured{};
  const char* failureStage{"wayland_connect"};

  bool Connect()
  {
    try
    {
      display = std::make_unique<wayland::display_t>();
    }
    catch (...)
    {
      return false;
    }
    failureStage = "registry";
    try
    {
      registry = display->get_registry();
      registry.on_global() = [&](uint32_t name, const std::string& interface, uint32_t version)
      {
        if (interface == wayland::compositor_t::interface_name)
          registry.bind(name, compositor, std::min(version, 4U));
        else if (interface == wayland::xdg_wm_base_t::interface_name)
          registry.bind(name, shell, std::min(version, 1U));
      };
      display->roundtrip();
    }
    catch (...)
    {
      return false;
    }
    if (!compositor)
    {
      failureStage = "compositor";
      return false;
    }
    if (!shell)
    {
      failureStage = "xdg_wm_base";
      return false;
    }
    failureStage = "wl_surface";
    try
    {
      shell.on_ping() = [&](uint32_t serial) { shell.pong(serial); };
      surface = compositor.create_surface();
    }
    catch (...)
    {
      return false;
    }
    if (!surface)
      return false;
    failureStage = "xdg_surface";
    try
    {
      xdgSurface = shell.get_xdg_surface(surface);
    }
    catch (...)
    {
      return false;
    }
    if (!xdgSurface)
      return false;
    failureStage = "xdg_toplevel";
    try
    {
      toplevel = xdgSurface.get_toplevel();
    }
    catch (...)
    {
      return false;
    }
    if (!xdgSurface || !toplevel)
      return false;
    failureStage = "configure_dispatch";
    xdgSurface.on_configure() = [&](uint32_t serial)
    {
      configureSerial = serial;
      configured = true;
      xdgSurface.ack_configure(serial);
      configureAcked = true;
    };
    toplevel.on_configure() = [&](int32_t newWidth, int32_t newHeight,
                                  const std::vector<wayland::xdg_toplevel_state>&)
    {
      toplevelConfigured = true;
      if (newWidth > 0 && newHeight > 0)
      {
        width = newWidth;
        height = newHeight;
      }
    };
    toplevel.set_app_id("kodi-vulkan-presentation-qualification");
    toplevel.set_title("Kodi Vulkan presentation qualification");
    toplevel.set_min_size(640, 360);
    failureStage = "initial_commit";
    try
    {
      surface.commit();
    }
    catch (...)
    {
      return false;
    }
    failureStage = "configure_dispatch";
    try
    {
      for (unsigned i = 0; i != MaxPolls && !configured; ++i)
        display->roundtrip();
    }
    catch (...)
    {
      return false;
    }
    if (!configured)
    {
      failureStage = "xdg_surface_configure";
      return false;
    }
    if (!toplevelConfigured)
    {
      failureStage = "xdg_toplevel_configure";
      return false;
    }
    if (configureSerial == 0)
    {
      failureStage = "configure_ack";
      return false;
    }
    if (!configureAcked)
    {
      failureStage = "configure_ack";
      return false;
    }
    failureStage = "configured_extent";
    return width > 0 && height > 0;
  }
};

PresentationGeometry Geometry(const VkExtent2D extent)
{
  PresentationGeometry geometry;
  geometry.configuredExtent.Set(extent.width, extent.height);
  geometry.logicalSurfaceExtent.Set(extent.width, extent.height);
  geometry.drawableExtent.Set(extent.width, extent.height);
  geometry.scale = 1.0;
  geometry.generation = PresentationGeneration{SurfaceGeneration};
  geometry.drawableGeneration = PresentationDrawableGeneration{DrawableGeneration};
  return geometry;
}

PresentationTargetIdentity LogicalIdentity()
{
  PresentationTargetIdentity identity;
  identity.surface = PresentationSurfaceIdentity{SurfaceGeneration};
  identity.drawable = PresentationDrawableGeneration{DrawableGeneration};
  identity.output = {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                     OutputColorTransfer::SDR, OutputColorRange::FULL,
                     OutputEncoding::SDR_BT709};
  identity.formatAlpha = {PresentationTargetComponentModel::RGB,
                          PresentationTargetPrecisionRequirement::UNKNOWN,
                          PresentationTargetAlphaRequirement::NOT_REQUIRED};
  return identity;
}
} // namespace

int Run()
{
  WaylandSession wayland;
  if (!wayland.Connect())
    return Blocked(wayland.failureStage, "unavailable");
  const VkExtent2D requestedExtent{static_cast<uint32_t>(wayland.width),
                                   static_cast<uint32_t>(wayland.height)};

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
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
      {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, foundation.instance->Get());
  if (!deviceResult.device)
    return Blocked("device", "creation");
  auto device = std::move(deviceResult.device);
  const auto identity = device->ExecutionContext();
  const auto geometry = Geometry(requestedExtent);
  const auto surfaceIdentity = PresentationSurfaceIdentity{SurfaceGeneration};
  const auto drawable = PresentationDrawableGeneration{DrawableGeneration};
  VulkanWaylandSurfaceOwner surface;
  VulkanWaylandSurfaceRequest surfaceRequest{
      foundation.instance->Get(), reinterpret_cast<wl_display*>(wayland.display->c_ptr()),
      reinterpret_cast<wl_surface*>(wayland.surface.c_ptr()), identity, surfaceIdentity};
  if (surface.Create(surfaceRequest) != VulkanWaylandSurfaceStatus::SUCCESS)
    return Blocked("surface", "owner_create");

  VkSurfaceCapabilitiesKHR capabilities{};
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device->PhysicalDevice(), surface.Surface(),
                                                &capabilities) != VK_SUCCESS)
    return Blocked("surface", "capabilities");
  VkExtent2D extent = requestedExtent;
  if (capabilities.currentExtent.width != UINT32_MAX)
    extent = capabilities.currentExtent;
  if (extent.width == 0 || extent.height == 0)
    return Blocked("surface", "drawable_extent_invalid");
  if (extent.width != requestedExtent.width || extent.height != requestedExtent.height)
    return Blocked("wayland_configure", "drawable_changed_after_configure");

  VulkanCompletionAuthority completion(device->Get(), device->QueueAuthority(), identity,
                                       {device->GraphicsFamily(), 0},
                                       device->TimelineSemaphoreMaxValueDifference());
  VulkanCommandPool commands(device->Get(), device->QueueAuthority(), identity,
                             {device->GraphicsFamily(), 0}, 16);
  if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
      commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
    return Blocked("device", "submission_objects");

  std::vector<VkSurfaceFormatKHR> formats;
  uint32_t formatCount{};
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(device->PhysicalDevice(), surface.Surface(),
                                           &formatCount, nullptr) != VK_SUCCESS ||
      formatCount == 0)
    return Blocked("swapchain", "formats");
  formats.resize(formatCount);
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(device->PhysicalDevice(), surface.Surface(),
                                           &formatCount, formats.data()) != VK_SUCCESS)
    return Blocked("swapchain", "format_query");

  VulkanOutputTransformContract realizationContract;
  realizationContract.inputTarget = {1, 0, 1, 1, 1, identity};
  realizationContract.inputExecutionContext = identity;
  realizationContract.inputExtent = extent;
  realizationContract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  realizationContract.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  realizationContract.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  realizationContract.inputReferenceWhiteIsSdr = true;
  realizationContract.inputPremultipliedAlpha = true;
  realizationContract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  realizationContract.primaries = OutputColorPrimaries::BT709;
  realizationContract.transfer = OutputColorTransfer::SDR;
  realizationContract.range = OutputColorRange::FULL;
  realizationContract.channelDepth = 8;
  realizationContract.encoding = OutputEncoding::SDR_BT709;
  realizationContract.outputWidth = extent.width;
  realizationContract.outputHeight = extent.height;
  realizationContract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  realizationContract.sdrReferenceWhiteNits = 203.0F;
  realizationContract.videoProvenance = KODI::VIDEO::VideoOutputContractGenerations{
      1, 1, 1, SurfaceGeneration, 1, 1, 1, identity.contextGeneration, 1, 1};
  VulkanWaylandSurfaceSnapshot surfaceSnapshot{SurfaceGeneration, capabilities, formats};
  const auto realization = ResolveVulkanWaylandOutputRealization(realizationContract,
                                                                  surfaceSnapshot);
  if (!realization.IsValid())
    return Blocked("w1b_realization", "format_selection");

  auto fixture = VulkanSdrOutputHostFixture::Create(
      *device, commands, completion, extent, 1, realization.realization->format);
  if (!fixture || !fixture->Publication().Current() ||
      fixture->Publication().Current()->view.extent.width != extent.width ||
      fixture->Publication().Current()->view.extent.height != extent.height ||
      fixture->Publication().Current()->view.format != realization.realization->format)
    return Blocked("o1b2_fixture", "extent_or_format");

  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest swapchainRequest{device->Get(), surface.Surface(), VK_NULL_HANDLE,
                                                 identity, SwapchainGeneration, SurfaceGeneration,
                                                 realization.realization->format,
                                                 VK_COLOR_SPACE_PASS_THROUGH_EXT, extent,
                                                 capabilities, device->GraphicsFamily(),
                                                 device->PresentFamily(), VK_PRESENT_MODE_FIFO_KHR,
                                                 {}, {}};
  if (swapchain.Create(swapchainRequest) != VulkanWaylandSwapchainStatus::SUCCESS)
    return Blocked("swapchain", "create");
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandPresentationTarget target;
  VulkanWaylandPresentationTargetIdentity nativeIdentity{
      surfaceIdentity, drawable, TargetGeneration, swapchain.Generation(), identity};
  if (target.Bind(std::make_shared<VulkanWaylandSurfaceOwner>(std::move(surface)),
                  std::move(swapchain), std::move(lifecycle), geometry,
                  nativeIdentity) !=
      VulkanWaylandPresentationTargetStatus::READY)
    return Blocked("target", "bind");

  const auto swapchainImageCount = static_cast<uint32_t>(target.Swapchain()->ImageCount());
  if (swapchainImageCount == 0)
    return Blocked("swapchain", "no_images");
  const auto maxPresentCycles = swapchainImageCount * 4;
  std::cout << "VULKAN_WAYLAND_PRESENTATION_SEQUENCE_CONFIG image_count="
            << swapchainImageCount << " min_image_count=" << capabilities.minImageCount
            << " present_mode=" << VK_PRESENT_MODE_FIFO_KHR
            << " max_present_cycles=" << maxPresentCycles << '\n';

  VulkanSdrWaylandPresentationCoordinator coordinator(
      target, commands, completion, device->QueueAuthority(),
      {device->PresentFamily(), 0}, identity);
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &fixture->Publication();
  request.targetIdentity = LogicalIdentity();
  request.targetGeneration = PresentationTargetGeneration{TargetGeneration};
  request.geometry = geometry;
  request.surfaceIdentity = surfaceIdentity;
  request.drawableGeneration = drawable;
  request.realization = *realization.realization;
  request.realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  request.realization.channelDepth = 8;
  request.realization.executionContext = identity;
  request.realization.generations.executionContextGeneration = identity.contextGeneration;
  request.executionContext = identity;
  request.realizationGeneration = 1;

  uint32_t presents{};
  uint32_t reacquisitions{};
  uint32_t imagesObserved{};
  std::vector<uint64_t> presentedImageGenerations(swapchainImageCount);
  std::vector<bool> presentedImages(swapchainImageCount);
  bool sameImageRetired{};
  for (uint32_t frame = 0; frame != maxPresentCycles; ++frame)
  {
    VulkanSdrWaylandPresentationReceipt receipt;
    bool entryComplete{};
    for (unsigned attempt = 0; attempt != MaxPolls; ++attempt)
    {
      receipt = coordinator.Present(request);
      if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
          receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
      {
        entryComplete = true;
        break;
      }
      if (receipt.result != VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
          receipt.result != VulkanSdrWaylandPresentationResult::PENDING)
        return BlockedReceipt(receipt);
      try
      {
        wayland.display->roundtrip();
      }
      catch (...)
      {
        return Blocked("present", "wayland_dispatch");
      }
      std::this_thread::yield();
    }
    if (!entryComplete)
      return BlockedReceipt(receipt);
    ++presents;
    const bool previousPresentedSameIndex = receipt.imageIndex < presentedImages.size() &&
                                            presentedImages[receipt.imageIndex];
    const bool retirementObserved = previousPresentedSameIndex &&
                                    receipt.imageGeneration ==
                                        presentedImageGenerations[receipt.imageIndex];
    if (retirementObserved)
    {
      ++reacquisitions;
      sameImageRetired = true;
    }
    if (receipt.imageIndex < presentedImages.size())
    {
      presentedImages[receipt.imageIndex] = true;
      presentedImageGenerations[receipt.imageIndex] = receipt.imageGeneration;
    }
    imagesObserved = std::max(imagesObserved, receipt.imageIndex + 1);
    std::cout << "VULKAN_WAYLAND_PRESENTATION_SEQUENCE frame=" << frame
              << " swapchain_generation=" << receipt.swapchainGeneration
              << " acquired_image_index=" << receipt.imageIndex
              << " acquired_image_generation=" << receipt.imageGeneration
              << " present_result=" << ResultName(receipt.result)
              << " application_completion="
              << (receipt.applicationCompletion.IsValid() ? "valid:" : "invalid:")
              << receipt.applicationCompletion.timelineValue
              << " previous_presented_same_index="
              << (previousPresentedSameIndex ? "yes" : "no")
              << " retirement_observed=" << (retirementObserved ? "yes" : "no") << '\n';
    bool complete{};
    for (unsigned poll = 0; poll != MaxPolls; ++poll)
    {
      const auto reconciled = coordinator.Reconcile();
      if (reconciled.result == VulkanSdrWaylandPresentationResult::PRESENTED)
      {
        complete = true;
        break;
      }
      if (reconciled.result != VulkanSdrWaylandPresentationResult::COMPLETION_PENDING)
        return BlockedReceipt(reconciled);
      try
      {
        wayland.display->roundtrip();
      }
      catch (...)
      {
        return Blocked("completion", "wayland_dispatch");
      }
      std::this_thread::yield();
    }
    if (!complete)
      return Blocked("completion", "pending_exhausted");
  }
  if (!sameImageRetired || reacquisitions == 0 || imagesObserved < 2)
    return Blocked("reacquire", "same_image_not_observed");
  if (!fixture->Publication().Retire())
    return Blocked("shutdown", "publication_retire");
  std::cout << "VULKAN_WAYLAND_PRESENTATION_HOST_PASS identity=226:128"
               " production_o1b2=yes presentation_entry=yes native_target=yes surface=yes"
               " swapchain=yes acquire=yes copy=yes application_completion=yes present=yes"
               " repeat=yes same_image_reacquire=yes present_retired=yes extent="
            << extent.width << 'x' << extent.height << " format=" << VK_FORMAT_B8G8R8A8_UNORM
            << " colorspace=" << VK_COLOR_SPACE_PASS_THROUGH_EXT
            << " present_mode=" << VK_PRESENT_MODE_FIFO_KHR
            << " swapchain_generation=" << nativeIdentity.swapchainGeneration
            << " images_observed=" << imagesObserved << " presents=" << presents
            << " reacquisitions=" << reacquisitions << '\n';
  return 0;
}

int main()
{
  try
  {
    return Run();
  }
  catch (const std::exception&)
  {
    return Blocked("wayland_configure", "display_or_protocol_exception");
  }
}

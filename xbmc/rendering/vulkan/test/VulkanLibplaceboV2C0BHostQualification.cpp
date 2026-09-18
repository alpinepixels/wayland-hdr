/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

namespace
{
using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

constexpr GraphicsPhysicalDeviceIdentity ExpectedIdentity =
    GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr uint32_t Size = 4;
constexpr unsigned int Iterations = 10;
constexpr unsigned int MaxCompletionPollIterations = 2000;

int Blocked(const char* stage, const char* status = "unknown")
{
  std::cerr << "V2C0D1_HOST_BLOCKED stage=" << stage << " status=" << status << '\n';
  return 1;
}

void Stage(const char* name)
{
  std::cout << "V2C0D1_STAGE " << name << '\n';
}

pl_frame MakeFrame(pl_tex texture)
{
  pl_frame frame{};
  frame.num_planes = 1;
  frame.planes[0].texture = texture;
  frame.planes[0].components = 4;
  frame.planes[0].component_mapping[0] = PL_CHANNEL_R;
  frame.planes[0].component_mapping[1] = PL_CHANNEL_G;
  frame.planes[0].component_mapping[2] = PL_CHANNEL_B;
  frame.planes[0].component_mapping[3] = PL_CHANNEL_A;
  frame.crop = {0, 0, static_cast<float>(Size), static_cast<float>(Size)};
  frame.repr = pl_color_repr_rgb;
  frame.color = pl_color_space_bt709;
  frame.color.transfer = PL_COLOR_TRC_LINEAR;
  return frame;
}
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return Blocked("wayland_connect", "display_unavailable");

  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), ExpectedIdentity);
  if (!foundation.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("foundation");
  }

  const auto& selected = *foundation.deviceSelection.selected;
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
    wl_display_disconnect(display);
    return Blocked("device");
  }
  auto& device = *deviceResult.device;
  const auto identity = device.ExecutionContext();
  auto backendResult = CreateVulkanLibplaceboBackend(device);
  if (!backendResult.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("libplacebo_import");
  }
  auto& backend = *backendResult.backend;
  const LibplaceboBackendSnapshot snapshot{
      backend.Gpu()->log,
      backend.Gpu(),
      identity,
      {true, true, true, PL_MAX_PLANES,
       (backend.Gpu()->import_caps.tex & PL_HANDLE_DMA_BUF) != 0, true},
      true,
      {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, identity.contextGeneration}};

  auto completion = std::make_unique<VulkanCompletionAuthority>(
      device.Get(), device.QueueAuthority(), identity, VulkanQueueCoordinate{device.GraphicsFamily(), 0},
      device.TimelineSemaphoreMaxValueDifference());
  if (completion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("completion");
  }
  auto* completionAuthority = completion.get();
  VulkanLibplaceboCompletionProvider completionProvider(
      backend.Gpu(), std::move(completion), identity, snapshot.executionDomain, 4);

  CVulkanLibplaceboRenderTargetProvider targetProvider(device);
  auto targetResult = targetProvider.Create(snapshot, {identity, Size, Size});
  if (targetResult.status != LibplaceboRenderTargetStatus::SUCCESS || !targetResult.target)
  {
    wl_display_disconnect(display);
    return Blocked("target");
  }
  auto& target = *targetResult.target;
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical)
  {
    wl_display_disconnect(display);
    return Blocked("target_physical");
  }
  Stage("target_ready");

  pl_fmt format = pl_find_fmt(backend.Gpu(), PL_FMT_UNORM, 4, 8, 8, PL_FMT_CAP_SAMPLEABLE);
  pl_tex_params sourceParams{};
  sourceParams.w = Size;
  sourceParams.h = Size;
  sourceParams.format = format;
  sourceParams.sampleable = true;
  sourceParams.host_writable = true;
  pl_tex source = format ? pl_tex_create(backend.Gpu(), &sourceParams) : nullptr;
  if (!source)
  {
    wl_display_disconnect(display);
    return Blocked("source_texture");
  }
  std::array<uint8_t, Size * Size * 4> pixels{};
  for (uint32_t i = 0; i != Size * Size; ++i)
  {
    pixels[i * 4 + 1] = 255;
    pixels[i * 4 + 3] = 255;
  }
  pl_tex_transfer_params upload{};
  upload.tex = source;
  upload.ptr = pixels.data();
  upload.row_pitch = Size * 4;
  if (!pl_tex_upload(backend.Gpu(), &upload))
  {
    pl_tex_destroy(backend.Gpu(), &source);
    wl_display_disconnect(display);
    return Blocked("source_upload");
  }

  LibplaceboImportedResourceBundle imported{
      PresentationResourceLease::Primary({0, 1}),
      identity,
      LibplaceboFrameImporterKind::SOFTWARE,
      {{0, Size, Size}},
      LibplaceboImportedResourceRetirementObligation::NONE};
  pl_plane plane{};
  plane.texture = source;
  plane.components = 4;
  plane.component_mapping[0] = PL_CHANNEL_R;
  plane.component_mapping[1] = PL_CHANNEL_G;
  plane.component_mapping[2] = PL_CHANNEL_B;
  plane.component_mapping[3] = PL_CHANNEL_A;
  imported.planes.emplace_back(LibplaceboImportedImageDescriptor{0, Size, Size}, plane, source);

  CVulkanLibplaceboRenderExecution execution(
      backend.Gpu(), *physical, *completionAuthority, device.QueueAuthority(),
      {device.GraphicsFamily(), 0},
      identity, target.Descriptor().identity.targetGeneration);
  if (!execution.Initialize())
  {
    pl_tex_destroy(backend.Gpu(), &source);
    wl_display_disconnect(display);
    return Blocked("execution");
  }
  CLibplaceboRenderCore core({}, execution.Api());
  if (!core.Initialize(snapshot))
  {
    pl_tex_destroy(backend.Gpu(), &source);
    wl_display_disconnect(display);
    return Blocked("render_core");
  }

  const auto presentation = VideoPictureIdentity{1, 1, 1};
  const auto resource = PresentationResourceLease::Primary({0, 1});
  const RendererWorkIdentity work{{0, 1}, resource, 1};
  const RenderTargetContentIdentity content{target.Descriptor().identity, work, 1};
  VideoColorRenderRequest color;
  color.identity = presentation;
  color.handle = {0, 1};
  color.rendererGeneration = 1;
  color.rendererExecutionGeneration = 1;
  color.displayGeneration = 1;
  color.settingsGeneration = 1;
  const pl_frame sourceFrame = MakeFrame(source);
  const pl_frame targetFrame = MakeFrame(physical->Texture());
  const pl_render_params params = pl_render_default_params;
  uint64_t previousMarker = 0;
  for (unsigned int iteration = 0; iteration != Iterations; ++iteration)
  {
    Stage("transaction_prepare");
    const LibplaceboRenderRequest authority{presentation,
                                            work,
                                            {&imported},
                                            target.Descriptor().identity,
                                            content,
                                            snapshot.executionDomain,
                                            &color,
                                            nullptr};
    const auto result = core.ExecuteRenderRequest(
        {authority, &sourceFrame, &targetFrame, &params,
         {identity, snapshot.executionDomain, LibplaceboExecutionLeaseStatus::ACCEPTED}});
    Stage("released_to_libplacebo");
    Stage("render_issued");
    std::cout << "V2C0D1_STAGE render_result success="
              << (result.status == LibplaceboOperationStatus::SUCCESS ? 1 : 0) << '\n';
    if (result.status != LibplaceboOperationStatus::SUCCESS)
      return Blocked("render", std::to_string(static_cast<int>(result.status)).c_str());
    Stage("flush_complete");
    if (execution.Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION)
      return Blocked("hold", "pending_ownership_not_observed");
    std::cout << "V2C0D1_STAGE hold_complete layout="
              << static_cast<int>(execution.Layout()) << '\n';
    if (execution.Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
      return Blocked("hold", "not_observed");
    if (!result.postRenderReceipt)
      return Blocked("receipt", "missing");
    Stage("receipt_created");
    const auto reservation = completionProvider.Reserve(
        RendererCompletionKey::Render(work), identity, snapshot.executionDomain);
    if (!reservation.IsAccepted())
      return Blocked("attach_after_issue", "reservation");
    Stage("attach_after_issue");
    const auto attach = completionProvider.AttachAfterIssue(reservation.reservation,
                                                             *result.postRenderReceipt);
    if (attach != RendererCompletionProviderStatus::SUCCESS)
      return Blocked("attach_after_issue", std::to_string(static_cast<int>(attach)).c_str());
    std::cout << "V2C0D1_STAGE marker_issued marker="
              << completionAuthority->LastAllocatedValue() << '\n';
    if (completionAuthority->LastAllocatedValue() <= previousMarker)
      return Blocked("marker", "not_monotonic");
    if (execution.Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION)
      return Blocked("ownership_completion", "not_pending");
    bool completed = false;
    for (unsigned int pollIteration = 0; pollIteration != MaxCompletionPollIterations;
         ++pollIteration)
    {
      const auto poll = completionProvider.Poll(identity, snapshot.executionDomain);
      if (poll.results.empty())
        return Blocked("completion", "no_result");

      const auto disposition = poll.results.front().disposition;
      if (disposition == RendererCompletionPollDisposition::COMPLETE)
      {
        completed = true;
        break;
      }
      if (disposition == RendererCompletionPollDisposition::PENDING)
      {
        std::this_thread::yield();
        continue;
      }
      return Blocked("completion", std::to_string(static_cast<int>(disposition)).c_str());
    }
    if (!completed)
      return Blocked("completion", "pending_exhausted");
    Stage("completion_complete");
    if (execution.Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD)
      return Blocked("target_completion_applied", "not_native_held");
    Stage("target_completion_applied");
    Stage("final_native_held");
    if (completionProvider.RemoveTerminal(reservation.reservation) !=
        RendererCompletionProviderStatus::SUCCESS)
    {
      pl_tex_destroy(backend.Gpu(), &source);
      wl_display_disconnect(display);
      return Blocked("completion", "remove_terminal");
    }
    previousMarker = completionAuthority->LastAllocatedValue();
  }

  const auto finalLayout = execution.Layout();
  const auto imageGeneration = physical->ImageGeneration();
  pl_tex_destroy(backend.Gpu(), &source);
  wl_display_disconnect(display);
  std::cout << "V2C0D1_HOST_PASS iterations=" << Iterations
            << " image_generation=" << imageGeneration
            << " final_layout=" << static_cast<int>(finalLayout)
            << " native_held=yes markers_monotonic=yes markers_per_iteration=1\n";
  return 0;
}

#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanOffscreenTarget.h"
#include "rendering/vulkan/VulkanOwnedImage.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <libplacebo/vulkan.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr uint32_t Size = 4;

bool Poll(VulkanCompletionAuthority& completion, const VulkanCompletionToken& token)
{
  for (unsigned int i = 0; i != 2000; ++i)
  {
    const auto status = completion.Poll(token);
    if (status == VulkanCompletionPollStatus::COMPLETE)
      return true;
    if (status != VulkanCompletionPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

bool Poll(VulkanCommandPool& pool, const VulkanCommandRecording& recording,
          const GraphicsExecutionContextIdentity& identity)
{
  for (unsigned int i = 0; i != 2000; ++i)
  {
    const auto status = pool.Poll(recording, identity);
    if (status == VulkanCommandPollStatus::COMPLETE)
      return true;
    if (status != VulkanCommandPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

uint32_t FindMemory(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags wanted)
{
  VkPhysicalDeviceMemoryProperties properties{};
  vkGetPhysicalDeviceMemoryProperties(physical, &properties);
  for (uint32_t i = 0; i != properties.memoryTypeCount; ++i)
  {
    if ((bits & (1U << i)) &&
        (properties.memoryTypes[i].propertyFlags & wanted) == wanted)
      return i;
  }
  return VK_MAX_MEMORY_TYPES;
}

uint16_t ReadU16(const uint8_t* data)
{
  uint16_t value{};
  std::memcpy(&value, data, sizeof(value));
  return value;
}

float Half(uint16_t value)
{
  const uint32_t sign = (value & 0x8000U) << 16U;
  const uint32_t exponent = (value >> 10U) & 0x1fU;
  const uint32_t fraction = value & 0x3ffU;
  uint32_t bits{};
  if (exponent == 0)
  {
    if (fraction == 0)
      bits = sign;
    else
    {
      uint32_t mantissa = fraction;
      uint32_t e = 127U - 14U;
      while ((mantissa & 0x400U) == 0)
      {
        mantissa <<= 1U;
        --e;
      }
      bits = sign | (e << 23U) | ((mantissa & 0x3ffU) << 13U);
    }
  }
  else if (exponent == 31)
    bits = sign | 0x7f800000U | (fraction << 13U);
  else
    bits = sign | ((exponent + 112U) << 23U) | (fraction << 13U);
  float result{};
  std::memcpy(&result, &bits, sizeof(result));
  return result;
}

bool NativeCopy(VkDevice device, VulkanQueueAuthority& authority, VulkanCommandPool& pool,
                const GraphicsExecutionContextIdentity& identity, VkImage image,
                VkImageLayout oldLayout, VkBuffer buffer, VkSemaphore waitSemaphore,
                VulkanQueueCoordinate queueCoordinate)
{
  VulkanCommandRecording recording;
  if (pool.Begin(recording, identity) != VulkanCommandBeginStatus::SUCCESS)
    return false;
  VkImageMemoryBarrier2 barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
  barrier.oldLayout = oldLayout;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo dependency{};
  dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(recording.commandBuffer, &dependency);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {Size, Size, 1};
  vkCmdCopyImageToBuffer(recording.commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         buffer, 1, &region);
  if (pool.End(recording, identity) != VulkanCommandEndStatus::SUCCESS)
    return false;

  const auto queue = authority.Queue(queueCoordinate);
  if (!queue)
    return false;
  auto lock = authority.Acquire(queueCoordinate);
  if (!lock)
    return false;
  VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

  // pl_vulkan_hold_ex() signals this timeline semaphore at value 1.
  // A legacy VkSubmitInfo wait must carry the corresponding timeline value.
  const uint64_t waitValue = 1;
  VkTimelineSemaphoreSubmitInfo timeline{};
  timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timeline.waitSemaphoreValueCount = 1;
  timeline.pWaitSemaphoreValues = &waitValue;

  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.pNext = &timeline;
  submit.waitSemaphoreCount = 1;
  submit.pWaitSemaphores = &waitSemaphore;
  submit.pWaitDstStageMask = &waitStage;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &recording.commandBuffer;
  return vkQueueSubmit(*queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS;
}
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
  {
    std::cerr << "Q0T_LIBPLACEBO_TARGET_BLOCKED wayland\n";
    return 1;
  }
  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
  if (!foundation.Succeeded())
  {
    std::cerr << "Q0T_LIBPLACEBO_TARGET_BLOCKED foundation\n";
    wl_display_disconnect(display);
    return 1;
  }
  const auto& selected = *foundation.deviceSelection.selected;
  auto deviceResult = CreateVulkanDevice(
      {vkGetPhysicalDeviceQueueFamilyProperties,
       vkGetPhysicalDeviceWaylandPresentationSupportKHR,
       SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
       vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2, vkCreateDevice,
       vkDestroyDevice, vkGetDeviceQueue},
      selected, display, {GraphicsBackendType::VULKAN, Expected, 0}, foundation.instance->Get());
  if (!deviceResult.device)
  {
    std::cerr << "Q0T_LIBPLACEBO_TARGET_BLOCKED device\n";
    wl_display_disconnect(display);
    return 1;
  }
  auto& device = *deviceResult.device;
  const auto identity = device.ExecutionContext();
  auto backend = CreateVulkanLibplaceboBackend(device);
  VulkanCompletionAuthority completion(device.Get(), device.QueueAuthority(), identity,
                                       {device.GraphicsFamily(), 0},
                                       device.TimelineSemaphoreMaxValueDifference());
  VulkanCommandPool pool(device.Get(), device.QueueAuthority(), identity,
                         {device.GraphicsFamily(), 0}, 4);
  if (!backend.Succeeded() || completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
      pool.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  {
    std::cerr << "Q0T_LIBPLACEBO_TARGET_BLOCKED substrate\n";
    wl_display_disconnect(display);
    return 1;
  }

  const auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  auto image = CreateVulkanOwnedImage(
      {}, selected.handle, device.Get(), {identity, VK_FORMAT_R16G16B16A16_SFLOAT, {Size, Size}, usage});
  if (!image.image)
  {
    std::cerr << "Q0T_TRANSFER_READBACK_BLOCKED image\n";
    wl_display_disconnect(display);
    return 1;
  }
  auto targetOwner = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), pool, completion,
                                                              identity);
  VulkanOffscreenTransaction transition;
  if (targetOwner->BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, transition) !=
          VulkanOffscreenTransitionStatus::SUCCESS ||
      !([&] {
        for (unsigned int i = 0; i != 2000; ++i)
        {
          const auto status = targetOwner->Poll(transition);
          if (status == VulkanOffscreenPollStatus::COMPLETE)
            return true;
          if (status != VulkanOffscreenPollStatus::PENDING)
            return false;
          std::this_thread::yield();
        }
        return false;
      }()))
  {
    std::cerr << "Q0T_TRANSFER_READBACK_BLOCKED initial_layout\n";
    wl_display_disconnect(display);
    return 1;
  }
  VulkanCommandRecording clearRecording;
  const auto clearBegin = pool.Begin(clearRecording, identity);
  if (clearBegin != VulkanCommandBeginStatus::SUCCESS)
  {
    std::cerr << "Q0T_DIAG clear_begin status=" << static_cast<int>(clearBegin) << '\n';
    return 1;
  }
  VkClearColorValue sentinel{{1.0F, 0.0F, 1.0F, 1.0F}};
  VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(clearRecording.commandBuffer, targetOwner->Image()->Image(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &sentinel, 1, &range);
  const auto clearEnd = pool.End(clearRecording, identity);
  if (clearEnd != VulkanCommandEndStatus::SUCCESS)
  {
    std::cerr << "Q0T_DIAG clear_end status=" << static_cast<int>(clearEnd) << '\n';
    return 1;
  }

  const auto clearSubmit = pool.Submit(clearRecording, identity, completion);
  if (clearSubmit != VulkanCommandSubmitStatus::SUCCESS)
  {
    std::cerr << "Q0T_DIAG clear_submit status=" << static_cast<int>(clearSubmit) << '\n';
    return 1;
  }

  if (!Poll(pool, clearRecording, identity))
  {
    std::cerr << "Q0T_DIAG clear_poll\n";
    return 1;
  }

  std::cerr << "Q0T_STAGE sentinel_clear_complete\n";

  pl_vulkan_wrap_params wrapParams{};
  wrapParams.image = targetOwner->Image()->Image();
  wrapParams.width = Size;
  wrapParams.height = Size;
  wrapParams.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  wrapParams.usage = usage;
  pl_tex target = pl_vulkan_wrap(backend.backend->Gpu(), &wrapParams);
  pl_fmt format =
      pl_find_fmt(backend.backend->Gpu(), PL_FMT_FLOAT, 4, 32, 32,
                  PL_FMT_CAP_SAMPLEABLE);
  pl_tex_params sourceParams{};
  sourceParams.w = Size;
  sourceParams.h = Size;
  sourceParams.format = format;
  sourceParams.sampleable = true;
  sourceParams.host_writable = true;
  pl_tex source = format ? pl_tex_create(backend.backend->Gpu(), &sourceParams) : nullptr;
  if (!target || !source)
  {
    std::cerr << "Q0T_DIAG wrap_or_source_create target=" << (target ? 1 : 0)
              << " source=" << (source ? 1 : 0) << '\n';
    return 1;
  }

  std::cerr << "Q0T_STAGE wrap_and_source_created"
            << " target_renderable=" << target->params.renderable
            << " target_sampleable=" << target->params.sampleable
            << " source_sampleable=" << source->params.sampleable
            << " source_host_writable=" << source->params.host_writable
            << '\n';
  std::vector<float> green(Size * Size * 4);
  for (unsigned int i = 0; i != Size * Size; ++i)
  {
    green[i * 4 + 0] = 0.0F;
    green[i * 4 + 1] = 1.0F;
    green[i * 4 + 2] = 0.0F;
    green[i * 4 + 3] = 1.0F;
  }
  pl_tex_transfer_params upload{};
  upload.tex = source;
  upload.ptr = green.data();
  upload.row_pitch = Size * 4 * sizeof(float);
  if (!pl_tex_upload(backend.backend->Gpu(), &upload))
  {
    std::cerr << "Q0T_DIAG source_upload\n";
    return 1;
  }

  std::cerr << "Q0T_STAGE source_upload_complete\n";
  pl_vulkan_release_params release{};
  release.tex = target;
  release.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  release.qf = VK_QUEUE_FAMILY_IGNORED;
  pl_vulkan_release_ex(backend.backend->Gpu(), &release);
  pl_renderer renderer = pl_renderer_create(backend.backend->Gpu()->log, backend.backend->Gpu());
  pl_frame input{};
  input.num_planes = 1;
  input.planes[0].texture = source;
  input.planes[0].components = 4;
  input.planes[0].component_mapping[0] = PL_CHANNEL_R;
  input.planes[0].component_mapping[1] = PL_CHANNEL_G;
  input.planes[0].component_mapping[2] = PL_CHANNEL_B;
  input.planes[0].component_mapping[3] = PL_CHANNEL_A;
  input.crop = {0, 0, static_cast<float>(Size), static_cast<float>(Size)};
  input.color = pl_color_space_bt709;
  input.color.transfer = PL_COLOR_TRC_LINEAR;
  pl_frame output{};
  output.num_planes = 1;
  output.planes[0].texture = target;
  output.planes[0].components = 4;
  output.planes[0].component_mapping[0] = PL_CHANNEL_R;
  output.planes[0].component_mapping[1] = PL_CHANNEL_G;
  output.planes[0].component_mapping[2] = PL_CHANNEL_B;
  output.planes[0].component_mapping[3] = PL_CHANNEL_A;
  output.crop = input.crop;
  output.color = input.color;
  const bool rendered = renderer && pl_render_image(renderer, &input, &output, &pl_render_default_params);
  pl_gpu_flush(backend.backend->Gpu());
  VkImageLayout postLayout{};
  pl_vulkan_sem_params semaphoreParams{};
  semaphoreParams.type = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphore handoff = pl_vulkan_sem_create(backend.backend->Gpu(), &semaphoreParams);
  pl_vulkan_hold_params hold{};
  hold.tex = target;
  hold.out_layout = &postLayout;
  hold.qf = VK_QUEUE_FAMILY_IGNORED;
  hold.semaphore = {handoff, 1};
  if (!rendered)
  {
    const auto errors = renderer ? pl_renderer_get_errors(renderer) : pl_render_errors{};
    std::cerr << "Q0T_DIAG pl_render_image errors="
              << static_cast<unsigned int>(errors.errors) << '\n';
    return 1;
  }

  if (!handoff)
  {
    std::cerr << "Q0T_DIAG handoff_semaphore_create\n";
    return 1;
  }

  if (!pl_vulkan_hold_ex(backend.backend->Gpu(), &hold))
  {
    std::cerr << "Q0T_DIAG pl_vulkan_hold_ex\n";
    return 1;
  }

  std::cerr << "Q0T_STAGE libplacebo_handoff post_layout="
            << static_cast<int>(postLayout) << '\n';

  VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bufferInfo.size = Size * Size * 4 * sizeof(uint16_t);
  bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer buffer{};
  VkDeviceMemory memory{};
  const VkResult createBufferResult =
      vkCreateBuffer(device.Get(), &bufferInfo, nullptr, &buffer);
  if (createBufferResult != VK_SUCCESS)
  {
    std::cerr << "Q0T_DIAG buffer_create result=" << createBufferResult << '\n';
    return 1;
  }
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(device.Get(), buffer, &requirements);
  const uint32_t memoryType = FindMemory(selected.handle, requirements.memoryTypeBits,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memoryType;
  if (memoryType == VK_MAX_MEMORY_TYPES)
  {
    std::cerr << "Q0T_DIAG memory_type\n";
    return 1;
  }

  const VkResult allocateResult =
      vkAllocateMemory(device.Get(), &allocation, nullptr, &memory);
  if (allocateResult != VK_SUCCESS)
  {
    std::cerr << "Q0T_DIAG memory_allocate result=" << allocateResult << '\n';
    return 1;
  }

  const VkResult bindResult = vkBindBufferMemory(device.Get(), buffer, memory, 0);
  if (bindResult != VK_SUCCESS)
  {
    std::cerr << "Q0T_DIAG memory_bind result=" << bindResult << '\n';
    return 1;
  }

  if (!NativeCopy(device.Get(), device.QueueAuthority(), pool, identity,
                  targetOwner->Image()->Image(), postLayout, buffer, handoff,
                  {device.GraphicsFamily(), 0}))
  {
    std::cerr << "Q0T_DIAG native_copy_submit\n";
    return 1;
  }

  std::cerr << "Q0T_STAGE native_copy_submitted\n";
  VulkanCompletionToken token;
  const auto markerStatus = completion.IssueMarker(token);
  if (markerStatus != VulkanCompletionIssueStatus::SUCCESS)
  {
    std::cerr << "Q0T_DIAG copy_marker_issue status="
              << static_cast<int>(markerStatus) << '\n';
    return 1;
  }

  if (!Poll(completion, token))
  {
    std::cerr << "Q0T_DIAG copy_marker_poll\n";
    return 1;
  }

  std::cerr << "Q0T_STAGE copy_complete\n";
  void* mapped{};
  bool read = vkMapMemory(device.Get(), memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS;
  if (read)
  {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(selected.handle, &properties);
    const bool coherent = (properties.memoryTypes[memoryType].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    if (!coherent)
    {
      VkMappedMemoryRange rangeInfo{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
      rangeInfo.memory = memory;
      rangeInfo.size = VK_WHOLE_SIZE;
      read = vkInvalidateMappedMemoryRanges(device.Get(), 1, &rangeInfo) == VK_SUCCESS;
    }
  }
  bool pixels = read;
  if (read)
  {
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    for (unsigned int i = 0; i != Size * Size; ++i)
      pixels &= Half(ReadU16(bytes + i * 8 + 0)) < 0.05F && Half(ReadU16(bytes + i * 8 + 2)) > 0.95F &&
                Half(ReadU16(bytes + i * 8 + 4)) < 0.05F && Half(ReadU16(bytes + i * 8 + 6)) > 0.95F;
  }
  if (mapped)
    vkUnmapMemory(device.Get(), memory);
  if (handoff)
    pl_vulkan_sem_destroy(backend.backend->Gpu(), &handoff);
  if (renderer)
    pl_renderer_destroy(&renderer);
  pl_tex_destroy(backend.backend->Gpu(), &source);
  pl_tex_destroy(backend.backend->Gpu(), &target);
  vkFreeMemory(device.Get(), memory, nullptr);
  vkDestroyBuffer(device.Get(), buffer, nullptr);
  wl_display_disconnect(display);
  std::cout << (pixels ? "Q0T_PASS" : "Q0T_PIXEL_PROOF_FAILED") << " iterations=1 post_layout="
            << static_cast<int>(postLayout) << " sentinel_replaced=" << (pixels ? "yes" : "no") << '\n';
  return pixels ? 0 : 1;
}

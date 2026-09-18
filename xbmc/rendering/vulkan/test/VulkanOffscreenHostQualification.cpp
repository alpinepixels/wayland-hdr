#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanOffscreenDraw.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr uint32_t Width = 64;
constexpr uint32_t Height = 64;
constexpr unsigned int MaxPolls = 2000;

bool PollTarget(VulkanOffscreenTarget& target, const VulkanOffscreenTransaction& transaction)
{
  for (unsigned int i = 0; i != MaxPolls; ++i)
  {
    const auto status = target.Poll(transaction);
    if (status == VulkanOffscreenPollStatus::COMPLETE)
      return true;
    if (status != VulkanOffscreenPollStatus::PENDING)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

bool PollCommand(VulkanCommandPool& pool, const VulkanCommandRecording& recording,
                 const GraphicsExecutionContextIdentity& identity)
{
  for (unsigned int i = 0; i != MaxPolls; ++i)
  {
    const auto status = pool.Poll(recording, identity);
    if (status == VulkanCommandPollStatus::COMPLETE)
      return true;
    if (status != VulkanCommandPollStatus::PENDING)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

bool Transition(VulkanOffscreenTarget& target, VkImageLayout layout)
{
  VulkanOffscreenTransaction transaction;
  return target.BeginTransition(layout, transaction) == VulkanOffscreenTransitionStatus::SUCCESS &&
         PollTarget(target, transaction) && target.State() == VulkanOffscreenTargetState::READY &&
         target.Image()->Layout() == layout;
}

bool Readback(VkPhysicalDevice physical, VkDevice device, VulkanCommandPool& pool,
              VulkanCompletionAuthority& completion, const GraphicsExecutionContextIdentity& identity,
              VkImage image, std::vector<uint8_t>& pixels, uint32_t& memoryType,
              bool& coherent)
{
  VkBufferCreateInfo bufferInfo{};
  bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufferInfo.size = Width * Height * 4;
  bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer buffer{};
  if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(device, buffer, &requirements);
  VkPhysicalDeviceMemoryProperties properties{};
  vkGetPhysicalDeviceMemoryProperties(physical, &properties);
  memoryType = VK_MAX_MEMORY_TYPES;
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((requirements.memoryTypeBits & (1U << i)) &&
        (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
    { memoryType = i; break; }
  }
  if (memoryType == VK_MAX_MEMORY_TYPES)
  { vkDestroyBuffer(device, buffer, nullptr); return false; }
  coherent = (properties.memoryTypes[memoryType].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memoryType;
  VkDeviceMemory memory{};
  if (vkAllocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS ||
      vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS)
  { if (memory) vkFreeMemory(device, memory, nullptr); vkDestroyBuffer(device, buffer, nullptr); return false; }

  VulkanCommandRecording recording;
  bool ok = pool.Begin(recording, identity) == VulkanCommandBeginStatus::SUCCESS;
  if (ok)
  {
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {Width, Height, 1};
    vkCmdCopyImageToBuffer(recording.commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           buffer, 1, &region);
    ok = pool.End(recording, identity) == VulkanCommandEndStatus::SUCCESS;
  }
  if (ok)
    ok = pool.Submit(recording, identity, completion) == VulkanCommandSubmitStatus::SUCCESS;
  if (ok)
    ok = PollCommand(pool, recording, identity);
  if (ok)
  {
    void* mapped{};
    ok = vkMapMemory(device, memory, 0, allocation.allocationSize, 0, &mapped) == VK_SUCCESS;
    if (ok && !coherent)
    {
      VkMappedMemoryRange range{};
      range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.memory = memory;
      range.size = VK_WHOLE_SIZE;
      ok = vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS;
    }
    if (ok)
    {
      const auto* bytes = static_cast<const uint8_t*>(mapped);
      pixels.assign(bytes, bytes + Width * Height * 4);
    }
    if (mapped) vkUnmapMemory(device, memory);
  }
  vkFreeMemory(device, memory, nullptr);
  vkDestroyBuffer(device, buffer, nullptr);
  return ok;
}
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
  { std::cerr << "VKG3D_HOST_CONSTRUCTION_BLOCKED\n"; return 1; }
  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
  if (!foundation.Succeeded())
  { wl_display_disconnect(display); std::cerr << "VKG3D_HOST_IDENTITY_MISMATCH\n"; return 1; }
  const auto& selected = *foundation.deviceSelection.selected;
  VulkanDeviceNativeApi api{vkGetPhysicalDeviceQueueFamilyProperties,
                            vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                            SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
                            vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                            vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(api, selected, display,
                                         {GraphicsBackendType::VULKAN, Expected, 0},
                                         foundation.instance->Get());
  if (!deviceResult.device)
  { wl_display_disconnect(display); std::cerr << "VKG3D_HOST_CONSTRUCTION_BLOCKED\n"; return 1; }
  auto& device = *deviceResult.device;
  const auto identity = device.ExecutionContext();
  VulkanCompletionAuthority completion(device.Get(), device.QueueAuthority(), identity,
                                       {device.GraphicsFamily(), 0},
                                       device.TimelineSemaphoreMaxValueDifference());
  VulkanCommandPool pool(device.Get(), device.QueueAuthority(), identity,
                         {device.GraphicsFamily(), 0}, 8);
  if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
      pool.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  { wl_display_disconnect(display); std::cerr << "VKG3D_HOST_CONSTRUCTION_BLOCKED\n"; return 1; }
  auto image = CreateVulkanOwnedImage({}, selected.handle, device.Get(),
                                      {identity, VK_FORMAT_R8G8B8A8_UNORM, {Width, Height},
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                           VK_IMAGE_USAGE_SAMPLED_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
  if (!image.image)
  { wl_display_disconnect(display); std::cerr << "VKG3D_TARGET_CREATION_FAILED\n"; return 1; }
  auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), pool, completion, identity);
  if (!Transition(*target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  { wl_display_disconnect(display); std::cerr << "VKG3D_INITIAL_TRANSITION_FAILED\n"; return 1; }
  VulkanGraphicsPipelineRequest request{identity, VK_FORMAT_R8G8B8A8_UNORM,
                                       QualificationVertexShaderWords, QualificationFragmentShaderWords};
  auto pipeline = CreateVulkanGraphicsPipeline(device, request);
  if (!pipeline.pipeline)
  { wl_display_disconnect(display); std::cerr << "VKG3D_PIPELINE_CREATION_FAILED\n"; return 1; }
  VulkanOffscreenDraw draw(std::move(target), std::move(pipeline.pipeline), pool, completion, identity);
  VulkanOffscreenDrawTransaction transaction;
  if (draw.Draw(transaction) != VulkanOffscreenDrawStatus::SUCCESS)
  { wl_display_disconnect(display); std::cerr << "VKG3D_DRAW_FAILED\n"; return 1; }
  for (unsigned int i = 0; i != MaxPolls && draw.State() == VulkanOffscreenDrawState::DRAW_PENDING; ++i)
  {
    if (draw.Poll(transaction) == VulkanOffscreenDrawPollStatus::CONTAINED)
    {
      wl_display_disconnect(display);
      std::cerr << "VKG3D_DRAW_COMPLETION_FAILED\n";
      return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (draw.State() != VulkanOffscreenDrawState::READY)
  { wl_display_disconnect(display); std::cerr << "VKG3D_DRAW_COMPLETION_FAILED\n"; return 1; }
  auto completed = draw.TakeCompletedTarget();
  if (!completed || !completed->IsValid())
  { wl_display_disconnect(display); std::cerr << "VKG3D_OWNERSHIP_CONTRADICTION\n"; return 1; }
  auto completedTarget = std::move(completed->target);
  if (!Transition(*completedTarget, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  { wl_display_disconnect(display); std::cerr << "VKG3D_TRANSFER_TRANSITION_FAILED\n"; return 1; }
  std::vector<uint8_t> pixels;
  uint32_t memoryType{}; bool coherent{};
  if (!Readback(selected.handle, device.Get(), pool, completion, identity,
                completedTarget->Image()->Image(), pixels, memoryType, coherent))
  { wl_display_disconnect(display); std::cerr << "VKG3D_COPY_OR_READBACK_FAILED\n"; return 1; }
  if (!Transition(*completedTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  { wl_display_disconnect(display); std::cerr << "VKG3D_RESTORE_TRANSITION_FAILED\n"; return 1; }
  size_t green{}, clear{}, other{};
  for (size_t i = 0; i < pixels.size(); i += 4)
  {
    const auto r = pixels[i], g = pixels[i + 1], b = pixels[i + 2], a = pixels[i + 3];
    if (r == 0 && g == 255 && b == 0 && a == 255) ++green;
    else if (r >= 4 && r <= 6 && g >= 4 && g <= 6 && b >= 4 && b <= 6 && a == 255) ++clear;
    else ++other;
  }
  const size_t centre = (Height / 2 * Width + Width / 2) * 4;
  const bool pass = pixels.size() == Width * Height * 4 && pixels[centre] == 0 &&
                    pixels[centre + 1] == 255 && pixels[centre + 2] == 0 && pixels[centre + 3] == 255 &&
                    green > 0 && clear > 0;
  std::cout << "VKG3D HOST QUALIFICATION\nphysical identity: 226:128\n"
            << "extent: 64x64\nmemory type: " << memoryType << " coherent: "
            << (coherent ? "yes" : "no") << "\ncentre: [" << unsigned(pixels[centre]) << ','
            << unsigned(pixels[centre + 1]) << ',' << unsigned(pixels[centre + 2]) << ','
            << unsigned(pixels[centre + 3]) << "]\ngreen-like: " << green
            << " clear-like: " << clear << " other: " << other << "\n"
            << (pass ? "VKG3D_PASS\n" : "VKG3D_PIXEL_MISMATCH\n");
  wl_display_disconnect(display);
  return pass ? 0 : 1;
}

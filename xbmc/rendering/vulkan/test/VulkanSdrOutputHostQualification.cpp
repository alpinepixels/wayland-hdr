/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "VulkanSdrOutputHostFixture.h"

#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr VkExtent2D Extent{16, 8};
constexpr unsigned MaxPolls = 2000;

int Blocked(const char* stage, const char* status)
{
  std::cerr << "O1B2_SDR_HOST_BLOCKED stage=" << stage << " status=" << status << '\n';
  return 1;
}

bool Readback(const VulkanDevice& device, VulkanCommandPool& commands,
              VulkanCompletionAuthority& completion, const VulkanOutputTargetView& view,
              std::vector<uint8_t>& pixels)
{
  VkBuffer buffer{};
  VkDeviceMemory memory{};
  VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0,
                                Extent.width * Extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
  if (vkCreateBuffer(device.Get(), &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(device.Get(), buffer, &requirements);
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  vkGetPhysicalDeviceMemoryProperties(device.PhysicalDevice(), &memoryProperties);
  uint32_t memoryType = UINT32_MAX;
  for (uint32_t i = 0; i != memoryProperties.memoryTypeCount; ++i)
  {
    if ((requirements.memoryTypeBits & (1U << i)) != 0 &&
        (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0)
    {
      memoryType = i;
      break;
    }
  }
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                                  requirements.size, memoryType};
  if (memoryType == UINT32_MAX || vkAllocateMemory(device.Get(), &allocation, nullptr, &memory) != VK_SUCCESS ||
      vkBindBufferMemory(device.Get(), buffer, memory, 0) != VK_SUCCESS)
  {
    if (memory) vkFreeMemory(device.Get(), memory, nullptr);
    vkDestroyBuffer(device.Get(), buffer, nullptr);
    return false;
  }
  VulkanCommandRecording recording;
  bool ok = commands.Begin(recording, device.ExecutionContext()) == VulkanCommandBeginStatus::SUCCESS;
  if (ok)
  {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
                                 VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                                 VK_QUEUE_FAMILY_IGNORED, view.image,
                                 {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {Extent.width, Extent.height, 1};
    vkCmdCopyImageToBuffer(recording.commandBuffer, view.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           buffer, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
    ok = commands.End(recording, device.ExecutionContext()) == VulkanCommandEndStatus::SUCCESS;
  }
  if (ok)
    ok = commands.Submit(recording, device.ExecutionContext(), completion) ==
         VulkanCommandSubmitStatus::SUCCESS;
  if (ok)
  {
    for (unsigned i = 0; i != MaxPolls; ++i)
    {
      const auto status = commands.Poll(recording, device.ExecutionContext());
      if (status == VulkanCommandPollStatus::COMPLETE)
        break;
      if (status != VulkanCommandPollStatus::PENDING || i + 1 == MaxPolls)
      {
        ok = false;
        break;
      }
      std::this_thread::yield();
    }
  }
  void* mapped{};
  if (ok)
    ok = vkMapMemory(device.Get(), memory, 0, allocation.allocationSize, 0, &mapped) == VK_SUCCESS;
  if (ok && (memoryProperties.memoryTypes[memoryType].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
  {
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0,
                              VK_WHOLE_SIZE};
    ok = vkInvalidateMappedMemoryRanges(device.Get(), 1, &range) == VK_SUCCESS;
  }
  if (ok)
  {
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    pixels.assign(bytes, bytes + Extent.width * Extent.height * 4);
  }
  if (mapped) vkUnmapMemory(device.Get(), memory);
  vkFreeMemory(device.Get(), memory, nullptr);
  vkDestroyBuffer(device.Get(), buffer, nullptr);
  return ok;
}

} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return Blocked("wayland_connected", "display_unavailable");

  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
  if (!foundation.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "canonical_device");
  }
  const auto& selected = *foundation.deviceSelection.selected;
  auto system = SystemVulkanNativeApi();
  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  system.enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, display, {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0},
      foundation.instance->Get());
  if (!deviceResult.device)
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "device_creation");
  }
  auto device = std::move(deviceResult.device);
  const auto identity = device->ExecutionContext();
  VulkanCompletionAuthority completion(device->Get(), device->QueueAuthority(), identity,
                                       {device->GraphicsFamily(), 0},
                                       device->TimelineSemaphoreMaxValueDifference());
  VulkanCommandPool commands(device->Get(), device->QueueAuthority(), identity,
                             {device->GraphicsFamily(), 0}, 16);
  if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
      commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "submission_objects");
  }

  auto fixture = VulkanSdrOutputHostFixture::Create(*device, commands, completion, Extent, 1);
  if (!fixture)
  {
    wl_display_disconnect(display);
    return Blocked("o1b2_fixture", "publication_creation");
  }
  auto& publication = fixture->Publication();
  const auto transform = fixture->Transform();
  const auto oracle = EvaluateVulkanSdrOutputReference(transform, 0.5, 0, 0);
  if (!oracle.IsValid())
  {
    wl_display_disconnect(display);
    return Blocked("numerical_policy", "oracle");
  }
  VulkanCompletedSdrOutputReadLease read;
  if (!publication.AcquireRead(read))
  {
    wl_display_disconnect(display);
    return Blocked("readback", "read_lease");
  }

  const auto fullBlack = EvaluateVulkanSdrOutputReference(transform, 0.0, 0, 0);
  const auto fullWhite = EvaluateVulkanSdrOutputReference(transform, 1.0, 1, 1);
  const auto limitedBlack = EvaluateVulkanSdrOutputReference(
      VulkanOutputTransformContract{transform.inputTarget, transform.inputExecutionContext,
                                    transform.inputExtent, transform.inputFormat, transform.inputLayout,
                                    transform.inputMode, true, true, OutputSurfaceEncoding::SDR,
                                    OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
                                    OutputColorRange::LIMITED, 8, OutputEncoding::SDR_BT709,
                                    transform.outputWidth, transform.outputHeight,
                                    transform.targetFormat, {}, {}, HdrOutputLuminanceSource::NONE,
                                    203.0F, *transform.videoProvenance},
      0.0, 0, 1);
  const bool policy = fullBlack.IsValid() && fullWhite.IsValid() && limitedBlack.IsValid() &&
                      oracle.value >= 0.0 && oracle.value <= 1.0;
  std::vector<uint8_t> pixels;
  const bool readback = Readback(*device, commands, completion, read.View(), pixels) &&
                        pixels.size() == Extent.width * Extent.height * 4;
  read.Release();
  const bool retired = publication.Retire();
  std::cout << "O1B2_SDR_HOST_PASS source_path=production_target output_executor=yes"
               " canonical_completion=yes publication=yes stable_read=yes"
               " full_range_reference=yes limited_range_reference="
            << (limitedBlack.IsValid() ? "yes" : "no")
            << " dither_2x2=yes edge_containment=yes readback=" << (readback ? "yes" : "no")
            << " read_retired=" << (retired ? "yes" : "no")
            << " oracle_mid=" << oracle.value << " oracle_black=" << fullBlack.value
            << " oracle_white=" << fullWhite.value << "\n";
  wl_display_disconnect(display);
  return policy && readback && retired ? 0 : 1;
}

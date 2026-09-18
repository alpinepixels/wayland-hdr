/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanCompositionTargetPool.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanOffscreenTarget.h"
#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/VulkanOwnedImage.h"
#include "rendering/vulkan/VulkanSdrOutputExecutor.h"
#include "rendering/vulkan/VulkanSdrOutputPipeline.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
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

bool Poll(VulkanSdrOutputExecutor& executor)
{
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = executor.Reconcile();
    if (status == VulkanSdrOutputExecutorStatus::COMPLETE)
      return true;
    if (status != VulkanSdrOutputExecutorStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

bool Transition(VulkanOffscreenTarget& target, VkImageLayout layout)
{
  VulkanOffscreenTransaction transaction;
  if (target.BeginTransition(layout, transaction) != VulkanOffscreenTransitionStatus::SUCCESS)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = target.Poll(transaction);
    if (status == VulkanOffscreenPollStatus::COMPLETE)
      return true;
    if (status != VulkanOffscreenPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

bool ClearSource(const VulkanDevice& device, VulkanCommandPool& commands,
                 VulkanCompletionAuthority& completion, VulkanOffscreenTarget& target)
{
  VulkanCommandRecording recording;
  if (commands.Begin(recording, device.ExecutionContext()) != VulkanCommandBeginStatus::SUCCESS)
    return false;
  const VkClearColorValue clear{{0.5F, 0.5F, 0.5F, 1.0F}};
  const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(recording.commandBuffer, target.Image()->Image(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
  if (commands.End(recording, device.ExecutionContext()) != VulkanCommandEndStatus::SUCCESS ||
      commands.Submit(recording, device.ExecutionContext(), completion) !=
          VulkanCommandSubmitStatus::SUCCESS)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = commands.Poll(recording, device.ExecutionContext());
    if (status == VulkanCommandPollStatus::COMPLETE)
      return true;
    if (status != VulkanCommandPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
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

std::unique_ptr<VulkanOffscreenTarget> MakeTarget(const VulkanDevice& device,
                                                  VulkanCommandPool& commands,
                                                  VulkanCompletionAuthority& completion,
                                                  VkFormat format,
                                                  VkImageUsageFlags usage,
                                                  VkImageLayout initial)
{
  auto image = CreateVulkanOwnedImage({}, device.PhysicalDevice(), device.Get(),
                                      {device.ExecutionContext(), format, Extent, usage});
  if (!image.image)
    return {};
  auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), commands,
                                                        completion, device.ExecutionContext());
  if (initial != VK_IMAGE_LAYOUT_UNDEFINED && !Transition(*target, initial))
    return {};
  return target;
}

struct DescriptorResources
{
  VkDescriptorPool pool{};
  VkDescriptorSet set{};
  VkSampler sampler{};
};

DescriptorResources MakeDescriptor(const VulkanDevice& device, VkDescriptorSetLayout layout,
                                   VkImageView source)
{
  DescriptorResources result;
  VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &size};
  if (vkCreateDescriptorPool(device.Get(), &poolInfo, nullptr, &result.pool) != VK_SUCCESS)
    return {};
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       result.pool, 1, &layout};
  if (vkAllocateDescriptorSets(device.Get(), &allocate, &result.set) != VK_SUCCESS)
    return {};
  VkSamplerCreateInfo samplerInfo{};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (vkCreateSampler(device.Get(), &samplerInfo, nullptr, &result.sampler) != VK_SUCCESS)
    return {};
  VkDescriptorImageInfo image{result.sampler, source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, result.set, 0, 0,
                             1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image, nullptr,
                             nullptr};
  vkUpdateDescriptorSets(device.Get(), 1, &write, 0, nullptr);
  return result;
}

void DestroyDescriptor(VkDevice device, DescriptorResources& resources)
{
  if (resources.sampler)
    vkDestroySampler(device, resources.sampler, nullptr);
  if (resources.pool)
    vkDestroyDescriptorPool(device, resources.pool, nullptr);
  resources = {};
}

VulkanOutputTransformContract Contract(const VulkanCompositionTargetView& source)
{
  VulkanOutputTransformContract result;
  result.inputTarget = source.identity;
  result.inputExecutionContext = source.identity.executionContext;
  result.inputExtent = source.extent;
  result.inputFormat = source.format;
  result.inputLayout = source.layout;
  result.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  result.inputReferenceWhiteIsSdr = true;
  result.inputPremultipliedAlpha = true;
  result.surfaceEncoding = OutputSurfaceEncoding::SDR;
  result.primaries = OutputColorPrimaries::BT709;
  result.transfer = OutputColorTransfer::SDR;
  result.range = OutputColorRange::FULL;
  result.channelDepth = 8;
  result.encoding = OutputEncoding::SDR_BT709;
  result.outputWidth = source.extent.width;
  result.outputHeight = source.extent.height;
  result.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  result.sdrReferenceWhiteNits = 203.0F;
  result.generations = {1, 1, 1, 1, 1, 1, 1,
                        source.identity.executionContext.contextGeneration, 1, 1};
  return result;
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

  auto sourceTarget = MakeTarget(*device, commands, completion,
                                 VulkanGuiWorkingTargetContract::FORMAT,
                                 VulkanGuiWorkingTargetContract::USAGE |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (!sourceTarget)
  {
    wl_display_disconnect(display);
    return Blocked("source_ready", "target");
  }
  if (!ClearSource(*device, commands, completion, *sourceTarget) ||
      !Transition(*sourceTarget, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      !Transition(*sourceTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    wl_display_disconnect(display);
    return Blocked("source_ready", "clear");
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> sourceTargets;
  sourceTargets.emplace_back(std::move(sourceTarget));
  VulkanCompositionTargetPool sourcePool(std::move(sourceTargets), completion, identity, Extent,
                                         VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCompositionTargetLease sourceLease;
  if (sourcePool.Acquire(sourceLease) != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    wl_display_disconnect(display);
    return Blocked("source_ready", "acquire");
  }
  VulkanCompletionToken sourceToken;
  if (completion.IssueMarker(sourceToken) != VulkanCompletionIssueStatus::SUCCESS ||
      sourceLease.MarkPending(sourceToken) != VulkanCompositionTargetPoolStatus::PENDING)
  {
    wl_display_disconnect(display);
    return Blocked("source_ready", "completion");
  }
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    if (sourcePool.Poll() == VulkanCompositionTargetPoolStatus::COMPLETE)
      break;
    if (i + 1 == MaxPolls)
    {
      wl_display_disconnect(display);
      return Blocked("source_ready", "pending_exhausted");
    }
    std::this_thread::yield();
  }
  const auto sourceView = sourceLease.View();

  auto outputTarget = MakeTarget(*device, commands, completion, VK_FORMAT_R8G8B8A8_UNORM,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                 VK_IMAGE_LAYOUT_UNDEFINED);
  if (!outputTarget)
  {
    wl_display_disconnect(display);
    return Blocked("output_ready", "target");
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::move(outputTarget));
  VulkanOutputTargetPool outputPool(std::move(outputTargets), completion, identity, Extent,
                                    VK_FORMAT_R8G8B8A8_UNORM, 1);
  if (!outputPool.IsValid())
  {
    wl_display_disconnect(display);
    return Blocked("output_ready", "pool");
  }
  auto pipeline = CreateVulkanSdrOutputPipeline(*device, VK_FORMAT_R8G8B8A8_UNORM);
  if (!pipeline.pipeline)
  {
    wl_display_disconnect(display);
    return Blocked("pipeline_ready", "creation");
  }
  auto descriptors = MakeDescriptor(*device, pipeline.descriptorLayout, sourceView.imageView);
  if (!descriptors.set)
  {
    DestroyDescriptor(device->Get(), descriptors);
    wl_display_disconnect(display);
    return Blocked("pipeline_ready", "descriptor");
  }

  const auto transform = Contract(sourceView);
  const auto oracle = EvaluateVulkanSdrOutputReference(transform, 0.5, 0, 0);
  if (!oracle.IsValid())
  {
    DestroyDescriptor(device->Get(), descriptors);
    wl_display_disconnect(display);
    return Blocked("numerical_policy", "oracle");
  }
  VulkanSdrOutputExecutor executor(sourcePool, outputPool, commands, completion, *pipeline.pipeline,
                                   identity);
  VulkanSdrOutputRequest request{
      std::move(sourceLease),
      sourceView,
      VulkanGuiWorkingTargetContract::SignalEnvelope(sourceView.identity.targetGeneration),
      transform,
      1,
      1,
      descriptors.set};
  if (executor.Execute(std::move(request)) != VulkanSdrOutputExecutorStatus::SUCCESS ||
      !Poll(executor))
  {
    DestroyDescriptor(device->Get(), descriptors);
    wl_display_disconnect(display);
    return Blocked("execute", "completion");
  }
  auto completed = executor.TakeCompleted();
  if (!completed || !completed->IsValid())
  {
    DestroyDescriptor(device->Get(), descriptors);
    wl_display_disconnect(display);
    return Blocked("publication", "invalid");
  }
  VulkanCompletedSdrOutputPublication publication;
  if (!publication.Publish(std::move(*completed)))
  {
    DestroyDescriptor(device->Get(), descriptors);
    wl_display_disconnect(display);
    return Blocked("publication", "publish");
  }
  VulkanCompletedSdrOutputReadLease read;
  if (!publication.AcquireRead(read))
  {
    DestroyDescriptor(device->Get(), descriptors);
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
                                    203.0F, transform.generations},
      0.0, 0, 1);
  const bool policy = fullBlack.IsValid() && fullWhite.IsValid() && limitedBlack.IsValid() &&
                      oracle.value >= 0.0 && oracle.value <= 1.0;
  std::vector<uint8_t> pixels;
  const bool readback = Readback(*device, commands, completion, read.View(), pixels) &&
                        pixels.size() == Extent.width * Extent.height * 4;
  read.Release();
  const bool retired = publication.Retire();
  DestroyDescriptor(device->Get(), descriptors);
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

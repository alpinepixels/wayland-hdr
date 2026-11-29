#include "VulkanGuiPixelProbe.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "utils/log.h"

#include <cstdlib>
#include <cstring>
#include <limits>

namespace KODI::RENDERING::VULKAN
{
bool VulkanGuiPixelProbeEnabled() noexcept
{
  const char* value = std::getenv("KODI_VULKAN_GUI_PIXEL_PROBE");
  return value && value[0] == '1' && value[1] == '\0';
}

float VulkanGuiBinary16ToFloat(uint16_t bits) noexcept
{
  const uint32_t sign = static_cast<uint32_t>(bits & 0x8000U) << 16;
  uint32_t exponent = (bits >> 10) & 0x1fU;
  uint32_t mantissa = bits & 0x3ffU;
  uint32_t value{};
  if (exponent == 0)
  {
    if (mantissa == 0)
      value = sign;
    else
    {
      int shift = 0;
      while ((mantissa & 0x400U) == 0)
      {
        mantissa <<= 1;
        ++shift;
      }
      mantissa &= 0x3ffU;
      value = sign | (static_cast<uint32_t>(127 - 14 - shift) << 23) | (mantissa << 13);
    }
  }
  else if (exponent == 0x1fU)
    value = sign | 0x7f800000U | (mantissa << 13);
  else
    value = sign | ((exponent + (127 - 15)) << 23) | (mantissa << 13);
  float result{};
  std::memcpy(&result, &value, sizeof(result));
  return result;
}

VulkanGuiPixelProbe::~VulkanGuiPixelProbe()
{
  Reset();
}

void VulkanGuiPixelProbe::Reset() noexcept
{
  if (m_device != VK_NULL_HANDLE && m_buffer != VK_NULL_HANDLE && m_api.destroyBuffer)
    m_api.destroyBuffer(m_device, m_buffer, nullptr);
  if (m_device != VK_NULL_HANDLE && m_memory != VK_NULL_HANDLE && m_api.freeMemory)
    m_api.freeMemory(m_device, m_memory, nullptr);
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_allocationSize = 0;
  m_transaction = {};
  m_token = {};
}

void VulkanGuiPixelProbe::AbandonForDeviceTeardown() noexcept
{
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
  m_device = VK_NULL_HANDLE;
  m_allocationSize = 0;
  m_transaction = {};
  m_token = {};
}

VulkanGuiPixelProbeResult VulkanGuiPixelProbe::Read(
    VulkanOffscreenTarget& target,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    const GraphicsExecutionContextIdentity& identity,
    uint32_t x,
    uint32_t y,
    uint64_t timeoutNanoseconds,
    VulkanGuiPixelProbeNativeApi api) noexcept
{
  VulkanGuiPixelProbeResult result;
  m_api = api;
  auto* image = target.Image();
  if (!image || !image->IsValid() || image->Format() != VulkanGuiWorkingTargetContract::FORMAT ||
      (image->Usage() & VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE) !=
          VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE ||
      image->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      target.State() != VulkanOffscreenTargetState::READY ||
      identity != target.ExecutionContext() || identity != completion.ExecutionContext() ||
      x >= image->Extent().width || y >= image->Extent().height ||
      m_api.getMemoryProperties == nullptr || m_api.createBuffer == nullptr ||
      m_api.destroyBuffer == nullptr || m_api.getBufferMemoryRequirements == nullptr ||
      m_api.allocateMemory == nullptr || m_api.freeMemory == nullptr ||
      m_api.bindBufferMemory == nullptr || m_api.mapMemory == nullptr ||
      m_api.unmapMemory == nullptr || m_api.cmdCopyImageToBuffer == nullptr)
    return result;

  const VkDevice device = image->Device();
  m_device = device;
  VkBufferCreateInfo bufferInfo{};
  bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufferInfo.size = sizeof(uint16_t) * 4;
  bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (m_api.createBuffer(device, &bufferInfo, nullptr, &m_buffer) != VK_SUCCESS)
    return result;
  VkMemoryRequirements requirements{};
  m_api.getBufferMemoryRequirements(device, m_buffer, &requirements);
  if (requirements.size == 0 || requirements.memoryTypeBits == 0)
    return result;
  VkPhysicalDeviceMemoryProperties properties{};
  m_api.getMemoryProperties(image->PhysicalDevice(), &properties);
  uint32_t memoryType = VK_MAX_MEMORY_TYPES;
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((requirements.memoryTypeBits & (uint32_t{1} << i)) &&
        (properties.memoryTypes[i].propertyFlags &
         (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
    {
      memoryType = i;
      m_coherent = true;
      break;
    }
    if (memoryType == VK_MAX_MEMORY_TYPES && (requirements.memoryTypeBits & (uint32_t{1} << i)) &&
        (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
      memoryType = i;
  }
  if (memoryType == VK_MAX_MEMORY_TYPES)
    return result;
  m_coherent = (properties.memoryTypes[memoryType].propertyFlags &
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memoryType;
  m_allocationSize = requirements.size;
  if (m_api.allocateMemory(device, &allocation, nullptr, &m_memory) != VK_SUCCESS ||
      m_api.bindBufferMemory(device, m_buffer, m_memory, 0) != VK_SUCCESS)
    return result;

  VulkanCommandRecording recording;
  if (commands.Begin(recording, identity, target.CommandOrigin(),
                     KODI::UTILS::FlightVulkanCommandStage::GUI_PIXEL_PROBE) !=
      VulkanCommandBeginStatus::SUCCESS)
    return result;
  if (!target.RecordLayoutBarrier(recording.commandBuffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  {
    static_cast<void>(commands.Abort(recording, identity));
    return result;
  }
  VkBufferImageCopy copy{};
  copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  copy.imageSubresource.layerCount = 1;
  copy.imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
  copy.imageExtent = {1, 1, 1};
  m_api.cmdCopyImageToBuffer(recording.commandBuffer, image->Image(),
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_buffer, 1, &copy);
  if (!target.RecordLayoutBarrier(recording.commandBuffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      commands.End(recording, identity) != VulkanCommandEndStatus::SUCCESS)
  {
    static_cast<void>(commands.Abort(recording, identity));
    return result;
  }
  result.submissionAttempted = true;
  const auto submit = commands.Submit(recording, identity, completion, result.token);
  if (submit != VulkanCommandSubmitStatus::SUCCESS)
  {
    result.status = commands.LastSubmitAttempted() ? VulkanGuiPixelProbeStatus::SUBMISSION_UNCERTAIN
                                                   : VulkanGuiPixelProbeStatus::PRE_SUBMIT_FAILED;
    return result;
  }
  if (target.m_sequence == std::numeric_limits<uint64_t>::max())
  {
    m_transaction = {target.ImageGeneration(), target.m_sequence,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, recording};
    m_token = result.token;
    result.status = VulkanGuiPixelProbeStatus::SUBMISSION_UNCERTAIN;
    return result;
  }
  ++target.m_sequence;
  m_transaction = {target.ImageGeneration(), target.m_sequence,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, recording};
  target.m_pending = m_transaction;
  target.m_state = VulkanOffscreenTargetState::TRANSITION_PENDING;
  m_token = result.token;
  const auto waited = commands.Wait(recording, identity, timeoutNanoseconds);
  if (waited == VulkanCommandPollStatus::PENDING)
  {
    result.status = VulkanGuiPixelProbeStatus::PENDING;
    return result;
  }
  if (waited != VulkanCommandPollStatus::COMPLETE)
  {
    // Keep the exact recording and token so the caller can retain this object
    // against the submitted work before containing the target.
    result.status = waited == VulkanCommandPollStatus::DEVICE_LOST
                        ? VulkanGuiPixelProbeStatus::DEVICE_LOST
                        : VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  if (target.ApplyCompletion(VulkanCommandPollStatus::COMPLETE) !=
      VulkanOffscreenPollStatus::COMPLETE)
  {
    result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  result = ReadMapped(target);
  result.token = m_token;
  result.submissionAttempted = true;
  m_transaction = {};
  m_token = {};
  return result;
}

VulkanGuiPixelProbeResult VulkanGuiPixelProbe::Poll(
    VulkanOffscreenTarget& target,
    VulkanCommandPool& commands,
    const GraphicsExecutionContextIdentity& identity) noexcept
{
  VulkanGuiPixelProbeResult result;
  result.token = m_token;
  result.submissionAttempted = true;
  if (!m_transaction.IsValid() || !m_token.IsValid())
  {
    result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  if (identity != target.ExecutionContext() || m_transaction.recording.executionContext != identity)
  {
    result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  const auto commandStatus = commands.Poll(m_transaction.recording, identity);
  if (commandStatus == VulkanCommandPollStatus::PENDING)
  {
    result.status = VulkanGuiPixelProbeStatus::PENDING;
    return result;
  }
  if (commandStatus != VulkanCommandPollStatus::COMPLETE)
  {
    result.status = commandStatus == VulkanCommandPollStatus::DEVICE_LOST
                        ? VulkanGuiPixelProbeStatus::DEVICE_LOST
                        : VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  if (target.ApplyCompletion(VulkanCommandPollStatus::COMPLETE) !=
      VulkanOffscreenPollStatus::COMPLETE)
  {
    result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  result = ReadMapped(target);
  result.token = m_token;
  result.submissionAttempted = true;
  m_transaction = {};
  m_token = {};
  return result;
}

VulkanGuiPixelProbeResult VulkanGuiPixelProbe::ReadMapped(VulkanOffscreenTarget& target) noexcept
{
  VulkanGuiPixelProbeResult result;
  if (target.State() != VulkanOffscreenTargetState::READY || !target.Image() ||
      target.Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
  {
    result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
    return result;
  }
  result.status = VulkanGuiPixelProbeStatus::COMPLETION_FAILED;
  void* mapped{};
  if (m_api.mapMemory(m_device, m_memory, 0, m_allocationSize, 0, &mapped) != VK_SUCCESS)
  {
    result.status = VulkanGuiPixelProbeStatus::PRE_SUBMIT_FAILED;
    return result;
  }
  bool valid = true;
  if (!m_coherent)
  {
    if (!m_api.invalidateMappedMemoryRanges)
      valid = false;
    else
    {
      VkMappedMemoryRange range{};
      range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.memory = m_memory;
      range.size = VK_WHOLE_SIZE;
      valid = m_api.invalidateMappedMemoryRanges(m_device, 1, &range) == VK_SUCCESS;
    }
  }
  if (valid)
  {
    std::memcpy(result.raw.data(), mapped, sizeof(result.raw));
    for (std::size_t i = 0; i < result.raw.size(); ++i)
      result.rgba[i] = VulkanGuiBinary16ToFloat(result.raw[i]);
    result.status = VulkanGuiPixelProbeStatus::COMPLETE;
  }
  m_api.unmapMemory(m_device, m_memory);
  if (!valid)
    result.status = VulkanGuiPixelProbeStatus::PRE_SUBMIT_FAILED;
  return result;
}
} // namespace KODI::RENDERING::VULKAN

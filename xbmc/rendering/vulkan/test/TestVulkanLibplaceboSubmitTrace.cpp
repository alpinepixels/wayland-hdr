#include "rendering/vulkan/VulkanLibplaceboSubmitTrace.h"

#include <cstring>
#include <type_traits>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VkDevice Device()
{
  return reinterpret_cast<VkDevice>(0x101);
}
VkInstance Instance()
{
  return reinterpret_cast<VkInstance>(0x102);
}
VkQueue Queue()
{
  return reinterpret_cast<VkQueue>(0x103);
}
VkSemaphore Sem(uintptr_t n)
{
  return reinterpret_cast<VkSemaphore>(n);
}
VkCommandBuffer Cmd()
{
  return reinterpret_cast<VkCommandBuffer>(0x104);
}
VkFence Fence()
{
  return reinterpret_cast<VkFence>(0x105);
}

struct Calls
{
  const VkSubmitInfo* legacy{};
  const VkSubmitInfo2* submit2{};
  VkFence fence{};
  VkQueue queue{};
  uint32_t count{};
} g_calls;

VkResult VKAPI_CALL NativeSubmit(VkQueue q, uint32_t count, const VkSubmitInfo* info, VkFence fence)
{
  g_calls = {info, nullptr, fence, q, count};
  return VK_ERROR_DEVICE_LOST;
}
VkResult VKAPI_CALL NativeSubmit2(VkQueue q,
                                  uint32_t count,
                                  const VkSubmitInfo2* info,
                                  VkFence fence)
{
  g_calls = {nullptr, info, fence, q, count};
  return VK_SUBOPTIMAL_KHR;
}
PFN_vkVoidFunction VKAPI_CALL NativeGdpa(VkDevice, const char* name)
{
  if (std::strcmp(name, "vkQueueSubmit") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(NativeSubmit);
  if (std::strcmp(name, "vkQueueSubmit2") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(NativeSubmit2);
  if (std::strcmp(name, "vkQueueSubmit2KHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(NativeSubmit2);
  return nullptr;
}
PFN_vkVoidFunction VKAPI_CALL NativeGipa(VkInstance, const char* name)
{
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(NativeGdpa);
  return nullptr;
}

struct Registered
{
  uint64_t id{
      RegisterLibplaceboSubmitTrace(Instance(), Device(), NativeGipa, Queue(), {3, 0}, 77, 6, 12)};
  ~Registered() { UnregisterLibplaceboSubmitTrace(id); }
};
} // namespace

TEST(VulkanLibplaceboSubmitTrace, LegacySubmitPreservesTimelineArgumentsAndResult)
{
  g_calls = {};
  Registered registration;
  ASSERT_NE(registration.id, 0U);
  const auto gipa = LibplaceboTraceGetInstanceProcAddr();
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(gipa(Instance(), "vkQueueSubmit"));
  ASSERT_NE(submit, nullptr);
  const VkSemaphore wait = Sem(0x201), signal = Sem(0x202);
  const uint64_t waitValue = 19, signalValue = 23;
  const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  const VkCommandBuffer command = Cmd();
  VkTimelineSemaphoreSubmitInfo timeline{};
  timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timeline.waitSemaphoreValueCount = 1;
  timeline.pWaitSemaphoreValues = &waitValue;
  timeline.signalSemaphoreValueCount = 1;
  timeline.pSignalSemaphoreValues = &signalValue;
  VkSubmitInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  info.pNext = &timeline;
  info.waitSemaphoreCount = 1;
  info.pWaitSemaphores = &wait;
  info.pWaitDstStageMask = &stage;
  info.commandBufferCount = 1;
  info.pCommandBuffers = &command;
  info.signalSemaphoreCount = 1;
  info.pSignalSemaphores = &signal;
  EXPECT_EQ(submit(Queue(), 1, &info, Fence()), VK_ERROR_DEVICE_LOST);
  EXPECT_EQ(g_calls.legacy, &info);
  EXPECT_EQ(g_calls.queue, Queue());
  EXPECT_EQ(g_calls.fence, Fence());
  EXPECT_EQ(g_calls.count, 1U);
}

TEST(VulkanLibplaceboSubmitTrace, Submit2PreservesWaitSignalAndStageValues)
{
  g_calls = {};
  Registered registration;
  ASSERT_NE(registration.id, 0U);
  const auto gipa = LibplaceboTraceGetInstanceProcAddr();
  const auto gdpa =
      reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(Instance(), "vkGetDeviceProcAddr"));
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit2>(gdpa(Device(), "vkQueueSubmit2"));
  ASSERT_NE(submit, nullptr);
  VkCommandBufferSubmitInfo command{};
  command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
  command.commandBuffer = Cmd();
  VkSemaphoreSubmitInfo wait{};
  wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
  wait.semaphore = Sem(0x211);
  wait.value = 29;
  wait.stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  VkSemaphoreSubmitInfo signal{};
  signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
  signal.semaphore = Sem(0x212);
  signal.value = 31;
  signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkSubmitInfo2 info{};
  info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  info.waitSemaphoreInfoCount = 1;
  info.pWaitSemaphoreInfos = &wait;
  info.commandBufferInfoCount = 1;
  info.pCommandBufferInfos = &command;
  info.signalSemaphoreInfoCount = 1;
  info.pSignalSemaphoreInfos = &signal;
  EXPECT_EQ(submit(Queue(), 1, &info, Fence()), VK_SUBOPTIMAL_KHR);
  EXPECT_EQ(g_calls.submit2, &info);
  EXPECT_EQ(g_calls.queue, Queue());
  EXPECT_EQ(g_calls.fence, Fence());
}

TEST(VulkanLibplaceboSubmitTrace, KhrSubmit2UsesItsMatchingNativeEntryPoint)
{
  g_calls = {};
  Registered registration;
  ASSERT_NE(registration.id, 0U);
  const auto gipa = LibplaceboTraceGetInstanceProcAddr();
  const auto gdpa =
      reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(Instance(), "vkGetDeviceProcAddr"));
  const auto submit = reinterpret_cast<PFN_vkQueueSubmit2KHR>(gdpa(Device(), "vkQueueSubmit2KHR"));
  ASSERT_NE(submit, nullptr);
  VkSubmitInfo2 info{};
  info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  EXPECT_EQ(submit(Queue(), 1, &info, Fence()), VK_SUBOPTIMAL_KHR);
  EXPECT_EQ(g_calls.submit2, &info);
}

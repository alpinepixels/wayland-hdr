/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanCompositionPipeline.h"
#include "rendering/vulkan/VulkanDescriptorSetRecycler.h"
#include "rendering/vulkan/VulkanQueueAuthority.h"
#include "rendering/vulkan/VulkanRuntimeSdrOutputDescriptor.h"

#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x61);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x62);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x63);
const VkDescriptorSetLayout Layout = reinterpret_cast<VkDescriptorSetLayout>(0x64);

GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{9}, 23};
}

struct FakeState
{
  int poolCreates{};
  int poolDestroys{};
  int setAllocations{};
  int samplerCreates{};
  int samplerDestroys{};
  uint32_t lastPoolMaxSets{};
  uint32_t lastPoolDescriptorCount{};
  uint64_t counter{};
  VkResult queryResult{VK_SUCCESS};
  int queryCalls{};
};

FakeState* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL CreatePool(VkDevice,
                                          const VkDescriptorPoolCreateInfo* info,
                                          const VkAllocationCallbacks*,
                                          VkDescriptorPool* pool)
{
  ++g_state->poolCreates;
  g_state->lastPoolMaxSets = info->maxSets;
  g_state->lastPoolDescriptorCount = info->pPoolSizes[0].descriptorCount;
  *pool = reinterpret_cast<VkDescriptorPool>(static_cast<uintptr_t>(0x1000 + g_state->poolCreates));
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*)
{
  ++g_state->poolDestroys;
}

VKAPI_ATTR VkResult VKAPI_CALL AllocateSet(VkDevice,
                                           const VkDescriptorSetAllocateInfo*,
                                           VkDescriptorSet* set)
{
  ++g_state->setAllocations;
  *set = reinterpret_cast<VkDescriptorSet>(
      static_cast<uintptr_t>(0x2000 + g_state->setAllocations));
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSampler(VkDevice,
                                             const VkSamplerCreateInfo*,
                                             const VkAllocationCallbacks*,
                                             VkSampler* sampler)
{
  ++g_state->samplerCreates;
  *sampler = reinterpret_cast<VkSampler>(static_cast<uintptr_t>(0x3000 + g_state->samplerCreates));
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroySampler(VkDevice, VkSampler, const VkAllocationCallbacks*)
{
  ++g_state->samplerDestroys;
}

VKAPI_ATTR void VKAPI_CALL UpdateSets(
    VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*)
{
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice,
                                               const VkSemaphoreCreateInfo*,
                                               const VkAllocationCallbacks*,
                                               VkSemaphore* semaphore)
{
  *semaphore = Semaphore;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  ++g_state->queryCalls;
  *value = g_state->counter;
  return g_state->queryResult;
}

VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo*, uint64_t)
{
  return VK_SUCCESS;
}

VulkanDescriptorNativeApi DescriptorApi()
{
  VulkanDescriptorNativeApi api;
  api.createDescriptorPool = CreatePool;
  api.destroyDescriptorPool = DestroyPool;
  api.allocateDescriptorSets = AllocateSet;
  api.createSampler = CreateSampler;
  api.destroySampler = DestroySampler;
  api.updateDescriptorSets = UpdateSets;
  return api;
}

VulkanDevice FakeDevice()
{
  return VulkanDevice(reinterpret_cast<VkInstance>(0x71), reinterpret_cast<VkPhysicalDevice>(0x72),
                      Device, nullptr, 0, 0, Queue, Queue, Identity());
}

class VulkanDescriptorSetRecyclerTest : public testing::Test
{
protected:
  FakeState state;
  std::unique_ptr<VulkanQueueAuthority> queues;
  std::unique_ptr<VulkanCompletionAuthority> completion;

  void SetUp() override
  {
    g_state = &state;
    queues = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{2, 0}, Queue}}});
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queues, Identity(), VulkanQueueCoordinate{2, 0}, UINT64_MAX,
        VulkanCompletionApi{CreateSemaphore, DestroySemaphore, QueueSubmit, GetCounter,
                            WaitSemaphores});
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }
  void TearDown() override
  {
    completion.reset();
    queues.reset();
    g_state = nullptr;
  }

  uint64_t Issue()
  {
    VulkanCompletionToken token;
    EXPECT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
    return token.timelineValue;
  }

  std::unique_ptr<VulkanDescriptorSetRecycler> Make(VulkanDescriptorSetRecyclerConfig config = {})
  {
    return std::make_unique<VulkanDescriptorSetRecycler>(Device, Layout, completion.get(), config,
                                                         DescriptorApi());
  }
};
} // namespace

TEST_F(VulkanDescriptorSetRecyclerTest, TerminalAbandonDisarmsSharedNativeOwner)
{
  auto recycler = Make();
  auto first = recycler->Acquire();
  auto second = recycler->Acquire();
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());
  ASSERT_NE(recycler->Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP), VK_NULL_HANDLE);
  first.AbandonForDeviceTeardown();
  EXPECT_FALSE(first.IsValid());
  EXPECT_FALSE(recycler->IsValid());
  EXPECT_FALSE(recycler->Acquire().IsValid());
  EXPECT_EQ(recycler->Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP), VK_NULL_HANDLE);
  second.Release();
  recycler.reset();
  EXPECT_EQ(state.poolDestroys, 0);
  EXPECT_EQ(state.samplerDestroys, 0);
}

TEST_F(VulkanDescriptorSetRecyclerTest, ChunkIsSizedForTheLayout)
{
  auto recycler = Make({2, 8, 8});
  auto lease = recycler->Acquire();
  ASSERT_TRUE(lease.IsValid());
  EXPECT_EQ(state.poolCreates, 1);
  EXPECT_EQ(state.lastPoolMaxSets, 8U);
  EXPECT_EQ(state.lastPoolDescriptorCount, 16U);
}

TEST_F(VulkanDescriptorSetRecyclerTest, ReleasedSetIsNotReusedBeforeRetirement)
{
  auto recycler = Make();
  auto first = recycler->Acquire();
  ASSERT_TRUE(first.IsValid());
  const VkDescriptorSet firstSet = first.Set();
  const uint64_t submitted = Issue();
  first.Release();

  state.counter = submitted - 1;
  auto second = recycler->Acquire();
  ASSERT_TRUE(second.IsValid());
  EXPECT_NE(second.Set(), firstSet);
  EXPECT_EQ(recycler->Stats().retiringSets, 1U);

  state.counter = submitted;
  auto third = recycler->Acquire();
  ASSERT_TRUE(third.IsValid());
  EXPECT_EQ(third.Set(), firstSet);
  EXPECT_EQ(recycler->Stats().reuses, 1U);
  EXPECT_EQ(state.poolCreates, 1);
  EXPECT_EQ(state.setAllocations, 2);
}

TEST_F(VulkanDescriptorSetRecyclerTest, ReleaseStampCoversWorkIssuedBeforeRelease)
{
  auto recycler = Make();
  auto lease = recycler->Acquire();
  const VkDescriptorSet set = lease.Set();
  Issue();
  const uint64_t latest = Issue();
  lease.Release();

  // The earlier value completing is not enough: any submission up to release may reference it.
  state.counter = latest - 1;
  auto other = recycler->Acquire();
  EXPECT_NE(other.Set(), set);

  state.counter = latest;
  auto reused = recycler->Acquire();
  EXPECT_EQ(reused.Set(), set);
}

TEST_F(VulkanDescriptorSetRecyclerTest, SetReleasedBeforeAnySubmissionIsImmediatelyReusable)
{
  auto recycler = Make();
  auto lease = recycler->Acquire();
  const VkDescriptorSet set = lease.Set();
  lease.Release();
  auto again = recycler->Acquire();
  EXPECT_EQ(again.Set(), set);
  EXPECT_EQ(state.setAllocations, 1);
}

TEST_F(VulkanDescriptorSetRecyclerTest, QueryFailureFailsClosed)
{
  auto recycler = Make();
  auto lease = recycler->Acquire();
  const VkDescriptorSet set = lease.Set();
  const uint64_t submitted = Issue();
  lease.Release();
  state.counter = submitted;
  state.queryResult = VK_ERROR_DEVICE_LOST;
  auto other = recycler->Acquire();
  ASSERT_TRUE(other.IsValid());
  EXPECT_NE(other.Set(), set);
  EXPECT_EQ(recycler->Stats().retiringSets, 1U);
}

TEST_F(VulkanDescriptorSetRecyclerTest, HighWaterBoundIsEnforced)
{
  auto recycler = Make({1, 2, 2});
  std::vector<VulkanDescriptorSetLease> leases;
  for (int index = 0; index < 4; ++index)
  {
    leases.push_back(recycler->Acquire());
    ASSERT_TRUE(leases.back().IsValid());
  }
  EXPECT_FALSE(recycler->Acquire().IsValid());
  EXPECT_EQ(state.poolCreates, 2);
  EXPECT_EQ(recycler->Stats().outstandingSets, 4U);
}

TEST_F(VulkanDescriptorSetRecyclerTest, SteadyStateReuseAllocatesNoNewPools)
{
  auto recycler = Make({1, 4, 4});
  for (int frame = 0; frame < 120; ++frame)
  {
    auto lease = recycler->Acquire();
    ASSERT_TRUE(lease.IsValid());
    state.counter = Issue();
  }
  EXPECT_EQ(state.poolCreates, 1);
  EXPECT_EQ(state.poolDestroys, 0);
  EXPECT_LE(state.setAllocations, 2);
}

TEST_F(VulkanDescriptorSetRecyclerTest, ClosedRecyclerKeepsPoolUntilLastLease)
{
  auto recycler = Make();
  auto lease = recycler->Acquire();
  ASSERT_TRUE(lease.IsValid());
  EXPECT_NE(recycler->Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP), VK_NULL_HANDLE);
  recycler.reset();
  EXPECT_EQ(state.poolDestroys, 0);
  EXPECT_EQ(state.samplerDestroys, 0);
  EXPECT_NE(lease.Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP), VK_NULL_HANDLE);
  lease.Release();
  EXPECT_EQ(state.poolDestroys, 1);
  EXPECT_EQ(state.samplerDestroys, 1);
}

TEST_F(VulkanDescriptorSetRecyclerTest, ClosedRecyclerDestroysIdlePoolImmediately)
{
  auto recycler = Make();
  {
    auto lease = recycler->Acquire();
    ASSERT_TRUE(lease.IsValid());
  }
  recycler.reset();
  EXPECT_EQ(state.poolDestroys, 1);
}

TEST_F(VulkanDescriptorSetRecyclerTest, SamplersAreCreatedOncePerKind)
{
  auto recycler = Make();
  const VkSampler nearest = recycler->Sampler(VulkanDescriptorSamplerKind::NEAREST_CLAMP);
  EXPECT_EQ(recycler->Sampler(VulkanDescriptorSamplerKind::NEAREST_CLAMP), nearest);
  const VkSampler linear = recycler->Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP);
  EXPECT_NE(linear, nearest);
  EXPECT_EQ(state.samplerCreates, 2);
  recycler.reset();
  EXPECT_EQ(state.samplerDestroys, 2);
}

TEST_F(VulkanDescriptorSetRecyclerTest, StandaloneSetIsNeverReused)
{
  VulkanDescriptorSetRecycler recycler(Device, Layout, nullptr,
                                       VulkanDescriptorSetRecycler::StandaloneConfig(1),
                                       DescriptorApi());
  auto lease = recycler.Acquire();
  ASSERT_TRUE(lease.IsValid());
  lease.Release();
  EXPECT_FALSE(recycler.Acquire().IsValid());
  EXPECT_EQ(state.poolCreates, 1);
}

TEST_F(VulkanDescriptorSetRecyclerTest, CompositionDescriptorsReuseSetsAndSamplers)
{
  auto device = FakeDevice();
  auto recycler = Make({VulkanCompositionDescriptorSamplersPerSet(VulkanCompositionMode::VIDEO_GUI),
                        8, 8});
  const VulkanCompositionDescriptorImages images{
      reinterpret_cast<VkImageView>(0x81), reinterpret_cast<VkImageView>(0x82),
      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VulkanCompositionMode::VIDEO_GUI};
  VkDescriptorSet firstSet{};
  VkSampler videoSampler{};
  VkSampler guiSampler{};
  for (int frame = 0; frame < 60; ++frame)
  {
    auto result = CreateVulkanCompositionDescriptorSet(device, *recycler, images, DescriptorApi());
    ASSERT_NE(result.descriptorSet, nullptr);
    if (frame == 0)
    {
      firstSet = result.descriptorSet->Set();
      videoSampler = result.descriptorSet->VideoSampler();
      guiSampler = result.descriptorSet->GuiSampler();
    }
    EXPECT_EQ(result.descriptorSet->Binding().descriptorSet, result.descriptorSet->Set());
    EXPECT_EQ(result.descriptorSet->VideoSampler(), videoSampler);
    EXPECT_EQ(result.descriptorSet->GuiSampler(), guiSampler);
    state.counter = Issue();
  }
  EXPECT_NE(firstSet, VK_NULL_HANDLE);
  EXPECT_NE(videoSampler, guiSampler);
  EXPECT_EQ(state.poolCreates, 1);
  EXPECT_EQ(state.poolDestroys, 0);
  EXPECT_EQ(state.samplerCreates, 2);
  EXPECT_LE(state.setAllocations, 2);
  recycler.reset();
  EXPECT_EQ(state.poolDestroys, 1);
  EXPECT_EQ(state.samplerDestroys, 2);
}

TEST_F(VulkanDescriptorSetRecyclerTest, InFlightOutputDescriptorIsNotRewritten)
{
  auto device = FakeDevice();
  auto recycler = Make({1, 4, 4});
  const auto view = reinterpret_cast<VkImageView>(0x91);
  auto first = VulkanRuntimeSdrOutputDescriptor::Create(
      device, *recycler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 3, DescriptorApi());
  ASSERT_NE(first, nullptr);
  const VkDescriptorSet firstSet = first->Set();
  const uint64_t submitted = Issue();
  first.reset();

  auto second = VulkanRuntimeSdrOutputDescriptor::Create(
      device, *recycler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 4, DescriptorApi());
  ASSERT_NE(second, nullptr);
  EXPECT_NE(second->Set(), firstSet);
  const VkDescriptorSet secondSet = second->Set();

  state.counter = submitted;
  second.reset();
  auto third = VulkanRuntimeSdrOutputDescriptor::Create(
      device, *recycler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 5, DescriptorApi());
  ASSERT_NE(third, nullptr);
  // Both earlier sets are proven retired; either may be reused, but no new set is allocated.
  EXPECT_TRUE(third->Set() == firstSet || third->Set() == secondSet);
  EXPECT_EQ(state.setAllocations, 2);
  EXPECT_EQ(state.samplerCreates, 1);
  EXPECT_EQ(state.poolCreates, 1);
}

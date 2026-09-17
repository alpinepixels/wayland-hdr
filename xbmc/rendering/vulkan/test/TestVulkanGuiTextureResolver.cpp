#include "VulkanGuiTextureResolverTestHelpers.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST::RESOLVER;

TEST(VulkanGuiTextureResolverTest, DefaultSourceIsRejectedBeforeNativeAccess)
{
  const VulkanGuiTextureSourceSnapshot source;
  EXPECT_FALSE(source.IsValid());
  EXPECT_EQ(source.Identity(), 0U);
}

TEST(VulkanGuiTextureResolverTest, CacheMissStartsOnePendingUpload)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_TRUE(source.IsValid());
  const auto result = fixture.resolver->Resolve(source);
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 1U);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, PendingResolveReusesUpload)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 1);
  EXPECT_EQ(fixture.state.bufferCreates, 1);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, CompletePublishesAtomicReadyBinding)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, PendingRetirementDoesNotPublishBinding)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::IDLE);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionAndPendingRemainAggregatePending)
{
  Fixture fixture;
  const auto retired = fixture.Source();
  const auto pending = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.resolver->Resolve(pending).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(retired.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 5;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 1U);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
  EXPECT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.resolver->Resolve(pending).status, VulkanGuiTextureResolveStatus::PENDING);
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionDoesNotMaskRealReadyPublication)
{
  Fixture fixture;
  const auto retired = fixture.Source();
  const auto ready = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.resolver->Resolve(ready).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(retired.Identity()));
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 5;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 6;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  EXPECT_EQ(fixture.resolver->Resolve(retired).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  const auto result = fixture.resolver->Resolve(ready);
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_TRUE(result.lease.IsValid());
}

TEST(VulkanGuiTextureResolverTest, RetiredCompletionUncertaintyRemainsContained)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  fixture.state.command.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::CONTAINED);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiTextureResolverTest, NormalCompletionStillPublishesReady)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
}

TEST(VulkanGuiTextureResolverTest, PreIssueFailureLeavesNoEntry)
{
  Fixture fixture;
  fixture.state.imageResult = VK_ERROR_INITIALIZATION_FAILED;
  const auto result = fixture.resolver->Resolve(fixture.Source());
  EXPECT_EQ(result.status, VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorAllocations, 0);
}

TEST(VulkanGuiTextureResolverTest, ReadyLeaseRetainsBindingUntilReleased)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);

  auto ready = fixture.resolver->Resolve(source);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(ready.lease.IsValid());
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_EQ(fixture.state.descriptorFrees, 0);

  ready.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiTextureResolverTest, IndependentLeasesDelayFinalBindingDestruction)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 1;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);

  auto first = fixture.resolver->Resolve(source);
  auto second = fixture.resolver->Resolve(source);
  ASSERT_TRUE(first.lease.IsValid());
  ASSERT_TRUE(second.lease.IsValid());
  ASSERT_TRUE(fixture.resolver->RetireSource(source.Identity()));

  first.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 0);
  second.lease = {};
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

TEST(VulkanGuiTextureResolverTest, BindingFailureRollsBackAndRetryReachesReady)
{
  Fixture fixture;
  const auto source = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.descriptorResult = VK_ERROR_OUT_OF_POOL_MEMORY;
  fixture.state.command.counter = 1;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 2;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 3;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::FAILED);
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);

  fixture.state.descriptorResult = VK_SUCCESS;
  ASSERT_EQ(fixture.resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::PENDING);
  fixture.state.command.counter = 4;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 5;
  ASSERT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.state.command.counter = 6;
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
}

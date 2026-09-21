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

TEST(VulkanGuiTextureResolverTest, DescriptorPoolSeparatesLocalExhaustionFromNativeFailure)
{
  {
    Fixture fixture(1);
    const auto source = fixture.Source();
    ASSERT_EQ(fixture.CompleteUpload(source), VulkanGuiTextureResolverPollStatus::READY);
    EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

    VkDescriptorSet unused{};
    const auto local = fixture.descriptors->Allocate(unused);
    EXPECT_EQ(local.status, VulkanGuiDescriptorAllocateStatus::EXHAUSTED);
    EXPECT_FALSE(local.nativeCallMade);
    EXPECT_EQ(fixture.state.descriptorAllocations, 1);
  }

  {
    Fixture nativeFailure(1);
    nativeFailure.state.descriptorResult = VK_ERROR_OUT_OF_POOL_MEMORY;
    VkDescriptorSet failedSet{};
    const auto native = nativeFailure.descriptors->Allocate(failedSet);
    EXPECT_EQ(native.status, VulkanGuiDescriptorAllocateStatus::ALLOCATION_FAILED);
    EXPECT_TRUE(native.nativeCallMade);
    EXPECT_EQ(native.nativeResult, VK_ERROR_OUT_OF_POOL_MEMORY);
    EXPECT_EQ(nativeFailure.state.descriptorAllocations, 1);
    EXPECT_EQ(nativeFailure.descriptors->Outstanding(), 0U);
  }
}

TEST(VulkanGuiTextureResolverTest, SixtyFourReadyBindingsStayWithinDescriptorCapacity)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  sources.reserve(64);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
  }
  EXPECT_EQ(fixture.descriptors->Capacity(), 64U);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.resolver->EntryCount(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 64);
}

TEST(VulkanGuiTextureResolverTest, LeaseFreeOldestReadyBindingIsEvictedForNewPublication)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  sources.reserve(65);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
  }
  sources.emplace_back(fixture.Source());
  ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY);

  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.resolver->EntryCount(), 64U);
  EXPECT_EQ(fixture.resolver->State(sources.front().Identity()),
            VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.resolver->Resolve(sources.front()).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(sources.front().Identity()),
            VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);
  EXPECT_EQ(fixture.state.imageCreates, 66);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
}

TEST(VulkanGuiTextureResolverTest, AllLeasedBindingsDeferCompletedResourceUntilLeaseRelease)
{
  Fixture fixture(64);
  std::vector<VulkanGuiTextureSourceSnapshot> sources;
  std::vector<VulkanGuiTextureBindingLease> leases;
  sources.reserve(65);
  leases.reserve(64);
  for (std::size_t i = 0; i < 64; ++i)
  {
    sources.emplace_back(fixture.Source());
    ASSERT_EQ(fixture.CompleteUpload(sources.back()), VulkanGuiTextureResolverPollStatus::READY)
        << "source index=" << i;
    auto ready = fixture.resolver->Resolve(sources.back());
    ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
    ASSERT_TRUE(ready.lease.IsValid());
    leases.emplace_back(std::move(ready.lease));
  }

  sources.emplace_back(fixture.Source());
  ASSERT_EQ(fixture.resolver->Resolve(sources.back()).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 &&
                     fixture.resolver->State(sources.back().Identity()) ==
                         VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(sources.back().Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.resolver->Resolve(sources.back()).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(sources.back().Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 65);
  EXPECT_EQ(fixture.state.uploadCopies, 65);
  EXPECT_EQ(fixture.state.descriptorAllocations, 64);

  const auto deferredSource = fixture.Source();
  EXPECT_EQ(fixture.resolver->Resolve(deferredSource).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 65U);
  EXPECT_EQ(fixture.state.imageCreates, 65);

  leases.front() = {};
  EXPECT_EQ(fixture.resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(sources.back().Identity()), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 64U);
  EXPECT_EQ(fixture.state.imageCreates, 65);
  EXPECT_EQ(fixture.state.uploadCopies, 65);
  EXPECT_EQ(fixture.state.descriptorAllocations, 65);
  EXPECT_EQ(fixture.resolver->Resolve(deferredSource).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->EntryCount(), 65U);
  EXPECT_EQ(fixture.state.imageCreates, 66);
}

TEST(VulkanGuiTextureResolverTest, RetiringDeferredPublicationDestroysResourceAndAllowsNewGeneration)
{
  Fixture fixture(1);
  const auto first = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(first), VulkanGuiTextureResolverPollStatus::READY);
  auto lease = fixture.resolver->Resolve(first);
  ASSERT_EQ(lease.status, VulkanGuiTextureResolveStatus::READY);

  const auto obsolete = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 && fixture.resolver->State(obsolete.Identity()) ==
                                     VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(obsolete.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  const int destroyedBefore = fixture.state.imageDestroys;
  ASSERT_TRUE(fixture.resolver->RetireSource(obsolete.Identity()));
  EXPECT_EQ(fixture.resolver->State(obsolete.Identity()), VulkanGuiTextureResolverEntryState::CONTAINED);
  EXPECT_EQ(fixture.state.imageDestroys, destroyedBefore + 1);
  EXPECT_EQ(fixture.resolver->Resolve(obsolete).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);

  const auto replacement = fixture.Source();
  EXPECT_EQ(fixture.resolver->Resolve(replacement).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.resolver->State(replacement.Identity()), VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);
}

TEST(VulkanGuiTextureResolverTest, ResolverDestructionReleasesReadyBindingsAndDeferredResources)
{
  Fixture fixture(1);
  const auto ready = fixture.Source();
  ASSERT_EQ(fixture.CompleteUpload(ready), VulkanGuiTextureResolverPollStatus::READY);
  auto readyLease = fixture.resolver->Resolve(ready);
  ASSERT_EQ(readyLease.status, VulkanGuiTextureResolveStatus::READY);

  const auto deferred = fixture.Source();
  ASSERT_EQ(fixture.resolver->Resolve(deferred).status, VulkanGuiTextureResolveStatus::PENDING);
  for (int poll = 0; poll < 4 && fixture.resolver->State(deferred.Identity()) ==
                                     VulkanGuiTextureResolverEntryState::UPLOAD_PENDING;
       ++poll)
  {
    fixture.state.command.counter = fixture.completion->LastAllocatedValue();
    static_cast<void>(fixture.resolver->Poll());
  }
  ASSERT_EQ(fixture.resolver->State(deferred.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(fixture.descriptors->Outstanding(), 1U);

  readyLease.lease = {};
  fixture.resolver.reset();
  EXPECT_EQ(fixture.descriptors->Outstanding(), 0U);
  EXPECT_EQ(fixture.state.imageDestroys, 2);
}

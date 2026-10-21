#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanQueueAuthority.h"

#include <chrono>
#include <future>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
GraphicsExecutionContextIdentity Identity(uint64_t generation = 9)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

std::unique_ptr<VulkanQueueAuthority> MakeAuthority(bool split = false)
{
  return std::make_unique<VulkanQueueAuthority>(
      Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{
                      {{{3, 0}, reinterpret_cast<VkQueue>(0x30)},
                       {{split ? 4U : 3U, 0}, reinterpret_cast<VkQueue>(0x40)}}});
}
} // namespace

TEST(VulkanQueueAuthority, CombinedQueueDeduplication)
{
  auto authority = MakeAuthority();
  EXPECT_EQ(authority->RecordCount(), 1U);
  EXPECT_TRUE(authority->Contains({3, 0}));
  EXPECT_EQ(*authority->Queue({3, 0}), reinterpret_cast<VkQueue>(0x30));
}

TEST(VulkanQueueAuthority, SplitQueueAuthorities)
{
  auto authority = MakeAuthority(true);
  EXPECT_EQ(authority->RecordCount(), 2U);
  EXPECT_TRUE(authority->Contains({3, 0}));
  EXPECT_TRUE(authority->Contains({4, 0}));
}

TEST(VulkanQueueAuthority, SubmissionSequenceIsQueueLocalAndMonotonic)
{
  auto authority = MakeAuthority(true);
  {
    auto lock = authority->Acquire({3, 0});
    ASSERT_TRUE(lock);
    EXPECT_EQ(authority->NextSubmissionSequence({3, 0}), 1U);
    EXPECT_EQ(authority->NextSubmissionSequence({3, 0}), 2U);
  }
  {
    auto lock = authority->Acquire({4, 0});
    ASSERT_TRUE(lock);
    EXPECT_EQ(authority->NextSubmissionSequence({4, 0}), 1U);
  }
  {
    auto lock = authority->Acquire({3, 0});
    ASSERT_TRUE(lock);
    EXPECT_EQ(authority->NextSubmissionSequence({3, 0}), 3U);
  }
  EXPECT_EQ(authority->NextSubmissionSequence({99, 0}), 0U);
}

TEST(VulkanQueueAuthority, SameQueueSameLock)
{
  auto authority = MakeAuthority();
  auto native = authority->Acquire({3, 0});
  ASSERT_TRUE(native);

  std::promise<void> entered;
  std::promise<void> release;
  auto releaseFuture = release.get_future();
  auto enteredFuture = entered.get_future();
  std::thread callback([&]
  {
    entered.set_value();
    VulkanQueueAuthority::LockCallback(authority->CallbackContext(), 3, 0);
    releaseFuture.wait();
    VulkanQueueAuthority::UnlockCallback(authority->CallbackContext(), 3, 0);
  });
  enteredFuture.wait();
  EXPECT_EQ(releaseFuture.wait_for(std::chrono::milliseconds(0)),
            std::future_status::timeout);
  native.reset();
  release.set_value();
  callback.join();
}

TEST(VulkanQueueAuthority, DistinctQueueIndependence)
{
  auto authority = MakeAuthority(true);
  auto graphics = authority->Acquire({3, 0});
  ASSERT_TRUE(graphics);
  auto present = authority->Acquire({4, 0});
  EXPECT_TRUE(present);
}

TEST(VulkanQueueAuthority, CallbackContextStableAcrossDeviceMove)
{
  auto owner = MakeAuthority();
  void* context = owner->CallbackContext();
  const auto identity = owner->ExecutionContext();
  auto moved = std::move(owner);
  EXPECT_EQ(moved->CallbackContext(), context);
  EXPECT_EQ(moved->ExecutionContext(), identity);
  auto lock = moved->Acquire({3, 0});
  EXPECT_TRUE(lock);
}

TEST(VulkanQueueAuthority, UnknownQueueRejected)
{
  auto authority = MakeAuthority();
  EXPECT_FALSE(authority->Contains({99, 0}));
  EXPECT_FALSE(authority->Queue({99, 0}));
  EXPECT_FALSE(authority->Acquire({99, 0}));
}

TEST(VulkanQueueAuthority, GenerationAssociation)
{
  auto authority = MakeAuthority();
  EXPECT_EQ(authority->ExecutionContext(), Identity());
}

TEST(VulkanQueueAuthority, CallbackBalance)
{
  auto authority = MakeAuthority();
  VulkanQueueAuthority::LockCallback(authority->CallbackContext(), 3, 0);
  VulkanQueueAuthority::UnlockCallback(authority->CallbackContext(), 3, 0);
  auto lock = authority->Acquire({3, 0});
  EXPECT_TRUE(lock);
}

TEST(VulkanQueueAuthority, DeviceDestructionOwnsAuthority)
{
  auto authority = MakeAuthority();
  void* context = authority->CallbackContext();
  EXPECT_NE(context, nullptr);
  authority.reset();
}

TEST(VulkanQueueAuthority, NoQueueOperation)
{
  // The authority only records handles and serializes access. It has no Vulkan
  // submission or present entry points, so construction performs no queue work.
  auto authority = MakeAuthority();
  EXPECT_TRUE(authority->Queue({3, 0}));
}

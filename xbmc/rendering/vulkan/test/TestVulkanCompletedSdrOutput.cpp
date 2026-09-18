#include "rendering/vulkan/VulkanCompletedSdrOutput.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanCompletedSdrOutputTest, EmptyPublicationHasNoReadableOutput)
{
  VulkanCompletedSdrOutputPublication publication;
  VulkanCompletedSdrOutputReadLease lease;
  EXPECT_FALSE(publication.AcquireRead(lease));
  EXPECT_FALSE(lease.IsValid());
  EXPECT_FALSE(publication.Retire());
}

TEST(VulkanCompletedSdrOutputTest, IncompleteCandidateCannotBePublished)
{
  VulkanCompletedSdrOutputPublication publication;
  EXPECT_FALSE(publication.Publish(VulkanCompletedSdrOutput{}));
  EXPECT_FALSE(publication.Current().has_value());
}

TEST(VulkanCompletedSdrOutputTest, InvalidReadLeaseReleaseIsHarmless)
{
  VulkanCompletedSdrOutputReadLease lease;
  lease.Release();
  EXPECT_FALSE(lease.IsValid());
}

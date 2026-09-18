#include "rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{10}, 11};
}

TEST(VulkanSdrWaylandPresentationCoordinatorTest, EmptyPublicationIsRejectedBeforeAcquire)
{
  VulkanWaylandPresentationTarget target;
  VulkanCommandPool commandPool;
  VulkanQueueAuthority queueAuthority(Identity, {});
  VulkanCompletionAuthority completion(VK_NULL_HANDLE, queueAuthority, Identity, {0, 0});
  VulkanSdrWaylandPresentationCoordinator coordinator(
      target, commandPool, completion, queueAuthority, {0, 0}, Identity);
  VulkanCompletedSdrOutputPublication publication;
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &publication;
  EXPECT_EQ(coordinator.Present(request).result,
            VulkanSdrWaylandPresentationResult::STALE_SOURCE);
  EXPECT_FALSE(coordinator.IsPending());
}

TEST(VulkanSdrWaylandPresentationCoordinatorTest, NullPublicationIsRejectedBeforeAcquire)
{
  VulkanWaylandPresentationTarget target;
  VulkanCommandPool commandPool;
  VulkanQueueAuthority queueAuthority(Identity, {});
  VulkanCompletionAuthority completion(VK_NULL_HANDLE, queueAuthority, Identity, {0, 0});
  VulkanSdrWaylandPresentationCoordinator coordinator(
      target, commandPool, completion, queueAuthority, {0, 0}, Identity);
  VulkanSdrWaylandPresentationRequest request;
  EXPECT_EQ(coordinator.Present(request).result,
            VulkanSdrWaylandPresentationResult::STALE_SOURCE);
}

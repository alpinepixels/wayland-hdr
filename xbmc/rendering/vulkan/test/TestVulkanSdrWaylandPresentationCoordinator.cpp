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
  request.diagnosticOpportunityIdentity = 1234;
  const auto receipt = coordinator.Present(request);
  EXPECT_EQ(receipt.result, VulkanSdrWaylandPresentationResult::STALE_SOURCE);
  EXPECT_EQ(receipt.diagnosticBlocker, VulkanSdrPresentationBlocker::NO_PUBLICATION);
  EXPECT_EQ(receipt.diagnosticOpportunityIdentity, 1234U);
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
  request.diagnosticOpportunityIdentity = 5678;
  const auto receipt = coordinator.Present(request);
  EXPECT_EQ(receipt.result, VulkanSdrWaylandPresentationResult::STALE_SOURCE);
  EXPECT_EQ(receipt.diagnosticBlocker, VulkanSdrPresentationBlocker::PUBLICATION_POINTER_MISSING);
  EXPECT_EQ(receipt.diagnosticOpportunityIdentity, 5678U);
}

TEST(VulkanSdrWaylandPresentationCoordinatorTest, PresentationGuardRejectsPackedTenBitAndPq)
{
  VulkanWaylandOutputRealization sdr;
  sdr.format = VK_FORMAT_B8G8R8A8_UNORM;
  sdr.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  sdr.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  sdr.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  sdr.transfer = KODI::VIDEO::OutputColorTransfer::SDR;
  EXPECT_TRUE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));

  sdr.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_B8G8R8A8_UNORM));

  sdr.format = VK_FORMAT_B8G8R8A8_UNORM;
  sdr.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  sdr.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  sdr.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));
}

TEST(VulkanSdrWaylandPresentationCoordinatorTest, PresentationGuardFollowsColorAuthority)
{
  VulkanWaylandOutputRealization sdr;
  sdr.format = VK_FORMAT_B8G8R8A8_UNORM;
  sdr.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  sdr.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  sdr.transfer = KODI::VIDEO::OutputColorTransfer::SDR;

  sdr.wsiColorAuthority = VulkanWaylandWsiColorAuthority::SRGB_UNMANAGED_NONE;
  sdr.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  EXPECT_TRUE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));
  sdr.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));

  sdr.wsiColorAuthority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
  sdr.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));

  sdr.wsiColorAuthority = VulkanWaylandWsiColorAuthority::WSI_MANAGED;
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(
      sdr, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));
}

TEST(VulkanSdrWaylandPresentationCoordinatorTest, LinearStorageCannotUseLegacySdrPresentation)
{
  VulkanWaylandOutputRealization linear;
  linear.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  linear.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  linear.storagePrecision = VulkanWaylandStoragePrecision::FLOAT16;
  linear.channelDepth = 16;
  linear.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
  linear.quantisationOwner = VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT;
  linear.ditherPolicy = VulkanWaylandDitherPolicy::NONE;
  ASSERT_TRUE(linear.IsLinearSdrStorage());
  EXPECT_FALSE(IsVulkanSdrPresentationCompatible(linear, linear.format, linear.format));
}

#include "rendering/vulkan/VulkanWaylandPresentationExecutor.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING;

namespace
{
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                                GraphicsPhysicalDeviceIdentity{10}, 11};
}

TEST(VulkanWaylandPresentationExecutorTest,
     GenericSdrSubmissionCarriesExactSourceFeedbackAndWsiIdentity)
{
  VulkanCompletedSdrOutput output;
  output.videoSourceIdentity = VideoPictureIdentity{8, 290, 9};

  VulkanWaylandAcquiredImage acquired;
  acquired.index = 2;
  acquired.swapchainGeneration = 7;
  acquired.imageGeneration = 31;

  VulkanWaylandPresentOperation operation;
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  operation.result = VK_SUCCESS;
  operation.releaseFenceRequired = true;
  operation.identity = {Identity, 5, 7, 31, 901};

  const auto facts = MakeSdrVideoWsiSubmissionFacts(output, 4401, acquired, operation);
  ASSERT_TRUE(facts);
  EXPECT_EQ((*facts)[0], 8U);
  EXPECT_EQ((*facts)[1], 290U);
  EXPECT_EQ((*facts)[2], 9U);
  EXPECT_EQ((*facts)[3], 0U); // No work ticket is carried by this output contract.
  EXPECT_EQ((*facts)[4], 0U);
  EXPECT_EQ((*facts)[5], 4401U);
  EXPECT_EQ((*facts)[6], 901U);
  EXPECT_EQ((*facts)[7], 5U);
  EXPECT_EQ((*facts)[8], 7U);
  EXPECT_EQ((*facts)[9], 2U);
  EXPECT_EQ((*facts)[10], 31U);
  EXPECT_EQ((*facts)[11], static_cast<uint32_t>(VK_SUCCESS) | (uint64_t{1} << 34U));
}

TEST(VulkanWaylandPresentationExecutorTest,
     SourceCorrelatedSubmissionRejectsMissingOrMismatchedEvidence)
{
  VulkanCompletedSdrOutput output;
  output.videoSourceIdentity = VideoPictureIdentity{8, 290, 9};
  VulkanWaylandAcquiredImage acquired{2, VK_NULL_HANDLE, 7, 31};
  VulkanWaylandPresentOperation operation;
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  operation.identity = {Identity, 5, 7, 31, 901};

  EXPECT_FALSE(MakeSdrVideoWsiSubmissionFacts(output, 0, acquired, operation));

  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
  EXPECT_FALSE(MakeSdrVideoWsiSubmissionFacts(output, 4401, acquired, operation));

  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  operation.identity.imageGeneration = 32;
  EXPECT_FALSE(MakeSdrVideoWsiSubmissionFacts(output, 4401, acquired, operation));

  operation.identity.imageGeneration = 31;
  output.videoSourceIdentity.reset(); // GUI-only output cannot masquerade as a video submission.
  EXPECT_FALSE(MakeSdrVideoWsiSubmissionFacts(output, 4401, acquired, operation));
}

TEST(VulkanWaylandPresentationExecutorTest, SdrPermitSettlementRequiresExactNativeReceipt)
{
  using Result = KODI::VIDEO::VideoPresentationIssueResult;
  const VulkanWaylandPresentOperationIdentity attempted{Identity, 5, 7, 31, 901};
  VulkanWaylandPresentOperation operation;
  operation.identity = attempted;
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  operation.result = VK_SUCCESS;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation), Result::ACCEPTED);
  operation.result = VK_SUBOPTIMAL_KHR;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation), Result::ACCEPTED);
  operation.result = VK_ERROR_OUT_OF_DATE_KHR;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation), Result::UNCERTAIN);
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation), Result::UNCERTAIN);
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation),
            Result::DEFINITIVELY_NOT_SUBMITTED);
  EXPECT_EQ(ClassifySdrVideoPresentationIssue({}, {}), Result::DEFINITIVELY_NOT_SUBMITTED);
  operation.enqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  operation.result = VK_SUCCESS;
  ++operation.identity.serial;
  EXPECT_EQ(ClassifySdrVideoPresentationIssue(attempted, operation), Result::UNCERTAIN);
}

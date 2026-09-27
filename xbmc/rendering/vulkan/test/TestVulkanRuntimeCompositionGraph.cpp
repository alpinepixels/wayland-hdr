#include "../VulkanRuntimeCompositionGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
KODI::VIDEO::OutputRealizationIntent Intent(
    KODI::VIDEO::OutputColorTransfer transfer,
    std::optional<KODI::VIDEO::OutputColorPrimaries> primaries)
{
  KODI::VIDEO::OutputRealizationIntent intent;
  intent.policy = {1, 1};
  intent.transfer = transfer;
  intent.outputPrimaries = primaries;
  return intent;
}
} // namespace

TEST(VulkanRuntimeCompositionGraphTest, SelectsOnlyExplicitSupportedTransferPrimariesPairs)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::VIDEO::OutputColorTransfer;

  const auto sdr = ResolveVulkanCompositionWorkingDomain(
      Intent(OutputColorTransfer::SDR, OutputColorPrimaries::BT709));
  ASSERT_TRUE(sdr.IsValid());
  EXPECT_EQ(sdr.domain.mode, VulkanCompositionWorkingMode::SDR_LINEAR_BT709);

  const auto pq = ResolveVulkanCompositionWorkingDomain(
      Intent(OutputColorTransfer::PQ, OutputColorPrimaries::BT2020));
  ASSERT_TRUE(pq.IsValid());
  EXPECT_EQ(pq.domain.mode, VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(pq.domain.policy, (KODI::VIDEO::OutputPolicyGenerationIdentity{1, 1}));

  for (const auto& unsupported : {
           Intent(OutputColorTransfer::PQ, OutputColorPrimaries::BT709),
           Intent(OutputColorTransfer::PQ, std::nullopt),
           Intent(OutputColorTransfer::SDR, OutputColorPrimaries::BT2020),
           Intent(OutputColorTransfer::HLG, OutputColorPrimaries::BT2020),
           Intent(static_cast<OutputColorTransfer>(-1), OutputColorPrimaries::BT709),
           Intent(OutputColorTransfer::SDR,
                  static_cast<OutputColorPrimaries>(-1))})
  {
    EXPECT_FALSE(ResolveVulkanCompositionWorkingDomain(unsupported).IsValid());
  }
}

TEST(VulkanRuntimeCompositionGraphTest, SelectionRetainsTheIntentPolicyGeneration)
{
  auto first = Intent(KODI::VIDEO::OutputColorTransfer::PQ,
                      KODI::VIDEO::OutputColorPrimaries::BT2020);
  first.policy.generation = 7;
  auto second = first;
  second.policy.generation = 8;

  const auto firstDomain = ResolveVulkanCompositionWorkingDomain(first);
  const auto secondDomain = ResolveVulkanCompositionWorkingDomain(second);
  ASSERT_TRUE(firstDomain.IsValid());
  ASSERT_TRUE(secondDomain.IsValid());
  EXPECT_EQ(firstDomain.domain.mode, secondDomain.domain.mode);
  EXPECT_NE(firstDomain.domain.policy, secondDomain.domain.policy);
  EXPECT_EQ(firstDomain.domain.policy.generation, 7U);
  EXPECT_EQ(secondDomain.domain.policy.generation, 8U);
}

TEST(VulkanRuntimeCompositionGraphTest, RejectsInvalidExtentBeforeNativeCreation)
{
  VulkanRuntimeFoundation foundation;
  VulkanRuntimeCompositionGraphInput input{foundation, nullptr, {}, 1, {}, {}, {}, {}, {}, {}};
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeCompositionGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeCompositionGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}

#include "VulkanNativeRuntimeTestSupport.h"
#include "../VulkanRuntimeSdrOutputGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeSdrOutputGraphTest, RejectsInvalidRealizationBeforeNativeCreation)
{
  TEST::NativeGraphState state;
  auto validRuntime = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(validRuntime.Succeeded());
  ASSERT_NE(validRuntime.bundle, nullptr);
  ASSERT_NE(validRuntime.bundle->CompositionGraph(), nullptr);

  VulkanRuntimeFoundation foundation;
  VulkanRuntimeSdrOutputGraphInput input{foundation, *validRuntime.bundle->CompositionGraph(),
                                         {}, {}, 0};
  input.extent = {1, 1};
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeSdrOutputGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}

TEST(VulkanRuntimeSdrOutputGraphTest, ConstructsOnlyFusedPipelinesAndBalancesDestruction)
{
  TEST::NativeGraphState state;
  auto runtime = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(runtime.Succeeded());
  auto& bundle = *runtime.bundle;
  ASSERT_NE(bundle.OutputGraph(), nullptr);
  ASSERT_NE(bundle.CompositionGraph(), nullptr);
  const auto creates = state.draw.pipelineCreate;
  const auto destroys = state.draw.pipelineDestroy;
  const auto images = state.draw.imageCreate;
  const auto imageDestroys = state.draw.imageDestroy;
  const auto views = state.draw.viewCreate;
  const auto viewDestroys = state.draw.viewDestroy;
  const auto allocations = state.draw.memoryAllocate;
  const auto frees = state.draw.memoryFree;
  const auto apis = TEST::NativeApis();
  VulkanRuntimeSdrOutputGraphInput input{*bundle.Foundation(), *bundle.CompositionGraph(),
                                        bundle.OutputGraph()->Realization(), {64, 36}, 71,
                                        TEST::PipelineApi(), TEST::ImageApi(),
                                        TEST::OffscreenApi(), apis.output, apis.descriptors};
  input.fusedOutputApi = apis.fusedOutput;
  auto [status, graph] = VulkanRuntimeSdrOutputGraph::Create(input);
  ASSERT_EQ(status, VulkanRuntimeSdrOutputGraphStatus::SUCCESS);
  ASSERT_TRUE(graph);
  EXPECT_EQ(state.draw.pipelineCreate - creates, 3);
  EXPECT_EQ(state.draw.imageCreate - images, 1);
  EXPECT_TRUE(graph->NormalExecutionIdle());
  EXPECT_NE(&graph->FusedExecutor(), &graph->FusedPreparationExecutor());
  EXPECT_EQ(graph->FusedPreparationExecutor().State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(graph->HasOutstandingOwnership());
  EXPECT_EQ(graph->Targets().TargetCount(), 1U);
  graph.reset();
  EXPECT_EQ(state.draw.pipelineDestroy - destroys, 3);
  EXPECT_EQ(state.draw.imageDestroy - imageDestroys, state.draw.imageCreate - images);
  EXPECT_EQ(state.draw.viewDestroy - viewDestroys, state.draw.viewCreate - views);
  EXPECT_EQ(state.draw.memoryFree - frees, state.draw.memoryAllocate - allocations);
}

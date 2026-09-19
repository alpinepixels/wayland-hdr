#include "../VulkanVideoRenderer.h"

#include <atomic>
#include <memory>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanVideoRendererTest, RequiresAnExplicitRuntimeContext)
{
  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, {}), nullptr);
}

TEST(VulkanVideoRendererTest, RejectsAnInvalidatedBorrowedRuntime)
{
  auto token = std::make_shared<std::atomic_bool>(false);
  VIDEOPLAYER::RendererCreationContext context{
      reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1)), token};

  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, context), nullptr);
}

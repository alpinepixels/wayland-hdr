#include "../VulkanNativeRuntimeBuilder.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanNativeRuntimeBuilderTest, RejectsMissingAdmissionDisplayBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

TEST(VulkanNativeRuntimeBuilderTest, RejectsMissingSurfaceBeforeFoundation)
{
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.display = reinterpret_cast<wl_display*>(0x1);
  const auto result = VulkanNativeRuntimeBuilder::Create(facts);
  EXPECT_EQ(result.status, VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS);
  EXPECT_FALSE(result.bundle);
}

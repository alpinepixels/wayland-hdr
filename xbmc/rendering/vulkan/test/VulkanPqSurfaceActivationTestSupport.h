#pragma once

#include "rendering/vulkan/wayland/VulkanPqSurfaceActivation.h"

#include <gtest/gtest.h>

class VulkanPqSurfaceActivationTest : public ::testing::Test
{
};

namespace KODI::RENDERING::VULKAN
{
VulkanPqSurfaceActivationIdentity MakePqSurfaceActivationIdentity(
    uint64_t candidate = 1,
    uint64_t runtimeGeneration = 2,
    uint64_t surfaceGeneration = 3,
    uint64_t drawableGeneration = 4,
    uint64_t presentationGeneration = 5,
    uint64_t swapchainGeneration = 6);
} // namespace KODI::RENDERING::VULKAN

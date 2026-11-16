#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeBundle;

namespace TEST
{
struct NativeGraphState;
}

KODI::VIDEO::OutputImageDescriptionContract MakePqDescriptionContract(
    KODI::VIDEO::OutputColorRange range = KODI::VIDEO::OutputColorRange::FULL);
KODI::VIDEO::VideoOutputColorState MakePqOutputState();

// Shared by the output-policy and runtime-controller fixtures. This version models Vulkan's
// two-call surface-format query contract, including a zero-capacity second call.
VKAPI_ATTR VkResult VKAPI_CALL PackedTenBitPqSurfaceFormatsWithCapacityCheck(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* count,
    VkSurfaceFormatKHR* formats);

bool AdvanceToPendingPresentation(VulkanRuntimeBundle& bundle,
                                 TEST::NativeGraphState& state,
                                 unsigned int expectedPresentCount);
bool DrainBundle(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state);
bool ProgressPqUntilPublished(VulkanRuntimeBundle& bundle);
bool CompleteCompositionAndAdvance(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state);
} // namespace KODI::RENDERING::VULKAN

#include "VulkanNativeRuntimeTestUtilities.h"

#include "../VulkanRuntimeBundle.h"
#include "VulkanNativeGraphTestFixture.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
KODI::VIDEO::OutputImageDescriptionContract MakePqDescriptionContract(
    KODI::VIDEO::OutputColorRange range)
{
  return {KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020,
          KODI::VIDEO::OutputColorTransfer::PQ, range, {}};
}

KODI::VIDEO::VideoOutputColorState MakePqOutputState()
{
  KODI::VIDEO::VideoOutputColorState state;
  state.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  state.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  state.renderTarget.peakLuminanceNits = 1000.0F;
  state.renderTarget.luminanceSource = KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  state.outputSignal.decision = KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
  return state;
}

VKAPI_ATTR VkResult VKAPI_CALL PackedTenBitPqSurfaceFormatsWithCapacityCheck(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  if (*count == 0)
    return VK_INCOMPLETE;
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 1;
  return VK_SUCCESS;
}

bool AdvanceToPendingPresentation(VulkanRuntimeBundle& bundle,
                                 TEST::NativeGraphState& state,
                                 unsigned int expectedPresentCount)
{
  for (unsigned int i = 0; i < 32 && state.presents == expectedPresentCount; ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    bundle.ProgressNativeFrameWork();
    static_cast<void>(bundle.PresentCompletedNativeFrame());
  }
  return state.presents == expectedPresentCount + 1 &&
         bundle.PresentationGraph()->Coordinator().IsPending();
}

bool DrainBundle(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state)
{
  for (unsigned int i = 0; i < 64 && !bundle.IsQuiescent(); ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(bundle.ProgressQuiesce());
  }
  return bundle.IsQuiescent();
}

bool ProgressPqUntilPublished(VulkanRuntimeBundle& bundle)
{
  for (unsigned int i = 0; i < 16 && !bundle.PqOutputGraph()->Publication().HasCurrent(); ++i)
    bundle.ProgressNativeFrameWork();
  return bundle.PqOutputGraph()->Publication().HasCurrent();
}

bool CompleteCompositionAndAdvance(VulkanRuntimeBundle& bundle, TEST::NativeGraphState& state)
{
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto status = bundle.FrameCoordinator()->Reconcile();
  return status == VulkanRuntimeFrameCoordinatorStatus::PENDING ||
         status == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE ||
         status == VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
}
} // namespace KODI::RENDERING::VULKAN

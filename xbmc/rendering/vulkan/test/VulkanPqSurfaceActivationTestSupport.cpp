#include "VulkanPqSurfaceActivationTestSupport.h"

namespace KODI::RENDERING::VULKAN
{
VulkanPqSurfaceActivationIdentity MakePqSurfaceActivationIdentity(
    uint64_t candidate,
    uint64_t runtimeGeneration,
    uint64_t surfaceGeneration,
    uint64_t drawableGeneration,
    uint64_t presentationGeneration,
    uint64_t swapchainGeneration)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  const PresentationSurfaceIdentity surface{surfaceGeneration};
  const PresentationDrawableGeneration drawable{drawableGeneration};
  const OutputOwnerInstanceIdentity candidateIdentity{candidate};
  const OutputPolicyGenerationIdentity policy{7, 8};
  const WaylandCandidateImageDescriptionIdentity description{
      candidateIdentity, runtimeGeneration, policy, 9, 10, 11, 12, surface, drawable};
  const KODI::RENDERING::GraphicsExecutionContextIdentity execution{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{13}, 14};
  const VulkanWaylandPresentationTargetIdentity target{
      surface, drawable, presentationGeneration, swapchainGeneration, execution};
  return {description, target};
}
} // namespace KODI::RENDERING::VULKAN

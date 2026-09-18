#include "rendering/vulkan/VulkanWaylandSurfaceOwner.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkInstance Instance = reinterpret_cast<VkInstance>(0x11);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x12);
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{4}, 8};
int createCalls{};
int destroyCalls{};

VKAPI_ATTR VkResult VKAPI_CALL CreateSurface(VkInstance,
                                              const VkWaylandSurfaceCreateInfoKHR*,
                                              const VkAllocationCallbacks*, VkSurfaceKHR* surface)
{
  ++createCalls;
  *surface = Surface;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySurface(VkInstance, VkSurfaceKHR,
                                           const VkAllocationCallbacks*)
{
  ++destroyCalls;
}
} // namespace

TEST(TestVulkanWaylandSurfaceOwner, OwnsOnlyCreatedSurfaceAndPreservesBorrowedHandles)
{
  createCalls = 0;
  destroyCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 17, Identity, {}, {}, {}};
  ASSERT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::SUCCESS);
  EXPECT_EQ(createCalls, 1);
  EXPECT_EQ(owner.Surface(), Surface);
  EXPECT_EQ(owner.SurfaceGeneration(), 17U);
  EXPECT_EQ(owner.Display(), request.display);
  EXPECT_EQ(owner.WaylandSurface(), request.surface);
  owner.Destroy();
  EXPECT_EQ(destroyCalls, 1);
  EXPECT_FALSE(owner.IsValid());
}

TEST(TestVulkanWaylandSurfaceOwner, InvalidRequestDoesNotCallNativeApi)
{
  createCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  VulkanWaylandSurfaceRequest request{};
  EXPECT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::INVALID_REQUEST);
  EXPECT_EQ(createCalls, 0);
}

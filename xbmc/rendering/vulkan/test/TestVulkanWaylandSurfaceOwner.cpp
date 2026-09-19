#include "rendering/vulkan/VulkanWaylandSurfaceOwner.h"

#include <gtest/gtest.h>

#include <utility>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::WINDOWING;

namespace
{
const VkInstance Instance = reinterpret_cast<VkInstance>(0x11);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x12);
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{4}, 8};
int createCalls{};
int destroyCalls{};

KODI::WINDOWING::PresentationGeometry ValidGeometry()
{
  KODI::WINDOWING::PresentationGeometry geometry;
  geometry.configuredExtent.Set(1, 1);
  geometry.logicalSurfaceExtent.Set(1, 1);
  geometry.drawableExtent.Set(1, 1);
  geometry.scale = 1.0;
  geometry.generation = KODI::WINDOWING::PresentationGeneration{17};
  geometry.drawableGeneration = KODI::WINDOWING::PresentationDrawableGeneration{4};
  return geometry;
}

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

TEST(TestVulkanWaylandSurfaceOwner, AcceptsIndependentGeometryRevision)
{
  createCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 3, Identity,
                                      PresentationSurfaceIdentity{3},
                                      PresentationDrawableGeneration{4}, ValidGeometry()};
  ASSERT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::SUCCESS);
  EXPECT_EQ(createCalls, 1);
}

TEST(TestVulkanWaylandSurfaceOwner, RejectsMismatchedSurfaceIdentityGeneration)
{
  createCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  auto geometry = ValidGeometry();
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 3, Identity,
                                      PresentationSurfaceIdentity{9},
                                      PresentationDrawableGeneration{4}, geometry};
  EXPECT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::INVALID_REQUEST);
  EXPECT_EQ(createCalls, 0);
}

TEST(TestVulkanWaylandSurfaceOwner, RejectsMismatchedDrawableGeneration)
{
  createCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  auto geometry = ValidGeometry();
  geometry.drawableGeneration = PresentationDrawableGeneration{8};
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 3, Identity,
                                      PresentationSurfaceIdentity{3},
                                      PresentationDrawableGeneration{4}, geometry};
  EXPECT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::INVALID_REQUEST);
  EXPECT_EQ(createCalls, 0);
}

TEST(TestVulkanWaylandSurfaceOwner, MoveTransfersSurfaceScopedLifetime)
{
  createCalls = 0;
  destroyCalls = 0;
  VulkanWaylandSurfaceOwner owner;
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 3, Identity,
                                      PresentationSurfaceIdentity{3},
                                      PresentationDrawableGeneration{4}, ValidGeometry()};
  ASSERT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::SUCCESS);

  const auto nativeSurface = owner.Surface();
  VulkanWaylandSurfaceOwner successor{std::move(owner)};
  EXPECT_FALSE(owner.IsValid());
  EXPECT_TRUE(successor.IsValid());
  EXPECT_EQ(successor.Surface(), nativeSurface);
  EXPECT_EQ(successor.WaylandSurface(), request.surface);
  EXPECT_EQ(successor.SurfaceIdentity(), request.surfaceIdentity);
  EXPECT_EQ(successor.ExecutionContext(), request.executionContext);
  EXPECT_EQ(destroyCalls, 0);

  successor.Destroy();
  EXPECT_EQ(destroyCalls, 1);
}

TEST(TestVulkanWaylandSurfaceOwner, NewOwnerAfterRetirementCreatesNewSurface)
{
  createCalls = 0;
  destroyCalls = 0;
  VulkanWaylandSurfaceRequest request{Instance, reinterpret_cast<wl_display*>(0x21),
                                      reinterpret_cast<wl_surface*>(0x22), 3, Identity,
                                      PresentationSurfaceIdentity{3},
                                      PresentationDrawableGeneration{4}, ValidGeometry()};
  {
    VulkanWaylandSurfaceOwner owner;
    ASSERT_EQ(owner.Create(request, {CreateSurface, DestroySurface}),
              VulkanWaylandSurfaceStatus::SUCCESS);
  }
  VulkanWaylandSurfaceOwner successor;
  ASSERT_EQ(successor.Create(request, {CreateSurface, DestroySurface}),
            VulkanWaylandSurfaceStatus::SUCCESS);
  EXPECT_EQ(createCalls, 2);
  successor.Destroy();
  EXPECT_EQ(destroyCalls, 2);
}

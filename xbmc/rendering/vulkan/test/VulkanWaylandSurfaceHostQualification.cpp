#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanWaylandSurfaceFacts.h"

#include <algorithm>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr auto ExpectedIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);

struct WaylandObjects
{
  wl_display* display{};
  wl_registry* registry{};
  wl_compositor* compositor{};
  wl_surface* surface{};
};

void RegistryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface,
                    uint32_t version)
{
  auto& objects = *static_cast<WaylandObjects*>(data);
  if (std::string_view(interface) == wl_compositor_interface.name)
  {
    objects.compositor = static_cast<wl_compositor*>(wl_registry_bind(
        registry, name, &wl_compositor_interface, std::min(version, 4U)));
  }
}

void RegistryRemove(void*, wl_registry*, uint32_t) {}

std::string IdentityText(GraphicsPhysicalDeviceIdentity identity)
{
  if (!identity.IsValid())
    return "invalid";
  return std::to_string(static_cast<uint32_t>(identity.value >> 32U) - 1U) + ':' +
         std::to_string(static_cast<uint32_t>(identity.value) - 1U);
}

std::string_view FormatClass(VulkanSurfaceFormatClass value)
{
  switch (value)
  {
    case VulkanSurfaceFormatClass::UNORM8:
      return "UNORM8";
    case VulkanSurfaceFormatClass::SRGB8:
      return "SRGB8";
    case VulkanSurfaceFormatClass::PACKED10:
      return "PACKED10";
    case VulkanSurfaceFormatClass::FP16:
      return "FP16";
    case VulkanSurfaceFormatClass::OTHER:
      return "OTHER";
  }
  return "UNKNOWN";
}

std::string_view ColorSpaceName(VkColorSpaceKHR value)
{
  return VulkanSurfaceColorSpaceName(value);
}

std::string_view PresentModeName(VkPresentModeKHR value)
{
  switch (value)
  {
    case VK_PRESENT_MODE_IMMEDIATE_KHR:
      return "IMMEDIATE";
    case VK_PRESENT_MODE_MAILBOX_KHR:
      return "MAILBOX";
    case VK_PRESENT_MODE_FIFO_KHR:
      return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
      return "FIFO_RELAXED";
    default:
      return "OTHER";
  }
}

int Fail(std::string_view stage, std::string_view reason)
{
  std::cerr << "W1A_HOST_BLOCKED stage=" << stage << " reason=" << reason << '\n';
  return 1;
}

void PrintFeatures(VkFormat format, const VkFormatProperties& properties)
{
  const auto features = properties.optimalTilingFeatures;
  std::cout << "color_attachment="
            << ((features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0)
            << " sampled=" << ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0)
            << " transfer_src=" << ((features & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) != 0)
            << " transfer_dst=" << ((features & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) != 0)
            << " storage=" << ((features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0)
            << " linear_filter="
            << ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0)
            << " format=" << static_cast<int>(format);
}
} // namespace

int main()
{
  WaylandObjects wayland;
  wayland.display = wl_display_connect(nullptr);
  if (!wayland.display)
    return Fail("wayland_connected", "display_unavailable");
  std::cout << "W1A_STAGE wayland_connected display=yes\n";

  static constexpr wl_registry_listener registryListener{RegistryGlobal, RegistryRemove};
  wayland.registry = wl_display_get_registry(wayland.display);
  wl_registry_add_listener(wayland.registry, &registryListener, &wayland);
  if (wl_display_roundtrip(wayland.display) < 0 || !wayland.compositor)
  {
    wl_registry_destroy(wayland.registry);
    wl_display_disconnect(wayland.display);
    return Fail("surface_created", "compositor_unavailable");
  }
  wayland.surface = wl_compositor_create_surface(wayland.compositor);
  if (!wayland.surface)
  {
    wl_compositor_destroy(wayland.compositor);
    wl_registry_destroy(wayland.registry);
    wl_display_disconnect(wayland.display);
    return Fail("surface_created", "wl_surface_creation_failed");
  }
  std::cout << "W1A_STAGE surface_created qualifier_owned=yes\n";

  auto cleanupWayland = [&]
  {
    if (wayland.surface)
      wl_surface_destroy(wayland.surface);
    if (wayland.compositor)
      wl_compositor_destroy(wayland.compositor);
    if (wayland.registry)
      wl_registry_destroy(wayland.registry);
    if (wayland.display)
      wl_display_disconnect(wayland.display);
  };

  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), ExpectedIdentity);
  if (!foundation.Succeeded())
  {
    cleanupWayland();
    return Fail("canonical_device", "foundation_or_identity_mismatch");
  }
  const auto& selected = *foundation.deviceSelection.selected;
  std::cout << "W1A_STAGE canonical_device identity=" << IdentityText(selected.canonicalIdentity)
            << " name=" << selected.deviceName << " vendor=" << selected.vendorId
            << " device=" << selected.deviceId << " api=" << selected.apiVersion << '\n';

  auto createSurface = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(
      vkGetInstanceProcAddr(foundation.instance->Get(), "vkCreateWaylandSurfaceKHR"));
  auto destroySurface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(
      vkGetInstanceProcAddr(foundation.instance->Get(), "vkDestroySurfaceKHR"));
  if (!createSurface || !destroySurface)
  {
    cleanupWayland();
    return Fail("surface_created", "vulkan_wayland_entrypoints_unavailable");
  }
  VkWaylandSurfaceCreateInfoKHR surfaceInfo{};
  surfaceInfo.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
  surfaceInfo.display = wayland.display;
  surfaceInfo.surface = wayland.surface;
  VkSurfaceKHR vkSurface{};
  if (createSurface(foundation.instance->Get(), &surfaceInfo, nullptr, &vkSurface) != VK_SUCCESS)
  {
    cleanupWayland();
    return Fail("surface_created", "vkCreateWaylandSurfaceKHR_failed");
  }

  auto destroyVulkan = [&]
  {
    if (vkSurface)
      destroySurface(foundation.instance->Get(), vkSurface, nullptr);
  };

  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, wayland.display,
      {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, foundation.instance->Get());
  if (!deviceResult.device)
  {
    destroyVulkan();
    cleanupWayland();
    return Fail("surface_support", "canonical_device_creation_failed");
  }
  auto& device = *deviceResult.device;

  uint32_t familyCount{};
  vkGetPhysicalDeviceQueueFamilyProperties(selected.handle, &familyCount, nullptr);
  std::vector<VkQueueFamilyProperties> families(familyCount);
  vkGetPhysicalDeviceQueueFamilyProperties(selected.handle, &familyCount, families.data());
  bool graphicsSurface = false;
  bool anyPresent = false;
  for (uint32_t family = 0; family < familyCount; ++family)
  {
    VkBool32 supports = VK_FALSE;
    const auto result = vkGetPhysicalDeviceSurfaceSupportKHR(selected.handle, family, vkSurface,
                                                             &supports);
    if (result != VK_SUCCESS)
    {
      deviceResult.device.reset();
      destroyVulkan();
      cleanupWayland();
      return Fail("surface_support", "vkGetPhysicalDeviceSurfaceSupportKHR_failed");
    }
    std::cout << "W1A_QUEUE family=" << family << " graphics="
              << ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
              << " surface_present=" << (supports == VK_TRUE) << '\n';
    anyPresent = anyPresent || supports == VK_TRUE;
    graphicsSurface = graphicsSurface ||
                      (supports == VK_TRUE && family == device.GraphicsFamily());
  }
  std::cout << "W1A_STAGE surface_support graphics_family=" << device.GraphicsFamily()
            << " canonical_present_family=" << device.PresentFamily()
            << " graphics_surface_present=" << graphicsSurface
            << " any_surface_present=" << anyPresent << '\n';
  if (!graphicsSurface || !anyPresent)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("surface_support", "canonical_graphics_family_not_surface_present");
  }

  VkSurfaceCapabilitiesKHR capabilities{};
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(selected.handle, vkSurface, &capabilities) != VK_SUCCESS)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("capabilities", "surface_capabilities_query_failed");
  }
  std::cout << "W1A_STAGE capabilities minImageCount=" << capabilities.minImageCount
            << " maxImageCount=" << capabilities.maxImageCount
            << " currentExtent=" << capabilities.currentExtent.width << 'x'
            << capabilities.currentExtent.height << " minExtent=" << capabilities.minImageExtent.width
            << 'x' << capabilities.minImageExtent.height << " maxExtent="
            << capabilities.maxImageExtent.width << 'x' << capabilities.maxImageExtent.height
            << " maxLayers=" << capabilities.maxImageArrayLayers << " transforms=0x"
            << std::hex << capabilities.supportedTransforms << " currentTransform=0x"
            << capabilities.currentTransform << " compositeAlpha=0x"
            << capabilities.supportedCompositeAlpha << " usage=0x"
            << capabilities.supportedUsageFlags << std::dec << " fixed_extent="
            << IsFixedVulkanSurfaceExtent(capabilities) << '\n';

  uint32_t formatCount{};
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(selected.handle, vkSurface, &formatCount, nullptr) != VK_SUCCESS ||
      formatCount == 0)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("formats", "empty_surface_format_set");
  }
  std::vector<VkSurfaceFormatKHR> formats(formatCount);
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(selected.handle, vkSurface, &formatCount, formats.data()) != VK_SUCCESS)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("formats", "surface_format_query_failed");
  }
  for (const auto& format : formats)
  {
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(selected.handle, format.format, &properties);
    std::cout << "W1A_FORMAT format=" << static_cast<int>(format.format)
              << " colorspace=" << static_cast<uint32_t>(format.colorSpace) << ':'
              << ColorSpaceName(format.colorSpace) << " class="
              << FormatClass(ClassifyVulkanSurfaceFormat(format.format)) << ' ';
    PrintFeatures(format.format, properties);
    std::cout << " pq_colorspace=" << IsPqVulkanColorSpace(format.colorSpace)
              << " hlg_colorspace=" << IsHlgVulkanColorSpace(format.colorSpace)
              << " srgb_colorspace=" << IsSrgbNonlinearVulkanColorSpace(format.colorSpace)
              << '\n';
  }

  uint32_t modeCount{};
  if (vkGetPhysicalDeviceSurfacePresentModesKHR(selected.handle, vkSurface, &modeCount, nullptr) != VK_SUCCESS ||
      modeCount == 0)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("present_modes", "empty_present_mode_set");
  }
  std::vector<VkPresentModeKHR> modes(modeCount);
  if (vkGetPhysicalDeviceSurfacePresentModesKHR(selected.handle, vkSurface, &modeCount, modes.data()) != VK_SUCCESS)
  {
    deviceResult.device.reset();
    destroyVulkan();
    cleanupWayland();
    return Fail("present_modes", "present_mode_query_failed");
  }
  for (const auto mode : modes)
    std::cout << "W1A_PRESENT_MODE value=" << static_cast<int>(mode) << ':' << PresentModeName(mode)
              << '\n';

  std::cout << "W1A_CORRELATION SDR=multiple_candidates_BT1886_or_sRGB_or_linear_or_pass_through"
               " PQ=HDR10_ST2084_colorspace_candidates"
               " HLG=native_HDR10_HLG_colorspace_not_inferred_from_wayland_semantics"
               " PASS_THROUGH=surface_format_colorspace_available_but_not_selected"
               " range=native_surface_range_unproven quantisation=VkFormat_dependent"
               " dithering=destination_precision_dependent\n";
  std::cout << "W1A_HOST_PASS identity=" << IdentityText(selected.canonicalIdentity)
            << " formats=" << formats.size() << " present_modes=" << modes.size()
            << " swapchain_created=no\n";

  deviceResult.device.reset();
  destroyVulkan();
  cleanupWayland();
  return 0;
}

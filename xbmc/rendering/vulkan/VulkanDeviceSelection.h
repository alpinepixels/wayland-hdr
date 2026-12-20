/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "rendering/GraphicsPhysicalDeviceIdentity.h"
#include "rendering/GraphicsRenderDeviceInventory.h"

#include <optional>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanDeviceSelectionStatus
{
  SUCCESS_EXPECTED_MATCH,
  SUCCESS_SINGLE_PROVEN_DEVICE,
  SUCCESS_OFFLOAD_FIRST_PROVEN,
  NO_PHYSICAL_DEVICES,
  EXPECTED_IDENTITY_INVALID,
  EXPECTED_IDENTITY_NOT_FOUND,
  NO_PROVEN_DRM_IDENTITY,
  AMBIGUOUS_PROVEN_DEVICES,
};

// Who decides which GPU Kodi renders on.
//  FOLLOW_COMPOSITOR: render on the GPU the compositor reports (dmabuf feedback). Default.
//  OFFLOAD: the user asked for render offload (DRI_PRIME / __NV_PRIME_RENDER_OFFLOAD, as set by
//           prime-run or the desktop's "run on discrete GPU"). The compositor's GPU is then not a
//           render requirement; the loader/layers express the user's choice through enumeration
//           order, so the first DRM-proven device wins. The WSI copies frames to the compositor's
//           GPU (PRIME), so presentation still works.
//  USER_SELECTED: the user chose a GPU model in Settings. That GPU is the render requirement,
//           whether or not it drives the display; the WSI copies across GPUs as for OFFLOAD.
enum class VulkanDevicePlacement
{
  FOLLOW_COMPOSITOR,
  OFFLOAD,
  USER_SELECTED,
};

[[nodiscard]] const char* VulkanDevicePlacementName(VulkanDevicePlacement placement) noexcept;

// Reads the standard offload requests. Arguments are the raw environment values (may be null).
[[nodiscard]] VulkanDevicePlacement ResolveVulkanDevicePlacement(
    const char* driPrime, const char* nvPrimeRenderOffload) noexcept;

// The render-device requirement that follows from the placement: the compositor's GPU when
// following the compositor, none when offloading.
[[nodiscard]] std::optional<GraphicsPhysicalDeviceIdentity> RequiredRenderDeviceIdentity(
    VulkanDevicePlacement placement,
    std::optional<GraphicsPhysicalDeviceIdentity> compositorIdentity) noexcept;

struct VulkanPhysicalDeviceCandidate
{
  VkPhysicalDevice handle{};
  uint32_t apiVersion{};
  GraphicsPhysicalDeviceIdentity canonicalIdentity{};
  bool drmExtensionAdvertised{};
  bool hasRender{};
  std::string deviceName;
  uint32_t vendorId{};
  uint32_t deviceId{};
  VkPhysicalDeviceType deviceType{VK_PHYSICAL_DEVICE_TYPE_OTHER};

  [[nodiscard]] bool IsProven() const noexcept
  {
    return drmExtensionAdvertised && hasRender && canonicalIdentity.IsValid();
  }
};

struct VulkanDeviceSelectionResult
{
  VulkanDeviceSelectionStatus status{VulkanDeviceSelectionStatus::NO_PHYSICAL_DEVICES};
  std::optional<VulkanPhysicalDeviceCandidate> selected;

  [[nodiscard]] bool Succeeded() const noexcept { return selected.has_value(); }
};

[[nodiscard]] VulkanDeviceSelectionResult SelectPhysicalDevice(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    std::optional<GraphicsPhysicalDeviceIdentity> expectedIdentity,
    VulkanDevicePlacement placement = VulkanDevicePlacement::FOLLOW_COMPOSITOR);

// The device identity of the first usable GPU of this model, in enumeration order. Identical
// models are not distinguished. Used to turn the user's rendering-GPU choice into the render
// device requirement for this session.
[[nodiscard]] std::optional<GraphicsPhysicalDeviceIdentity> FindProvenModelIdentity(
    const std::vector<VulkanPhysicalDeviceCandidate>& candidates,
    GraphicsRenderDeviceModel model) noexcept;

} // namespace KODI::RENDERING::VULKAN

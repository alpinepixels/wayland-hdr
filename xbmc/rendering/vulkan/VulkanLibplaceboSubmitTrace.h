#pragma once

#include "VulkanQueueAuthority.h"

#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
//! Installs an observational Vulkan dispatch layer for one libplacebo import.
//! Submit calls are forwarded to the loader's original function pointer unchanged.
[[nodiscard]] uint64_t RegisterLibplaceboSubmitTrace(VkInstance instance,
                                                     VkDevice device,
                                                     PFN_vkGetInstanceProcAddr getInstanceProcAddr,
                                                     VkQueue queue,
                                                     VulkanQueueCoordinate coordinate,
                                                     uint64_t executionId,
                                                     uint64_t physicalDeviceIdentity,
                                                     uint64_t contextGeneration) noexcept;
void UnregisterLibplaceboSubmitTrace(uint64_t registration) noexcept;
[[nodiscard]] PFN_vkGetInstanceProcAddr LibplaceboTraceGetInstanceProcAddr() noexcept;
} // namespace KODI::RENDERING::VULKAN

#pragma once

#include "VulkanGuiSamplerBank.h"
#include "cores/VideoPlayer/GuiCompositionColorDomain.h"

#include <cstddef>
#include <cstdint>
#include <vector>

class CTexture;

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiTextureSourceSnapshotResult;
VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
    const CTexture&) noexcept;

class VulkanGuiTextureSourceSnapshot
{
public:
  VulkanGuiTextureSourceSnapshot() = default;

  [[nodiscard]] uint64_t Identity() const noexcept { return m_identity; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] const std::vector<uint8_t>& Pixels() const noexcept { return m_pixels; }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept { return m_policy; }
  [[nodiscard]] const KODI::VIDEO::GuiSourceColorDomain& SourceColorDomain() const noexcept
  {
    return m_sourceColorDomain;
  }
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_identity != 0 && m_extent.width != 0 && m_extent.height != 0 &&
           m_pixels.size() == static_cast<size_t>(m_extent.width) * m_extent.height * 4 &&
           m_sourceColorDomain == KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
  }

private:
  friend VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
      const CTexture&) noexcept;

  uint64_t m_identity{};
  VkExtent2D m_extent{};
  std::vector<uint8_t> m_pixels;
  VulkanGuiSamplingPolicy m_policy{VulkanGuiSamplingPolicy::LINEAR_CLAMP};
  KODI::VIDEO::GuiSourceColorDomain m_sourceColorDomain{
      KODI::VIDEO::GuiSourceColorDomain::Unknown()};
};

enum class VulkanGuiTextureSourceSnapshotStatus
{
  SUCCESS,
  INVALID_SOURCE,
  SOURCE_UNAVAILABLE,
  UNSUPPORTED_FORMAT,
  UNSUPPORTED_SWIZZLE,
  UNSUPPORTED_SCALING,
  MIPMAPPING_UNSUPPORTED,
  UNSUPPORTED_COLOR_DOMAIN,
  ALLOCATION_FAILED,
};

struct VulkanGuiTextureSourceSnapshotResult
{
  VulkanGuiTextureSourceSnapshotStatus status{VulkanGuiTextureSourceSnapshotStatus::INVALID_SOURCE};
  VulkanGuiTextureSourceSnapshot snapshot;
};

[[nodiscard]] VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
    const CTexture& texture) noexcept;
} // namespace KODI::RENDERING::VULKAN

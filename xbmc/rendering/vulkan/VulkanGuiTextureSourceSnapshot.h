#pragma once

#include "VulkanGuiSamplerBank.h"
#include "cores/VideoPlayer/GuiCompositionColorDomain.h"

#include <array>
#include <optional>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <limits>
#include <span>
#include <vector>

class CTexture;
struct EncodedArtworkRecovery;

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiTextureSourceSnapshotResult;
VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
    const CTexture&, bool encodedOnly) noexcept;

class VulkanGuiTextureSourceSnapshot
{
public:
  VulkanGuiTextureSourceSnapshot() = default;

  [[nodiscard]] uint64_t Identity() const noexcept { return m_identity; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] std::span<const uint8_t> Pixels() const noexcept
  {
    return m_pixels ? std::span<const uint8_t>(m_pixels.get(), m_pixelBytes)
                    : std::span<const uint8_t>{};
  }
  [[nodiscard]] bool HasEncodedRecovery() const noexcept { return bool(m_encodedRecovery); }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept { return m_policy; }
  [[nodiscard]] const KODI::VIDEO::GuiSourceColorDomain& SourceColorDomain() const noexcept
  {
    return m_sourceColorDomain;
  }
  // Metadata validity and decoded residency are independent observations.
  [[nodiscard]] size_t ExpectedPixelBytes() const noexcept { return m_pixelBytes; }
  [[nodiscard]] bool HasDecodedPixels() const noexcept { return bool(m_pixels); }
  // A metadata view preserves the exact resolver identity and encoded owner.
  // It owns no decoded storage and cannot itself authorize a native upload.
  [[nodiscard]] VulkanGuiTextureSourceSnapshot WithoutDecodedPixels() const noexcept
  {
    auto metadata = *this;
    metadata.m_pixels.reset();
    return metadata;
  }
  // Authenticate an exact immutable payload before dropping its storage.
  // A plain metadata view never manufactures authentication authority.
  [[nodiscard]] std::optional<VulkanGuiTextureSourceSnapshot> AuthenticatedMetadata() const noexcept;
  // Restore the same source identity from an independently held immutable lease.
  // Reject mismatches instead of creating a replacement identity on cache misses.
  [[nodiscard]] std::optional<VulkanGuiTextureSourceSnapshot> WithAuthenticatedPixels(
      std::shared_ptr<const uint8_t> pixels, size_t bytes) const noexcept;
  [[nodiscard]] bool MatchesRecoveredPixels(std::span<const uint8_t> pixels) const noexcept;
  [[nodiscard]] bool HasValidMetadata() const noexcept
  {
    return m_identity != 0 && m_extent.width != 0 && m_extent.height != 0 &&
           (m_format == VK_FORMAT_R8G8B8A8_UNORM ||
            m_format == VK_FORMAT_B8G8R8A8_UNORM) &&
           static_cast<size_t>(m_extent.width) <= std::numeric_limits<size_t>::max() / 4 &&
           m_extent.height <= std::numeric_limits<size_t>::max() /
                                  (static_cast<size_t>(m_extent.width) * 4) &&
           m_pixelBytes == static_cast<size_t>(m_extent.width) * m_extent.height * 4 &&
           m_sourceColorDomain == KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
  }
  [[nodiscard]] bool IsValid() const noexcept
  {
    // Preserve the current upload admission contract until encoded-only recovery
    // and source recapture have been qualified.
    return HasValidMetadata() && HasDecodedPixels();
  }

private:
  friend VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
      const CTexture&, bool encodedOnly) noexcept;

  uint64_t m_identity{};
  VkExtent2D m_extent{};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  std::shared_ptr<const uint8_t> m_pixels;
  std::shared_ptr<const EncodedArtworkRecovery> m_encodedRecovery;
  size_t m_pixelBytes{};
  std::optional<std::array<uint8_t, 32>> m_recoveryDigest;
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
    const CTexture& texture, bool encodedOnly = false) noexcept;
} // namespace KODI::RENDERING::VULKAN

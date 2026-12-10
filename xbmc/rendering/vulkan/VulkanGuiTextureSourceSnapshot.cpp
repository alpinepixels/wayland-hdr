#include "VulkanGuiTextureSourceSnapshot.h"

#include "guilib/Texture.h"
#include <atomic>
#include <openssl/sha.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic_uint64_t g_nextSourceIdentity{1};

uint64_t AllocateIdentity() noexcept
{
  auto identity = g_nextSourceIdentity.load(std::memory_order_relaxed);
  while (identity != 0 && identity != std::numeric_limits<uint64_t>::max())
  {
    if (g_nextSourceIdentity.compare_exchange_weak(identity, identity + 1,
                                                   std::memory_order_relaxed,
                                                   std::memory_order_relaxed))
      return identity;
  }
  return 0;
}
} // namespace

std::optional<VulkanGuiTextureSourceSnapshot>
VulkanGuiTextureSourceSnapshot::AuthenticatedMetadata() const noexcept
{
  if (!IsValid())
    return std::nullopt;
  auto metadata = WithoutDecodedPixels();
  // Qualified artwork already has a digest recorded on the loading worker.
  if (metadata.m_recoveryDigest)
    return metadata;
  std::array<uint8_t, 32> digest{};
  if (!SHA256(Pixels().data(), Pixels().size(), digest.data()))
    return std::nullopt;
  metadata.m_recoveryDigest = digest;
  return metadata;
}

std::optional<VulkanGuiTextureSourceSnapshot>
VulkanGuiTextureSourceSnapshot::WithAuthenticatedPixels(
    std::shared_ptr<const uint8_t> pixels, size_t bytes) const noexcept
{
  if (!pixels || bytes != ExpectedPixelBytes() ||
      !MatchesRecoveredPixels({pixels.get(), bytes}))
    return std::nullopt;
  auto restored = *this;
  restored.m_pixels = std::move(pixels);
  return restored;
}

bool VulkanGuiTextureSourceSnapshot::MatchesRecoveredPixels(
    std::span<const uint8_t> pixels) const noexcept
{
  if (!HasValidMetadata() || pixels.size() != ExpectedPixelBytes() || !pixels.data())
    return false;
  if (HasDecodedPixels())
    return std::equal(Pixels().begin(), Pixels().end(), pixels.begin());
  if (!m_recoveryDigest)
    return false;
  std::array<uint8_t, 32> digest{};
  return SHA256(pixels.data(), pixels.size(), digest.data()) && digest == *m_recoveryDigest;
}

VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
    const CTexture& texture, bool encodedOnly) noexcept
{
  VulkanGuiTextureSourceSnapshotResult result;
  const bool retired = texture.HasRetiredArtwork();
  if ((!encodedOnly && !retired && texture.GetPixelsReadOnly() == nullptr) ||
      texture.GetTextureWidth() == 0 || texture.GetTextureHeight() == 0)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE;
    return result;
  }
  const auto format = texture.GetFormat();
  if (format != XB_FMT_RGBA8 && format != XB_FMT_A8R8G8B8)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_FORMAT;
    return result;
  }
  if (texture.GetSwizzle() != KD_TEX_SWIZ_RGBA)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SWIZZLE;
    return result;
  }
  if (texture.GetColorspace() != KD_TEX_COL_REC709 ||
      texture.GetTransfer() != KD_TEX_TRANSFER_SRGB)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_COLOR_DOMAIN;
    return result;
  }
  if (texture.IsMipmapped())
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::MIPMAPPING_UNSUPPORTED;
    return result;
  }
  VulkanGuiSamplingPolicy policy;
  switch (texture.GetScalingMethod())
  {
    case TEXTURE_SCALING::UNKNOWN:
      policy = VulkanGuiSamplingPolicy::LINEAR_CLAMP;
      break;
    case TEXTURE_SCALING::NEAREST:
      policy = VulkanGuiSamplingPolicy::NEAREST_CLAMP;
      break;
    case TEXTURE_SCALING::LINEAR:
      policy = VulkanGuiSamplingPolicy::LINEAR_CLAMP;
      break;
    default:
      result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SCALING;
      return result;
  }

  const auto width = texture.GetTextureWidth();
  const auto height = texture.GetTextureHeight();
  if (static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / 4)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::INVALID_SOURCE;
    return result;
  }
  const auto rowBytes = static_cast<size_t>(width) * 4;
  const auto sourcePitch = static_cast<size_t>(texture.GetPitch());
  if (rowBytes == 0 || sourcePitch < rowBytes ||
      height > std::numeric_limits<size_t>::max() / rowBytes ||
      (height > 1 && static_cast<size_t>(height - 1) >
                       (std::numeric_limits<size_t>::max() - rowBytes) / sourcePitch))
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::INVALID_SOURCE;
    return result;
  }
  try
  {
    result.snapshot.m_identity = AllocateIdentity();
    if (result.snapshot.m_identity == 0)
    {
      result.status = VulkanGuiTextureSourceSnapshotStatus::ALLOCATION_FAILED;
      return result;
    }
    result.snapshot.m_extent = {width, height};
    result.snapshot.m_format = format == XB_FMT_RGBA8 ? VK_FORMAT_R8G8B8A8_UNORM
                                                     : VK_FORMAT_B8G8R8A8_UNORM;
    result.snapshot.m_policy = policy;
    result.snapshot.m_sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
    result.snapshot.m_pixelBytes = rowBytes * height;
    if (encodedOnly || retired)
    {
      // A retired texture can be recaptured for a new runtime or sampling
      // generation using only its current immutable encoded authority.
      if (format != XB_FMT_A8R8G8B8 || sourcePitch != rowBytes ||
          (!retired && !texture.SharedImmutablePixels(result.snapshot.m_pixelBytes)))
      {
        result = {};
        result.status = VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE;
        return result;
      }
      result.snapshot.m_encodedRecovery = texture.AcquireEncodedArtworkRecovery();
      result.snapshot.m_recoveryDigest = texture.EncodedArtworkDigest();
      if (!result.snapshot.m_encodedRecovery || !result.snapshot.m_recoveryDigest ||
          !result.snapshot.HasValidMetadata())
      {
        result = {};
        result.status = VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE;
        return result;
      }
      result.status = VulkanGuiTextureSourceSnapshotStatus::SUCCESS;
      return result;
    }
    if (sourcePitch == rowBytes)
      result.snapshot.m_pixels = texture.SharedImmutablePixels(result.snapshot.m_pixelBytes);

    if (result.snapshot.m_pixels)
    {
      result.snapshot.m_encodedRecovery = texture.AcquireEncodedArtworkRecovery();
      result.snapshot.m_recoveryDigest = texture.EncodedArtworkDigest();
    }

    if (!result.snapshot.m_pixels)
    {
      // Dynamic, borrowed and otherwise unqualified sources retain the old
      // independent snapshot behaviour, including row repacking.
      auto copied = std::make_shared<std::vector<uint8_t>>(result.snapshot.m_pixelBytes);
      for (uint32_t y = 0; y < height; ++y)
      {
        const auto* source = texture.GetPixelsReadOnly() + y * sourcePitch;
        auto* destination = copied->data() + y * rowBytes;
        std::memcpy(destination, source, rowBytes);
      }
      const auto* data = copied->data();
      result.snapshot.m_pixels = std::shared_ptr<const uint8_t>(std::move(copied), data);
    }
  }
  catch (...)
  {
    result = {};
    result.status = VulkanGuiTextureSourceSnapshotStatus::ALLOCATION_FAILED;
    return result;
  }
  result.status = VulkanGuiTextureSourceSnapshotStatus::SUCCESS;
  return result;
}
} // namespace KODI::RENDERING::VULKAN

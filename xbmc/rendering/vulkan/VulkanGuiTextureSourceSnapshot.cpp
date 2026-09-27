#include "VulkanGuiTextureSourceSnapshot.h"

#include "guilib/Texture.h"
#include <atomic>
#include <cstring>
#include <limits>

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

VulkanGuiTextureSourceSnapshotResult CaptureVulkanGuiTextureSourceSnapshot(
    const CTexture& texture) noexcept
{
  VulkanGuiTextureSourceSnapshotResult result;
  if (texture.GetPixels() == nullptr || texture.GetTextureWidth() == 0 || texture.GetTextureHeight() == 0)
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
    result.snapshot.m_policy = policy;
    result.snapshot.m_sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
    result.snapshot.m_pixels.resize(rowBytes * height);
    for (uint32_t y = 0; y < height; ++y)
    {
      const auto* source = texture.GetPixels() + y * sourcePitch;
      auto* destination = result.snapshot.m_pixels.data() + y * rowBytes;
      if (format == XB_FMT_RGBA8)
      {
        std::memcpy(destination, source, rowBytes);
      }
      else
      {
        for (uint32_t x = 0; x < width; ++x)
        {
          destination[x * 4 + 0] = source[x * 4 + 2];
          destination[x * 4 + 1] = source[x * 4 + 1];
          destination[x * 4 + 2] = source[x * 4 + 0];
          destination[x * 4 + 3] = source[x * 4 + 3];
        }
      }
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

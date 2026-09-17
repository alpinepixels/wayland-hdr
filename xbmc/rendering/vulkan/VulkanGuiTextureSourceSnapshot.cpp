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
  if (texture.GetFormat() != XB_FMT_RGBA8)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_FORMAT;
    return result;
  }
  if (texture.GetSwizzle() != KD_TEX_SWIZ_RGBA)
  {
    result.status = VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SWIZZLE;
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
  if (height > std::numeric_limits<size_t>::max() / rowBytes)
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
    result.snapshot.m_pixels.resize(rowBytes * height);
    const auto sourcePitch = texture.GetPitch();
    for (uint32_t y = 0; y < height; ++y)
      std::memcpy(result.snapshot.m_pixels.data() + y * rowBytes,
                  texture.GetPixels() + y * sourcePitch, rowBytes);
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

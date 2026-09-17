#include "VulkanGuiTextureTestRenderSystem.h"

#include "guilib/Texture.h"
#include "rendering/vulkan/VulkanGuiTextureSourceSnapshot.h"

#include <array>
#include <algorithm>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
class SourceTexture final : public CTexture
{
public:
  SourceTexture(unsigned int width, unsigned int height, XB_FMT format)
    : CTexture(width, height, format)
  {
  }
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
  void SetTestSwizzle(KD_TEX_SWIZ swizzle) { m_textureSwizzle = swizzle; }
};
}

TEST(VulkanGuiTextureSourceSnapshotTest, CapturesRGBAAndPolicies)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{0, 1, 2, 3, 4, 5, 6, 7,
                                       8, 9, 10, 11, 12, 13, 14, 15};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  const auto nearest = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(nearest.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_NE(nearest.snapshot.Identity(), 0U);
  EXPECT_EQ(nearest.snapshot.Extent().width, 2U);
  EXPECT_EQ(nearest.snapshot.Extent().height, 2U);
  EXPECT_EQ(nearest.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::NEAREST_CLAMP);
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), nearest.snapshot.Pixels().begin()));

  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  const auto linear = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(linear.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(linear.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::LINEAR_CLAMP);
}

TEST(VulkanGuiTextureSourceSnapshotTest, RejectsUnsupportedSources)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture bgra(2, 2, XB_FMT_A8R8G8B8);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(bgra).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_FORMAT);

  SourceTexture swizzle(2, 2, XB_FMT_RGBA8);
  swizzle.SetTestSwizzle(KD_TEX_SWIZ_RGB1);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(swizzle).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SWIZZLE);

  SourceTexture mipmapped(2, 2, XB_FMT_RGBA8);
  mipmapped.SetMipmapping();
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(mipmapped).status,
            VulkanGuiTextureSourceSnapshotStatus::MIPMAPPING_UNSUPPORTED);

  SourceTexture scaling(2, 2, XB_FMT_RGBA8);
  scaling.SetScalingMethod(TEXTURE_SCALING::UNKNOWN);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(scaling).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SCALING);
}

TEST(VulkanGuiTextureSourceSnapshotTest, SnapshotSurvivesSourceMutationAndDestruction)
{
  VulkanGuiTextureSourceSnapshot snapshot;
  {
    ScopedVulkanGuiTextureTestServices services;
    SourceTexture texture(2, 2, XB_FMT_RGBA8);
    const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
    texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
    texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
    snapshot = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
    texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
    std::array<uint8_t, 16> replacement{};
    texture.Update(2, 2, 8, XB_FMT_RGBA8, replacement.data(), false);
    EXPECT_EQ(snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::NEAREST_CLAMP);
    EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), snapshot.Pixels().begin()));
  }
  EXPECT_TRUE(snapshot.IsValid());
  EXPECT_EQ(snapshot.Extent().width, 2U);
  EXPECT_EQ(snapshot.Extent().height, 2U);
}

TEST(VulkanGuiTextureSourceSnapshotTest, IdentityIsDistinctAndCopiesPreservePair)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  const auto one = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  const auto two = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  const auto copy = one;
  EXPECT_NE(one.Identity(), 0U);
  EXPECT_NE(one.Identity(), two.Identity());
  EXPECT_EQ(copy.Identity(), one.Identity());
  EXPECT_EQ(copy.Pixels(), one.Pixels());
  EXPECT_FALSE(VulkanGuiTextureSourceSnapshot{}.IsValid());
}

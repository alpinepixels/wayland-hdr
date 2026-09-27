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
class SourceTexture : public CTexture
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
  void SetSourceSemantics(KD_TEX_COL colorspace, KD_TEX_TRANSFER transfer)
  {
    m_textureColorspace = colorspace;
    m_textureTransfer = transfer;
  }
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
  EXPECT_EQ(nearest.snapshot.SourceColorDomain(),
            KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention());
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), nearest.snapshot.Pixels().begin()));

  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  const auto linear = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(linear.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(linear.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::LINEAR_CLAMP);
}

TEST(VulkanGuiTextureSourceSnapshotTest, RejectsNonCanonicalSourceTransferOrPrimaries)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  texture.SetSourceSemantics(KD_TEX_COL_REC2020, KD_TEX_TRANSFER_SRGB);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(texture).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_COLOR_DOMAIN);

  texture.SetSourceSemantics(KD_TEX_COL_REC709, KD_TEX_TRANSFER_LINEAR);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(texture).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_COLOR_DOMAIN);
}

TEST(VulkanGuiTextureSourceSnapshotTest, ConvertsA8R8G8B8ToCanonicalRGBA)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> bgra{10, 20, 30, 40, 50, 60, 70, 80,
                                     90, 100, 110, 120, 130, 140, 150, 160};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, bgra.data(), false);

  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  const std::array<uint8_t, 16> rgba{30, 20, 10, 40, 70, 60, 50, 80,
                                     110, 100, 90, 120, 150, 140, 130, 160};
  EXPECT_EQ(captured.snapshot.Pixels(), std::vector<uint8_t>(rgba.begin(), rgba.end()));
}

TEST(VulkanGuiTextureSourceSnapshotTest, AcceptsPaddedInputRowsAndPreservesAlpha)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(3, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 32> paddedBgra{1,  2,  3,  4,  5,  6,  7,  8,
                                           9,  10, 11, 12, 0xEE, 0xEE, 0xEE, 0xEE,
                                           13, 14, 15, 16, 17, 18, 19, 20,
                                           21, 22, 23, 24, 0xDD, 0xDD, 0xDD, 0xDD};
  texture.Update(3, 2, 16, XB_FMT_A8R8G8B8, paddedBgra.data(), false);

  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  const std::array<uint8_t, 24> expected{3,  2,  1,  4,  7,  6,  5,  8,
                                          11, 10, 9,  12, 15, 14, 13, 16,
                                          19, 18, 17, 20, 23, 22, 21, 24};
  EXPECT_EQ(captured.snapshot.Pixels(), std::vector<uint8_t>(expected.begin(), expected.end()));
}

TEST(VulkanGuiTextureSourceSnapshotTest, DefaultScalingCanonicalizesToLinear)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  texture.SetScalingMethod(TEXTURE_SCALING::UNKNOWN);

  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(captured.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::LINEAR_CLAMP);
}

TEST(VulkanGuiTextureSourceSnapshotTest, ExplicitLinearAndNearestRemainDistinct)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);

  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  const auto linear = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(linear.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(linear.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::LINEAR_CLAMP);

  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  const auto nearest = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(nearest.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(nearest.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::NEAREST_CLAMP);
}

TEST(VulkanGuiTextureSourceSnapshotTest, RejectsUnsupportedSources)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture unsupported(2, 2, XB_FMT_RGB8);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(unsupported).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_FORMAT);

  SourceTexture swizzle(2, 2, XB_FMT_RGBA8);
  swizzle.SetTestSwizzle(KD_TEX_SWIZ_RGB1);
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(swizzle).status,
            VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SWIZZLE);

  SourceTexture mipmapped(2, 2, XB_FMT_RGBA8);
  mipmapped.SetMipmapping();
  EXPECT_EQ(CaptureVulkanGuiTextureSourceSnapshot(mipmapped).status,
            VulkanGuiTextureSourceSnapshotStatus::MIPMAPPING_UNSUPPORTED);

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

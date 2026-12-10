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
  using CTexture::CpuAllocationPolicy;
  using CTexture::DecodeCpuArtwork;
  using CTexture::RetainQualifiedEncodedArtwork;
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
  EXPECT_EQ(nearest.snapshot.Format(), VK_FORMAT_R8G8B8A8_UNORM);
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

TEST(VulkanGuiTextureSourceSnapshotTest, PreservesNativeBgraBytes)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> bgra{10, 20, 30, 40, 50, 60, 70, 80,
                                     90, 100, 110, 120, 130, 140, 150, 160};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, bgra.data(), false);

  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(captured.snapshot.Format(), VK_FORMAT_B8G8R8A8_UNORM);
  EXPECT_TRUE(std::equal(bgra.begin(), bgra.end(), captured.snapshot.Pixels().begin(),
                         captured.snapshot.Pixels().end()));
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
  EXPECT_EQ(captured.snapshot.Format(), VK_FORMAT_B8G8R8A8_UNORM);
  const std::array<uint8_t, 24> expected{1,  2,  3,  4,  5,  6,  7,  8,
                                          9,  10, 11, 12, 13, 14, 15, 16,
                                          17, 18, 19, 20, 21, 22, 23, 24};
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), captured.snapshot.Pixels().begin(),
                         captured.snapshot.Pixels().end()));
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
  EXPECT_EQ(copy.Pixels().data(), one.Pixels().data());
  EXPECT_EQ(copy.Pixels().size(), one.Pixels().size());
  EXPECT_FALSE(VulkanGuiTextureSourceSnapshot{}.IsValid());
}


TEST(VulkanGuiTextureSourceSnapshotTest, PublishedArtworkSharesExactAllocation)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8,
                                       9, 10, 11, 12, 13, 14, 15, 16};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  const auto* allocation = texture.GetPixelsReadOnly();
  ASSERT_TRUE(texture.PublishImmutablePixels());
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto result = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(result.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(result.snapshot.Pixels().data(), allocation);
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), result.snapshot.Pixels().begin(),
                         result.snapshot.Pixels().end()));
}

TEST(VulkanGuiTextureSourceSnapshotTest, PublishedArtworkDetachesBeforeWritableAccess)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto generation = texture.SourceGeneration();
  const auto first = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  auto* writable = texture.GetPixels();
  ASSERT_NE(writable, first.Pixels().data());
  EXPECT_GT(texture.SourceGeneration().value, generation.value);
  writable[0] = 99;
  EXPECT_EQ(first.Pixels()[0], 42);
  const auto next = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  ASSERT_TRUE(next.IsValid());
  EXPECT_EQ(next.Pixels()[0], 99);
  EXPECT_NE(next.Pixels().data(), writable); // unqualified again after write access
}

TEST(VulkanGuiTextureSourceSnapshotTest, PublishedArtworkSurvivesReplacementAndDestruction)
{
  VulkanGuiTextureSourceSnapshot retained;
  {
    ScopedVulkanGuiTextureTestServices services;
    SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
    const std::array<uint8_t, 16> original{73};
    texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, original.data(), false);
    ASSERT_TRUE(texture.PublishImmutablePixels());
    retained = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
    ASSERT_TRUE(retained.IsValid());
    ASSERT_EQ(retained.Pixels().data(), texture.GetPixelsReadOnly());
    const std::array<uint8_t, 16> replacement{19};
    texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, replacement.data(), false);
    EXPECT_NE(retained.Pixels().data(), texture.GetPixelsReadOnly());
    EXPECT_EQ(retained.Pixels()[0], 73);
    ASSERT_TRUE(texture.PublishImmutablePixels());
    const auto successor = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
    ASSERT_TRUE(successor.IsValid());
    EXPECT_EQ(successor.Pixels().data(), texture.GetPixelsReadOnly());
    EXPECT_EQ(successor.Pixels()[0], 19);
  }
  ASSERT_TRUE(retained.IsValid());
  EXPECT_EQ(retained.Pixels()[0], 73);
}

TEST(VulkanGuiTextureSourceSnapshotTest, UnpublishedAndUnsupportedSourcesDoNotShare)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{17};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  const auto snapshot = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  ASSERT_TRUE(snapshot.IsValid());
  EXPECT_NE(snapshot.Pixels().data(), texture.GetPixelsReadOnly());
  EXPECT_FALSE(texture.SharedImmutablePixels(16));
  SourceTexture unsupported(2, 2, XB_FMT_RGB8);
  EXPECT_FALSE(unsupported.PublishImmutablePixels());
  SourceTexture empty(0, 0, XB_FMT_RGBA8);
  EXPECT_FALSE(empty.PublishImmutablePixels());
}

TEST(VulkanGuiTextureSourceSnapshotTest, OrdinaryPixelsDoNotAcquireEncodedRecovery)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  ASSERT_TRUE(texture.PublishImmutablePixels());
  EXPECT_FALSE(texture.AcquireEncodedArtworkRecovery());
  const auto snapshot = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  ASSERT_TRUE(snapshot.IsValid());
  EXPECT_FALSE(snapshot.HasEncodedRecovery());
  EXPECT_EQ(snapshot.Pixels().data(), texture.GetPixelsReadOnly());
}


TEST(VulkanGuiTextureSourceSnapshotTest, CpuArtworkDecodeUsesCapturedAllocationPolicy)
{
  // A 16x3 opaque RGBA PNG. Do not install renderer test services.
  const std::array<uint8_t, 75> png{
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x03,
      0x08, 0x06, 0x00, 0x00, 0x00, 0x9a, 0xb1, 0x8f, 0x54, 0x00, 0x00, 0x00,
      0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x10, 0x54, 0x32, 0xfe,
      0x4f, 0x09, 0x66, 0x18, 0x70, 0x03, 0x00, 0x3c, 0x1a, 0x42, 0xf1, 0x7b,
      0x47, 0x67, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
      0x42, 0x60, 0x82};
  const auto exact = SourceTexture::DecodeCpuArtwork(
      png.data(), png.size(), "image/png", 0, 0, CAspectRatio::CENTER, {64, true});
  const auto padded = SourceTexture::DecodeCpuArtwork(
      png.data(), png.size(), "image/png", 0, 0, CAspectRatio::CENTER, {64, false});
  ASSERT_TRUE(exact);
  ASSERT_TRUE(padded);
  EXPECT_EQ(exact->GetTextureWidth(), 16U);
  EXPECT_EQ(exact->GetTextureHeight(), 3U);
  EXPECT_EQ(padded->GetTextureWidth(), 16U);
  EXPECT_EQ(padded->GetTextureHeight(), 4U);
  ASSERT_EQ(exact->GetPitch(), 64U);
  ASSERT_EQ(padded->GetPitch(), 64U);
  ASSERT_NE(exact->GetPixelsReadOnly(), nullptr);
  ASSERT_NE(padded->GetPixelsReadOnly(), nullptr);
  EXPECT_TRUE(std::equal(exact->GetPixelsReadOnly(), exact->GetPixelsReadOnly() + 192,
                         padded->GetPixelsReadOnly()));
  EXPECT_TRUE(std::equal(padded->GetPixelsReadOnly() + 128,
                         padded->GetPixelsReadOnly() + 192,
                         padded->GetPixelsReadOnly() + 192));
  EXPECT_EQ(exact->GetPixelsReadOnly()[0], 51U);
  EXPECT_EQ(exact->GetPixelsReadOnly()[1], 34U);
  EXPECT_EQ(exact->GetPixelsReadOnly()[2], 17U);
  EXPECT_EQ(exact->GetPixelsReadOnly()[3], 255U);
}

TEST(VulkanGuiTextureSourceSnapshotTest, MissingEncodedRecoveryIsRejected)
{
  EXPECT_FALSE(CTexture::RecoverEncodedArtwork({}));
}

TEST(VulkanGuiTextureSourceSnapshotTest, SamplingPolicyPreservesRecoveryContentRevision)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const auto revision = texture.RecoveryContentRevision();
  const auto generation = texture.SourceGeneration().value;
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  EXPECT_GT(texture.SourceGeneration().value, generation);
  EXPECT_EQ(texture.RecoveryContentRevision(), revision);
  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  EXPECT_EQ(texture.RecoveryContentRevision(), revision);
}

TEST(VulkanGuiTextureSourceSnapshotTest, ContentChangesRevokeRecoveryRevision)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  auto revision = texture.RecoveryContentRevision();
  ASSERT_TRUE(texture.PublishImmutablePixels());
  EXPECT_EQ(texture.RecoveryContentRevision(), revision);
  ASSERT_NE(texture.GetPixels(), nullptr);
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
  revision = texture.RecoveryContentRevision();
  texture.Allocate(2, 2, XB_FMT_A8R8G8B8);
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
  revision = texture.RecoveryContentRevision();
  texture.MarkPixelsModified();
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
  revision = texture.RecoveryContentRevision();
  texture.SetAlpha(!texture.HasAlpha());
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
  revision = texture.RecoveryContentRevision();
  texture.SetOrientation(texture.GetOrientation() + 1);
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
}


TEST(VulkanGuiTextureSourceSnapshotTest, EncodedOnlyRecaptureRejectsUnqualifiedImmutablePixels)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto original = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_TRUE(original.snapshot.IsValid());
  const auto recaptured = CaptureVulkanGuiTextureSourceSnapshot(texture, true);
  EXPECT_EQ(recaptured.status, VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE);
  EXPECT_FALSE(recaptured.snapshot.HasValidMetadata());
  EXPECT_FALSE(recaptured.snapshot.HasDecodedPixels());
  EXPECT_FALSE(recaptured.snapshot.HasEncodedRecovery());
  EXPECT_EQ(original.snapshot.Pixels().data(), texture.GetPixelsReadOnly());
}

TEST(VulkanGuiTextureSourceSnapshotTest, EncodedOnlyRecaptureRejectsMutablePixels)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  const auto recaptured = CaptureVulkanGuiTextureSourceSnapshot(texture, true);
  EXPECT_EQ(recaptured.status, VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE);
  EXPECT_FALSE(recaptured.snapshot.HasDecodedPixels());
  EXPECT_TRUE(CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot.IsValid());
}

TEST(VulkanGuiTextureSourceSnapshotTest, AuthenticatedFallbackRequiresExactBytesAndPreservesIdentity)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_RGBA8);
  const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8,
                                      9, 10, 11, 12, 13, 14, 15, 16};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  ASSERT_TRUE(texture.PublishImmutablePixels());
  auto source = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  ASSERT_TRUE(source.IsValid());
  const auto metadata = source.AuthenticatedMetadata();
  ASSERT_TRUE(metadata);
  const auto bytes = source.ExpectedPixelBytes();
  const auto original = texture.SharedImmutablePixels(bytes);
  ASSERT_TRUE(original);
  EXPECT_FALSE(source.WithoutDecodedPixels().WithAuthenticatedPixels(original, bytes));
  source = {};
  EXPECT_FALSE(metadata->WithAuthenticatedPixels(original, bytes - 1));
  auto wrong = std::make_shared<std::array<uint8_t, 16>>(pixels);
  (*wrong)[0] ^= 1;
  EXPECT_FALSE(metadata->WithAuthenticatedPixels(
      std::shared_ptr<const uint8_t>(wrong, wrong->data()), bytes));
  auto restored = metadata->WithAuthenticatedPixels(original, bytes);
  ASSERT_TRUE(restored);
  EXPECT_TRUE(restored->IsValid());
  EXPECT_EQ(restored->Identity(), metadata->Identity());
  EXPECT_EQ(restored->SamplingPolicy(), metadata->SamplingPolicy());
  EXPECT_EQ(restored->Pixels().data(), original.get());
}


TEST(VulkanGuiTextureSourceSnapshotTest, RetiredArtworkReleasesAllocationAndRecapturesExactContent)
{
  ScopedVulkanGuiTextureTestServices services;
  const std::array<uint8_t, 75> png{
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x03,
      0x08, 0x06, 0x00, 0x00, 0x00, 0x9a, 0xb1, 0x8f, 0x54, 0x00, 0x00, 0x00,
      0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x10, 0x54, 0x32, 0xfe,
      0x4f, 0x09, 0x66, 0x18, 0x70, 0x03, 0x00, 0x3c, 0x1a, 0x42, 0xf1, 0x7b,
      0x47, 0x67, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
      0x42, 0x60, 0x82};
  const auto decoded = SourceTexture::DecodeCpuArtwork(
      png.data(), png.size(), "image/png", 0, 0, CAspectRatio::CENTER, {64, true});
  ASSERT_TRUE(decoded);
  ASSERT_EQ(decoded->GetTextureWidth(), 16U);
  ASSERT_EQ(decoded->GetTextureHeight(), 3U);
  ASSERT_NE(decoded->GetPixelsReadOnly(), nullptr);
  const size_t bytes = 192;
  const std::vector<uint8_t> original(decoded->GetPixelsReadOnly(),
                                      decoded->GetPixelsReadOnly() + bytes);
  SourceTexture texture(16, 3, XB_FMT_A8R8G8B8);
  texture.Update(16, 3, 64, XB_FMT_A8R8G8B8, original.data(), false);
  texture.SetAlpha(decoded->HasAlpha());
  texture.RetainQualifiedEncodedArtwork(std::vector<uint8_t>(png.begin(), png.end()),
                                       "image/png", 0, 0, CAspectRatio::CENTER, {64, true});
  ASSERT_TRUE(texture.AcquireEncodedArtworkRecovery());
  ASSERT_TRUE(texture.PublishImmutablePixels());
  const auto identity = texture.SourceIdentity();
  const auto revision = texture.RecoveryContentRevision();
  auto token = texture.RecoveryObservationToken();
  auto source = CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  ASSERT_TRUE(source.IsValid());
  const auto metadata = source.AuthenticatedMetadata();
  ASSERT_TRUE(metadata);
  std::weak_ptr<const uint8_t> allocation = texture.SharedImmutablePixels(bytes);

  // External leases must prevent retirement.
  auto external = texture.SharedImmutablePixels(bytes);
  ASSERT_TRUE(external);
  EXPECT_FALSE(texture.RetireDecodedArtwork(source.Pixels().data(), bytes));
  external.reset();
  EXPECT_FALSE(texture.RetireDecodedArtwork(source.Pixels().data(), bytes - 1));
  ASSERT_TRUE(texture.RetireDecodedArtwork(source.Pixels().data(), bytes));
  EXPECT_TRUE(texture.HasRetiredArtwork());
  EXPECT_EQ(texture.GetPixelsReadOnly(), nullptr);
  EXPECT_EQ(texture.SourceIdentity(), identity);
  EXPECT_EQ(texture.RecoveryContentRevision(), revision);
  EXPECT_FALSE(token.expired());
  EXPECT_FALSE(texture.NeedsArtworkReload());
  EXPECT_TRUE(texture.RequestArtworkReload());
  EXPECT_FALSE(texture.RequestArtworkReload());
  EXPECT_TRUE(texture.NeedsArtworkReload());
  EXPECT_FALSE(allocation.expired()); // the association still owns its snapshot
  source = {};
  EXPECT_TRUE(allocation.expired()); // actual original allocation destruction

  const auto recaptured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(recaptured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_FALSE(recaptured.snapshot.HasDecodedPixels());
  EXPECT_TRUE(recaptured.snapshot.HasEncodedRecovery());
  EXPECT_TRUE(recaptured.snapshot.MatchesRecoveredPixels(original));
  auto altered = original;
  altered[0] ^= 1;
  EXPECT_FALSE(recaptured.snapshot.MatchesRecoveredPixels(altered));

  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  EXPECT_TRUE(token.expired());
  EXPECT_EQ(texture.RecoveryContentRevision(), revision);
  EXPECT_FALSE(texture.RecoveryObservationToken().expired());
  const auto sampled = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(sampled.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_EQ(sampled.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::NEAREST_CLAMP);
  EXPECT_TRUE(sampled.snapshot.MatchesRecoveredPixels(original));

  // Explicit legacy writable access restores and authenticates bytes before
  // exposing them. Ordinary Vulkan recapture above did not materialize them.
  auto* writable = texture.GetPixels();
  ASSERT_NE(writable, nullptr);
  EXPECT_TRUE(std::equal(original.begin(), original.end(), writable));
  EXPECT_FALSE(texture.HasRetiredArtwork());
  EXPECT_FALSE(texture.NeedsArtworkReload());
  EXPECT_GT(texture.RecoveryContentRevision(), revision);
  EXPECT_FALSE(texture.AcquireEncodedArtworkRecovery());
}

TEST(VulkanGuiTextureSourceSnapshotTest, RetirementRejectsUnqualifiedStorage)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture(2, 2, XB_FMT_A8R8G8B8);
  const std::array<uint8_t, 16> pixels{42};
  texture.Update(2, 2, 8, XB_FMT_A8R8G8B8, pixels.data(), false);
  EXPECT_FALSE(texture.RequestArtworkReload());
  EXPECT_FALSE(texture.RetireDecodedArtwork(texture.GetPixelsReadOnly(), pixels.size()));
  ASSERT_TRUE(texture.PublishImmutablePixels());
  EXPECT_FALSE(texture.RetireDecodedArtwork(texture.GetPixelsReadOnly(), pixels.size()));
  EXPECT_FALSE(texture.HasRetiredArtwork());
  EXPECT_NE(texture.GetPixelsReadOnly(), nullptr);
}

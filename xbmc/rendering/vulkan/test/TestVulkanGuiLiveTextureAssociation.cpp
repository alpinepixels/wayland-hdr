#include "VulkanGuiTextureResolverTestHelpers.h"
#include "VulkanGuiTextureResolverTestAccess.h"
#include "rendering/vulkan/VulkanGuiLiveTextureAssociation.h"

#include "guilib/Texture.h"

#include <algorithm>
#include <array>
#include <memory>
#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
class SourceTexture final : public CTexture
{
public:
  explicit SourceTexture(bool populate = true) : CTexture(populate ? 2 : 0, populate ? 2 : 0, XB_FMT_RGBA8)
  {
    const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
    if (populate)
      Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  }
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
  void SetTestSwizzle(KD_TEX_SWIZ swizzle) { m_textureSwizzle = swizzle; }
};

struct AssociationFixture : RESOLVER::Fixture
{
  AssociationFixture() : association(*resolver) {}
  VulkanGuiLiveTextureAssociation association;
};
}

TEST(VulkanGuiLiveTextureIdentityTest, InstanceAndGenerationAreValidAndStable)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto first = texture.SourceIdentity();
  EXPECT_TRUE(first.IsValid());
  EXPECT_EQ(texture.SourceIdentity(), first);
  texture.SetScalingMethod(TEXTURE_SCALING::LINEAR);
  EXPECT_EQ(texture.SourceIdentity(), first);
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  EXPECT_EQ(texture.SourceIdentity().instance, first.instance);
  EXPECT_GT(texture.SourceIdentity().generation.value, first.generation.value);
}

TEST(VulkanGuiLiveTextureAssociationTest, FirstAndRepeatedObservationShareOneSnapshot)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto identity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto snapshot = fixture.association.SnapshotIdentity(identity);
  ASSERT_NE(snapshot, 0U);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.association.SnapshotIdentity(identity), snapshot);
  EXPECT_EQ(fixture.association.AssociationCount(), 1U);
}

TEST(VulkanGuiLiveTextureAssociationTest, ResolverSharesImmutableSnapshotPixelStorage)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto identity = texture.SourceIdentity();

  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto associated = fixture.association.Snapshot(identity);
  ASSERT_TRUE(associated);
  const auto retained = VulkanGuiTextureResolverTestAccess::RetainedSource(
      *fixture.resolver, associated->Identity());
  ASSERT_TRUE(retained);

  EXPECT_EQ(retained.get(), associated.get());
  EXPECT_EQ(retained->Pixels().data(), associated->Pixels().data());

  const std::array<uint8_t, 16> expected{1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), fixture.state.mapped.begin()));
}

TEST(VulkanGuiLiveTextureAssociationTest, MutationReplacesAndRetiresOldSnapshot)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture texture;
  const auto oldIdentity = texture.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto oldSnapshot = fixture.association.SnapshotIdentity(oldIdentity);
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  const auto newIdentity = texture.SourceIdentity();
  ASSERT_NE(newIdentity, oldIdentity);
  ASSERT_EQ(fixture.association.Resolve(texture).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_NE(fixture.association.SnapshotIdentity(newIdentity), oldSnapshot);
  EXPECT_EQ(fixture.association.SnapshotIdentity(oldIdentity), 0U);
  EXPECT_EQ(fixture.association.AssociationCount(), 1U);
}

TEST(VulkanGuiLiveTextureAssociationTest, ContentMutationAdvancesGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto first = texture.SourceIdentity();
  const std::array<uint8_t, 16> replacement{};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, replacement.data(), false);
  EXPECT_EQ(texture.SourceIdentity().instance, first.instance);
  EXPECT_GT(texture.SourceIdentity().generation.value, first.generation.value);
}

TEST(VulkanGuiLiveTextureIdentityTest, DirectPixelMutationKeepsInstanceAndAdvancesGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture texture;
  const auto initial = texture.SourceIdentity();

  texture.GetPixels()[0] = 0x7f;
  texture.MarkPixelsModified();

  const auto changed = texture.SourceIdentity();
  EXPECT_EQ(changed.instance, initial.instance);
  EXPECT_EQ(changed.generation.value, initial.generation.value + 1);
}

TEST(VulkanGuiLiveTextureAssociationTest, DistinctSourcesRemainDistinct)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture first;
  SourceTexture second;
  ASSERT_NE(first.SourceInstanceIdentity(), second.SourceInstanceIdentity());
  ASSERT_EQ(fixture.association.Resolve(first).status, VulkanGuiTextureResolveStatus::PENDING);
  ASSERT_EQ(fixture.association.Resolve(second).status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(fixture.association.AssociationCount(), 2U);
}

TEST(VulkanGuiLiveTextureAssociationTest, UnsupportedAndUnavailableSourcesFailClosed)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  SourceTexture unsupported;
  unsupported.SetTestSwizzle(KD_TEX_SWIZ_RGB1);
  EXPECT_EQ(fixture.association.Resolve(unsupported).status, VulkanGuiTextureResolveStatus::UNSUPPORTED);

  SourceTexture unavailable(false);
  EXPECT_EQ(fixture.association.Resolve(unavailable).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
}

TEST(VulkanGuiLiveTextureAssociationTest, AnimationFramesHaveDistinctInstances)
{
  ScopedVulkanGuiTextureTestServices services;
  SourceTexture frameOne;
  SourceTexture frameTwo;
  EXPECT_NE(frameOne.SourceInstanceIdentity(), frameTwo.SourceInstanceIdentity());
}

TEST(VulkanGuiLiveTextureAssociationTest, CpuSourceCanBeReleasedAfterCapture)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  auto texture = std::make_unique<SourceTexture>();
  const auto identity = texture->SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(*texture).status, VulkanGuiTextureResolveStatus::PENDING);
  texture.reset();
  EXPECT_NE(fixture.association.SnapshotIdentity(identity), 0U);
}

TEST(VulkanGuiLiveTextureAssociationTest,
     DestroyedTextureRetiresAssociationAndDefersAcceptedUploadUntilCompletion)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  auto texture = std::make_unique<SourceTexture>();
  const auto identity = texture->SourceIdentity();
  auto draw = fixture.association.ResolveForDraw(*texture);
  ASSERT_EQ(draw.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(draw.dependencyLease.IsValid());
  const auto snapshot = fixture.association.Snapshot(identity);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(fixture.state.imageCreates, 1);
  ASSERT_EQ(fixture.state.uploadCopies, 1);

  texture.reset();
  static_cast<void>(fixture.association.Poll());

  EXPECT_EQ(fixture.association.AssociationCount(), 0U);
  EXPECT_TRUE(draw.dependencyLease.IsValid());
  EXPECT_EQ(fixture.resolver->ResolveForDraw(snapshot).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageDestroys, 0);

  fixture.state.command.counter = fixture.completion->LastAllocatedValue();
  static_cast<void>(fixture.association.Poll());
  EXPECT_EQ(fixture.resolver->EntryCount(), 0U);
  EXPECT_TRUE(draw.dependencyLease.IsValid());
  EXPECT_EQ(fixture.resolver->Resolve(snapshot).status,
            VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_EQ(fixture.state.imageDestroys, 0);
  draw.dependencyLease = {};
  EXPECT_EQ(fixture.state.imageDestroys, 1);
  EXPECT_EQ(fixture.state.descriptorFrees, 1);
}

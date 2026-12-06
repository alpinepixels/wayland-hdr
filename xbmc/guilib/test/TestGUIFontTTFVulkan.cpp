/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/GUIFontTTF.h"
#include "guilib/GUIFontTTFVulkan.h"
#include "guilib/GUITextureVulkan.h"
#include "windowing/GraphicContext.h"
#include "rendering/vulkan/VulkanGuiLiveTextureAssociation.h"
#include "rendering/vulkan/test/VulkanGuiTextureResolverTestHelpers.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include <ft2build.h>
#include FT_GLYPH_H

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

class CGUIFontTTFVulkanTestAccess
{
public:
  static bool InitializeAtlas(CGUIFontTTFVulkan& font, unsigned int width, unsigned int height)
  {
    font.m_textureWidth = width;
    auto allocatedHeight = height;
    auto texture = font.ReallocTexture(allocatedHeight);
    if (!texture)
      return false;
    font.m_texture = std::move(texture);
    return true;
  }

  static bool ResizeAtlas(CGUIFontTTFVulkan& font, unsigned int height)
  {
    auto allocatedHeight = height;
    auto texture = font.ReallocTexture(allocatedHeight);
    if (!texture)
      return false;
    font.m_texture = std::move(texture);
    return true;
  }

  static CTexture& Atlas(CGUIFontTTFVulkan& font) { return *font.m_texture; }

  static bool CopyGlyph(CGUIFontTTFVulkan& font,
                        unsigned int x,
                        unsigned int y,
                        unsigned int width,
                        unsigned int height,
                        const std::vector<uint8_t>& alpha)
  {
    if (alpha.size() != static_cast<size_t>(width) * height)
      return false;
    FT_BitmapGlyphRec glyph{};
    glyph.bitmap.width = width;
    glyph.bitmap.rows = height;
    glyph.bitmap.pitch = static_cast<int>(width);
    glyph.bitmap.buffer = const_cast<unsigned char*>(alpha.data());
    return font.CopyCharToTexture(&glyph, x, y, x + width, y + height);
  }

  static bool CopyEmptyGlyph(CGUIFontTTFVulkan& font, unsigned int x, unsigned int y)
  {
    FT_BitmapGlyphRec glyph{};
    return font.CopyCharToTexture(&glyph, x, y, x, y);
  }

  static auto CachedColorRuns(const CGUIFontTTFVulkan& font, unsigned int handle)
  {
    return font.m_buffers.at(handle).colorRuns;
  }

  static bool HasBuffer(const CGUIFontTTFVulkan& font, unsigned int handle)
  {
    return font.m_buffers.find(handle) != font.m_buffers.end();
  }

  static void Queue(CGUIFontTTFVulkan& font,
                    const CVertexBuffer& buffer,
                    const GUIFontTTFTransformSnapshot& transform,
                    const CRect& clip,
                    float x,
                    float y,
                    float scrollX = 0.0F)
  {
    font.m_vertexTrans.emplace_back(x, y, 0.0F, &buffer, clip, transform, scrollX);
  }

  static size_t ScratchCapacity(const CGUIFontTTFVulkan& font)
  {
    return font.m_quadScratch.capacity();
  }

  static size_t ScratchSize(const CGUIFontTTFVulkan& font) { return font.m_quadScratch.size(); }

  static size_t ScratchLimit()
  {
    return CGUIFontTTFVulkan::MAX_RETAINED_QUAD_BYTES / sizeof(GUITextureDrawQuad);
  }

  static void DeleteAtlas(CGUIFontTTFVulkan& font) { font.DeleteHardwareTexture(); }

  static float TextureScaleY(const CGUIFontTTFVulkan& font) { return font.m_textureScaleY; }
};

namespace
{
GUIFontTTFTransformSnapshot Snapshot(CGraphicContext& context, const CRect& scissor)
{
  const auto captured = CaptureGUIFontTTFTransform(context);
  return {captured.guiMatrix, captured.guiScaleX, captured.guiScaleY, captured.depth, scissor};
}

float TriangleArea(const GUITextureDrawVertex& a,
                   const GUITextureDrawVertex& b,
                   const GUITextureDrawVertex& c)
{
  return std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * 0.5F;
}

struct AssociationFixture : KODI::RENDERING::VULKAN::TEST::RESOLVER::Fixture
{
  AssociationFixture() : association(*resolver) {}
  VulkanGuiLiveTextureAssociation association;
};
} // namespace

TEST(GUIFontTTFVulkan, GlyphCopyAdvancesGenerationAndSnapshotsOwnPixelBytes)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan font("font-atlas-mutation");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  auto& atlas = CGUIFontTTFVulkanTestAccess::Atlas(font);
  const auto beforeIdentity = atlas.SourceIdentity();
  const auto oldSnapshot = CaptureVulkanGuiTextureSourceSnapshot(atlas).snapshot;
  ASSERT_TRUE(oldSnapshot.IsValid());

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 1, 1, 2, 2,
                                                      {0x21, 0x32, 0x43, 0x54}));

  const auto afterIdentity = atlas.SourceIdentity();
  EXPECT_EQ(afterIdentity.instance, beforeIdentity.instance);
  EXPECT_EQ(afterIdentity.generation.value, beforeIdentity.generation.value + 1);
  const auto newSnapshot = CaptureVulkanGuiTextureSourceSnapshot(atlas).snapshot;
  ASSERT_TRUE(newSnapshot.IsValid());
  ASSERT_NE(newSnapshot.Identity(), oldSnapshot.Identity());

  const auto index = (1U * 4U + 1U) * 4U;
  EXPECT_EQ(newSnapshot.Pixels()[index + 0], 0xff);
  EXPECT_EQ(newSnapshot.Pixels()[index + 1], 0xff);
  EXPECT_EQ(newSnapshot.Pixels()[index + 2], 0xff);
  EXPECT_EQ(newSnapshot.Pixels()[index + 3], 0x21);
  EXPECT_EQ(oldSnapshot.Pixels()[index + 3], 0);
  EXPECT_EQ(oldSnapshot.Pixels()[(2U * 4U + 2U) * 4U + 3U], 0);
}

TEST(GUIFontTTFVulkan, EmptyGlyphCopyDoesNotAdvanceGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan font("font-atlas-empty-glyph");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  auto& atlas = CGUIFontTTFVulkanTestAccess::Atlas(font);
  const auto before = atlas.SourceIdentity();

  EXPECT_TRUE(CGUIFontTTFVulkanTestAccess::CopyEmptyGlyph(font, 2, 2));
  EXPECT_EQ(atlas.SourceIdentity(), before);
}

TEST(GUIFontTTFVulkan, MultipleAtlasesHaveIndependentContentGenerations)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan first("font-atlas-first");
  CGUIFontTTFVulkan second("font-atlas-second");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(first, 4, 4));
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(second, 4, 4));
  auto& firstAtlas = CGUIFontTTFVulkanTestAccess::Atlas(first);
  auto& secondAtlas = CGUIFontTTFVulkanTestAccess::Atlas(second);
  const auto firstIdentity = firstAtlas.SourceIdentity();
  const auto secondIdentity = secondAtlas.SourceIdentity();
  ASSERT_NE(firstIdentity.instance, secondIdentity.instance);

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(first, 0, 0, 1, 1, {0x80}));

  EXPECT_EQ(firstAtlas.SourceIdentity().instance, firstIdentity.instance);
  EXPECT_EQ(firstAtlas.SourceIdentity().generation.value, firstIdentity.generation.value + 1);
  EXPECT_EQ(secondAtlas.SourceIdentity(), secondIdentity);
}

TEST(GUIFontTTFVulkan, ResizeCreatesNewIdentityAndCorrectSnapshotExtent)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan font("font-atlas-resize");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 1, 1, 1, 1, {0xa5}));
  auto& oldAtlas = CGUIFontTTFVulkanTestAccess::Atlas(font);
  const auto oldIdentity = oldAtlas.SourceIdentity();
  const auto oldSnapshot = CaptureVulkanGuiTextureSourceSnapshot(oldAtlas).snapshot;

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::ResizeAtlas(font, 8));
  auto& resizedAtlas = CGUIFontTTFVulkanTestAccess::Atlas(font);
  const auto resizedIdentity = resizedAtlas.SourceIdentity();
  EXPECT_NE(resizedIdentity.instance, oldIdentity.instance);
  EXPECT_GT(resizedIdentity.generation.value, 1U);
  EXPECT_EQ(resizedAtlas.GetTextureWidth(), 4U);
  EXPECT_EQ(resizedAtlas.GetTextureHeight(), 8U);
  EXPECT_FLOAT_EQ(CGUIFontTTFVulkanTestAccess::TextureScaleY(font), 1.0F / 8.0F);

  const auto resizedSnapshot = CaptureVulkanGuiTextureSourceSnapshot(resizedAtlas).snapshot;
  ASSERT_TRUE(resizedSnapshot.IsValid());
  EXPECT_EQ(resizedSnapshot.Extent().width, 4U);
  EXPECT_EQ(resizedSnapshot.Extent().height, 8U);
  EXPECT_EQ(resizedSnapshot.Pixels()[(1U * 4U + 1U) * 4U + 3U], 0xa5);
  EXPECT_EQ(oldSnapshot.Extent().height, 4U);
  EXPECT_EQ(oldSnapshot.Pixels()[(1U * 4U + 1U) * 4U + 3U], 0xa5);
}

TEST(GUIFontTTFVulkan, AtlasMutationReplacesSnapshotAndUploadsLatestPixels)
{
  ScopedVulkanGuiTextureTestServices services;
  AssociationFixture fixture;
  CGUIFontTTFVulkan font("font-atlas-live-association");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 0, 0, 1, 1, {0x11}));
  auto& atlas = CGUIFontTTFVulkanTestAccess::Atlas(font);

  const auto firstSource = atlas.SourceIdentity();
  ASSERT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto firstSnapshot = fixture.association.SnapshotIdentity(firstSource);
  ASSERT_NE(firstSnapshot, 0U);
  EXPECT_EQ(fixture.resolver->State(firstSnapshot), VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);

  // The upload is pending until its submission completes, then publishes READY.
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.Complete();
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  auto firstReady = fixture.association.Resolve(atlas);
  ASSERT_EQ(firstReady.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(firstReady.lease.IsValid());
  const auto immutableFirstPixels = CaptureVulkanGuiTextureSourceSnapshot(atlas).snapshot;
  const int firstUploadCount = fixture.state.imageCreates;

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 1, 0, 1, 1, {0x72}));
  const auto secondSource = atlas.SourceIdentity();
  EXPECT_EQ(secondSource.instance, firstSource.instance);
  EXPECT_EQ(secondSource.generation.value, firstSource.generation.value + 1);
  ASSERT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto secondSnapshot = fixture.association.SnapshotIdentity(secondSource);
  ASSERT_NE(secondSnapshot, 0U);
  EXPECT_NE(secondSnapshot, firstSnapshot);
  EXPECT_EQ(fixture.association.SnapshotIdentity(firstSource), 0U);
  EXPECT_EQ(fixture.state.imageCreates, firstUploadCount + 1);
  EXPECT_EQ(fixture.resolver->State(secondSnapshot), VulkanGuiTextureResolverEntryState::UPLOAD_PENDING);

  const auto secondPixels = CaptureVulkanGuiTextureSourceSnapshot(atlas).snapshot;
  EXPECT_EQ(secondPixels.Pixels()[(0U * 4U + 1U) * 4U + 3U], 0x72);
  EXPECT_EQ(immutableFirstPixels.Pixels()[(0U * 4U + 1U) * 4U + 3U], 0);

  // The upload is pending until its submission completes, then publishes READY.
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.Complete();
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  auto secondReady = fixture.association.Resolve(atlas);
  ASSERT_EQ(secondReady.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.resolver->State(secondSnapshot), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_TRUE(firstReady.lease.IsValid());
  EXPECT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.imageCreates, firstUploadCount + 1);

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 2, 0, 1, 1, {0x83}));
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::CopyGlyph(font, 3, 0, 1, 1, {0x94}));
  const auto batchedSource = atlas.SourceIdentity();
  EXPECT_EQ(batchedSource.generation.value, secondSource.generation.value + 2);
  const auto latestPixels = CaptureVulkanGuiTextureSourceSnapshot(atlas).snapshot;
  EXPECT_EQ(latestPixels.Pixels()[(0U * 4U + 2U) * 4U + 3U], 0x83);
  EXPECT_EQ(latestPixels.Pixels()[(0U * 4U + 3U) * 4U + 3U], 0x94);
  ASSERT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto batchedSnapshot = fixture.association.SnapshotIdentity(batchedSource);
  ASSERT_NE(batchedSnapshot, 0U);
  EXPECT_NE(batchedSnapshot, secondSnapshot);
  EXPECT_EQ(fixture.state.imageCreates, firstUploadCount + 2);

  // The upload is pending until its submission completes, then publishes READY.
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.Complete();
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(batchedSnapshot), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::READY);
  const int afterBatchedUploadCount = fixture.state.imageCreates;
  EXPECT_EQ(fixture.association.Resolve(atlas).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.imageCreates, afterBatchedUploadCount);

  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::ResizeAtlas(font, 8));
  auto& resizedAtlas = CGUIFontTTFVulkanTestAccess::Atlas(font);
  const auto resizedSource = resizedAtlas.SourceIdentity();
  EXPECT_NE(resizedSource.instance, batchedSource.instance);
  EXPECT_EQ(resizedAtlas.GetTextureWidth(), 4U);
  EXPECT_EQ(resizedAtlas.GetTextureHeight(), 8U);
  ASSERT_EQ(fixture.association.Resolve(resizedAtlas).status, VulkanGuiTextureResolveStatus::PENDING);
  const auto resizedSnapshot = fixture.association.SnapshotIdentity(resizedSource);
  ASSERT_NE(resizedSnapshot, 0U);
  EXPECT_NE(resizedSnapshot, batchedSnapshot);
  EXPECT_EQ(fixture.state.imageCreates, afterBatchedUploadCount + 1);
  const auto resizedPixels = CaptureVulkanGuiTextureSourceSnapshot(resizedAtlas).snapshot;
  EXPECT_EQ(resizedPixels.Extent().width, 4U);
  EXPECT_EQ(resizedPixels.Extent().height, 8U);
  EXPECT_EQ(resizedPixels.Pixels()[(0U * 4U + 3U) * 4U + 3U], 0x94);

  // The upload is pending until its submission completes, then publishes READY.
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  fixture.Complete();
  EXPECT_EQ(fixture.association.Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(fixture.resolver->State(resizedSnapshot), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(fixture.association.Resolve(resizedAtlas).status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(fixture.state.imageCreates, afterBatchedUploadCount + 1);
}

TEST(GUIFontTTFVulkan, RegisteredFactorySelectsVulkanFont)
{
  CGUIFontTTFVulkan::Register();
  auto* font = CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test");
  ASSERT_NE(font, nullptr);
  EXPECT_NE(dynamic_cast<CGUIFontTTFVulkan*>(font), nullptr);
  delete font;
  CGUIFontTTF::ClearFactory();
}

TEST(GUIFontTTFVulkan, ClearFactoryRestoresNoOverride)
{
  CGUIFontTTFVulkan::Register();
  auto* font = CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test");
  ASSERT_NE(font, nullptr);
  CGUIFontTTF::ClearFactory();
  EXPECT_EQ(CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test"), nullptr);
  delete font;
}

TEST(GUIFontTTFVulkan, CapturedDrawUsesQueueTimeTransformAfterContextChanges)
{
  CGraphicContext context;
  auto transformA = TransformMatrix::CreateTranslation(100.0F, 50.0F) *
                    TransformMatrix::CreateScaler(2.0F, 4.0F);
  transformA.depth = 4;
  context.SetTransform(transformA, 0.5F, 0.25F);
  const auto drawA = Snapshot(context, CRect{0.0F, 0.0F, 500.0F, 400.0F});

  auto transformB = TransformMatrix::CreateTranslation(-200.0F, -300.0F) *
                    TransformMatrix::CreateScaler(3.0F, 5.0F);
  transformB.depth = 12;
  context.SetTransform(transformB, 0.25F, 0.2F);
  const auto drawB = Snapshot(context, CRect{-500.0F, -500.0F, 0.0F, 0.0F});

  const auto vertexA = GUIFontTTFVulkanGeometry::TransformVertex(drawA, 4.0F, 8.0F,
                                                                  10.0F, 8.0F, 2.0F, -1.0F);
  EXPECT_FLOAT_EQ(vertexA.x, 128.0F);
  EXPECT_FLOAT_EQ(vertexA.y, 86.0F);
  EXPECT_FLOAT_EQ(GUIFontTTFVulkanGeometry::DrawDepth(drawA), 3.0F);
  EXPECT_EQ(GUIFontTTFVulkanGeometry::TransformClip(drawA, CRect{0, 0, 20, 20}),
            CRect(100, 50, 140, 130));

  const auto vertexB = GUIFontTTFVulkanGeometry::TransformVertex(drawB, 4.0F, 8.0F,
                                                                  10.0F, 8.0F, 2.0F, -1.0F);
  EXPECT_FLOAT_EQ(vertexB.x, -161.0F);
  EXPECT_FLOAT_EQ(vertexB.y, -257.0F);
  EXPECT_FLOAT_EQ(GUIFontTTFVulkanGeometry::DrawDepth(drawB), 11.0F);
}

TEST(GUIFontTTFVulkan, MultipleQueuedDrawsKeepIndependentTransforms)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(10.0F, 20.0F) *
                           TransformMatrix::CreateScaler(2.0F, 2.0F),
                       0.5F, 0.5F);
  const auto drawA = Snapshot(context, CRect{0, 0, 100, 100});
  context.SetTransform(TransformMatrix::CreateTranslation(100.0F, 200.0F) *
                           TransformMatrix::CreateScaler(3.0F, 4.0F),
                       1.0F / 3.0F, 0.25F);
  const auto drawB = Snapshot(context, CRect{100, 200, 400, 600});

  const auto a = GUIFontTTFVulkanGeometry::TransformVertex(drawA, 6, 8, 4, 2, 2, -2);
  const auto b = GUIFontTTFVulkanGeometry::TransformVertex(drawB, 6, 8, 4, 2, 2, -2);

  EXPECT_FLOAT_EQ(a.x, 28.0F);
  EXPECT_FLOAT_EQ(a.y, 28.0F);
  EXPECT_FLOAT_EQ(b.x, 124.0F);
  EXPECT_FLOAT_EQ(b.y, 208.0F);
}

TEST(GUIFontTTFVulkan, IdentityUiTransformPreservesFontTranslationAndOffsets)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix{}, 1.0F, 1.0F);
  const auto snapshot = Snapshot(context, CRect{-100, -100, 100, 100});

  const auto vertex = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 5, 7, 11, 13, 2, -3);

  EXPECT_FLOAT_EQ(vertex.x, 18.0F);
  EXPECT_FLOAT_EQ(vertex.y, 17.0F);
  EXPECT_FLOAT_EQ(GUIFontTTFVulkanGeometry::DrawDepth(snapshot), context.GetTransformDepth());
}

TEST(GUIFontTTFVulkan, FontAnchorMatchesOrdinaryGuiVertexWithReferenceScale)
{
  CGraphicContext context;
  auto matrix = TransformMatrix::CreateTranslation(20.0F, 30.0F) *
                TransformMatrix::CreateScaler(2.0F, 2.0F);
  context.SetTransform(matrix, 0.5F, 0.5F);
  const auto snapshot = Snapshot(context, CRect{0, 0, 500, 500});

  const auto fontAnchor = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 0, 0, 10, 15, 0, 0);
  const auto textureAnchor = TransformGUIVertexToFinal(context, 10, 15);

  EXPECT_FLOAT_EQ(fontAnchor.x, textureAnchor.x);
  EXPECT_FLOAT_EQ(fontAnchor.y, textureAnchor.y);
  EXPECT_FLOAT_EQ(fontAnchor.z, textureAnchor.z);
}

TEST(GUIFontTTFVulkan, FontLocalDimensionsAreNotScaledTwice)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(10.0F, 20.0F) *
                           TransformMatrix::CreateScaler(2.0F, 2.0F),
                       0.5F, 0.5F);
  const auto snapshot = Snapshot(context, CRect{0, 0, 100, 100});

  const auto topLeft = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 0, 0, 0, 0, 0, 0);
  const auto bottomRight = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 10, 20, 0, 0, 0, 0);

  EXPECT_FLOAT_EQ(bottomRight.x - topLeft.x, 10.0F);
  EXPECT_FLOAT_EQ(bottomRight.y - topLeft.y, 20.0F);
  EXPECT_FLOAT_EQ(topLeft.x, 10.0F);
  EXPECT_FLOAT_EQ(topLeft.y, 20.0F);
}

TEST(GUIFontTTFVulkan, ScrollOffsetAndTextTranslationPrecedeCapturedUiTransform)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(10.0F, 7.0F) *
                           TransformMatrix::CreateScaler(2.0F, 3.0F),
                       0.5F, 0.25F);
  const auto snapshot = Snapshot(context, CRect{0, 0, 100, 100});

  // GL/GLES applies the font-local scale correction to the raw cached mesh,
  // then text translation and scroll offset, followed by the UI matrix.
  const auto vertex = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 4, 8, 10, 6, 2, -1);
  EXPECT_FLOAT_EQ(vertex.x, 38.0F); // ((4 * .5) + 10 + 2) * 2 + 10
  EXPECT_FLOAT_EQ(vertex.y, 28.0F); // ((8 * .25) + 6 - 1) * 3 + 7
}

TEST(GUIFontTTFVulkan, PixelAlignmentCorrectionMatchesFontBackend)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(0.25F, 0.5F) *
                       TransformMatrix::CreateScaler(1.0F, 1.0F));
  const auto snapshot = Snapshot(context, CRect{-100, -100, 100, 100});

  const auto vertex = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 1.75F, 2.5F,
                                                                 0.25F, 0.5F, 0, 0);
  // Final position of the translation is (0.5, 1.0), so the GL correction
  // adds (0.5, 0) to the glyph-local point before the GUI matrix.
  EXPECT_FLOAT_EQ(vertex.x, 2.75F);
  EXPECT_FLOAT_EQ(vertex.y, 3.5F);
}

TEST(GUIFontTTFVulkan, StripVerticesBecomeCanonicalQuadAndPreserveUvs)
{
  // RenderCharacter() source order is TL, BL, TR, BR. UV values are distinct
  // so the mapping proves they travel with their source corner.
  struct Vertex
  {
    float x;
    float y;
    float u;
    float v;
  };
  const std::array<Vertex, 4> source{{{1, 2, 0.1F, 0.2F}, {1, 12, 0.3F, 0.4F},
                                      {11, 2, 0.5F, 0.6F}, {11, 12, 0.7F, 0.8F}}};
  std::array<GUITextureDrawVertex, 4> quad{};
  for (size_t i = 0; i < quad.size(); ++i)
  {
    const auto& from = source[GUIFontTTFVulkanGeometry::VULKAN_QUAD_SOURCE_ORDER[i]];
    quad[i] = {from.x, from.y, 0, from.u, from.v};
  }

  EXPECT_EQ(quad[0].x, 1.0F);  // TL
  EXPECT_EQ(quad[0].y, 2.0F);
  EXPECT_EQ(quad[1].x, 11.0F); // TR
  EXPECT_EQ(quad[1].y, 2.0F);
  EXPECT_EQ(quad[2].x, 11.0F); // BR
  EXPECT_EQ(quad[2].y, 12.0F);
  EXPECT_EQ(quad[3].x, 1.0F);  // BL
  EXPECT_EQ(quad[3].y, 12.0F);
  EXPECT_FLOAT_EQ(quad[0].u, 0.1F);
  EXPECT_FLOAT_EQ(quad[1].u, 0.5F);
  EXPECT_FLOAT_EQ(quad[2].u, 0.7F);
  EXPECT_FLOAT_EQ(quad[3].u, 0.3F);

  // The production Vulkan geometry buffer uses indices 0,1,2, 2,3,0.
  const float firstTriangleArea = TriangleArea(quad[0], quad[1], quad[2]);
  const float secondTriangleArea = TriangleArea(quad[2], quad[3], quad[0]);
  EXPECT_FLOAT_EQ(firstTriangleArea, 50.0F);
  EXPECT_FLOAT_EQ(secondTriangleArea, 50.0F);
  EXPECT_FLOAT_EQ(firstTriangleArea + secondTriangleArea, 100.0F);
}

TEST(GUIFontTTFVulkan, ColorRunsSplitGlyphsWhereTheGlyphColourChanges)
{
  // "SIZE: 3.45": a coloured label run, a white value run, then the label colour again.
  const auto glyph = [](unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    SVertex vertex{};
    vertex.r = r;
    vertex.g = g;
    vertex.b = b;
    vertex.a = a;
    return std::array<SVertex, 4>{vertex, vertex, vertex, vertex};
  };
  std::vector<SVertex> vertices;
  for (const auto& g : {glyph(0xff, 0x40, 0, 0xff), glyph(0xff, 0x40, 0, 0xff),
                        glyph(0xff, 0xff, 0xff, 0xff), glyph(0xff, 0xff, 0xff, 0xff),
                        glyph(0xff, 0xff, 0xff, 0xff), glyph(0xff, 0x40, 0, 0xff)})
    vertices.insert(vertices.end(), g.begin(), g.end());

  const auto runs = GUIFontTTFVulkanGeometry::GlyphColorRuns(vertices);
  ASSERT_EQ(runs.size(), 3U);
  EXPECT_EQ(runs[0], std::make_pair(size_t{0}, size_t{8}));
  EXPECT_EQ(runs[1], std::make_pair(size_t{8}, size_t{20}));
  EXPECT_EQ(runs[2], std::make_pair(size_t{20}, size_t{24}));
  EXPECT_EQ(GUIFontTTFVulkanGeometry::PackVertexColor(vertices[runs[0].first]), 0xffff4000U);
  EXPECT_EQ(GUIFontTTFVulkanGeometry::PackVertexColor(vertices[runs[1].first]), 0xffffffffU);

  // Alpha is part of the colour: a fading run is its own item.
  std::vector<SVertex> fading;
  for (const auto& g : {glyph(0xff, 0xff, 0xff, 0xff), glyph(0xff, 0xff, 0xff, 0x80)})
    fading.insert(fading.end(), g.begin(), g.end());
  EXPECT_EQ(GUIFontTTFVulkanGeometry::GlyphColorRuns(fading).size(), 2U);

  // A single-colour label is one run; a partial trailing glyph is ignored.
  std::vector<SVertex> single(vertices.begin() + 8, vertices.begin() + 20);
  single.push_back(single.front());
  ASSERT_EQ(GUIFontTTFVulkanGeometry::GlyphColorRuns(single).size(), 1U);
  EXPECT_EQ(GUIFontTTFVulkanGeometry::GlyphColorRuns(single)[0].second, 12U);
  EXPECT_TRUE(GUIFontTTFVulkanGeometry::GlyphColorRuns({}).empty());
}

TEST(GUIFontTTFVulkan, ClipUsesCapturedTransformAndScissorAfterContextChanges)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(5.0F, 7.0F) *
                           TransformMatrix::CreateScaler(2.0F, 3.0F),
                       0.5F, 1.0F / 3.0F);
  const auto drawA = Snapshot(context, CRect{20.0F, 30.0F, 55.0F, 80.0F});
  auto ordinaryClip = TransformGUIRectToFinalBounds(context, CRect{10, 10, 30, 30});
  ordinaryClip.Intersect(drawA.scissor);
  context.SetTransform(TransformMatrix::CreateTranslation(-100.0F, -200.0F) *
                           TransformMatrix::CreateScaler(4.0F, 5.0F),
                       0.25F, 0.2F);

  const auto clip = GUIFontTTFVulkanGeometry::TransformClip(drawA, CRect{10, 10, 30, 30});
  EXPECT_EQ(clip, CRect(25, 37, 55, 80));
  EXPECT_EQ(clip, ordinaryClip);
}

TEST(GUIFontTTFVulkan, TranslatedTextRemainsCoherentWithFixedFinalClip)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(5.0F, 7.0F) *
                           TransformMatrix::CreateScaler(2.0F, 3.0F),
                       0.5F, 1.0F / 3.0F);
  const CRect rawClip{0, 0, 20, 20};
  const auto snapshot = Snapshot(context, CRect{0, 0, 100, 100});

  const auto finalClip = GUIFontTTFVulkanGeometry::TransformClip(snapshot, rawClip);
  const auto finalGlyphPoint = GUIFontTTFVulkanGeometry::TransformVertex(
      snapshot, 2, 2, 3, 4, 1, -1);

  EXPECT_EQ(finalClip, TransformGUIRectToFinalBounds(context, rawClip));
  EXPECT_GE(finalGlyphPoint.x, finalClip.x1);
  EXPECT_LT(finalGlyphPoint.x, finalClip.x2);
  EXPECT_GE(finalGlyphPoint.y, finalClip.y1);
  EXPECT_LT(finalGlyphPoint.y, finalClip.y2);
}

TEST(GUIFontTTFVulkan, RotatedClipUsesAllFourTransformedCorners)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateZRotation(1.57079632679F, 0.0F, 0.0F));
  const auto snapshot = Snapshot(context, CRect{-100.0F, 0.0F, 0.0F, 100.0F});

  const auto clip = GUIFontTTFVulkanGeometry::TransformClip(snapshot, CRect{10, 20, 30, 40});
  EXPECT_NEAR(clip.x1, -40.0F, 0.0001F);
  EXPECT_NEAR(clip.y1, 10.0F, 0.0001F);
  EXPECT_NEAR(clip.x2, -20.0F, 0.0001F);
  EXPECT_NEAR(clip.y2, 30.0F, 0.0001F);
}

TEST(GUIFontTTFVulkan, DepthIsCapturedAndUnaffectedByScrollOffsets)
{
  CGraphicContext context;
  auto matrix = TransformMatrix::CreateTranslation(0.0F, 0.0F, 0.25F);
  matrix.m[2][0] = 0.01F;
  matrix.m[2][1] = 0.02F;
  matrix.depth = 4;
  context.SetTransform(matrix, 1.0F, 1.0F);
  const auto snapshot = Snapshot(context, CRect{-100, -100, 100, 100});

  const auto a = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 10, 20, 0, 0, 0, 0);
  const auto b = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 10, 20, 0, 0, 100, -50);
  EXPECT_FLOAT_EQ(a.z, 0.75F);
  EXPECT_FLOAT_EQ(b.z, 0.75F);
  EXPECT_FLOAT_EQ(GUIFontTTFVulkanGeometry::DrawDepth(snapshot), 3.0F);
}

TEST(GUIFontTTFVulkan, RawGlyphCoordinatesAreTransformedOnlyOnce)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(10.0F, 20.0F) *
                           TransformMatrix::CreateScaler(2.0F, 2.0F),
                       0.5F, 0.5F);
  const auto snapshot = Snapshot(context, CRect{-100, -100, 100, 100});

  const auto vertex = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 5, 7, 0, 0, 0, 0);
  EXPECT_FLOAT_EQ(vertex.x, 15.0F);
  EXPECT_FLOAT_EQ(vertex.y, 27.0F);
}

TEST(GUIFontTTFVulkan, HostShapedReferenceScaleFits3840By2161Target)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateScaler(2.0F, 2.0F), 0.5F, 0.5F);
  const auto snapshot = Snapshot(context, CRect{0, 0, 3840, 2161});

  const auto logicalBottom = GUIFontTTFVulkanGeometry::TransformVertex(
      snapshot, 0, 0, 1920, 1080, 0, 0);
  const auto guiBottom = TransformGUIVertexToFinal(context, 1920, 1080);
  const auto glyphTop = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 100, 100, 0, 0, 0, 0);
  const auto glyphBottom = GUIFontTTFVulkanGeometry::TransformVertex(snapshot, 112, 120, 0, 0, 0, 0);

  EXPECT_FLOAT_EQ(logicalBottom.x, 3840.0F);
  EXPECT_FLOAT_EQ(logicalBottom.y, 2160.0F);
  EXPECT_FLOAT_EQ(logicalBottom.x, guiBottom.x);
  EXPECT_FLOAT_EQ(logicalBottom.y, guiBottom.y);
  EXPECT_LT(logicalBottom.y, 2161.0F);
  EXPECT_FLOAT_EQ(glyphBottom.x - glyphTop.x, 12.0F);
  EXPECT_FLOAT_EQ(glyphBottom.y - glyphTop.y, 20.0F);
}

TEST(GUIFontTTFVulkan, OrdinaryGuiVertexTransformRemainsTheSharedOracle)
{
  CGraphicContext context;
  context.SetTransform(TransformMatrix::CreateTranslation(12.0F, 9.0F) *
                           TransformMatrix::CreateScaler(1.5F, 2.0F),
                       2.0F / 3.0F, 0.5F);
  constexpr float x = 20.0F;
  constexpr float y = 30.0F;

  const auto ordinaryVertex = TransformGUIVertexToFinal(context, x, y);
  EXPECT_FLOAT_EQ(ordinaryVertex.x, context.ScaleFinalXCoord(x, y));
  EXPECT_FLOAT_EQ(ordinaryVertex.y, context.ScaleFinalYCoord(x, y));
  EXPECT_FLOAT_EQ(ordinaryVertex.z, context.ScaleFinalZCoord(x, y));
}

TEST(GUIFontTTFVulkan, CachedGlyphColorRunsFollowBufferLifetime)
{
  CGUIFontTTFVulkan font("cached-color-runs");
  std::vector<SVertex> vertices(12);
  for (size_t i = 0; i < vertices.size(); ++i)
  {
    vertices[i].r = 0xff;
    vertices[i].g = i >= 4 && i < 8 ? 0 : 0xff;
    vertices[i].b = 0xff;
    vertices[i].a = 0xff;
  }
  auto buffer = font.CreateVertexBuffer(vertices);
  const auto handle = buffer.bufferHandle;
  const std::vector<std::pair<size_t, size_t>> expected{{0, 4}, {4, 8}, {8, 12}};
  EXPECT_EQ(CGUIFontTTFVulkanTestAccess::CachedColorRuns(font, handle), expected);
  // Editing the input after creation cannot affect the immutable cached mesh.
  vertices[4].g = 0xff;
  EXPECT_EQ(CGUIFontTTFVulkanTestAccess::CachedColorRuns(font, handle), expected);
  font.DestroyVertexBuffer(buffer);
  EXPECT_FALSE(CGUIFontTTFVulkanTestAccess::HasBuffer(font, handle));
  EXPECT_EQ(buffer.bufferHandle, 0U);
}

TEST(GUIFontTTFVulkan, PreparedVertexTransformMatchesOriginalPerVertexArithmetic)
{
  const auto matrix = TransformMatrix::CreateTranslation(19.25F, -7.375F) *
                      TransformMatrix::CreateScaler(1.75F, 2.25F);
  const GUIFontTTFTransformSnapshot snapshot(matrix, 0.625F, 0.375F, 4.0F,
                                              CRect{0, 0, 100, 100});
  for (const float translateX : {-3.125F, 0.0F, 20.5F})
  {
    const float translateY = translateX * 0.75F;
    const float offsetX = -2.25F;
    const float offsetY = 3.125F;
    const GUIFontTTFVulkanGeometry::PreparedVertexTransform prepared(
        snapshot, translateX, translateY, offsetX, offsetY);
    for (const float sourceX : {-1.0F, 0.0F, 1.125F, 42.75F})
    {
      const float sourceY = sourceX * -0.875F;
      const float pixelX = matrix.TransformXCoord(translateX, translateY, 0.0F);
      const float pixelY = matrix.TransformYCoord(translateX, translateY, 0.0F);
      const float correctionX = -pixelX + std::round(pixelX);
      const float correctionY = -pixelY + std::round(pixelY);
      float x = (sourceX + correctionX) * snapshot.guiScaleX + translateX + offsetX;
      float y = (sourceY + correctionY) * snapshot.guiScaleY + translateY + offsetY;
      float z = 0.0F;
      matrix.TransformPosition(x, y, z);
      const auto actual = prepared.Apply(sourceX, sourceY);
      EXPECT_EQ(actual.x, x);
      EXPECT_EQ(actual.y, y);
      EXPECT_EQ(actual.z, z);
    }
  }
}


TEST(GUIFontTTFVulkan, ReusesBorrowedQuadStorageAcrossLabelsAndFlushes)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan font("reusable-font-quads");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  std::vector<SVertex> vertices(16);
  for (size_t i = 0; i < vertices.size(); ++i)
  {
    auto& vertex = vertices[i];
    vertex.x = static_cast<float>(i * 2);
    vertex.y = static_cast<float>(i * 3);
    vertex.u = static_cast<float>(i) / 16.0F;
    vertex.v = 0.25F;
    vertex.r = vertex.b = vertex.a = 0xff;
    vertex.g = i < 12 ? 0xff : 0;
  }
  auto buffer = font.CreateVertexBuffer(vertices);
  const CRect clip{1, 2, 100, 200};
  const GUIFontTTFTransformSnapshot transform(
      TransformMatrix::CreateTranslation(3.0F, 4.0F), 1.0F, 1.0F, 0.25F,
      CRect{0, 0, 500, 500});
  struct SinkCleanup
  {
    ~SinkCleanup() { CGUITextureVulkan::ClearDrawSink(); }
  } cleanup;
  size_t calls = 0;
  std::uintptr_t storage = 0;
  CGUITextureVulkan::SetDrawSink([&](const GUITextureDrawItem& item) {
    const size_t run = calls % 2;
    const size_t label = calls / 2;
    const auto address = reinterpret_cast<std::uintptr_t>(item.quads.data());
    if (calls == 0)
      storage = address;
    EXPECT_EQ(address, storage);
    EXPECT_EQ(item.texture, &CGUIFontTTFVulkanTestAccess::Atlas(font));
    EXPECT_EQ(item.diagnosticPrimitive, GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS);
    EXPECT_EQ(item.color, run == 0 ? 0xffffffffU : 0xffff00ffU);
    EXPECT_FLOAT_EQ(item.depth, 0.25F);
    EXPECT_TRUE(item.hasClip);
    EXPECT_EQ(item.clip, GUIFontTTFVulkanGeometry::TransformClip(transform, clip));
    ASSERT_EQ(item.quads.size(), run == 0 ? 3U : 1U);
    for (size_t q = 0; q < item.quads.size(); ++q)
    {
      const auto& quad = item.quads[q];
      for (size_t i = 0; i < 4; ++i)
      {
        const auto& source = vertices[run * 12 + q * 4 +
                                      GUIFontTTFVulkanGeometry::VULKAN_QUAD_SOURCE_ORDER[i]];
        const auto expected = GUIFontTTFVulkanGeometry::TransformVertex(
            transform, source.x, source.y, static_cast<float>(label * 10), 5.0F, 2.0F, 0.0F);
        EXPECT_FLOAT_EQ(quad.vertices[i].x, expected.x);
        EXPECT_FLOAT_EQ(quad.vertices[i].y, expected.y);
        EXPECT_FLOAT_EQ(quad.vertices[i].z, expected.z);
        EXPECT_FLOAT_EQ(quad.vertices[i].u, source.u);
        EXPECT_FLOAT_EQ(quad.vertices[i].v, source.v);
      }
      EXPECT_EQ(quad.textureRect, CRect(0, 0, 1, 1));
      EXPECT_EQ(quad.diffuseRect, quad.textureRect);
    }
    ++calls;
  });
  for (size_t frame = 0; frame < 2; ++frame)
  {
    font.Begin();
    for (size_t label = frame * 2; label < frame * 2 + 2; ++label)
      CGUIFontTTFVulkanTestAccess::Queue(font, buffer, transform, clip,
                                        static_cast<float>(label * 10), 5.0F, 2.0F);
    font.End();
    EXPECT_GE(CGUIFontTTFVulkanTestAccess::ScratchCapacity(font), 3U);
    EXPECT_EQ(CGUIFontTTFVulkanTestAccess::ScratchSize(font), 0U);
  }
  EXPECT_EQ(calls, 8U);
  font.DestroyVertexBuffer(buffer);
  CGUIFontTTFVulkanTestAccess::DeleteAtlas(font);
  EXPECT_EQ(CGUIFontTTFVulkanTestAccess::ScratchCapacity(font), 0U);
}

TEST(GUIFontTTFVulkan, OversizedQuadRunIsDrawnButNotRetained)
{
  ScopedVulkanGuiTextureTestServices services;
  CGUIFontTTFVulkan font("oversized-font-quads");
  ASSERT_TRUE(CGUIFontTTFVulkanTestAccess::InitializeAtlas(font, 4, 4));
  const size_t count = CGUIFontTTFVulkanTestAccess::ScratchLimit() + 1;
  std::vector<SVertex> vertices(count * 4);
  for (auto& vertex : vertices)
    vertex.r = vertex.g = vertex.b = vertex.a = 0xff;
  auto buffer = font.CreateVertexBuffer(vertices);
  const CRect clip{0, 0, 100, 100};
  const GUIFontTTFTransformSnapshot transform(
      TransformMatrix::CreateTranslation(0.0F, 0.0F), 1.0F, 1.0F, 0.0F, clip);
  struct SinkCleanup
  {
    ~SinkCleanup() { CGUITextureVulkan::ClearDrawSink(); }
  } cleanup;
  size_t calls = 0;
  CGUITextureVulkan::SetDrawSink([&](const GUITextureDrawItem& item) {
    ++calls;
    EXPECT_EQ(item.quads.size(), count);
  });
  font.Begin();
  CGUIFontTTFVulkanTestAccess::Queue(font, buffer, transform, clip, 0.0F, 0.0F);
  font.End();
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(CGUIFontTTFVulkanTestAccess::ScratchCapacity(font), 0U);
  font.DestroyVertexBuffer(buffer);
}

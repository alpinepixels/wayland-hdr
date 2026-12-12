/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDescriptor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboDiagnostics.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboPresentationLayout.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/PresentationResources.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererCompletion.h"

#include <optional>
#include <type_traits>
#include <unistd.h>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{

GraphicsExecutionContextIdentity OpenGlContext(uint64_t generation = 17)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

VideoPictureIdentity PresentationIdentity()
{
  return {3, 5, 7};
}

RenderFrameHandle PrimaryHandle()
{
  return {2, 11};
}

RendererWorkIdentity Work(uint64_t generation = 13)
{
  return {{1, 7}, PresentationResourceLease::Primary(PrimaryHandle()), generation};
}

KODI::VIDEO::PresentationTargetUseCorrelation TargetUse(uint64_t drawableGeneration)
{
  const KODI::VIDEO::PresentationTargetOutputProjection output{
      KODI::VIDEO::OutputSurfaceEncoding::SDR,
      KODI::VIDEO::OutputColorPrimaries::BT709,
      KODI::VIDEO::OutputColorTransfer::SDR,
      KODI::VIDEO::OutputColorRange::FULL,
      KODI::VIDEO::OutputEncoding::SDR_BT709};
  const KODI::VIDEO::PresentationTargetFormatAlphaRequirements formatAlpha{};
  const KODI::VIDEO::PresentationTargetIdentity identity{
      {1}, {drawableGeneration}, output, formatAlpha};
  return {{9}, identity};
}

LibplaceboBackendSnapshot ReadyBackendSnapshot()
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(uintptr_t{2}),
          OpenGlContext(),
          {true, true, false, 4},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 17}};
}

class CTestImporter final : public ILibplaceboFrameImporter
{
public:
  [[nodiscard]] LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::SOFTWARE;
  }

  [[nodiscard]] LibplaceboFrameImportAdmission CanImport(
      const LibplaceboFrameImportRequest& request) const override
  {
    return request.IsStructurallyValid() ? LibplaceboFrameImportAdmission::ACCEPTED
                                         : LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }

  [[nodiscard]] LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  [[nodiscard]] LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle&,
                                                 const LibplaceboBackendSnapshot&) override
  {
    return LibplaceboOperationStatus::UNSUPPORTED;
  }
};

class CTestTargetProvider final : public ILibplaceboRenderTargetProvider
{
public:
  [[nodiscard]] LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) const override
  {
    if (!backend.IsReady() || !request.IsStructurallyValid())
      return LibplaceboRenderTargetAdmission::INVALID_DESCRIPTOR;
    return backend.executionContext == request.executionContext
               ? LibplaceboRenderTargetAdmission::ACCEPTED
               : LibplaceboRenderTargetAdmission::STALE_CONTEXT;
  }
};
} // namespace

TEST(LibplaceboArchitectureTrenchTest, ExecutionContextIdentityIsExactAndGenerationQualified)
{
  const auto context = OpenGlContext();
  EXPECT_TRUE(context.IsValid());
  EXPECT_EQ(context, OpenGlContext());

  auto stale = context;
  ++stale.contextGeneration;
  EXPECT_NE(stale, context);

  stale = context;
  stale.backendType = GraphicsBackendType::UNKNOWN;
  EXPECT_FALSE(stale.IsValid());
  EXPECT_NE(stale, context);
}

TEST(LibplaceboArchitectureTrenchTest, VideoDamageUsesPresenterProjectionAndDrawableGeneration)
{
  LibplaceboPresentationLayoutSnapshot layout;
  layout.surface = {OpenGlContext(), 23};
  layout.layoutGeneration = 4;
  layout.backbufferPixelWidth = 3840;
  layout.backbufferPixelHeight = 2161;
  layout.destination = {{{100.0F, 50.0F}, {2020.0F, 50.0F},
                        {2020.0F, 1050.0F}, {100.0F, 1050.0F}}};
  layout.compositeAlpha = 1.0F;
  layout.authorization = {PresentationIdentity(), PrimaryHandle(), 17, TargetUse(41)};

  const auto damage = ResolveLibplaceboPresentationDamageRegion(layout);
  ASSERT_TRUE(damage);
  EXPECT_EQ(damage->drawableGeneration, 41);
  EXPECT_EQ(damage->x, 100);
  EXPECT_EQ(damage->y, 50);
  EXPECT_EQ(damage->width, 1920);
  EXPECT_EQ(damage->height, 1000);
}

TEST(LibplaceboArchitectureTrenchTest, VideoDamageKeepsDrawableAndVideoExtentsDistinct)
{
  LibplaceboPresentationLayoutSnapshot layout;
  layout.surface = {OpenGlContext(), 24};
  layout.layoutGeneration = 5;
  layout.backbufferPixelWidth = 3840;
  layout.backbufferPixelHeight = 2161;
  layout.destination = {{{0.0F, 0.0F}, {3840.0F, 0.0F},
                        {3840.0F, 2160.0F}, {0.0F, 2160.0F}}};
  layout.compositeAlpha = 1.0F;
  layout.authorization = {PresentationIdentity(), PrimaryHandle(), 17, TargetUse(42)};

  const auto damage = ResolveLibplaceboPresentationDamageRegion(layout);
  ASSERT_TRUE(damage);
  EXPECT_EQ(damage->width, 3840);
  EXPECT_EQ(damage->height, 2160);
  EXPECT_NE(damage->height, layout.backbufferPixelHeight);
}

TEST(LibplaceboArchitectureTrenchTest, VideoDamageRequiresQualifiedDrawableLifetime)
{
  LibplaceboPresentationLayoutSnapshot layout;
  layout.surface = {OpenGlContext(), 99};
  layout.layoutGeneration = 6;
  layout.backbufferPixelWidth = 3840;
  layout.backbufferPixelHeight = 2161;
  layout.destination = {{{0.0F, 0.0F}, {3840.0F, 0.0F},
                        {3840.0F, 2160.0F}, {0.0F, 2160.0F}}};
  layout.compositeAlpha = 1.0F;
  layout.authorization = {PresentationIdentity(), PrimaryHandle(), 17, TargetUse(43)};

  const auto damage = ResolveLibplaceboPresentationDamageRegion(layout);
  ASSERT_TRUE(damage);
  EXPECT_EQ(damage->drawableGeneration, 43);
  EXPECT_NE(damage->drawableGeneration, layout.surface.surfaceGeneration);

  layout.authorization.targetUse.reset();
  EXPECT_FALSE(ResolveLibplaceboPresentationDamageRegion(layout));
}

TEST(LibplaceboArchitectureTrenchTest, BackendSnapshotPreservesIdentityAndCapabilitiesExactly)
{
  const auto snapshot = ReadyBackendSnapshot();

  EXPECT_TRUE(snapshot.IsReady());
  EXPECT_EQ(snapshot.executionContext, OpenGlContext());
  EXPECT_TRUE(snapshot.capabilities.externalImageImport);
  EXPECT_TRUE(snapshot.capabilities.explicitCompletionEvidence);
  EXPECT_FALSE(snapshot.capabilities.renderTargetProvider);
  EXPECT_EQ(snapshot.capabilities.maxExternalImagePlanes, 4U);
  EXPECT_TRUE(snapshot.executionDomain.IsValid());
  EXPECT_EQ(snapshot.executionDomain.kind, LibplaceboExecutionDomainKind::CONTEXT_AFFINE);
  EXPECT_EQ(snapshot.executionDomain.generation, 17U);
}

TEST(LibplaceboArchitectureTrenchTest, SinglePrimaryResourceRetainsOneLogicalPresentationIdentity)
{
  const auto identity = PresentationIdentity();
  const auto handle = PrimaryHandle();
  const auto resources = PresentationResourceSet::SinglePrimary(identity, handle);

  EXPECT_TRUE(resources.IsSinglePrimary());
  EXPECT_TRUE(resources.IsStructurallyValid());
  EXPECT_EQ(resources.presentationIdentity.epoch, identity.epoch);
  EXPECT_EQ(resources.presentationIdentity.sequence, identity.sequence);
  ASSERT_TRUE(resources.primary.primaryHandle.has_value());
  EXPECT_EQ(*resources.primary.primaryHandle, handle);
  EXPECT_FALSE(resources.primary.auxiliaryIdentity.has_value());
}

TEST(LibplaceboArchitectureTrenchTest, AuxiliaryResourceLeasesRemainIndependentlyQualified)
{
  auto resources = PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const PresentationResourceLease enhancement{PresentationResourceRole::ENHANCEMENT_LAYER,
                                              std::nullopt,
                                              PresentationResourceLeaseIdentity{101, 13}};
  const PresentationResourceLease alpha{PresentationResourceRole::ALPHA, std::nullopt,
                                        PresentationResourceLeaseIdentity{102, 17}};
  resources.auxiliaryResources = {enhancement, alpha};

  EXPECT_TRUE(resources.IsStructurallyValid());
  EXPECT_FALSE(resources.IsSinglePrimary());
  ASSERT_TRUE(resources.auxiliaryResources[0].auxiliaryIdentity.has_value());
  ASSERT_TRUE(resources.auxiliaryResources[1].auxiliaryIdentity.has_value());
  EXPECT_NE(*resources.auxiliaryResources[0].auxiliaryIdentity,
            *resources.auxiliaryResources[1].auxiliaryIdentity);

  ++resources.auxiliaryResources[0].auxiliaryIdentity->lifetimeGeneration;
  EXPECT_TRUE(resources.IsStructurallyValid());
  EXPECT_EQ(resources.presentationIdentity.epoch, PresentationIdentity().epoch);
  EXPECT_EQ(resources.presentationIdentity.sequence, PresentationIdentity().sequence);
}

TEST(LibplaceboArchitectureTrenchTest, DuplicateAuxiliaryLeaseIsRejectedWithoutChangingPrimary)
{
  auto resources = PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const PresentationResourceLease auxiliary{PresentationResourceRole::SECONDARY_VIEW, std::nullopt,
                                            PresentationResourceLeaseIdentity{301, 23}};
  resources.auxiliaryResources = {auxiliary, auxiliary};

  EXPECT_FALSE(resources.IsStructurallyValid());
  ASSERT_TRUE(resources.primary.primaryHandle.has_value());
  EXPECT_EQ(*resources.primary.primaryHandle, PrimaryHandle());
}

TEST(LibplaceboArchitectureTrenchTest, DuplicateAuxiliaryRoleIsRejectedWithoutChangingPrimary)
{
  auto resources = PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  resources.auxiliaryResources = {
      {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
       PresentationResourceLeaseIdentity{301, 23}},
      {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
       PresentationResourceLeaseIdentity{302, 29}}};

  EXPECT_FALSE(resources.IsStructurallyValid());
  ASSERT_TRUE(resources.primary.primaryHandle.has_value());
  EXPECT_EQ(*resources.primary.primaryHandle, PrimaryHandle());
}

TEST(LibplaceboArchitectureTrenchTest, CompletionTokenRequiresExactContextAndWorkIdentity)
{
  RendererCompletionToken token{OpenGlContext(), Work(), RendererCompletionState::PENDING};

  EXPECT_TRUE(token.IsValid());
  EXPECT_TRUE(token.IsExactFor(OpenGlContext(), Work()));
  EXPECT_FALSE(token.IsExactFor(OpenGlContext(), Work(14)));
  EXPECT_FALSE(token.IsExactFor(OpenGlContext(18), Work()));

  token.state = RendererCompletionState::INVALID;
  EXPECT_FALSE(token.IsValid());
}

TEST(LibplaceboArchitectureTrenchTest, ExternalImageDescriptionIsMoveOnlyAndValidatesLayout)
{
  static_assert(!std::is_copy_constructible_v<ExternalImageDescriptor>);
  ExternalImageDescriptor descriptor;
  descriptor.width = 1920;
  descriptor.height = 1080;
  descriptor.sourceFormat = {0x3231564e};
  descriptor.objects.emplace_back(ExternalImageHandle{dup(STDIN_FILENO)}, 4096,
                                  ExternalImageModifier::ImplicitOrUnknown());
  descriptor.layers = {
      {0, {0x20203852}, 0, 0, 1920},
      {1, {0x38385247}, 0, 2048, 1920}};

  EXPECT_TRUE(descriptor.IsStructurallyValid());
  EXPECT_TRUE(descriptor.objects.front().handle.IsValid());

  descriptor.layers[1].objectIndex = 1;
  EXPECT_FALSE(descriptor.IsStructurallyValid());
}

TEST(LibplaceboArchitectureTrenchTest, ImporterAndTargetContractsRemainAdmissionOnly)
{
  static_assert(std::is_abstract_v<ILibplaceboFrameImporter>);
  static_assert(std::is_abstract_v<ILibplaceboRenderTargetProvider>);

  CTestImporter importer;
  LibplaceboFrameImportRequest importRequest{nullptr,
                                             PresentationResourceLease::Primary(PrimaryHandle()),
                                             OpenGlContext(), ReadyBackendSnapshot(), {}};
  EXPECT_EQ(importer.Kind(), LibplaceboFrameImporterKind::SOFTWARE);
  EXPECT_EQ(importer.CanImport(importRequest), LibplaceboFrameImportAdmission::INVALID_REQUEST);

  CTestTargetProvider targetProvider;
  const LibplaceboRenderTargetRequest target{
      OpenGlContext(), 1920, 1080, LibplaceboRenderTargetFormat::FLOAT_RGBA_16};
  EXPECT_EQ(targetProvider.CanProvide(ReadyBackendSnapshot(), target),
            LibplaceboRenderTargetAdmission::ACCEPTED);
  EXPECT_EQ(targetProvider.CanProvide(
                ReadyBackendSnapshot(),
                {OpenGlContext(18), 1920, 1080, LibplaceboRenderTargetFormat::FLOAT_RGBA_16}),
            LibplaceboRenderTargetAdmission::STALE_CONTEXT);
}

TEST(LibplaceboArchitectureTrenchTest, DiagnosticsArePassiveBackendNeutralValueFacts)
{
  LibplaceboRendererDiagnosticSnapshot diagnostic;
  diagnostic.stage = LibplaceboRendererDiagnosticStage::COMPLETION;
  diagnostic.outcome = LibplaceboRendererDiagnosticOutcome::PENDING;
  diagnostic.executionContext = OpenGlContext();
  diagnostic.presentationIdentity = PresentationIdentity();
  diagnostic.resourceRole = PresentationResourceRole::PRIMARY;
  diagnostic.primaryHandle = PrimaryHandle();
  diagnostic.work = Work();
  diagnostic.completion = {OpenGlContext(), Work(), RendererCompletionState::PENDING};

  EXPECT_TRUE(diagnostic.executionContext.IsValid());
  ASSERT_TRUE(diagnostic.completion.has_value());
  EXPECT_TRUE(diagnostic.completion->IsExactFor(OpenGlContext(), Work()));
}

/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboPresenter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_target, g_source;
bool g_drawIssued;
pl_log Log() { return reinterpret_cast<pl_log>(&g_log); }
pl_gpu Gpu() { return reinterpret_cast<pl_gpu>(&g_gpu); }
pl_fmt Format(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return reinterpret_cast<pl_fmt>(&g_format);
}
pl_tex Texture(pl_gpu, const pl_tex_params*) { return reinterpret_cast<pl_tex>(&g_target); }
void Destroy(pl_gpu, pl_tex* texture) { *texture = nullptr; }
unsigned int Unwrap(pl_gpu, pl_tex, unsigned int* target, int* format, unsigned int* fbo)
{
  *target = 0x0DE1; // GL_TEXTURE_2D without including a GL header in this test.
  *format = 0;
  *fbo = 0;
  return 91;
}
bool Draw(const OpenGLLibplaceboNativeTarget&, const LibplaceboPresentationLayoutSnapshot&)
{
  g_drawIssued = true;
  return true;
}
bool FailDraw(const OpenGLLibplaceboNativeTarget&, const LibplaceboPresentationLayoutSnapshot&)
{
  g_drawIssued = true;
  return false;
}
GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}
LibplaceboBackendSnapshot Snapshot()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7}};
}
class Backend final : public ILibplaceboBackend
{
public:
  LibplaceboBackendSnapshot Snapshot() const override { return ::Snapshot(); }
  void Shutdown() override {}
};
class Authorization final : public ILibplaceboPresentationAuthorizationValidator
{
public:
  bool current{true};
  bool IsCurrent(const LibplaceboPresentationAuthorization&) const override { return current; }
};
VideoPictureIdentity Picture(uint64_t sequence = 2) { return {1, sequence, 3}; }
PresentationResourceSet Resources(const VideoPictureIdentity& picture, int index)
{
  return PresentationResourceSet::SinglePrimary(picture, {index, static_cast<uint64_t>(index + 4)});
}
class Importer final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::SOFTWARE; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle&,
                                   const LibplaceboBackendSnapshot&) override
  {
    return LibplaceboOperationStatus::SUCCESS;
  }
};
LibplaceboImportedResourceBundle Imported(const PresentationResourceLease& lease)
{
  LibplaceboImportedResourceLayout layout{KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
                                          16, 16, 8, 8, 0,
                                          {{0, 16, 16, 1, {PL_CHANNEL_Y}}}};
  LibplaceboImportedResourceBundle bundle{lease, Context(), LibplaceboFrameImporterKind::SOFTWARE,
                                          {{0, 16, 16}},
                                          LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
                                          layout};
  pl_plane plane{};
  plane.texture = reinterpret_cast<pl_tex>(&g_source);
  plane.components = 1;
  plane.component_mapping[0] = PL_CHANNEL_Y;
  bundle.planes.push_back({{0, 16, 16}, plane, plane.texture});
  return bundle;
}
LibplaceboPresentationLayoutSnapshot Layout(CLibplaceboRenderSurfaceOwner& surfaceOwner,
                                            CLibplaceboPresentationLayoutOwner& owner,
                                            const VideoPictureIdentity& picture,
                                            const RenderFrameHandle& frame)
{
  const auto surface = surfaceOwner.Publish(Context());
  EXPECT_TRUE(surface);
  LibplaceboPresentationLayoutSnapshot candidate{};
  candidate.surface = *surface;
  candidate.backbufferPixelWidth = 16;
  candidate.backbufferPixelHeight = 16;
  candidate.destination = {{{0, 0}, {16, 0}, {16, 16}, {0, 16}}};
  candidate.sampling = LibplaceboPresentationSampling::LINEAR;
  candidate.compositeAlpha = 1.0F;
  candidate.authorization = {picture, frame, 11};
  const auto layout = owner.Publish(candidate);
  EXPECT_TRUE(layout);
  return *layout;
}
} // namespace

TEST(OpenGLLibplaceboPresenterTest, SubmittedPresentationConsumesCurrentButRetainsExactHistory)
{
  g_drawIssued = false;
  const auto picture = Picture();
  const auto resources = Resources(picture, 0);
  CLibplaceboRendererSlots slots(2);
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported, importer,
                                         Snapshot()),
            RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Snapshot(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator workCoordinator;
  const auto first = workCoordinator.Reserve(slots, *target.target, slot.handle, picture,
                                             resources.primary, Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_EQ(target.target->MarkContentSubmission(first.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto borrow = target.target->Borrow();
  ASSERT_TRUE(borrow);
  CLibplaceboRenderSurfaceOwner surfaceOwner;
  CLibplaceboPresentationLayoutOwner layoutOwner;
  const auto layout = Layout(surfaceOwner, layoutOwner, picture, *resources.primary.primaryHandle);
  Authorization authorization;
  const LibplaceboBackendExecutionLease lease{Context(),
                                               {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7},
                                               LibplaceboExecutionLeaseStatus::ACCEPTED};
  const LibplaceboPresentationRequest request{first.work,
                                               first.target,
                                               lease.executionDomain,
                                               picture,
                                               first.content,
                                               &*borrow,
                                               &lease,
                                               &layout,
                                               &layoutOwner,
                                               &authorization};
  Backend backend;
  CLibplaceboPresentationCoordinator presenterCoordinator;
  COpenGLLibplaceboPresenter presenter{presenterCoordinator, backend, {Unwrap, Draw}};
  const auto present = presenter.Present(request);
  ASSERT_EQ(present.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(present.use);
  EXPECT_TRUE(present.use->IsValid());
  EXPECT_TRUE(g_drawIssued);
  EXPECT_FALSE(target.target->CurrentContent());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 1U);
  EXPECT_EQ(target.target->OutstandingUseCount(), 2U);

  const auto picture2 = Picture(4);
  const auto resources2 = Resources(picture2, 1);
  const auto slot2 = slots.ReserveCurrentExecution(resources2, Context());
  ASSERT_TRUE(slot2.IsAccepted());
  auto imported2 = Imported(resources2.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot2.handle, resources2.primary, Context(), imported2, importer,
                                         Snapshot()),
            RendererSlotImportStatus::ACCEPTED);
  const auto second = workCoordinator.Reserve(slots, *target.target, slot2.handle, picture2,
                                              resources2.primary, Context());
  EXPECT_TRUE(second.IsAccepted());
  EXPECT_NE(second.content, first.content);
  // W1/P1 remain pending when C2 becomes current; only OpenGL command order,
  // not physical completion, makes the sequential overwrite admissible.
  EXPECT_EQ(target.target->OutstandingUseCount(), 3U);
  ASSERT_EQ(target.target->MarkContentSubmission(second.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  const auto layout2 = Layout(surfaceOwner, layoutOwner, picture2, *resources2.primary.primaryHandle);
  const LibplaceboPresentationRequest secondRequest{second.work,
                                                     second.target,
                                                     lease.executionDomain,
                                                     picture2,
                                                     second.content,
                                                     &*borrow,
                                                     &lease,
                                                     &layout2,
                                                     &layoutOwner,
                                                     &authorization};
  EXPECT_EQ(presenter.Present(secondRequest).status, LibplaceboOperationStatus::RETRY_LATER);
  EXPECT_TRUE(workCoordinator.ReconcileSyntheticCompletion(
      slots, *target.target, first, {Context(), first.work, RendererCompletionState::COMPLETE}));
}

TEST(OpenGLLibplaceboPresenterTest, PreIssueFailureRestoresCurrentAndPostIssueFailureContainsUse)
{
  const auto picture = Picture();
  const auto resources = Resources(picture, 0);
  CLibplaceboRendererSlots slots(1);
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported, importer,
                                         Snapshot()),
            RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Snapshot(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator workCoordinator;
  const auto work = workCoordinator.Reserve(slots, *target.target, slot.handle, picture,
                                            resources.primary, Context());
  ASSERT_TRUE(work.IsAccepted());
  ASSERT_EQ(target.target->MarkContentSubmission(work.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto borrow = target.target->Borrow();
  ASSERT_TRUE(borrow);
  CLibplaceboRenderSurfaceOwner surfaceOwner;
  CLibplaceboPresentationLayoutOwner layoutOwner;
  const auto layout = Layout(surfaceOwner, layoutOwner, picture, *resources.primary.primaryHandle);
  Authorization authorization;
  const LibplaceboBackendExecutionLease lease{Context(),
                                               {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7},
                                               LibplaceboExecutionLeaseStatus::ACCEPTED};
  const LibplaceboPresentationRequest request{work.work, work.target, lease.executionDomain, picture,
                                               work.content, &*borrow, &lease, &layout, &layoutOwner,
                                               &authorization};
  Backend backend;
  CLibplaceboPresentationCoordinator coordinator;
  COpenGLLibplaceboPresenter preIssue{coordinator, backend, {nullptr, Draw}};
  EXPECT_EQ(preIssue.Present(request).status, LibplaceboOperationStatus::BACKEND_ERROR);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 0U);

  COpenGLLibplaceboPresenter postIssue{coordinator, backend, {Unwrap, FailDraw}};
  const auto postIssueResult = postIssue.Present(request);
  EXPECT_EQ(postIssueResult.status, LibplaceboOperationStatus::BACKEND_ERROR);
  ASSERT_TRUE(postIssueResult.use);
  EXPECT_EQ(postIssueResult.use->presentationUseGeneration, 2U);
  EXPECT_FALSE(target.target->CurrentContent());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 1U);
}

TEST(OpenGLLibplaceboPresenterTest, LayoutAndSurfaceGenerationsRejectStalePresentation)
{
  CLibplaceboRenderSurfaceOwner surfaceOwner;
  CLibplaceboPresentationLayoutOwner owner;
  const auto firstSurface = surfaceOwner.Publish(Context());
  const auto secondSurface = surfaceOwner.Publish(Context());
  ASSERT_TRUE(firstSurface && secondSurface);
  EXPECT_NE(firstSurface->surfaceGeneration, secondSurface->surfaceGeneration);
  EXPECT_EQ(firstSurface->executionContext, secondSurface->executionContext);
  LibplaceboPresentationLayoutSnapshot candidate{};
  candidate.surface = *secondSurface;
  candidate.backbufferPixelWidth = 16;
  candidate.backbufferPixelHeight = 16;
  candidate.compositeAlpha = 1.0F;
  candidate.authorization = {Picture(), {0, 4}, 11};
  const auto firstLayout = owner.Publish(candidate);
  ASSERT_TRUE(firstLayout);
  candidate.backbufferPixelWidth = 32;
  const auto secondLayout = owner.Publish(candidate);
  ASSERT_TRUE(secondLayout);
  EXPECT_NE(firstLayout->layoutGeneration, secondLayout->layoutGeneration);
  EXPECT_FALSE(owner.IsCurrent(*firstLayout));
  EXPECT_TRUE(owner.IsCurrent(*secondLayout));
}

TEST(OpenGLLibplaceboPresenterTest, PresenterGenerationExhaustionFailsClosed)
{
  CLibplaceboPresentationCoordinator coordinator{std::numeric_limits<uint64_t>::max()};
  CLibplaceboRenderSurfaceOwner surfaceOwner;
  CLibplaceboPresentationLayoutOwner layoutOwner;
  const auto picture = Picture();
  const auto resources = Resources(picture, 0);
  CLibplaceboRendererSlots slots(1);
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported, importer,
                                         Snapshot()), RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Snapshot(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator workCoordinator;
  const auto work = workCoordinator.Reserve(slots, *target.target, slot.handle, picture,
                                            resources.primary, Context());
  ASSERT_TRUE(work.IsAccepted());
  ASSERT_EQ(target.target->MarkContentSubmission(work.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto borrow = target.target->Borrow();
  ASSERT_TRUE(borrow);
  const auto layout = Layout(surfaceOwner, layoutOwner, picture, *resources.primary.primaryHandle);
  Authorization authorization;
  const LibplaceboBackendExecutionLease lease{Context(),
                                               {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7},
                                               LibplaceboExecutionLeaseStatus::ACCEPTED};
  const LibplaceboPresentationRequest request{work.work, work.target, lease.executionDomain, picture,
                                               work.content, &*borrow, &lease, &layout, &layoutOwner,
                                               &authorization};
  EXPECT_EQ(coordinator.Reserve(*target.target, request).status, LibplaceboOperationStatus::RETRY_LATER);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
}

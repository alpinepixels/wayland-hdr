/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboPresenter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationCadenceTrace.h"

#include <cstdlib>
#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_target, g_source;
bool g_drawIssued;
unsigned int g_drawTexture;
uint32_t g_frozenCaptureCount;
uint32_t g_frozenDestroyCount;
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
bool Draw(const OpenGLLibplaceboNativeTarget& target,
          const LibplaceboPresentationLayoutSnapshot&)
{
  g_drawIssued = true;
  g_drawTexture = target.texture;
  return true;
}
bool CaptureFrozen(const OpenGLLibplaceboNativeTarget& source,
                   uint32_t width,
                   uint32_t height,
                   OpenGLLibplaceboNativeTarget* frozen)
{
  if (source.texture != 91 || width != 16 || height != 16 || frozen == nullptr)
    return false;
  ++g_frozenCaptureCount;
  *frozen = {197, 0x0DE1, 0, 0};
  return true;
}
void DestroyFrozen(OpenGLLibplaceboNativeTarget* frozen)
{
  ++g_frozenDestroyCount;
  *frozen = {};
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
class CompletionProvider final : public IRendererCompletionProvider
{
public:
  RendererCompletionReservationResult Reserve(const RendererCompletionKey& key,
                                              const GraphicsExecutionContextIdentity& context,
                                              const LibplaceboExecutionDomain& domain) override
  {
    ++reserveCalls;
    if (reserveFails)
      return {RendererCompletionProviderStatus::RETRY_LATER, {}};
    reservation = {key, context, domain, ++generation};
    state = RendererCompletionReservationState::RESERVED_PRE_ISSUE;
    return {RendererCompletionProviderStatus::SUCCESS, reservation};
  }
  RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& candidate) override
  {
    ++cancelCalls;
    if (candidate != reservation || state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = RendererCompletionReservationState::INVALID;
    return RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& candidate) override
  {
    ++attachCalls;
    attachSawDraw = g_drawIssued;
    if (candidate != reservation || state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = attachFails ? RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE
                        : RendererCompletionReservationState::ATTACHED_PENDING;
    return attachFails ? RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE
                       : RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                   const LibplaceboExecutionDomain& domain) override
  {
    if (context != reservation.executionContext || domain != reservation.executionDomain)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    if (state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
      return {RendererCompletionProviderStatus::SUCCESS,
              {{reservation, RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE}}};
    if (state != RendererCompletionReservationState::ATTACHED_PENDING &&
        state != RendererCompletionReservationState::TERMINAL)
      return {};
    if (complete)
      state = RendererCompletionReservationState::TERMINAL;
    return {RendererCompletionProviderStatus::SUCCESS,
            {{reservation, complete ? RendererCompletionPollDisposition::COMPLETE
                                    : RendererCompletionPollDisposition::PENDING}}};
  }
  RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& candidate) override
  {
    ++removeCalls;
    if (candidate != reservation || state != RendererCompletionReservationState::TERMINAL)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = RendererCompletionReservationState::INVALID;
    return RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionRegistrySnapshot Snapshot() const override
  {
    return {1, state == RendererCompletionReservationState::INVALID ? 0U : 1U,
            state == RendererCompletionReservationState::ATTACHED_PENDING ? 1U : 0U,
            state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE ? 1U
                                                                                             : 0U};
  }

  bool reserveFails{};
  bool attachFails{};
  bool complete{};
  bool attachSawDraw{};
  uint32_t reserveCalls{};
  uint32_t cancelCalls{};
  uint32_t attachCalls{};
  uint32_t removeCalls{};

private:
  uint64_t generation{};
  RendererCompletionReservation reservation;
  RendererCompletionReservationState state{RendererCompletionReservationState::INVALID};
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

TEST(OpenGLLibplaceboPresenterTest, SubmittedPresentationRetainsCurrentUntilReplacement)
{
  g_drawIssued = false;
  g_drawTexture = 0;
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
  CompletionProvider completion;
  COpenGLLibplaceboPresenter presenter{presenterCoordinator, backend, completion, {Unwrap, Draw}};
  const auto present = presenter.Present(request);
  ASSERT_EQ(present.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(present.use);
  EXPECT_TRUE(present.use->IsValid());
  EXPECT_TRUE(g_drawIssued);
  EXPECT_EQ(g_drawTexture, 91U);
  EXPECT_TRUE(completion.attachSawDraw);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, first.content);
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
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
  // C1 remains repeat-presentable after its first submission, but C2 is the
  // explicit replacement boundary. W1/P1 may still be pending; only OpenGL
  // command order, not physical completion, makes the sequential overwrite
  // admissible, exactly as before retained-current semantics.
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

  completion.complete = true;
  CLibplaceboCompletionCoordinator completionCoordinator;
  EXPECT_EQ(
      completionCoordinator
          .PollAndReconcile(completion, slots, *target.target, Context(), lease.executionDomain)
          .completed,
      1U);
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 0U);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, second.content);
  EXPECT_EQ(presenter.Present(secondRequest).status, LibplaceboOperationStatus::SUCCESS);
}

TEST(OpenGLLibplaceboPresenterTest, SameCurrentContentCanBePresentedAgainAfterCompletion)
{
  setenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE", "1", 1);
  KODI::VIDEO::CPresentationCadenceTrace::ResetForTesting();
  static_cast<void>(KODI::VIDEO::CPresentationCadenceTrace::BeginRenderLoop());
  g_drawIssued = false;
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
  CompletionProvider completion;
  COpenGLLibplaceboPresenter presenter{coordinator, backend, completion, {Unwrap, Draw}};

  const auto first = presenter.Present(request);
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.use);
  EXPECT_EQ(KODI::VIDEO::CPresentationCadenceTrace::Snapshot().videoDrawCountSincePreviousSwap,
            1U);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, work.content);
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());

  completion.complete = true;
  CLibplaceboCompletionCoordinator completionCoordinator;
  EXPECT_EQ(completionCoordinator
                .PollAndReconcile(completion, slots, *target.target, Context(), lease.executionDomain)
                .completed,
            1U);
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 0U);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());

  g_drawIssued = false;
  const auto repeated = presenter.Present(request);
  EXPECT_EQ(repeated.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(repeated.use);
  EXPECT_TRUE(g_drawIssued);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, work.content);
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
  unsetenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE");
  KODI::VIDEO::CPresentationCadenceTrace::ResetForTesting();
}

TEST(OpenGLLibplaceboPresenterTest, StableRedrawCanOverlapEarlierPresenterRead)
{
  g_drawIssued = false;
  const auto picture = Picture();
  const RendererSlotHandle slot{0, 11};
  const auto primary = PresentationResourceLease::Primary({0, 11});
  const RendererWorkIdentity work{slot, primary, 101, {}};
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Snapshot(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  const RenderTargetContentIdentity content{target.target->Descriptor().identity, work, 201};
  ASSERT_EQ(target.target->ReserveContent(content, picture, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.target->CommitContent(content, Context()), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.target->RegisterWork(work, content, picture, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.target->MarkContentSubmission(content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto borrow = target.target->Borrow();
  ASSERT_TRUE(borrow);
  CLibplaceboRenderSurfaceOwner surfaceOwner;
  CLibplaceboPresentationLayoutOwner layoutOwner;
  const auto layout = Layout(surfaceOwner, layoutOwner, picture, {0, 11});
  Authorization authorization;
  const LibplaceboBackendExecutionLease lease{Context(),
                                              {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7},
                                              LibplaceboExecutionLeaseStatus::ACCEPTED};
  LibplaceboPresentationRequest request{work, target.target->Descriptor().identity,
                                         lease.executionDomain, picture, content, &*borrow, &lease,
                                         &layout, &layoutOwner, &authorization};
  Backend backend;
  CLibplaceboPresentationCoordinator coordinator;
  CompletionProvider completion;
  COpenGLLibplaceboPresenter presenter{coordinator, backend, completion, {Unwrap, Draw}};

  ASSERT_EQ(presenter.Present(request).status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 1U);

  request.useKind = LibplaceboPresentationUseKind::STABLE_REDRAW;
  EXPECT_EQ(presenter.Present(request).status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 2U);
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
}

TEST(OpenGLLibplaceboPresenterTest, FrozenOutputDiagnosticCopiesOnceAndKeepsNormalUseOwnership)
{
  g_drawIssued = false;
  g_drawTexture = 0;
  g_frozenCaptureCount = 0;
  g_frozenDestroyCount = 0;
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
  CompletionProvider completion;
  ASSERT_EQ(setenv("KODI_STAGE5_DIAGNOSTIC_FROZEN_OUTPUT_STOP_RENDER", "1", 1), 0);
  {
    COpenGLLibplaceboPresenter presenter{
        coordinator, backend, completion, {Unwrap, Draw, CaptureFrozen, DestroyFrozen}};
    const auto first = presenter.Present(request);
    ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
    EXPECT_EQ(g_frozenCaptureCount, 1U);
    EXPECT_EQ(g_drawTexture, 197U);
    EXPECT_EQ(target.target->PendingPresenterUseCount(), 1U);

    completion.complete = true;
    CLibplaceboCompletionCoordinator completionCoordinator;
    EXPECT_EQ(completionCoordinator
                  .PollAndReconcile(completion, slots, *target.target, Context(), lease.executionDomain)
                  .completed,
              1U);
    g_drawTexture = 0;
    EXPECT_EQ(presenter.PresentFrozenOutputDiagnostic(layout, layoutOwner, authorization),
              LibplaceboOperationStatus::SUCCESS);
    EXPECT_EQ(g_frozenCaptureCount, 1U);
    EXPECT_EQ(g_drawTexture, 197U);
  }
  unsetenv("KODI_STAGE5_DIAGNOSTIC_FROZEN_OUTPUT_STOP_RENDER");
  EXPECT_EQ(g_frozenDestroyCount, 1U);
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
  CompletionProvider preIssueCompletion;
  COpenGLLibplaceboPresenter preIssue{coordinator, backend, preIssueCompletion, {nullptr, Draw}};
  EXPECT_EQ(preIssue.Present(request).status, LibplaceboOperationStatus::BACKEND_ERROR);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 0U);
  EXPECT_EQ(preIssueCompletion.attachCalls, 0U);
  EXPECT_EQ(preIssueCompletion.cancelCalls, 1U);

  g_drawIssued = false;
  CompletionProvider capacityCompletion;
  capacityCompletion.reserveFails = true;
  COpenGLLibplaceboPresenter capacity{coordinator, backend, capacityCompletion, {Unwrap, Draw}};
  EXPECT_EQ(capacity.Present(request).status, LibplaceboOperationStatus::RETRY_LATER);
  EXPECT_FALSE(g_drawIssued);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 0U);

  g_drawIssued = false;
  CompletionProvider postIssueCompletion;
  postIssueCompletion.attachFails = true;
  COpenGLLibplaceboPresenter postIssue{
      coordinator, backend, postIssueCompletion, {Unwrap, FailDraw}};
  const auto postIssueResult = postIssue.Present(request);
  EXPECT_EQ(postIssueResult.status, LibplaceboOperationStatus::BACKEND_ERROR);
  ASSERT_TRUE(postIssueResult.use);
  // The capacity-rejected pre-issue candidate consumed its presentation-use
  // generation; a cancelled lifetime may not alias the post-issue use.
  EXPECT_EQ(postIssueResult.use->presentationUseGeneration, 3U);
  EXPECT_FALSE(target.target->CurrentContent());
  EXPECT_EQ(target.target->PendingPresenterUseCount(), 1U);
  EXPECT_TRUE(postIssueCompletion.attachSawDraw);
  EXPECT_EQ(postIssueCompletion.attachCalls, 1U);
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

/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_texture, g_source;
pl_log Log()
{
  return reinterpret_cast<pl_log>(&g_log);
}
pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}
pl_tex Texture(pl_gpu, const pl_tex_params*)
{
  return reinterpret_cast<pl_tex>(&g_texture);
}
void Destroy(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}
pl_fmt Format(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return reinterpret_cast<pl_fmt>(&g_format);
}
GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}
LibplaceboBackendSnapshot Backend()
{
  return {Log(),     Gpu(),
          Context(), {false, false, true, 0},
          true,      {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 7}};
}
VideoPictureIdentity Presentation()
{
  return {1, 2, 3};
}
PresentationResourceSet Resources()
{
  return PresentationResourceSet::SinglePrimary(Presentation(), {0, 4});
}
class Importer final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::SOFTWARE;
  }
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
                                          16,
                                          16,
                                          8,
                                          8,
                                          0,
                                          {{0, 16, 16, 1, {PL_CHANNEL_Y}}}};
  LibplaceboImportedResourceBundle bundle{
      lease,
      Context(),
      LibplaceboFrameImporterKind::SOFTWARE,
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
} // namespace

TEST(LibplaceboRenderExecutionTest, WorkReservationIsAtomicPendingAndExactlyReconciled)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  const auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator coordinator;
  const auto reserved = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                            resources.primary, Context());
  ASSERT_TRUE(reserved.IsAccepted());
  EXPECT_TRUE(reserved.content.IsValid());
  EXPECT_EQ(reserved.content.target, reserved.target);
  EXPECT_EQ(reserved.content.renderedWork, reserved.work);
  EXPECT_NE(reserved.content.contentGeneration, reserved.work.workGeneration);
  EXPECT_NE(reserved.content.contentGeneration, reserved.target.targetGeneration);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, reserved.content);
  EXPECT_EQ(target.target->CurrentContent()->lifecycle, RenderTargetContentLifecycle::COMMITTED);
  const auto slotSnapshot = slots.Snapshot(slot.handle);
  ASSERT_TRUE(slotSnapshot);
  ASSERT_EQ(slotSnapshot->resourceStates.size(), 1U);
  ASSERT_EQ(slotSnapshot->resourceStates.front().renderWork.size(), 1U);
  EXPECT_EQ(slotSnapshot->resourceStates.front().renderWork.front().content, reserved.content);
  EXPECT_EQ(target.target->OutstandingUseCount(), 1U);
  ASSERT_EQ(target.target->MarkContentSubmission(reserved.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(slots.Retire(slot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_TRUE(coordinator.ReconcileSyntheticCompletion(
      slots, *target.target, reserved,
      {Context(), reserved.work, RendererCompletionState::COMPLETE}));
  EXPECT_EQ(target.target->OutstandingUseCount(), 0U);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->physicalCompletion, RendererCompletionState::COMPLETE);
  EXPECT_EQ(target.target->RetireContent(reserved.content, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
}

TEST(LibplaceboRenderExecutionTest,
     CurrentContentBlocksOverwriteAndExplicitRetirementIssuesNewIdentity)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);

  CLibplaceboRenderWorkCoordinator coordinator;
  const auto first = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                         resources.primary, Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_EQ(target.target->MarkContentSubmission(first.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_TRUE(target.target->CurrentContent()->IsPresentable());
  EXPECT_TRUE(target.target->IsCurrentPresentableContent(Presentation(), first.content, Context()));
  auto differentPresentation = Presentation();
  ++differentPresentation.sequence;
  EXPECT_FALSE(
      target.target->IsCurrentPresentableContent(differentPresentation, first.content, Context()));
  EXPECT_EQ(target.target->CurrentContent()->physicalCompletion, RendererCompletionState::PENDING);

  const auto blocked = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                           resources.primary, Context());
  EXPECT_FALSE(blocked.IsAccepted());
  EXPECT_EQ(blocked.status, LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->identity, first.content);
  EXPECT_EQ(target.target->OutstandingUseCount(), 1U);

  ASSERT_TRUE(coordinator.ReconcileSyntheticCompletion(
      slots, *target.target, first, {Context(), first.work, RendererCompletionState::COMPLETE}));
  ASSERT_EQ(target.target->RetireContent(first.content, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  const auto successor = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                             resources.primary, Context());
  ASSERT_TRUE(successor.IsAccepted());
  EXPECT_NE(successor.content, first.content);
  EXPECT_GT(successor.content.contentGeneration, first.content.contentGeneration);
  EXPECT_EQ(successor.content.target, first.target);
}

TEST(LibplaceboRenderExecutionTest,
     PreIssueFailureCancelsAllParticipantsAndConsumesContentGeneration)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator coordinator;

  const auto failed = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                          resources.primary, Context());
  EXPECT_FALSE(failed.IsAccepted());
  EXPECT_EQ(failed.status, LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED);
  EXPECT_FALSE(target.target->CurrentContent());
  EXPECT_EQ(target.target->OutstandingUseCount(), 0U);
  const auto afterFailure = slots.Snapshot(slot.handle);
  ASSERT_TRUE(afterFailure);
  EXPECT_TRUE(afterFailure->resourceStates.front().renderWork.empty());

  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  const auto accepted = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                            resources.primary, Context());
  ASSERT_TRUE(accepted.IsAccepted());
  // The initially distinct content sequence consumed generation two for the
  // cancelled candidate; it cannot alias this committed content lifetime.
  EXPECT_EQ(accepted.content.contentGeneration, 3U);
}

TEST(LibplaceboRenderExecutionTest, FailedContainedContentIsNeverPresentableOrClearedByCompletion)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);
  CLibplaceboRenderWorkCoordinator coordinator;
  const auto reserved = coordinator.Reserve(slots, *target.target, slot.handle, Presentation(),
                                            resources.primary, Context());
  ASSERT_TRUE(reserved.IsAccepted());

  ASSERT_EQ(target.target->MarkContentSubmission(reserved.content, false, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(target.target->CurrentContent());
  EXPECT_EQ(target.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::FAILED_CONTAINMENT);
  EXPECT_FALSE(target.target->CurrentContent()->IsPresentable());
  auto staleContent = reserved.content;
  ++staleContent.contentGeneration;
  EXPECT_EQ(target.target->MarkContentSubmission(staleContent, true, Context()),
            LibplaceboRenderTargetStatus::STALE_CONTENT);

  ASSERT_TRUE(coordinator.ReconcileSyntheticCompletion(
      slots, *target.target, reserved,
      {Context(), reserved.work, RendererCompletionState::COMPLETE}));
  EXPECT_EQ(target.target->RetireContent(reserved.content, Context()),
            LibplaceboRenderTargetStatus::PENDING_CONTENT);
  EXPECT_EQ(target.target->RequestRetirement(), LibplaceboRenderTargetStatus::PENDING_CONTENT);
  EXPECT_EQ(target.target->Retire(Backend(), Destroy),
            LibplaceboRenderTargetStatus::PENDING_CONTENT);
  EXPECT_EQ(target.target->MarkContentSubmission(reserved.content, true, Context(8)),
            LibplaceboRenderTargetStatus::STALE_CONTEXT);
}

TEST(LibplaceboRenderExecutionTest,
     ContentGenerationExhaustionFailsClosedBeforeAnyParticipantMutation)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  Importer importer;
  auto imported = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};
  auto target = provider.Create(Backend(), {Context(), 16, 16});
  ASSERT_EQ(target.status, LibplaceboRenderTargetStatus::SUCCESS);

  CLibplaceboRenderWorkCoordinator exhausted{0, std::numeric_limits<uint64_t>::max()};
  const auto result = exhausted.Reserve(slots, *target.target, slot.handle, Presentation(),
                                        resources.primary, Context());
  EXPECT_EQ(result.status, LibplaceboRenderWorkReservationStatus::GENERATION_EXHAUSTED);
  EXPECT_FALSE(result.IsAccepted());
  EXPECT_FALSE(target.target->CurrentContent());
  EXPECT_EQ(target.target->OutstandingUseCount(), 0U);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"

#include <type_traits>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{

GraphicsExecutionContextIdentity Context(uint64_t generation = 19)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot Backend(uint64_t generation = 19)
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(uintptr_t{2}),
          Context(generation),
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

VideoPictureIdentity PresentationIdentity(uint64_t sequence = 7)
{
  return {3, sequence, 11};
}

RenderFrameHandle PrimaryHandle(uint64_t generation = 23)
{
  return {4, generation};
}

PresentationResourceSet SinglePrimary(uint64_t sequence = 7, uint64_t generation = 23)
{
  return PresentationResourceSet::SinglePrimary(PresentationIdentity(sequence),
                                                PrimaryHandle(generation));
}

PresentationResourceLease Auxiliary(PresentationResourceRole role,
                                    uint64_t resourceId,
                                    uint64_t generation)
{
  return {role, std::nullopt, PresentationResourceLeaseIdentity{resourceId, generation}};
}

PresentationResourceSet StructuralResources()
{
  auto resources = SinglePrimary();
  resources.auxiliaryResources = {Auxiliary(PresentationResourceRole::ENHANCEMENT_LAYER, 101, 29),
                                  Auxiliary(PresentationResourceRole::ALPHA, 103, 31)};
  return resources;
}

class CTrackingImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::SOFTWARE;
  }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++retireCalls;
    imported.planes.clear();
    imported.images.clear();
    imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
    if (retireHook)
      retireHook();
    return LibplaceboOperationStatus::SUCCESS;
  }

  uint32_t retireCalls{};
  uint32_t issueCalls{};
  LibplaceboOperationStatus issueStatus{LibplaceboOperationStatus::SUCCESS};
  bool issueOccurred{true};
  std::vector<int>* events{};
  std::function<void()> retireHook;
};

class CTrackingCompletionProvider final : public IRendererCompletionProvider
{
public:
  CTrackingCompletionProvider(GraphicsExecutionContextIdentity context,
                              LibplaceboExecutionDomain domain)
    : m_context(context), m_domain(domain)
  {
  }

  RendererCompletionReservationResult Reserve(
      const RendererCompletionKey& key,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) override
  {
    ++reserveCalls;
    if (events)
      events->push_back(1);
    if (failReservation)
      return {RendererCompletionProviderStatus::RETRY_LATER, {}};
    if (!key.IsValid() || context != m_context)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    if (domain != m_domain)
      return {RendererCompletionProviderStatus::STALE_DOMAIN, {}};
    RendererCompletionReservation reservation{key, context, domain, ++m_generation};
    m_reservation = reservation;
    return {RendererCompletionProviderStatus::SUCCESS, reservation};
  }

  RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) override
  {
    ++cancelCalls;
    if (m_reservation != reservation)
      return RendererCompletionProviderStatus::INVALID_RESERVATION;
    m_reservation = {};
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) override
  {
    ++attachCalls;
    if (events)
      events->push_back(4);
    if (m_reservation != reservation)
      return RendererCompletionProviderStatus::INVALID_RESERVATION;
    if (failAttach)
      return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                   const LibplaceboExecutionDomain& domain) override
  {
    if (context != m_context || domain != m_domain)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    return {RendererCompletionProviderStatus::SUCCESS, {}};
  }

  RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) override
  {
    return m_reservation == reservation ? RendererCompletionProviderStatus::SUCCESS
                                        : RendererCompletionProviderStatus::INVALID_RESERVATION;
  }

  RendererCompletionRegistrySnapshot Snapshot() const override
  {
    return {1, m_reservation.IsValid() ? 1U : 0U, 0, 0};
  }

private:
  GraphicsExecutionContextIdentity m_context;
  LibplaceboExecutionDomain m_domain;
  RendererCompletionReservation m_reservation;
  uint64_t m_generation{};

public:
  bool failReservation{};
  bool failAttach{};
  uint32_t reserveCalls{};
  uint32_t cancelCalls{};
  uint32_t attachCalls{};
  std::vector<int>* events{};
};

LibplaceboImportedResourceBundle Imported(const PresentationResourceLease& resource)
{
  LibplaceboImportedResourceLayout layout{
      KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
      16,
      16,
      8,
      8,
      0,
      {{0, 16, 16, 1, {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}}};
  LibplaceboImportedResourceBundle bundle{
      resource,
      Context(),
      LibplaceboFrameImporterKind::SOFTWARE,
      {{0, 16, 16}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(layout)};
  pl_plane plane{};
  plane.texture = reinterpret_cast<pl_tex>(uintptr_t{101});
  plane.components = 1;
  plane.component_mapping[0] = PL_CHANNEL_Y;
  bundle.planes.push_back({{0, 16, 16}, plane, plane.texture});
  return bundle;
}

TEST(LibplaceboRendererSlotsTest, RetainedExecutionSurvivesDecoderStagingCleanup)
{
  CLibplaceboRendererSlots slots(1);

  const auto resources = SinglePrimary();
  ASSERT_TRUE(resources.IsStructurallyValid());
  ASSERT_TRUE(resources.primary.primaryHandle.has_value());

  const auto reservation =
      slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  VideoPicture picture;
  picture.identity = resources.presentationIdentity;

  KODI::VIDEO::VideoColorRenderRequest color;
  color.identity = picture.identity;
  color.handle = *resources.primary.primaryHandle;
  color.rendererGeneration = 1;
  color.rendererExecutionGeneration = 1;
  color.displayGeneration = 1;
  color.settingsGeneration = 1;

  const auto execution =
      KODI::VIDEO::QualifiedVideoExecution::Process(color);

  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_NE(execution.Identity(), nullptr);
  ASSERT_NE(execution.Handle(), nullptr);

  ASSERT_EQ(
      slots.StageSubmission(
          reservation.handle,
          resources.primary,
          Context(),
          picture,
          execution),
      RendererSlotStageStatus::ACCEPTED);

  RendererSlotHandle stagedSlot;
  const auto staged =
      slots.FindStagedSubmission(
          *resources.primary.primaryHandle,
          Context(),
          &stagedSlot);

  ASSERT_NE(staged, nullptr);
  EXPECT_EQ(stagedSlot, reservation.handle);
  ASSERT_NE(staged->picture, nullptr);
  EXPECT_EQ(
      staged->picture->identity.epoch,
      resources.presentationIdentity.epoch);
  EXPECT_EQ(
      staged->picture->identity.sequence,
      resources.presentationIdentity.sequence);
  EXPECT_EQ(
      staged->picture->identity.timelineGeneration,
      resources.presentationIdentity.timelineGeneration);

  RendererSlotHandle retainedSlot;
  auto retained =
      slots.FindRetainedExecution(
          *resources.primary.primaryHandle,
          Context(),
          &retainedSlot);

  ASSERT_TRUE(retained);
  EXPECT_EQ(retainedSlot, reservation.handle);
  ASSERT_NE(retained->Identity(), nullptr);
  ASSERT_NE(retained->Handle(), nullptr);
  EXPECT_EQ(*retained->Handle(), *resources.primary.primaryHandle);
  EXPECT_EQ(
      retained->Identity()->epoch,
      resources.presentationIdentity.epoch);
  EXPECT_EQ(
      retained->Identity()->sequence,
      resources.presentationIdentity.sequence);
  EXPECT_EQ(
      retained->Identity()->timelineGeneration,
      resources.presentationIdentity.timelineGeneration);

  // Decoder/video-buffer staging has a shorter lifetime than renderer-work
  // authority. Releasing the staged CopyRef must not revoke the exact
  // generation-qualified execution retained by the occupied slot.
  slots.ClearStagedSubmission(reservation.handle, Context());

  EXPECT_EQ(
      slots.FindStagedSubmission(
          *resources.primary.primaryHandle,
          Context()),
      nullptr);

  retained =
      slots.FindRetainedExecution(
          *resources.primary.primaryHandle,
          Context(),
          &retainedSlot);

  ASSERT_TRUE(retained);
  EXPECT_EQ(retainedSlot, reservation.handle);
  ASSERT_NE(retained->Handle(), nullptr);
  EXPECT_EQ(*retained->Handle(), *resources.primary.primaryHandle);
  EXPECT_TRUE(retained->IsGenerationQualified());

  // Retained execution has exactly the renderer-slot lifetime. Once the
  // unimported resource is retired and terminalized, the occupancy returns
  // FREE and no stale execution may remain discoverable.
  ASSERT_EQ(
      slots.Retire(reservation.handle, Context()),
      RendererSlotTransitionStatus::ACCEPTED);

  ASSERT_EQ(
      slots.TerminalizeResource(
          reservation.handle,
          resources.primary,
          Context()),
      RendererSlotTransitionStatus::ACCEPTED);

  EXPECT_FALSE(slots.FindRetainedExecution(*resources.primary.primaryHandle, Context()));

  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());
}

TEST(LibplaceboRendererSlotsTest, SlotReuseCannotRetainStaleEnhancementFacts)
{
  CLibplaceboRendererSlots slots(1);
  const auto firstResources = SinglePrimary(7, 23);
  const auto first = slots.ReserveCurrentExecution(firstResources, Context());
  ASSERT_TRUE(first.IsAccepted());

  VideoPicture firstPicture;
  firstPicture.identity = firstResources.presentationIdentity;
  KODI::VIDEO::VideoColorRenderRequest firstColor;
  firstColor.identity = firstPicture.identity;
  firstColor.handle = *firstResources.primary.primaryHandle;
  firstColor.rendererGeneration = 1;
  firstColor.rendererExecutionGeneration = 1;
  firstColor.displayGeneration = 1;
  firstColor.settingsGeneration = 1;
  KODI::VIDEO::QualifiedVideoExecutionContributors firstContributors;
  firstContributors.primary = {71, 11};
  firstContributors.enhancement = {{71, 11}, 3, 1.0, 1.0, std::nullopt};
  ASSERT_EQ(slots.StageSubmission(first.handle, firstResources.primary, Context(), firstPicture,
                                  KODI::VIDEO::QualifiedVideoExecution::Process(firstColor,
                                                                                firstContributors)),
            RendererSlotStageStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(first.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(first.handle, firstResources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  const auto secondResources = SinglePrimary(8, 24);
  const auto second = slots.ReserveCurrentExecution(secondResources, Context());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_EQ(second.handle.index, first.handle.index);
  EXPECT_NE(second.handle.generation, first.handle.generation);

  VideoPicture secondPicture;
  secondPicture.identity = secondResources.presentationIdentity;
  auto secondColor = firstColor;
  secondColor.identity = secondPicture.identity;
  secondColor.handle = *secondResources.primary.primaryHandle;
  ASSERT_EQ(slots.StageSubmission(second.handle, secondResources.primary, Context(), secondPicture,
                                  KODI::VIDEO::QualifiedVideoExecution::Process(secondColor)),
            RendererSlotStageStatus::ACCEPTED);
  const auto staged =
      slots.FindStagedSubmission(*secondResources.primary.primaryHandle, Context());
  ASSERT_NE(staged, nullptr);
  EXPECT_FALSE(staged->execution.contributors.enhancement);
}

TEST(LibplaceboRendererSlotsTest, StagedReaderLeaseSurvivesClearAndGenerationReuse)
{
  CLibplaceboRendererSlots slots(1);
  const auto firstResources = SinglePrimary(17, 53);
  const auto firstSlot = slots.ReserveCurrentExecution(firstResources, Context());
  ASSERT_TRUE(firstSlot.IsAccepted());
  VideoPicture firstPicture;
  firstPicture.identity = firstResources.presentationIdentity;
  KODI::VIDEO::VideoColorRenderRequest firstColor;
  firstColor.identity = firstPicture.identity;
  firstColor.handle = *firstResources.primary.primaryHandle;
  firstColor.rendererGeneration = 1;
  firstColor.rendererExecutionGeneration = 1;
  firstColor.displayGeneration = 1;
  firstColor.settingsGeneration = 1;
  ASSERT_EQ(slots.StageSubmission(firstSlot.handle, firstResources.primary, Context(), firstPicture,
                                  firstColor),
            RendererSlotStageStatus::ACCEPTED);

  const auto readerLease =
      slots.FindStagedSubmission(*firstResources.primary.primaryHandle, Context());
  ASSERT_TRUE(readerLease);
  ASSERT_TRUE(readerLease->picture);
  ASSERT_EQ(readerLease->picture->identity, firstResources.presentationIdentity);

  std::mutex barrierMutex;
  std::condition_variable barrier;
  bool clearRequested{false};
  bool clearCompleted{false};
  bool reuseSucceeded{false};
  std::thread retirer([&]
  {
    {
      std::unique_lock lock(barrierMutex);
      barrier.wait(lock, [&] { return clearRequested; });
    }
    slots.ClearStagedSubmission(firstSlot.handle, Context());
    const bool retired =
        slots.Retire(firstSlot.handle, Context()) == RendererSlotTransitionStatus::ACCEPTED &&
        slots.TerminalizeResource(firstSlot.handle, firstResources.primary, Context()) ==
            RendererSlotTransitionStatus::ACCEPTED;
    const auto nextResources = SinglePrimary(18, 54);
    const auto nextSlot = retired ? slots.ReserveCurrentExecution(nextResources, Context())
                                  : RendererSlotAcquireResult{};
    bool stagedNext{false};
    if (nextSlot.IsAccepted())
    {
      VideoPicture nextPicture;
      nextPicture.identity = nextResources.presentationIdentity;
      auto nextColor = firstColor;
      nextColor.identity = nextPicture.identity;
      nextColor.handle = *nextResources.primary.primaryHandle;
      stagedNext = slots.StageSubmission(nextSlot.handle, nextResources.primary, Context(),
                                         nextPicture, nextColor) ==
                   RendererSlotStageStatus::ACCEPTED;
    }
    {
      std::lock_guard lock(barrierMutex);
      reuseSucceeded = stagedNext;
      clearCompleted = true;
    }
    barrier.notify_all();
  });

  {
    std::lock_guard lock(barrierMutex);
    clearRequested = true;
  }
  barrier.notify_all();
  {
    std::unique_lock lock(barrierMutex);
    barrier.wait(lock, [&] { return clearCompleted; });
  }
  retirer.join();

  // The exact old payload remains alive for its reader and cannot be rebound
  // to the newer incarnation occupying the same table index.
  EXPECT_EQ(readerLease->picture->identity, firstResources.presentationIdentity);
  EXPECT_TRUE(reuseSucceeded);
  const auto nextResources = SinglePrimary(18, 54);
  const auto current =
      slots.FindStagedSubmission(*nextResources.primary.primaryHandle, Context());
  ASSERT_TRUE(current);
  EXPECT_EQ(current->picture->identity, PresentationIdentity(18));
}

TEST(LibplaceboRendererSlotsTest, ImportRetirementCallbackRunsOutsideMetadataLock)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto imported = Imported(resources.primary);
  CTrackingImporter importer;
  const auto backend = Backend();
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), imported,
                                         importer, backend),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  std::optional<RendererSlotSnapshot> callbackSnapshot;
  importer.retireHook = [&]
  { callbackSnapshot = slots.Snapshot(reservation.handle); };
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, backend, importer),
            RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_TRUE(callbackSnapshot);
  ASSERT_EQ(callbackSnapshot->resourceStates.size(), 1U);
  EXPECT_TRUE(callbackSnapshot->resourceStates.front().importedImages.empty());
  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());
}


} // namespace

TEST(LibplaceboRendererSlotsTest, FirstCurrentExecutionReservationRetainsExactOwnershipFacts)
{
  CLibplaceboRendererSlots slots(2);
  const auto resources = SinglePrimary();
  const auto result = slots.ReserveCurrentExecution(resources, Context());

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_TRUE(result.handle.IsValid());
  const auto snapshot = slots.Snapshot(result.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->handle, result.handle);
  EXPECT_EQ(snapshot->presentationIdentity.epoch, resources.presentationIdentity.epoch);
  EXPECT_EQ(snapshot->presentationIdentity.sequence, resources.presentationIdentity.sequence);
  EXPECT_EQ(snapshot->resources.primary.primaryHandle, resources.primary.primaryHandle);
  EXPECT_EQ(snapshot->executionContext, Context());
  ASSERT_EQ(snapshot->resourceStates.size(), 1U);
  EXPECT_EQ(snapshot->resourceStates.front().lease.role, PresentationResourceRole::PRIMARY);
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::NOT_IMPORTED);
  EXPECT_TRUE(snapshot->resourceStates.front().outstandingWork.empty());
}

TEST(LibplaceboRendererSlotsTest, SlotAndPresentationAndPrimaryLeaseIdentitiesRemainDistinct)
{
  static_assert(!std::is_same_v<RendererSlotHandle, RenderFrameHandle>);

  CLibplaceboRendererSlots slots(1);
  const auto resources = SinglePrimary(41, 53);
  const auto result = slots.ReserveCurrentExecution(resources, Context());

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(result.handle.index, 0U);
  EXPECT_NE(result.handle.generation, resources.primary.primaryHandle->generation);
  EXPECT_NE(resources.presentationIdentity.sequence, result.handle.generation);
  EXPECT_EQ(resources.primary.primaryHandle, PrimaryHandle(53));
}

TEST(LibplaceboRendererSlotsTest, StagedSubmissionRemainsBoundToExactSlotContextAndPrimaryHandle)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  VideoPicture picture;
  picture.identity = resources.presentationIdentity;
  KODI::VIDEO::VideoColorRenderRequest color;
  color.identity = picture.identity;
  color.handle = *resources.primary.primaryHandle;

  EXPECT_EQ(slots.StageSubmission(reservation.handle, resources.primary, Context(), picture, color),
            RendererSlotStageStatus::ACCEPTED);
  RendererSlotHandle stagedSlot;
  const auto staged =
      slots.FindStagedSubmission(*resources.primary.primaryHandle, Context(), &stagedSlot);
  ASSERT_NE(staged, nullptr);
  ASSERT_NE(staged->picture, nullptr);
  EXPECT_EQ(stagedSlot, reservation.handle);
  EXPECT_EQ(staged->picture->identity.sequence, picture.identity.sequence);

  EXPECT_EQ(slots.StageSubmission(reservation.handle, resources.primary, Context(), picture, color),
            RendererSlotStageStatus::INVALID_STATE);
  EXPECT_EQ(slots.FindStagedSubmission(*resources.primary.primaryHandle, Context(20)), nullptr);
  slots.ClearStagedSubmission(reservation.handle, Context());
  EXPECT_EQ(slots.FindStagedSubmission(*resources.primary.primaryHandle, Context()), nullptr);
}

TEST(LibplaceboRendererSlotsTest, SlotReuseAdvancesGenerationAndContainsStaleSlotMutation)
{
  CLibplaceboRendererSlots slots(1);
  const auto first = slots.ReserveCurrentExecution(SinglePrimary(), Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_EQ(slots.Retire(first.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.ReserveCurrentExecution(SinglePrimary(8, 29), Context()).status,
            RendererSlotAcquireStatus::NO_FREE_SLOT);
  ASSERT_EQ(slots.TerminalizeResource(first.handle, SinglePrimary().primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(first.handle).has_value());

  const auto second = slots.ReserveCurrentExecution(SinglePrimary(9, 41), Context());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_EQ(second.handle.index, first.handle.index);
  EXPECT_NE(second.handle.generation, first.handle.generation);
  EXPECT_EQ(slots.Retire(first.handle, Context()), RendererSlotTransitionStatus::STALE_SLOT);
  EXPECT_TRUE(slots.Snapshot(second.handle).has_value());
}

TEST(LibplaceboRendererSlotsTest,
     CurrentExecutionRejectsAuxiliaryResourcesWhileStructuralSeamRepresentsThem)
{
  CLibplaceboRendererSlots slots(2);
  const auto resources = StructuralResources();

  EXPECT_EQ(slots.ReserveCurrentExecution(resources, Context()).status,
            RendererSlotAcquireStatus::UNSUPPORTED_RESOURCE_SET);

  const auto structural = slots.ReserveForStructuralOwnership(resources, Context());
  ASSERT_TRUE(structural.IsAccepted());
  const auto snapshot = slots.Snapshot(structural.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.size(), 3U);
  EXPECT_EQ(snapshot->resourceStates[1].lease.role, PresentationResourceRole::ENHANCEMENT_LAYER);
  EXPECT_EQ(snapshot->resourceStates[2].lease.role, PresentationResourceRole::ALPHA);
}

TEST(LibplaceboRendererSlotsTest,
     CurrentLayeredExecutionReservesAndTerminalizesExactEnhancementLifetime)
{
  CLibplaceboRendererSlots slots(1);
  auto resources = SinglePrimary();
  resources.auxiliaryResources = {
      Auxiliary(PresentationResourceRole::ENHANCEMENT_LAYER, 101, 29)};

  const auto reservation = slots.ReserveCurrentLayeredExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  const auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->resourceStates.size(), 2U);
  EXPECT_EQ(snapshot->resourceStates[1].lease, resources.auxiliaryResources.front());
  EXPECT_EQ(snapshot->resourceStates[1].state, RendererResourceLifecycleState::NOT_IMPORTED);

  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(reservation.handle, resources.auxiliaryResources.front(), Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_TRUE(slots.Snapshot(reservation.handle).has_value());
  ASSERT_EQ(slots.TerminalizeResource(reservation.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());

  const auto nextResources = SinglePrimary(8, 29);
  const auto next = slots.ReserveCurrentExecution(nextResources, Context());
  ASSERT_TRUE(next.IsAccepted());
  EXPECT_EQ(next.handle.index, reservation.handle.index);
  EXPECT_NE(next.handle.generation, reservation.handle.generation);
  EXPECT_EQ(slots.TerminalizeResource(reservation.handle, resources.auxiliaryResources.front(), Context()),
            RendererSlotTransitionStatus::STALE_SLOT);
}

TEST(LibplaceboRendererSlotsTest, PrimaryImportThenEnhancementFailureRetiresBothExactResources)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  auto resources = SinglePrimary();
  resources.auxiliaryResources = {
      Auxiliary(PresentationResourceRole::ENHANCEMENT_LAYER, 101, 29)};
  const auto reservation = slots.ReserveCurrentLayeredExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  // Model an EL importer failure after PRIMARY publication. There is no work
  // reservation, so retirement must release the primary bundle and terminalize
  // the never-imported exact EL lease without leaving the slot occupied.
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 1U);
  ASSERT_EQ(slots.TerminalizeResource(reservation.handle, resources.auxiliaryResources.front(), Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());
}

#if 0 // staging-specific tests removed with the unreachable staging path
TEST(LibplaceboRendererSlotsTest, PreparedImportCannotBeBorrowedBeforeSlotOwnedIssue)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  EXPECT_EQ(slots.AcquireImportedResourceBorrow(reservation.handle,
                                                resources.presentationIdentity,
                                                resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::INVALID_IMPORTED_RESOURCE);
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  ASSERT_TRUE(slots.IssuePreparedImportedResource(reservation.handle, resources.primary, Context(),
                                                  completionProvider, importer, Backend())
                  .IsAccepted());
  EXPECT_EQ(importer.issueCalls, 1U);

  auto borrow = slots.AcquireImportedResourceBorrow(reservation.handle,
                                                    resources.presentationIdentity,
                                                    resources.primary, Context());
  ASSERT_EQ(borrow.status, RendererSlotBorrowStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  borrow.borrow->Reset();
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  const auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->resourceStates.front().stagingCompletion.has_value());
  ASSERT_EQ(slots.ReconcileImportedResourceStagingCompletion(
                snapshot->resourceStates.front().stagingCompletion->reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 1U);
}

TEST(LibplaceboRendererSlotsTest, PreparedSourcesWaitForExactCompletionBeforeRetirement)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  ASSERT_TRUE(slots.IssuePreparedImportedResource(reservation.handle, resources.primary, Context(),
                                                  completionProvider, importer, Backend())
                  .IsAccepted());

  const RendererWorkIdentity work{reservation.handle, resources.primary, 1, {}};
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(work, Context()),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.retireCalls, 0U);

  const auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_EQ(snapshot->resourceStates.front().outstandingWork.size(), 1U);
  auto completion = snapshot->resourceStates.front().outstandingWork.front();
  completion.state = RendererCompletionState::COMPLETE;
  ASSERT_EQ(slots.ReconcileWorkCompletion(completion), RendererWorkTransitionStatus::ACCEPTED);
  const auto staging = snapshot->resourceStates.front().stagingCompletion;
  ASSERT_TRUE(staging.has_value());
  ASSERT_EQ(slots.ReconcileImportedResourceStagingCompletion(staging->reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 1U);
}

TEST(LibplaceboRendererSlotsTest, StagingCompletionReservedBeforeImporterIssue)
{
  CLibplaceboRendererSlots slots(1);
  std::vector<int> events;
  CTrackingImporter importer;
  importer.events = &events;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  completionProvider.events = &events;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  ASSERT_TRUE(issue.IsAccepted());
  EXPECT_EQ(events, std::vector<int>({1, 3, 4}));
  EXPECT_TRUE(slots.Snapshot(reservation.handle)
                  ->resourceStates.front()
                  .stagingCompletion.has_value());
}

TEST(LibplaceboRendererSlotsTest, StagingCompletionReservationFailureIssuesNoGpuWork)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  completionProvider.failReservation = true;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  EXPECT_FALSE(issue.IsAccepted());
  EXPECT_FALSE(issue.issueOccurred);
  EXPECT_EQ(importer.issueCalls, 0U);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
}

TEST(LibplaceboRendererSlotsTest, StagingAttachFailureAfterIssueRemainsContained)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  completionProvider.failAttach = true;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  EXPECT_FALSE(issue.IsAccepted());
  EXPECT_TRUE(issue.issueOccurred);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.retireCalls, 0U);
}

TEST(LibplaceboRendererSlotsTest,
     StagingIssueFailureAfterIssueTracksButDoesNotBecomeSampleable)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  importer.issueStatus = LibplaceboOperationStatus::BACKEND_ERROR;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  EXPECT_FALSE(issue.IsAccepted());
  EXPECT_TRUE(issue.issueOccurred);
  EXPECT_EQ(completionProvider.reserveCalls, 1U);
  EXPECT_EQ(completionProvider.cancelCalls, 0U);
  EXPECT_EQ(completionProvider.attachCalls, 1U);

  auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().stagingCopyState,
            LibplaceboStagingCopyState::ISSUED_TRACKED_FAILED);
  EXPECT_EQ(slots.AcquireImportedResourceBorrow(reservation.handle,
                                                resources.presentationIdentity,
                                                resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::INVALID_IMPORTED_RESOURCE);

  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.retireCalls, 0U);

  snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->resourceStates.front().stagingCompletion.has_value());
  ASSERT_EQ(slots.ReconcileImportedResourceStagingCompletion(
                snapshot->resourceStates.front().stagingCompletion->reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 1U);
}

TEST(LibplaceboRendererSlotsTest,
     StagingIssueFailureAfterIssueAndAttachFailureRemainsContained)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  importer.issueStatus = LibplaceboOperationStatus::BACKEND_ERROR;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  completionProvider.failAttach = true;
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  EXPECT_FALSE(issue.IsAccepted());
  EXPECT_TRUE(issue.issueOccurred);
  EXPECT_EQ(completionProvider.cancelCalls, 0U);
  EXPECT_EQ(completionProvider.attachCalls, 1U);
  EXPECT_EQ(slots.Snapshot(reservation.handle)
                ->resourceStates.front()
                .stagingCopyState,
            LibplaceboStagingCopyState::ISSUED_UNTRACKED);

  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.retireCalls, 0U);
}

TEST(LibplaceboRendererSlotsTest, StagingSuccessAfterIssueBecomesReadyOnlyAfterAttach)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  EXPECT_EQ(slots.Snapshot(reservation.handle)
                ->resourceStates.front()
                .stagingCopyState,
            LibplaceboStagingCopyState::PREPARED);
  EXPECT_EQ(slots.AcquireImportedResourceBorrow(reservation.handle,
                                                resources.presentationIdentity,
                                                resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::INVALID_IMPORTED_RESOURCE);

  ASSERT_TRUE(slots.IssuePreparedImportedResource(
                  reservation.handle, resources.primary, Context(), completionProvider, importer,
                  Backend())
                  .IsAccepted());
  EXPECT_EQ(slots.Snapshot(reservation.handle)
                ->resourceStates.front()
                .stagingCopyState,
            LibplaceboStagingCopyState::ISSUED_TRACKED_READY);
  EXPECT_EQ(slots.AcquireImportedResourceBorrow(reservation.handle,
                                                resources.presentationIdentity,
                                                resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::ACCEPTED);
}

TEST(LibplaceboRendererSlotsTest, SuccessfulStagingDoesNotWaitForFenceSignalBeforeRender)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  ASSERT_TRUE(slots.IssuePreparedImportedResource(
                  reservation.handle, resources.primary, Context(), completionProvider, importer,
                  Backend())
                  .IsAccepted());
  const auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->resourceStates.front().stagingCompletion.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().stagingCompletion->state,
            RendererCompletionState::PENDING);
  EXPECT_EQ(slots.AcquireImportedResourceBorrow(reservation.handle,
                                                resources.presentationIdentity,
                                                resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::ACCEPTED);
}

TEST(LibplaceboRendererSlotsTest, InconsistentSuccessWithoutIssueFailsClosed)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  importer.issueOccurred = false;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  const auto issue = slots.IssuePreparedImportedResource(
      reservation.handle, resources.primary, Context(), completionProvider, importer, Backend());
  EXPECT_FALSE(issue.IsAccepted());
  EXPECT_FALSE(issue.issueOccurred);
  EXPECT_EQ(completionProvider.reserveCalls, 1U);
  EXPECT_EQ(completionProvider.cancelCalls, 1U);
  EXPECT_EQ(completionProvider.attachCalls, 0U);
  EXPECT_EQ(slots.Snapshot(reservation.handle)
                ->resourceStates.front()
                .stagingCopyState,
            LibplaceboStagingCopyState::PREPARED);
}

TEST(LibplaceboRendererSlotsTest, StagingCompletionPreventsRetirementWithoutRenderWork)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  CTrackingCompletionProvider completionProvider{Context(), Backend().executionDomain};
  const auto resources = SinglePrimary();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto primary = Imported(resources.primary);
  primary.stagingCopyState = LibplaceboStagingCopyState::PREPARED;
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_TRUE(slots.IssuePreparedImportedResource(
                  reservation.handle, resources.primary, Context(), completionProvider, importer,
                  Backend())
                  .IsAccepted());
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.retireCalls, 0U);

  const auto pending = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(pending.has_value());
  ASSERT_TRUE(pending->resourceStates.front().stagingCompletion.has_value());
  ASSERT_EQ(slots.ReconcileImportedResourceStagingCompletion(
                pending->resourceStates.front().stagingCompletion->reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 1U);
}

TEST(LibplaceboRendererSlotsTest, CancellationRetiresBothImportedLayeredResources)
#endif

TEST(LibplaceboRendererSlotsTest, CancellationRetiresBothImportedLayeredResources)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  auto resources = SinglePrimary();
  resources.auxiliaryResources = {
      Auxiliary(PresentationResourceRole::ENHANCEMENT_LAYER, 101, 29)};
  const auto reservation = slots.ReserveCurrentLayeredExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  auto primary = Imported(resources.primary);
  auto enhancement = Imported(resources.auxiliaryResources.front());
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(), primary,
                                         importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.auxiliaryResources.front(), Context(),
                                         enhancement, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_TRUE(slots.Snapshot(reservation.handle).has_value());
  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.auxiliaryResources.front(),
                                         Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.retireCalls, 2U);
  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());
}

TEST(LibplaceboRendererSlotsTest, StaleEnhancementLeaseCannotReleaseCurrentLayeredResource)
{
  CLibplaceboRendererSlots slots(1);
  CTrackingImporter importer;
  auto resources = SinglePrimary();
  resources.auxiliaryResources = {
      Auxiliary(PresentationResourceRole::ENHANCEMENT_LAYER, 101, 29)};
  const auto reservation = slots.ReserveCurrentLayeredExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  auto enhancement = Imported(resources.auxiliaryResources.front());
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.auxiliaryResources.front(), Context(),
                                         enhancement, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);

  auto stale = resources.auxiliaryResources.front();
  ++stale.auxiliaryIdentity->lifetimeGeneration;
  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, stale, Backend(), importer),
            RendererSlotTransitionStatus::INVALID_RESOURCE);
  const auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->resourceStates[1].state, RendererResourceLifecycleState::RETIRING);
  EXPECT_EQ(importer.retireCalls, 0U);
}

TEST(LibplaceboRendererSlotsTest, ResourceTerminalFanInReturnsSlotFreeOnlyAfterAllResourcesTerminal)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = StructuralResources();
  const auto result = slots.ReserveForStructuralOwnership(resources, Context());
  ASSERT_TRUE(result.IsAccepted());
  ASSERT_EQ(slots.Retire(result.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);

  ASSERT_EQ(slots.TerminalizeResource(result.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  auto snapshot = slots.Snapshot(result.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->state, RendererSlotLifecycleState::RETIRING);
  EXPECT_EQ(snapshot->resourceStates[0].state, RendererResourceLifecycleState::TERMINAL);
  EXPECT_EQ(snapshot->resourceStates[1].state, RendererResourceLifecycleState::RETIRING);
  EXPECT_TRUE(snapshot->resourceStates[0].outstandingWork.empty());

  ASSERT_EQ(slots.TerminalizeResource(result.handle, resources.auxiliaryResources[0], Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_TRUE(slots.Snapshot(result.handle).has_value());

  ASSERT_EQ(slots.TerminalizeResource(result.handle, resources.auxiliaryResources[1], Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(result.handle).has_value());
}

TEST(LibplaceboRendererSlotsTest, StaleResourceResultCannotMutateNewerSlotIncarnation)
{
  CLibplaceboRendererSlots slots(1);
  const auto oldResources = SinglePrimary(7, 23);
  const auto oldSlot = slots.ReserveCurrentExecution(oldResources, Context());
  ASSERT_TRUE(oldSlot.IsAccepted());
  ASSERT_EQ(slots.Retire(oldSlot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(oldSlot.handle, oldResources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  const auto currentResources = SinglePrimary(8, 37);
  const auto currentSlot = slots.ReserveCurrentExecution(currentResources, Context());
  ASSERT_TRUE(currentSlot.IsAccepted());
  EXPECT_EQ(slots.TerminalizeResource(oldSlot.handle, oldResources.primary, Context()),
            RendererSlotTransitionStatus::STALE_SLOT);

  const auto current = slots.Snapshot(currentSlot.handle);
  ASSERT_TRUE(current.has_value());
  EXPECT_EQ(current->resourceStates.front().lease, currentResources.primary);
  EXPECT_EQ(current->resourceStates.front().state, RendererResourceLifecycleState::NOT_IMPORTED);
}

TEST(LibplaceboRendererSlotsTest, StaleExecutionContextIsRejectedWithoutTransition)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = SinglePrimary();
  const auto result = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(result.IsAccepted());

  EXPECT_EQ(slots.Retire(result.handle, Context(20)), RendererSlotTransitionStatus::STALE_CONTEXT);
  auto snapshot = slots.Snapshot(result.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->state, RendererSlotLifecycleState::OCCUPIED);

  ASSERT_EQ(slots.Retire(result.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(result.handle, resources.primary, Context(20)),
            RendererSlotTransitionStatus::STALE_CONTEXT);
  snapshot = slots.Snapshot(result.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::RETIRING);
}

TEST(LibplaceboRendererSlotsTest, RetirementAndTerminalizationAreIdempotentWithoutDoubleRelease)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = SinglePrimary();
  const auto result = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(result.IsAccepted());

  EXPECT_EQ(slots.Retire(result.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.Retire(result.handle, Context()), RendererSlotTransitionStatus::ALREADY_RETIRING);
  EXPECT_EQ(slots.TerminalizeResource(result.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(result.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::STALE_SLOT);
}

TEST(LibplaceboRendererSlotsTest, SnapshotsEnumerateEveryOccupiedSlotWithoutMutation)
{
  CLibplaceboRendererSlots slots(3);
  const auto first = slots.ReserveCurrentExecution(SinglePrimary(), Context());
  const auto second =
      slots.ReserveForStructuralOwnership(StructuralResources(), Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());

  const auto snapshots = slots.Snapshots();
  ASSERT_EQ(snapshots.size(), 2U);
  EXPECT_EQ(snapshots[0].handle, first.handle);
  EXPECT_EQ(snapshots[1].handle, second.handle);
  EXPECT_EQ(snapshots[0].state, RendererSlotLifecycleState::OCCUPIED);
  EXPECT_EQ(snapshots[1].state, RendererSlotLifecycleState::OCCUPIED);
  EXPECT_EQ(snapshots[0].resourceStates.size(), 1U);
  EXPECT_EQ(snapshots[1].resourceStates.size(), 3U);

  ASSERT_TRUE(slots.Snapshot(first.handle).has_value());
  ASSERT_TRUE(slots.Snapshot(second.handle).has_value());
  EXPECT_EQ(slots.Snapshot(first.handle)->state,
            RendererSlotLifecycleState::OCCUPIED);
  EXPECT_EQ(slots.Snapshot(second.handle)->state,
            RendererSlotLifecycleState::OCCUPIED);
}

TEST(LibplaceboRendererSlotsTest, SnapshotsExcludeFreeSlotsAndEmptyRegistryIsQuiescent)
{
  CLibplaceboRendererSlots slots(2);
  EXPECT_TRUE(slots.Snapshots().empty());

  const auto result = slots.ReserveCurrentExecution(SinglePrimary(), Context());
  ASSERT_TRUE(result.IsAccepted());
  ASSERT_EQ(slots.Retire(result.handle, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(result.handle, SinglePrimary().primary,
                                      Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  EXPECT_FALSE(slots.Snapshot(result.handle).has_value());
  EXPECT_TRUE(slots.Snapshots().empty());
}

TEST(LibplaceboRendererSlotsTest, ShutdownContainsUnimportedResourcesWithoutForgingGpuCompletion)
{
  CLibplaceboRendererSlots slots(2);
  const auto first = slots.ReserveCurrentExecution(SinglePrimary(), Context());
  const auto second = slots.ReserveForStructuralOwnership(StructuralResources(), Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());

  EXPECT_EQ(slots.Shutdown(), RendererSlotShutdownStatus::QUIESCENT);
  EXPECT_FALSE(slots.Snapshot(first.handle).has_value());
  EXPECT_FALSE(slots.Snapshot(second.handle).has_value());

  const auto reused = slots.ReserveCurrentExecution(SinglePrimary(9, 47), Context());
  EXPECT_TRUE(reused.IsAccepted());
  EXPECT_TRUE(reused.handle.generation > first.handle.generation ||
              reused.handle.index != first.handle.index);
}

TEST(LibplaceboRendererSlotsTest, OneSourceHandleCanOwnTwoIndependentFieldExecutions)
{
  CLibplaceboRendererSlots slots(2);
  const auto resources = SinglePrimary();
  const auto first = slots.ReserveCurrentExecution(resources, Context());
  const auto second = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_NE(first.handle, second.handle);

  const auto firstSnapshot = slots.Snapshot(first.handle);
  const auto secondSnapshot = slots.Snapshot(second.handle);
  ASSERT_TRUE(firstSnapshot);
  ASSERT_TRUE(secondSnapshot);
  EXPECT_EQ(firstSnapshot->presentationIdentity, resources.presentationIdentity);
  EXPECT_EQ(secondSnapshot->presentationIdentity, resources.presentationIdentity);
  EXPECT_EQ(firstSnapshot->resources.primary.primaryHandle, resources.primary.primaryHandle);
  EXPECT_EQ(secondSnapshot->resources.primary.primaryHandle, resources.primary.primaryHandle);

  const auto matching = slots.FindSlotsForPresentation(*resources.primary.primaryHandle, Context());
  ASSERT_EQ(matching.size(), 2U);
  EXPECT_EQ(matching[0], first.handle);
  EXPECT_EQ(matching[1], second.handle);
  EXPECT_EQ(slots.FindSlotForPresentation(*resources.primary.primaryHandle, Context()),
            first.handle);
}

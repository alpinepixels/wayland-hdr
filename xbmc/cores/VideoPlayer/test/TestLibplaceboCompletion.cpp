/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboCompletion.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <algorithm>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_target, g_source;

pl_log Log()
{
  return reinterpret_cast<pl_log>(&g_log);
}
pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}
pl_fmt Format(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return reinterpret_cast<pl_fmt>(&g_format);
}
pl_tex Texture(pl_gpu, const pl_tex_params*)
{
  return reinterpret_cast<pl_tex>(&g_target);
}
void Destroy(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 41)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}
LibplaceboExecutionDomain Domain(uint64_t generation = 41)
{
  return {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation};
}
LibplaceboBackendSnapshot Backend()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true, Domain()};
}
VideoPictureIdentity Presentation(uint64_t sequence = 9)
{
  return {5, sequence, 13};
}
PresentationResourceSet Resources()
{
  return PresentationResourceSet::SinglePrimary(Presentation(), {0, 91});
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
    ++retired;
    return LibplaceboOperationStatus::SUCCESS;
  }

  uint32_t retired{};
};

LibplaceboImportedResourceBundle Imported(const PresentationResourceLease& resource)
{
  LibplaceboImportedResourceLayout layout{KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
                                          16,
                                          16,
                                          8,
                                          8,
                                          0,
                                          {{0, 16, 16, 1, {PL_CHANNEL_Y}}}};
  LibplaceboImportedResourceBundle bundle{
      resource,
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

class FakeCompletionProvider final : public IRendererCompletionProvider
{
public:
  FakeCompletionProvider(GraphicsExecutionContextIdentity context,
                         LibplaceboExecutionDomain domain,
                         uint32_t capacity)
    : m_context(context),
      m_domain(domain),
      m_capacity(capacity)
  {
  }

  RendererCompletionReservationResult Reserve(const RendererCompletionKey& key,
                                              const GraphicsExecutionContextIdentity& context,
                                              const LibplaceboExecutionDomain& domain) override
  {
    if (!key.IsValid() || context != m_context)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    if (domain != m_domain)
      return {RendererCompletionProviderStatus::STALE_DOMAIN, {}};
    if (m_records.size() == m_capacity)
      return {RendererCompletionProviderStatus::RETRY_LATER, {}};
    if (std::any_of(m_records.begin(), m_records.end(),
                    [&key](const auto& record) { return record.reservation.key == key; }))
      return {RendererCompletionProviderStatus::INVALID_STATE, {}};
    if (m_lastGeneration == std::numeric_limits<uint64_t>::max())
      return {RendererCompletionProviderStatus::RETRY_LATER, {}};

    Record record{{key, context, domain, ++m_lastGeneration},
                  RendererCompletionReservationState::RESERVED_PRE_ISSUE,
                  {},
                  false};
    const auto scripted = std::find_if(m_scripts.begin(), m_scripts.end(),
                                       [&key](const auto& item) { return item.first == key; });
    if (scripted != m_scripts.end())
      record.script = scripted->second;
    const auto fail = std::find(m_attachFailures.begin(), m_attachFailures.end(), key);
    record.attachFails = fail != m_attachFailures.end();
    m_records.push_back(record);
    return {RendererCompletionProviderStatus::SUCCESS, record.reservation};
  }

  RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) override
  {
    const auto record = Find(reservation);
    if (!record)
      return RendererCompletionProviderStatus::INVALID_RESERVATION;
    if ((*record)->state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    m_records.erase(*record);
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) override
  {
    const auto record = Find(reservation);
    if (!record)
      return RendererCompletionProviderStatus::INVALID_RESERVATION;
    if ((*record)->state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    if ((*record)->attachFails)
    {
      (*record)->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
      return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
    }
    (*record)->state = RendererCompletionReservationState::ATTACHED_PENDING;
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                   const LibplaceboExecutionDomain& domain) override
  {
    if (context != m_context)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    if (domain != m_domain)
      return {RendererCompletionProviderStatus::STALE_DOMAIN, {}};

    RendererCompletionPollBatch batch;
    for (auto& record : m_records)
    {
      // Match the production OpenGL provider contract exactly: once native
      // completion becomes TERMINAL, COMPLETE remains observable on every
      // subsequent poll until RemoveTerminal acknowledges this exact
      // reservation generation.
      if (record.state == RendererCompletionReservationState::TERMINAL)
      {
        batch.results.push_back(
            {record.reservation, RendererCompletionPollDisposition::COMPLETE});
        continue;
      }

      if (record.state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
      {
        batch.results.push_back(
            {record.reservation,
             RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE});
        continue;
      }
      if (record.state != RendererCompletionReservationState::ATTACHED_PENDING)
        continue;

      const auto disposition = record.next < record.script.size()
                                   ? record.script[record.next++]
                                   : RendererCompletionPollDisposition::PENDING;
      if (disposition == RendererCompletionPollDisposition::COMPLETE)
        record.state = RendererCompletionReservationState::TERMINAL;
      else if (disposition == RendererCompletionPollDisposition::POLL_FAILED ||
               disposition == RendererCompletionPollDisposition::BACKEND_LOST)
        record.state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
      batch.results.push_back({record.reservation, disposition});
    }
    return batch;
  }

  RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) override
  {
    const auto record = Find(reservation);
    if (!record)
      return RendererCompletionProviderStatus::INVALID_RESERVATION;
    if ((*record)->state != RendererCompletionReservationState::TERMINAL)
      return RendererCompletionProviderStatus::INVALID_STATE;
    if (m_failNextRemove)
    {
      m_failNextRemove = false;
      return m_nextRemoveStatus;
    }
    m_records.erase(*record);
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionRegistrySnapshot Snapshot() const override
  {
    RendererCompletionRegistrySnapshot snapshot{m_capacity, static_cast<uint32_t>(m_records.size()),
                                                0, 0};
    for (const auto& record : m_records)
    {
      if (record.state == RendererCompletionReservationState::ATTACHED_PENDING)
        ++snapshot.attachedPending;
      if (record.state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
        ++snapshot.contained;
    }
    return snapshot;
  }

  void Script(const RendererCompletionKey& key,
              std::vector<RendererCompletionPollDisposition> script)
  {
    const auto record = std::find_if(m_records.begin(), m_records.end(), [&key](const auto& item)
                                     { return item.reservation.key == key; });
    if (record != m_records.end())
    {
      record->script = std::move(script);
      record->next = 0;
      return;
    }
    m_scripts.emplace_back(key, std::move(script));
  }
  void FailAttach(const RendererCompletionKey& key) { m_attachFailures.push_back(key); }

  void FailNextRemove(
      RendererCompletionProviderStatus status = RendererCompletionProviderStatus::RETRY_LATER)
  {
    m_failNextRemove = true;
    m_nextRemoveStatus = status;
  }

private:
  struct Record
  {
    RendererCompletionReservation reservation;
    RendererCompletionReservationState state;
    std::vector<RendererCompletionPollDisposition> script;
    bool attachFails{};
    std::size_t next{};
  };
  using RecordIterator = std::vector<Record>::iterator;

  std::optional<RecordIterator> Find(const RendererCompletionReservation& reservation)
  {
    const auto record =
        std::find_if(m_records.begin(), m_records.end(),
                     [&reservation](const auto& item) { return item.reservation == reservation; });
    return record == m_records.end() ? std::nullopt : std::optional<RecordIterator>{record};
  }

  GraphicsExecutionContextIdentity m_context;
  LibplaceboExecutionDomain m_domain;
  uint32_t m_capacity{};
  uint64_t m_lastGeneration{};
  std::vector<Record> m_records;
  std::vector<std::pair<RendererCompletionKey, std::vector<RendererCompletionPollDisposition>>>
      m_scripts;
  std::vector<RendererCompletionKey> m_attachFailures;
  bool m_failNextRemove{};
  RendererCompletionProviderStatus m_nextRemoveStatus{
      RendererCompletionProviderStatus::RETRY_LATER};
};

struct Scene
{
  explicit Scene()
  {
    slot = slots.ReserveCurrentExecution(resources, Context());
    EXPECT_TRUE(slot.IsAccepted());
    auto imported = Imported(resources.primary);
    EXPECT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(), imported,
                                           importer, Backend()),
              RendererSlotImportStatus::ACCEPTED);
    auto created = targetProvider.Create(
        Backend(), {Context(), 16, 16, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
    EXPECT_EQ(created.status, LibplaceboRenderTargetStatus::SUCCESS);
    target = std::move(created.target);
  }

  LibplaceboRenderWorkReservation ReserveWork()
  {
    return workCoordinator.Reserve(slots, *target, slot.handle, Presentation(), resources.primary,
                                   Context());
  }

  RendererPresentationUseIdentity Present(const LibplaceboRenderWorkReservation& work,
                                          uint64_t generation)
  {
    EXPECT_EQ(target->MarkContentSubmission(work.content, true, Context()),
              LibplaceboRenderTargetStatus::SUCCESS);
    RendererPresentationUseIdentity use{Presentation(), work.work, work.content,
                                        work.target,    Context(), generation};
    EXPECT_EQ(target->ReservePresentationUse(use), LibplaceboRenderTargetStatus::SUCCESS);
    EXPECT_EQ(target->SubmitPresentationUse(use, true), LibplaceboRenderTargetStatus::SUCCESS);
    return use;
  }

  CLibplaceboRendererSlots slots{1};
  PresentationResourceSet resources{Resources()};
  RendererSlotAcquireResult slot;
  Importer importer;
  COpenGLLibplaceboRenderTargetProvider targetProvider{{Format, Texture, Destroy}};
  std::unique_ptr<LibplaceboRenderTargetResource> target;
  CLibplaceboRenderWorkCoordinator workCoordinator;
};
} // namespace

TEST(LibplaceboCompletionTest, FlushBackendErrorClassificationIsExplicit)
{
  EXPECT_FALSE(IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::SUCCESS));
  EXPECT_FALSE(IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::PENDING));
  EXPECT_FALSE(IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::CONTAINED));
  EXPECT_TRUE(
      IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::STALE_IDENTITY));
  EXPECT_TRUE(
      IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::STALE_CONTEXT));
  EXPECT_TRUE(
      IsRendererCompletionBackendFailure(RendererCompletionReconcileStatus::INVALID_RESULT));

  EXPECT_STREQ(RendererCompletionReconcileStatusName(RendererCompletionReconcileStatus::PENDING),
               "PENDING");
}

TEST(LibplaceboCompletionTest, FieldRealizationFactoryMapsPresentationShape)
{
  const auto frame =
      MakeRendererFieldRealizationIdentity(false, false, false, false);

  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->field, RendererFieldSelection::FULL);
  EXPECT_EQ(frame->pass, RendererFieldPass::FRAME);

  const auto topField0 =
      MakeRendererFieldRealizationIdentity(true, false, true, false);

  ASSERT_TRUE(topField0);
  EXPECT_EQ(topField0->field, RendererFieldSelection::TOP);
  EXPECT_EQ(topField0->pass, RendererFieldPass::FIELD0);

  const auto bottomField1 =
      MakeRendererFieldRealizationIdentity(false, true, false, true);

  ASSERT_TRUE(bottomField1);
  EXPECT_EQ(bottomField1->field, RendererFieldSelection::BOTTOM);
  EXPECT_EQ(bottomField1->pass, RendererFieldPass::FIELD1);

  // PresentSingle/PresentBlend can select a physical field without a
  // FIELD0/FIELD1 scheduler-pass bit.
  const auto bottomFrame =
      MakeRendererFieldRealizationIdentity(false, true, false, false);

  ASSERT_TRUE(bottomFrame);
  EXPECT_EQ(bottomFrame->field, RendererFieldSelection::BOTTOM);
  EXPECT_EQ(bottomFrame->pass, RendererFieldPass::FRAME);

  // Ambiguous physical field.
  EXPECT_FALSE(
      MakeRendererFieldRealizationIdentity(true, true, false, false));

  // Ambiguous scheduler pass.
  EXPECT_FALSE(
      MakeRendererFieldRealizationIdentity(true, false, true, true));

  // FIELD0/FIELD1 cannot exist without selecting TOP or BOTTOM.
  EXPECT_FALSE(
      MakeRendererFieldRealizationIdentity(false, false, true, false));

  EXPECT_FALSE(
      MakeRendererFieldRealizationIdentity(false, false, false, true));
}

TEST(LibplaceboCompletionTest, FieldRealizationParticipatesInExactWorkIdentity)
{
  const RendererSlotHandle slot{0, 3};
  const auto resource = Resources().primary;

  // Existing three-member aggregate construction remains source-compatible
  // and represents the established progressive FULL/FRAME execution.
  const RendererWorkIdentity frame{slot, resource, 7};

  ASSERT_TRUE(frame.IsValid());
  EXPECT_EQ(frame.fieldRealization.field, RendererFieldSelection::FULL);
  EXPECT_EQ(frame.fieldRealization.pass, RendererFieldPass::FRAME);

  // Keep every historical identity dimension identical. Changing only the
  // physical realization must produce distinct exact renderer work.
  const RendererWorkIdentity topField0{
      slot,
      resource,
      7,
      {RendererFieldSelection::TOP, RendererFieldPass::FIELD0}};

  const RendererWorkIdentity bottomField1{
      slot,
      resource,
      7,
      {RendererFieldSelection::BOTTOM, RendererFieldPass::FIELD1}};

  ASSERT_TRUE(topField0.IsValid());
  ASSERT_TRUE(bottomField1.IsValid());

  EXPECT_NE(frame, topField0);
  EXPECT_NE(frame, bottomField1);
  EXPECT_NE(topField0, bottomField1);

  // RenderTargetContentIdentity embeds RendererWorkIdentity. Therefore target
  // content rendered for FIELD0 cannot satisfy a FIELD1 presentation.
  const LibplaceboRenderTargetIdentity target{Context(), 4};

  const RenderTargetContentIdentity topContent{
      target, topField0, 6};

  const RenderTargetContentIdentity bottomContent{
      target, bottomField1, 6};

  ASSERT_TRUE(topContent.IsValid());
  ASSERT_TRUE(bottomContent.IsValid());

  EXPECT_FALSE(topContent == bottomContent);
  EXPECT_EQ(topContent.renderedWork, topField0);
  EXPECT_EQ(bottomContent.renderedWork, bottomField1);

  // PresentBlend/PresentSingle select a physical field without FIELD0/FIELD1.
  const RendererWorkIdentity topFramePass{
      slot,
      resource,
      8,
      {RendererFieldSelection::TOP, RendererFieldPass::FRAME}};

  EXPECT_TRUE(topFramePass.IsValid());

  // A full frame cannot masquerade as one Bob scheduler pass.
  const RendererWorkIdentity invalidFullField0{
      slot,
      resource,
      9,
      {RendererFieldSelection::FULL, RendererFieldPass::FIELD0}};

  EXPECT_FALSE(invalidFullField0.IsValid());
}


TEST(LibplaceboCompletionTest, ExactReservationsAreBoundedDistinctAndPreIssueCancellable)
{
  static_assert(std::is_abstract_v<IRendererCompletionProvider>);
  const RendererWorkIdentity work{{0, 3}, Resources().primary, 7};
  const LibplaceboRenderTargetIdentity target{Context(), 4};
  const RenderTargetContentIdentity content{target, work, 6};
  const RendererPresentationUseIdentity use{Presentation(), work, content, target, Context(), 8};
  const auto renderKey = RendererCompletionKey::Render(work);
  const auto presentationKey = RendererCompletionKey::Presentation(use);
  ASSERT_TRUE(renderKey.IsValid());
  ASSERT_TRUE(presentationKey.IsValid());
  EXPECT_NE(renderKey, presentationKey);

  FakeCompletionProvider provider(Context(), Domain(), 2);
  const auto render = provider.Reserve(renderKey, Context(), Domain());
  ASSERT_TRUE(render.IsAccepted());
  EXPECT_EQ(provider.Reserve(renderKey, Context(), Domain()).status,
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(provider.Reserve(presentationKey, Context(), Domain()).status,
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider
                .Reserve(RendererCompletionKey::Render(
                             RendererWorkIdentity{{0, 3}, Resources().primary, 9}),
                         Context(), Domain())
                .status,
            RendererCompletionProviderStatus::RETRY_LATER);
  EXPECT_EQ(provider.CancelPreIssue(render.reservation), RendererCompletionProviderStatus::SUCCESS);
  const auto replacement = provider.Reserve(renderKey, Context(), Domain());
  ASSERT_TRUE(replacement.IsAccepted());
  EXPECT_GT(replacement.reservation.reservationGeneration,
            render.reservation.reservationGeneration);
  EXPECT_EQ(provider.AttachAfterIssue(replacement.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider.CancelPreIssue(replacement.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(provider.Reserve(RendererCompletionKey::Render(work), Context(42), Domain()).status,
            RendererCompletionProviderStatus::STALE_CONTEXT);
  EXPECT_EQ(provider.Snapshot().capacity, 2U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest, FakeProviderScriptsExactResultsAndContainsFailure)
{
  const RendererWorkIdentity work{{0, 3}, Resources().primary, 7};
  const auto key = RendererCompletionKey::Render(work);
  FakeCompletionProvider provider(Context(), Domain(), 2);
  provider.Script(key, {RendererCompletionPollDisposition::PENDING,
                        RendererCompletionPollDisposition::PENDING,
                        RendererCompletionPollDisposition::COMPLETE});
  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::PENDING);
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::PENDING);
  const auto complete = provider.Poll(Context(), Domain()).results.front();
  EXPECT_EQ(complete.disposition, RendererCompletionPollDisposition::COMPLETE);
  EXPECT_EQ(complete.reservation.key.renderWork, work);
  EXPECT_EQ(provider.RemoveTerminal(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  const RendererWorkIdentity failedWork{{0, 3}, Resources().primary, 9};
  const auto failedKey = RendererCompletionKey::Render(failedWork);
  provider.FailAttach(failedKey);
  const auto failed = provider.Reserve(failedKey, Context(), Domain());
  ASSERT_TRUE(failed.IsAccepted());
  EXPECT_EQ(provider.AttachAfterIssue(failed.reservation),
            RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE);
  const auto contained = provider.Poll(Context(), Domain());
  ASSERT_EQ(contained.results.size(), 1U);
  EXPECT_EQ(contained.results.front().disposition,
            RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE);
  EXPECT_EQ(provider.RemoveTerminal(failed.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(provider.Poll(Context(43), Domain()).status,
            RendererCompletionProviderStatus::STALE_CONTEXT);
}


TEST(LibplaceboCompletionTest, FakeProviderReplaysTerminalUntilAcknowledged)
{
  const RendererWorkIdentity work{{0, 3}, Resources().primary, 7};
  const auto key = RendererCompletionKey::Render(work);

  FakeCompletionProvider provider(Context(), Domain(), 1);
  provider.Script(key, {RendererCompletionPollDisposition::COMPLETE});

  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  const auto first = provider.Poll(Context(), Domain());
  ASSERT_EQ(first.results.size(), 1U);
  EXPECT_EQ(first.results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  EXPECT_EQ(first.results.front().reservation, reservation.reservation);

  // TERMINAL must remain observable until exact acknowledgement.
  const auto replay = provider.Poll(Context(), Domain());
  ASSERT_EQ(replay.results.size(), 1U);
  EXPECT_EQ(replay.results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  EXPECT_EQ(replay.results.front().reservation, reservation.reservation);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  EXPECT_EQ(provider.RemoveTerminal(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest, RenderTerminalReplayAfterRemoveRetryDoesNotReapplyOwners)
{
  Scene scene;
  const auto work = scene.ReserveWork();
  ASSERT_TRUE(work.IsAccepted());
  ASSERT_EQ(scene.target->MarkContentSubmission(work.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);

  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto reservation =
      provider.Reserve(RendererCompletionKey::Render(work.work), Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Render(work.work),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.FailNextRemove(RendererCompletionProviderStatus::RETRY_LATER);

  CLibplaceboCompletionCoordinator coordinator;

  const auto first =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());

  // Native completion was real and owner fan-out happened, but provider
  // acknowledgement is temporarily unavailable.
  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(first.completed, 0U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  const auto reconciled = scene.target->FindOutstandingRenderUse(work.work, Context());
  ASSERT_TRUE(reconciled);
  EXPECT_EQ(reconciled->completion.state, RendererCompletionState::COMPLETE);

  // The provider now replays the exact same TERMINAL reservation. Owner
  // mutation must not be attempted a second time.
  const auto replay =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());

  EXPECT_EQ(replay.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(replay.completed, 1U);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest, PresentationTerminalReplayAfterRemoveRetryDoesNotReapplyOwner)
{
  Scene scene;
  const auto work = scene.ReserveWork();
  ASSERT_TRUE(work.IsAccepted());
  const auto use = scene.Present(work, 1);

  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto reservation =
      provider.Reserve(RendererCompletionKey::Presentation(use), Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Presentation(use),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.FailNextRemove(RendererCompletionProviderStatus::RETRY_LATER);

  CLibplaceboCompletionCoordinator coordinator;

  const auto first =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());

  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(first.completed, 0U);
  EXPECT_EQ(scene.target->PendingPresenterUseCount(), 0U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  // ReconcilePresentationUse erased the exact presenter-use record on the
  // first delivery. Replay therefore must use coordinator transaction state,
  // not try to discover and mutate that owner again.
  const auto replay =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());

  EXPECT_EQ(replay.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(replay.completed, 1U);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}


TEST(LibplaceboCompletionTest,
     RenderReplayAfterAcknowledgementDelayDoesNotRequireTargetResolution)
{
  Scene scene;
  const auto work = scene.ReserveWork();
  ASSERT_TRUE(work.IsAccepted());
  ASSERT_EQ(scene.target->MarkContentSubmission(work.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);

  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto reservation =
      provider.Reserve(RendererCompletionKey::Render(work.work), Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Render(work.work),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.FailNextRemove(RendererCompletionProviderStatus::RETRY_LATER);

  bool targetAvailable = true;
  CLibplaceboCompletionCoordinator::TargetResolver resolver =
      [&](const RendererWorkIdentity& requested) -> LibplaceboRenderTargetResource*
  {
    return targetAvailable && requested == work.work ? scene.target.get() : nullptr;
  };

  CLibplaceboCompletionCoordinator coordinator;

  const auto first =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(first.completed, 0U);
  EXPECT_EQ(first.pending, 1U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->physicalCompletion,
            RendererCompletionState::COMPLETE);

  // Simulate the isolated-target resolver no longer being able to return the
  // target after owner reconciliation has already committed. Exact provider
  // replay must rely on the coordinator journal and only retry acknowledgement.
  targetAvailable = false;

  const auto replay =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(replay.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(replay.completed, 1U);
  EXPECT_EQ(replay.pending, 0U);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest,
     PresentationReplayAfterAcknowledgementDelayDoesNotRequireTargetResolution)
{
  Scene scene;
  const auto work = scene.ReserveWork();
  ASSERT_TRUE(work.IsAccepted());
  const auto use = scene.Present(work, 1);

  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto reservation =
      provider.Reserve(RendererCompletionKey::Presentation(use), Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Presentation(use),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.FailNextRemove(RendererCompletionProviderStatus::RETRY_LATER);

  bool targetAvailable = true;
  CLibplaceboCompletionCoordinator::TargetResolver resolver =
      [&](const RendererWorkIdentity& requested) -> LibplaceboRenderTargetResource*
  {
    return targetAvailable && requested == work.work ? scene.target.get() : nullptr;
  };

  CLibplaceboCompletionCoordinator coordinator;

  const auto first =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(first.completed, 0U);
  EXPECT_EQ(first.pending, 1U);
  EXPECT_EQ(scene.target->PendingPresenterUseCount(), 0U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  // ReconcilePresentationUse has already consumed the exact presenter-use
  // record. The target may therefore legitimately cease to be discoverable
  // before provider acknowledgement can be retried.
  targetAvailable = false;

  const auto replay =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(replay.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(replay.completed, 1U);
  EXPECT_EQ(replay.pending, 0U);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest,
     GenuineMissingTargetWithoutPriorProgressRemainsStaleIdentity)
{
  Scene scene;

  // Structurally valid, generation-qualified work, but it was never registered
  // with this slot/target ownership graph.
  const RendererWorkIdentity missingWork{
      scene.slot.handle, scene.resources.primary, 9001};

  ASSERT_TRUE(missingWork.IsValid());

  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto reservation =
      provider.Reserve(RendererCompletionKey::Render(missingWork), Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Render(missingWork),
                  {RendererCompletionPollDisposition::COMPLETE});

  CLibplaceboCompletionCoordinator::TargetResolver resolver =
      [](const RendererWorkIdentity&) -> LibplaceboRenderTargetResource*
  {
    return nullptr;
  };

  CLibplaceboCompletionCoordinator coordinator;

  const auto first =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::STALE_IDENTITY);
  EXPECT_EQ(first.completed, 0U);
  EXPECT_EQ(first.pending, 0U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());

  // Exact replay without any successfully committed owner progress must remain
  // fail-closed. The journal must never turn an arbitrary stale identity into
  // completion.
  const auto replay =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  EXPECT_EQ(replay.status, RendererCompletionReconcileStatus::STALE_IDENTITY);
  EXPECT_EQ(replay.completed, 0U);
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest,
     StaleTerminalDoesNotBlockIndependentCompletionLaterInSameBatch)
{
  Scene scene;

  const auto validWork = scene.ReserveWork();
  ASSERT_TRUE(validWork.IsAccepted());
  ASSERT_EQ(scene.target->MarkContentSubmission(validWork.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);

  const RendererWorkIdentity missingWork{
      scene.slot.handle,
      scene.resources.primary,
      validWork.work.workGeneration + 1000};

  ASSERT_TRUE(missingWork.IsValid());

  FakeCompletionProvider provider(Context(), Domain(), 2);

  // Insert the stale record first so it is encountered first by Poll().
  const auto stale =
      provider.Reserve(RendererCompletionKey::Render(missingWork), Context(), Domain());
  const auto valid =
      provider.Reserve(RendererCompletionKey::Render(validWork.work), Context(), Domain());

  ASSERT_TRUE(stale.IsAccepted());
  ASSERT_TRUE(valid.IsAccepted());

  ASSERT_EQ(provider.AttachAfterIssue(stale.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_EQ(provider.AttachAfterIssue(valid.reservation),
            RendererCompletionProviderStatus::SUCCESS);

  provider.Script(RendererCompletionKey::Render(missingWork),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.Script(RendererCompletionKey::Render(validWork.work),
                  {RendererCompletionPollDisposition::COMPLETE});

  CLibplaceboCompletionCoordinator::TargetResolver resolver =
      [&](const RendererWorkIdentity& requested) -> LibplaceboRenderTargetResource*
  {
    return requested == validWork.work ? scene.target.get() : nullptr;
  };

  CLibplaceboCompletionCoordinator coordinator;

  const auto result =
      coordinator.PollAndReconcile(provider, scene.slots, resolver, Context(), Domain());

  // Preserve the genuine failure as the aggregate result...
  EXPECT_EQ(result.status, RendererCompletionReconcileStatus::STALE_IDENTITY);

  // ...but do not let it head-of-line block an unrelated valid completion.
  EXPECT_EQ(result.completed, 1U);
  EXPECT_EQ(result.pending, 0U);
  EXPECT_EQ(result.contained, 0U);

  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->physicalCompletion,
            RendererCompletionState::COMPLETE);

  // Only the deliberately stale provider record remains unresolved.
  EXPECT_TRUE(provider.Snapshot().HasUnresolved());
  EXPECT_EQ(provider.Snapshot().activeReservations, 1U);
}

TEST(LibplaceboCompletionTest, CoordinatorReconcilesExactRenderAndPresentationFanIn)
{
  Scene scene;
  const auto first = scene.ReserveWork();
  ASSERT_TRUE(first.IsAccepted());
  const auto firstUse = scene.Present(first, 1);
  const auto second = scene.ReserveWork();
  ASSERT_TRUE(second.IsAccepted());
  ASSERT_EQ(scene.target->MarkContentSubmission(second.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->identity, second.content);

  FakeCompletionProvider provider(Context(), Domain(), 3);
  const auto renderFirst =
      provider.Reserve(RendererCompletionKey::Render(first.work), Context(), Domain());
  const auto presentFirst =
      provider.Reserve(RendererCompletionKey::Presentation(firstUse), Context(), Domain());
  const auto renderSecond =
      provider.Reserve(RendererCompletionKey::Render(second.work), Context(), Domain());
  ASSERT_TRUE(renderFirst.IsAccepted());
  ASSERT_TRUE(presentFirst.IsAccepted());
  ASSERT_TRUE(renderSecond.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(renderFirst.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_EQ(provider.AttachAfterIssue(presentFirst.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_EQ(provider.AttachAfterIssue(renderSecond.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  provider.Script(RendererCompletionKey::Render(first.work),
                  {RendererCompletionPollDisposition::COMPLETE});
  provider.Script(
      RendererCompletionKey::Presentation(firstUse),
      {RendererCompletionPollDisposition::PENDING, RendererCompletionPollDisposition::COMPLETE});
  provider.Script(RendererCompletionKey::Render(second.work),
                  {RendererCompletionPollDisposition::PENDING,
                   RendererCompletionPollDisposition::PENDING,
                   RendererCompletionPollDisposition::COMPLETE});

  CLibplaceboCompletionCoordinator coordinator;
  const auto firstPoll =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());
  EXPECT_EQ(firstPoll.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(firstPoll.completed, 1U);
  EXPECT_EQ(firstPoll.pending, 2U);
  EXPECT_EQ(scene.target->OutstandingUseCount(), 2U);
  EXPECT_EQ(scene.target->RenderUseRecordCount(), 2U);
  EXPECT_EQ(scene.target->RetireContent(second.content, Context()),
            LibplaceboRenderTargetStatus::PENDING_CONTENT);

  const auto secondPoll =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());
  EXPECT_EQ(secondPoll.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(secondPoll.completed, 1U);
  EXPECT_EQ(secondPoll.pending, 1U);
  EXPECT_EQ(scene.target->PendingPresenterUseCount(), 0U);
  EXPECT_EQ(scene.target->RenderUseRecordCount(), 1U);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->identity, second.content);
  EXPECT_EQ(scene.target->CurrentContent()->physicalCompletion, RendererCompletionState::PENDING);

  const auto thirdPoll =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());
  EXPECT_EQ(thirdPoll.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(thirdPoll.completed, 1U);
  EXPECT_EQ(scene.target->CurrentContent()->physicalCompletion, RendererCompletionState::COMPLETE);
  EXPECT_EQ(scene.target->RetireContent(second.content, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(scene.target->RenderUseRecordCount(), 0U);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

#if 0 // staging-specific tests removed with the unreachable staging path
TEST(LibplaceboCompletionTest, CoordinatorReconcilesExactImportedStagingCompletion)
{
  Scene scene(true);
  FakeCompletionProvider provider(Context(), Domain(), 2);
  const RendererImportStagingIdentity identity{scene.slot.handle, scene.resources.primary};
  const auto key = RendererCompletionKey::ImportStaging(identity);
  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(scene.slots.RegisterImportedResourceStagingWork(
                scene.slot.handle, scene.resources.primary, reservation.reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  provider.Script(key, {RendererCompletionPollDisposition::COMPLETE});

  CLibplaceboCompletionCoordinator coordinator;
  const auto result = coordinator.PollAndReconcile(provider, scene.slots, *scene.target,
                                                   Context(), Domain());
  EXPECT_EQ(result.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(result.completed, 1U);
  const auto snapshot = scene.slots.Snapshot(scene.slot.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->resourceStates.front().stagingCompletion.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().stagingCompletion->state,
            RendererCompletionState::COMPLETE);
}

TEST(LibplaceboCompletionTest, ImportStagingCompletionReplayIsExactlyOnce)
{
  Scene scene(true);
  FakeCompletionProvider provider(Context(), Domain(), 1);
  const auto key = RendererCompletionKey::ImportStaging(
      {scene.slot.handle, scene.resources.primary});
  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(scene.slots.RegisterImportedResourceStagingWork(
                scene.slot.handle, scene.resources.primary, reservation.reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  provider.Script(key, {RendererCompletionPollDisposition::COMPLETE});
  provider.FailNextRemove(RendererCompletionProviderStatus::RETRY_LATER);

  CLibplaceboCompletionCoordinator coordinator;
  const auto first = coordinator.PollAndReconcile(provider, scene.slots, *scene.target,
                                                  Context(), Domain());
  EXPECT_EQ(first.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(first.completed, 0U);
  auto snapshot = scene.slots.Snapshot(scene.slot.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().stagingCompletion->state,
            RendererCompletionState::COMPLETE);

  const auto second = coordinator.PollAndReconcile(provider, scene.slots, *scene.target,
                                                   Context(), Domain());
  EXPECT_EQ(second.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(second.completed, 1U);
  snapshot = scene.slots.Snapshot(scene.slot.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().stagingCompletion->state,
            RendererCompletionState::COMPLETE);
  EXPECT_FALSE(provider.Snapshot().HasUnresolved());
}

TEST(LibplaceboCompletionTest, StaleImportedStagingCompletionDoesNotMutateReplacement)
{
  Scene scene(true);
  FakeCompletionProvider provider(Context(), Domain(), 2);
  const RendererImportStagingIdentity identity{scene.slot.handle, scene.resources.primary};
  const auto reservation = provider.Reserve(RendererCompletionKey::ImportStaging(identity),
                                             Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(scene.slots.RegisterImportedResourceStagingWork(
                scene.slot.handle, scene.resources.primary, reservation.reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(scene.slots.ReconcileImportedResourceStagingCompletion(reservation.reservation),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(scene.slots.Retire(scene.slot.handle, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(scene.slots.RetireImportedResource(scene.slot.handle, scene.resources.primary,
                                               Backend(), scene.importer),
            RendererSlotTransitionStatus::ACCEPTED);
  const auto replacement = scene.slots.ReserveCurrentExecution(scene.resources, Context());
  ASSERT_TRUE(replacement.IsAccepted());
  EXPECT_EQ(scene.slots.ReconcileImportedResourceStagingCompletion(reservation.reservation),
            RendererWorkTransitionStatus::STALE_SLOT);
}

#endif

TEST(LibplaceboCompletionTest, ContainedCompletionCannotRetireExactSourceOrTarget)
{
  Scene scene;
  const auto work = scene.ReserveWork();
  ASSERT_TRUE(work.IsAccepted());
  ASSERT_EQ(scene.target->MarkContentSubmission(work.content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(scene.slots.Retire(scene.slot.handle, Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  const auto key = RendererCompletionKey::Render(work.work);
  FakeCompletionProvider provider(Context(), Domain(), 1);
  provider.FailAttach(key);
  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE);
  CLibplaceboCompletionCoordinator coordinator;
  const auto result =
      coordinator.PollAndReconcile(provider, scene.slots, *scene.target, Context(), Domain());
  EXPECT_EQ(result.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_EQ(scene.target->OutstandingUseCount(), 1U);
  EXPECT_EQ(scene.target->RetireContent(work.content, Context()),
            LibplaceboRenderTargetStatus::PENDING_CONTENT);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot.handle, scene.resources.primary,
                                               Backend(), scene.importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(provider.Snapshot().contained, 1U);
}

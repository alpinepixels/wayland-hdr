/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanLibplaceboProducerBundle.h"


namespace KODI::RENDERING::VULKAN
{
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

VulkanLibplaceboProducerBundleResult VulkanLibplaceboProducerBundle::Create(
    const VulkanLibplaceboProducerBundleRequest& request)
{
  VulkanLibplaceboProducerBundleResult result;
  if (request.device == nullptr || request.targetPoolCapacity == 0 || request.completionCapacity == 0)
  {
    result.diagnostic = "Vulkan producer bundle requires a device and nonzero capacities";
    return result;
  }

  auto bundle = std::unique_ptr<VulkanLibplaceboProducerBundle>(new VulkanLibplaceboProducerBundle);
  bundle->m_request = request;
  auto backend = CreateVulkanLibplaceboBackend(*request.device, request.backendApi);
  if (!backend.Succeeded())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = backend.diagnostic;
    return result;
  }
  bundle->m_backend = std::move(backend.backend);
  bundle->m_executionDomain = {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
                               request.device->ExecutionContext().contextGeneration};
  if (!bundle->m_backend->BindExecutionDomain(bundle->m_executionDomain))
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = "Vulkan backend execution domain rejected";
    return result;
  }

  VulkanCompletionAuthority* completion = request.completion;
  if (completion == nullptr)
  {
    bundle->m_ownedCompletion = std::make_unique<VulkanCompletionAuthority>(
        request.device->Get(), request.device->QueueAuthority(), request.device->ExecutionContext(),
        VulkanQueueCoordinate{request.device->GraphicsFamily(), 0},
        request.device->TimelineSemaphoreMaxValueDifference(), request.completionApi);
    if (bundle->m_ownedCompletion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
    {
      result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
      result.diagnostic = "Vulkan completion authority initialization failed";
      return result;
    }
    completion = bundle->m_ownedCompletion.get();
  }
  if (completion->ExecutionContext() != request.device->ExecutionContext())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
    result.diagnostic = "Vulkan completion authority execution identity mismatch";
    return result;
  }
  bundle->m_completionProvider = std::make_unique<VulkanLibplaceboCompletionProvider>(
      bundle->m_backend->Gpu(), *completion, request.device->ExecutionContext(),
      bundle->m_executionDomain, request.completionCapacity, request.completionProviderApi);
  bundle->m_targetRealizer = std::make_unique<CVulkanLibplaceboRenderTargetProvider>(
      *request.device, request.targetApi);
  bundle->m_targetPool = std::make_unique<CLibplaceboIsolatedTargetPool>(request.targetPoolCapacity);
  bundle->m_slots = std::make_unique<CLibplaceboRendererSlots>(request.targetPoolCapacity);
  bundle->m_executor = std::make_unique<CLibplaceboRenderExecutor>();
  result.status = VulkanLibplaceboProducerBundleStatus::SUCCESS;
  result.bundle = std::move(bundle);
  return result;
}

bool VulkanLibplaceboProducerBundle::PrepareTarget(const RendererSlotHandle& slot,
                                                   const VideoPictureIdentity& source,
                                                   RendererFieldRealizationIdentity field,
                                                   const RendererWorkIdentity& work,
                                                   uint32_t width,
                                                   uint32_t height)
{
  if (!m_backend || !m_targetRealizer || !m_targetPool || !m_completionProvider || !m_slots ||
      !m_executor || m_core || m_execution || m_work || !work.IsValid())
    return false;
  const auto snapshot = m_backend->Snapshot();
  const auto reservation = m_targetPool->Reserve(
      slot, source, field, [&]()
      { return m_targetRealizer->Create(snapshot, {snapshot.executionContext, width, height}).target; });
  if (!reservation.IsAccepted() || !m_targetPool->Commit(reservation, work))
    return false;
  auto* target = m_targetPool->Find(work);
  auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target) : nullptr;
  auto* authority = m_completionProvider->Authority();
  if (!target || !physical || !authority)
    return false;
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      target->Descriptor().identity.targetGeneration, m_request.executionApi);
  if (!m_execution->Initialize())
    return false;
  m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  if (!m_core->Initialize(snapshot))
    return false;
  m_work = work;
  return true;
}

LibplaceboRenderResult VulkanLibplaceboProducerBundle::ExecuteProduction(
    const VideoPicture& picture,
    const QualifiedVideoExecution& execution,
    RendererFieldRealizationIdentity field,
    const VideoColorRenderRequest& color,
    ILibplaceboFrameImporter& importer,
    uint32_t width,
    uint32_t height)
{
  const auto invalid = [](LibplaceboOperationStatus status)
  { return LibplaceboRenderResult{{}, status, std::nullopt}; };
  if (!m_backend || !m_targetRealizer || !m_targetPool || !m_completionProvider || !m_slots ||
      !m_executor || m_core || m_execution || m_work || m_targetReservation ||
      !picture.identity.IsPresentationAdmissible() || !execution.IsGenerationQualified() ||
      execution.Identity() == nullptr || execution.Handle() == nullptr ||
      picture.identity.epoch != execution.Identity()->epoch ||
      picture.identity.sequence != execution.Identity()->sequence ||
      picture.identity.timelineGeneration != execution.Identity()->timelineGeneration ||
      execution.RendererExecutionGeneration() != m_backend->ExecutionContext().contextGeneration ||
      !field.IsValid() || width == 0 || height == 0)
    return invalid(LibplaceboOperationStatus::INVALID_REQUEST);

  const auto snapshot = m_backend->Snapshot();
  const auto resources = PresentationResourceSet::SinglePrimary(picture.identity, *execution.Handle());
  if (!resources.IsSinglePrimary() || importer.Kind() != ResolveLibplaceboPrimaryFrameRoute(
                                        picture.sourceColorState.layout.kind).value_or(
                                        LibplaceboFrameImporterKind::UNKNOWN))
    return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);

  const auto staged = m_slots->ReserveCurrentExecution(resources, snapshot.executionContext);
  if (!staged.IsAccepted())
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  if (m_slots->StageSubmission(staged.handle, resources.primary, snapshot.executionContext, picture,
                               execution) != RendererSlotStageStatus::ACCEPTED)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  }

  LibplaceboFrameImportRequest importRequest{&picture, resources.primary, snapshot.executionContext,
                                             snapshot, {}};
  if (importer.Kind() == LibplaceboFrameImporterKind::SOFTWARE)
    importRequest.readiness = ProducerReadinessEvidence::ContextOrdered(
        resources.primary, snapshot.executionContext);
  if (importer.CanImport(importRequest) != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  }
  auto imported = importer.Import(importRequest);
  if (imported.status != LibplaceboOperationStatus::SUCCESS || !imported.imported)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(imported.status);
  }
  if (m_slots->AttachImportedResource(staged.handle, resources.primary, snapshot.executionContext,
                                      *imported.imported, importer, snapshot) !=
      RendererSlotImportStatus::ACCEPTED)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  }

  auto targetReservation = m_targetPool->Reserve(
      staged.handle, picture.identity, field,
      [&]()
      { return m_targetRealizer->Create(snapshot, {snapshot.executionContext, width, height}).target; });
  if (!targetReservation.IsAccepted())
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_TARGET);
  }
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetReservation.target);
  auto* authority = m_completionProvider->Authority();
  if (!physical || !authority)
  {
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_TARGET);
  }
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      targetReservation.target->Descriptor().identity.targetGeneration, m_request.executionApi);
  if (!m_execution->Initialize())
  {
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  if (!m_core->Initialize(snapshot))
  {
    m_core.reset();
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }

  const auto render = m_executor->ExecutePrimary(
      *m_backend, *m_core, *m_completionProvider, *m_slots, *targetReservation.target, staged.handle,
      picture.identity, resources.primary, execution, field);
  m_slots->ClearStagedSubmission(staged.handle, snapshot.executionContext);
  if (!render.work.IsValid())
  {
    m_core.reset();
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    return render;
  }
  if (!m_targetPool->Commit(targetReservation, render.work))
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  m_targetReservation = targetReservation;
  m_work = render.work;
  m_source = picture.identity;
  const auto policy = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, width, height,
      field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
      targetReservation.target->Descriptor().identity.targetGeneration);
  m_signalEnvelopePolicy = policy.identity;
  m_signalEnvelope = policy.envelope;
  return render;
}

LibplaceboRenderTargetResource* VulkanLibplaceboProducerBundle::Target() const noexcept
{
  return m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::Reconcile(
    const VideoPictureIdentity& currentSource,
    const GuiCompositionColorDomain& color,
    bool referenceWhiteIsSdr,
    bool alphaOpaque)
{
  if (!m_backend || !m_completionProvider || !m_slots || !m_targetPool || !m_executor || !m_work)
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  bool published = false;
  const auto observer = [this, &currentSource, &color, referenceWhiteIsSdr, alphaOpaque, &published](
                            const RendererCompletionReservation& reservation,
                            LibplaceboRenderTargetResource& target,
                            const TargetRenderUseRecord& use,
                            const RendererCompletionToken& completion)
  {
    if (reservation.key.kind != RendererCompletionWorkKind::RENDER || !m_completionProvider ||
        !m_work || !m_source || reservation.key.renderWork != *m_work)
      return;
    if (currentSource.epoch != m_source->epoch || currentSource.sequence != m_source->sequence ||
        currentSource.timelineGeneration != m_source->timelineGeneration)
      return;
    const auto token = m_completionProvider->CompletionToken(reservation);
    if (!token)
      return;
    const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
    if (!physical)
      return;
    VulkanCompletedVideoTargetCandidate candidate{currentSource,
                                                   reservation.key.renderWork,
                                                   use.content,
                                                   m_backend->ExecutionContext(),
                                                   target.Descriptor().identity.targetGeneration,
                                                   physical->ImageGeneration(),
                                                   *token,
                                                   color,
                                                   referenceWhiteIsSdr,
                                                   alphaOpaque,
                                                   m_signalEnvelope.IsStructurallyValid()
                                                       ? m_signalEnvelope
                                                       : KODI::VIDEO::LinearSignalEnvelope::Unknown(
                                                             color,
                                                             target.Descriptor().identity.targetGeneration),
                                                   m_signalEnvelopePolicy};
    static_cast<void>(completion);
    published = m_publication.Publish(*m_targetPool, target, candidate, currentSource) ==
                VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
  };
  const auto result = m_executor->MaintainCompletions(
      *m_backend, *m_completionProvider, *m_slots,
      [this](const RendererWorkIdentity& work) { return m_targetPool->Find(work); }, observer);
  if (result.status == RendererCompletionReconcileStatus::SUCCESS && published)
  {
    // The exact work, target and source have already been transferred to the
    // immutable publication and the pool's STABLE entry.  Release only the
    // driver call state so the next transaction can obtain fresh identities;
    // the authorities remain the owners of completion and retirement.
    m_work.reset();
    m_source.reset();
    m_targetReservation.reset();
    m_signalEnvelopePolicy = {};
    m_signalEnvelope = {};
    m_core.reset();
    m_execution.reset();
  }
  return result;
}
} // namespace KODI::RENDERING::VULKAN

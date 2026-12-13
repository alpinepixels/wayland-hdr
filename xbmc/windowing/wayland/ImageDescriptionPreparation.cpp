/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparation.h"

#include "utils/log.h"

#include <chrono>
#include <limits>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
bool IsValidParameters(const KODI::VIDEO::OutputImageDescriptionContract& parameters)
{
  using namespace KODI::VIDEO;
  const bool knownRange =
      parameters.range == OutputColorRange::LIMITED || parameters.range == OutputColorRange::FULL;
  const bool sdr = parameters.encoding == OutputSurfaceEncoding::SDR &&
                   parameters.primaries == OutputColorPrimaries::BT709 &&
                   parameters.transfer == OutputColorTransfer::SDR;
  const bool pq = parameters.encoding == OutputSurfaceEncoding::PQ &&
                  parameters.primaries == OutputColorPrimaries::BT2020 &&
                  parameters.transfer == OutputColorTransfer::PQ;
  const bool hlg = parameters.encoding == OutputSurfaceEncoding::HLG &&
                   parameters.primaries == OutputColorPrimaries::BT2020 &&
                   parameters.transfer == OutputColorTransfer::HLG;
  return knownRange && (sdr || pq || hlg) && parameters.staticMetadata.IsStructurallyValid();
}

WaylandImageDescriptionPreparationCreateStatus MapCreateStatus(
    WaylandImageDescriptionOwnerTaskEnqueueResult result)
{
  switch (result)
  {
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
      return WaylandImageDescriptionPreparationCreateStatus::OWNER_ADMISSION_CLOSED;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
    case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
      return WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      return WaylandImageDescriptionPreparationCreateStatus::INVALID_OWNER_TASK;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
      return WaylandImageDescriptionPreparationCreateStatus::CREATED;
  }
  return WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE;
}

WaylandImageDescriptionAttachmentResult MapAttachmentResult(
    WaylandImageDescriptionOwnerTaskEnqueueResult result)
{
  switch (result)
  {
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
      return WaylandImageDescriptionAttachmentResult::ACCEPTED;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
      return WaylandImageDescriptionAttachmentResult::ADMISSION_CLOSED;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
    case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
      return WaylandImageDescriptionAttachmentResult::OWNER_UNAVAILABLE;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      return WaylandImageDescriptionAttachmentResult::INVALID_OWNER_TASK;
  }
  return WaylandImageDescriptionAttachmentResult::OWNER_UNAVAILABLE;
}

WaylandImageDescriptionRetirementResult MapRetirementResult(
    WaylandImageDescriptionOwnerTaskEnqueueResult result)
{
  switch (result)
  {
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED:
      return WaylandImageDescriptionRetirementResult::ACCEPTED;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED:
      return WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
    case WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED:
      return WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE;
    case WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK:
      return WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK;
  }
  return WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE;
}
} // namespace

class CWaylandImageDescriptionPhysicalLifetime
  : public std::enable_shared_from_this<CWaylandImageDescriptionPhysicalLifetime>
{
public:
  enum class TerminalOperationState
  {
    ACTIVE,
    TERMINAL_FAILURE_CLAIMED,
    RETIREMENT_PENDING,
    RETIREMENT_QUEUED,
    COMPLETE,
  };

  CWaylandImageDescriptionPhysicalLifetime(
      uint64_t generation,
      bool candidateScoped,
      std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> executor,
      std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion)
    : m_generation(generation),
      m_candidateScoped(candidateScoped),
      m_executor(std::move(executor)),
      m_completion(std::move(completion))
  {
  }

  void Adopt(std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource,
             std::weak_ptr<CWaylandImageDescriptionPreparation> logicalOwner)
  {
    std::unique_lock lock(m_mutex);
    m_resource = std::move(resource);
    m_logicalOwner = std::move(logicalOwner);
  }

  void AbandonBeforeOwnerAcceptance()
  {
    std::unique_lock lock(m_mutex);
    m_resource.reset();
    m_logicalOwner.reset();
    m_operationState = TerminalOperationState::COMPLETE;
    m_cleanupHold.reset();
  }

  [[nodiscard]] WaylandImageDescriptionRetirementResult RequestRetirement()
  {
    bool markRequested{false};
    bool submit{false};
    WaylandImageDescriptionRetirementResult immediate{
        WaylandImageDescriptionRetirementResult::ACCEPTED};
    bool returnImmediate{false};

    {
      std::unique_lock lock(m_mutex);
      switch (m_operationState)
      {
        case TerminalOperationState::ACTIVE:
          m_operationState = TerminalOperationState::RETIREMENT_PENDING;
          markRequested = true;
          submit = true;
          break;
        case TerminalOperationState::TERMINAL_FAILURE_CLAIMED:
          if (!m_retirementPending)
          {
            m_retirementPending = true;
            markRequested = true;
          }
          else
          {
            immediate = WaylandImageDescriptionRetirementResult::DUPLICATE;
          }
          returnImmediate = true;
          break;
        case TerminalOperationState::RETIREMENT_PENDING:
          submit = true;
          break;
        case TerminalOperationState::RETIREMENT_QUEUED:
          immediate = WaylandImageDescriptionRetirementResult::DUPLICATE;
          returnImmediate = true;
          break;
        case TerminalOperationState::COMPLETE:
          immediate = WaylandImageDescriptionRetirementResult::STALE;
          returnImmediate = true;
          break;
      }
    }

    if (markRequested)
      m_completion->MarkRetirementRequested();

    if (returnImmediate)
      return immediate;
    if (submit)
      return SubmitDestruction();
    return WaylandImageDescriptionRetirementResult::STALE;
  }

  [[nodiscard]] bool CompleteTerminalFailure()
  {
    std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource;
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::ACTIVE)
        return false;
      m_operationState = TerminalOperationState::TERMINAL_FAILURE_CLAIMED;
      resource = m_resource;
    }

    const bool terminalComplete = resource && resource->ReleaseAfterTerminalFailure();
    bool submitRetirement = false;
    {
      std::unique_lock lock(m_mutex);
      if (terminalComplete)
      {
        m_resource.reset();
        m_operationState = TerminalOperationState::COMPLETE;
        m_retirementPending = false;
        m_cleanupHold.reset();
      }
      else if (m_retirementPending)
      {
        m_retirementPending = false;
        m_operationState = TerminalOperationState::RETIREMENT_PENDING;
        submitRetirement = true;
      }
      else
      {
        m_operationState = TerminalOperationState::ACTIVE;
      }
    }
    if (terminalComplete)
      RecordCompletion();
    else if (submitRetirement)
      static_cast<void>(SubmitDestruction());
    return terminalComplete;
  }

  [[nodiscard]] std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
  GetCompletionRecord() const
  {
    return m_completion;
  }

  [[nodiscard]] WaylandImageDescriptionAttachmentResult RequestAttachment(
      std::function<void()> ownerCompletionWake)
  {
    const auto self = shared_from_this();
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::ACTIVE)
        return WaylandImageDescriptionAttachmentResult::STALE;
      if (m_attachmentState ==
          WaylandCandidateImageDescriptionAttachmentState::MUTATION_UNCERTAIN)
        return WaylandImageDescriptionAttachmentResult::MUTATION_UNCERTAIN;
      if (m_attachmentQueued || m_attached)
        return WaylandImageDescriptionAttachmentResult::DUPLICATE;
      m_attachmentQueued = true;
      m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::QUEUED;
    }

    const auto submission = m_executor->Enqueue(
        {[self] { self->AttachOnOwnerThread(); },
         [self] { self->ReconcileAttachmentFailure(); }, 2,
         std::move(ownerCompletionWake)});

    if (submission != WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
    {
      std::unique_lock lock(m_mutex);
      m_attachmentQueued = false;
      m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED;
    }
    return MapAttachmentResult(submission);
  }

  [[nodiscard]] WaylandCandidateImageDescriptionAttachmentState CandidateAttachmentState() const
  {
    std::unique_lock lock(m_mutex);
    return m_attachmentState;
  }

  // A promoted LKG may be reattached, but only while this exact physical lifetime is still
  // active. Candidate attachment remains protected by m_attachmentQueued/m_attached above.
  [[nodiscard]] bool RestoreOnOwnerThread()
  {
    std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource;
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::ACTIVE || !m_attached ||
          m_attachmentQueued)
      {
        return false;
      }
      resource = m_resource;
    }

    return resource && resource->RestoreOnOwnerThread();
  }

private:
  void AttachOnOwnerThread()
  {
    if (!m_candidateScoped)
    {
      std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource;
      {
        std::unique_lock lock(m_mutex);
        if (m_operationState != TerminalOperationState::ACTIVE || !m_attachmentQueued ||
            m_attached)
          return;
        resource = m_resource;
      }

      const bool attached = resource && resource->AttachOnOwnerThread();
      std::unique_lock lock(m_mutex);
      if (m_operationState == TerminalOperationState::ACTIVE && m_attachmentQueued)
      {
        m_attachmentQueued = false;
        m_attached = attached;
        m_attachmentState = attached ? WaylandCandidateImageDescriptionAttachmentState::MARSHALLED
                                     : WaylandCandidateImageDescriptionAttachmentState::
                                           REJECTED_BEFORE_MARSHAL;
      }
      return;
    }

    std::unique_lock lock(m_mutex);
    if (m_operationState != TerminalOperationState::ACTIVE || !m_attachmentQueued || m_attached)
      return;

    // Serialize attachment with retirement. Otherwise MarkStale() could retire this exact
    // protocol object while set_image_description() is in flight, losing whether the mutation
    // was marshalled before the lifetime became stale.
    const auto result = m_resource
                            ? m_resource->AttachCandidateOnOwnerThread()
                            : WaylandCandidateImageDescriptionAttachmentExecutionResult::
                                  REJECTED_BEFORE_MARSHAL;
    m_attachmentQueued = false;
    m_attached = result ==
                 WaylandCandidateImageDescriptionAttachmentExecutionResult::MARSHALLED;
    switch (result)
    {
      case WaylandCandidateImageDescriptionAttachmentExecutionResult::REJECTED_BEFORE_MARSHAL:
        m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::REJECTED_BEFORE_MARSHAL;
        break;
      case WaylandCandidateImageDescriptionAttachmentExecutionResult::MARSHALLED:
        m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::MARSHALLED;
        break;
      case WaylandCandidateImageDescriptionAttachmentExecutionResult::MUTATION_UNCERTAIN:
        m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::MUTATION_UNCERTAIN;
        break;
    }
  }

  void ReconcileAttachmentFailure()
  {
    std::unique_lock lock(m_mutex);
    if (m_operationState == TerminalOperationState::ACTIVE)
    {
      m_attachmentQueued = false;
      m_attachmentState = WaylandCandidateImageDescriptionAttachmentState::MUTATION_UNCERTAIN;
    }
  }

  [[nodiscard]] WaylandImageDescriptionRetirementResult SubmitDestruction()
  {
    const auto self = shared_from_this();
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState == TerminalOperationState::RETIREMENT_QUEUED)
        return WaylandImageDescriptionRetirementResult::DUPLICATE;
      if (m_operationState == TerminalOperationState::COMPLETE)
        return WaylandImageDescriptionRetirementResult::STALE;
      if (m_operationState != TerminalOperationState::RETIREMENT_PENDING)
        return WaylandImageDescriptionRetirementResult::DUPLICATE;
      m_operationState = TerminalOperationState::RETIREMENT_QUEUED;
    }

    const auto submission = m_executor->Enqueue(
        {[self] { self->DestroyOnOwnerThread(); },
         [self] { self->ReconcileDestructionFailure(); }, 3});

    m_completion->RecordCleanupSubmission(submission);

    if (submission == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
    {
      std::unique_lock lock(m_mutex);
      m_cleanupHold.reset();
      return WaylandImageDescriptionRetirementResult::ACCEPTED;
    }

    {
      std::unique_lock lock(m_mutex);
      if (m_operationState == TerminalOperationState::RETIREMENT_QUEUED)
        m_operationState = TerminalOperationState::RETIREMENT_PENDING;
      m_cleanupHold = self;
    }
    return MapRetirementResult(submission);
  }

  void ReconcileDestructionFailure()
  {
    const auto self = shared_from_this();
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::RETIREMENT_QUEUED)
        return;
      m_operationState = TerminalOperationState::RETIREMENT_PENDING;
      m_cleanupHold = self;
    }
    m_completion->MarkCleanupExecutionFailed();
  }

  void DestroyOnOwnerThread()
  {
    std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource;
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::RETIREMENT_QUEUED)
        return;
      resource = m_resource;
    }

    if (resource)
      resource->DestroyOnOwnerThread();

    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::RETIREMENT_QUEUED)
        return;
      m_resource.reset();
      m_operationState = TerminalOperationState::COMPLETE;
      m_cleanupHold.reset();
    }
    resource.reset();
    RecordCompletion();
  }

  void RecordCompletion()
  {
    if (!m_completion->MarkComplete())
      return;
    const auto logicalOwner = m_logicalOwner.lock();
    if (logicalOwner)
      logicalOwner->HandlePhysicalComplete(m_generation);
  }

  const uint64_t m_generation;
  const bool m_candidateScoped;
  const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> m_executor;
  const std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> m_completion;
  mutable std::mutex m_mutex;
  TerminalOperationState m_operationState{TerminalOperationState::ACTIVE};
  bool m_retirementPending{false};
  bool m_attachmentQueued{false};
  bool m_attached{false};
  WaylandCandidateImageDescriptionAttachmentState m_attachmentState{
      WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED};
  std::shared_ptr<IWaylandImageDescriptionPreparationResource> m_resource;
  std::weak_ptr<CWaylandImageDescriptionPreparation> m_logicalOwner;
  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> m_cleanupHold;
};

CWaylandImageDescriptionPromotedPhysicalHandle::~CWaylandImageDescriptionPromotedPhysicalHandle() =
    default;

bool CWaylandImageDescriptionRestorationReference::IsValid() const noexcept
{
  return m_lifetime && m_preparedResourceGeneration != 0;
}

uint64_t CWaylandImageDescriptionRestorationReference::GetPreparedResourceGeneration() const noexcept
{
  return m_preparedResourceGeneration;
}

bool CWaylandImageDescriptionRestorationReference::RestoreOnOwnerThread() const
{
  return m_lifetime && m_lifetime->RestoreOnOwnerThread();
}

bool CWaylandImageDescriptionPromotedPhysicalHandle::IsValid() const noexcept
{
  return m_lifetime && m_completion && m_preparedResourceGeneration != 0;
}

uint64_t CWaylandImageDescriptionPromotedPhysicalHandle::GetPreparedResourceGeneration() const noexcept
{
  return m_preparedResourceGeneration;
}

std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
CWaylandImageDescriptionPromotedPhysicalHandle::GetCompletionRecord() const
{
  return m_completion;
}

bool CWaylandImageDescriptionPromotedPhysicalHandle::RestoreOnOwnerThread() const
{
  return m_lifetime && m_lifetime->RestoreOnOwnerThread();
}

CWaylandImageDescriptionRestorationReference
CWaylandImageDescriptionPromotedPhysicalHandle::AcquireRestorationReference() const
{
  return {m_lifetime, m_preparedResourceGeneration};
}

WaylandImageDescriptionRetirementResult CWaylandImageDescriptionPromotedPhysicalHandle::Retire()
    const
{
  return m_lifetime ? m_lifetime->RequestRetirement()
                    : WaylandImageDescriptionRetirementResult::STALE;
}

bool WaylandImageDescriptionPreparationRequest::IsValid() const
{
  if (candidateIdentity)
  {
    using namespace KODI::VIDEO;
    const bool noActiveOutputAuthority = bindingGeneration == 0 && surfaceLifetimeToken == 0 &&
                                         outputCommandMailboxGeneration == 0 &&
                                         transitionGeneration == 0 && rendererGeneration == 0 &&
                                         displayGeneration == 0 && settingsGeneration == 0 &&
                                         revocationGeneration == 0 &&
                                         qualification.requestGeneration == 0 &&
                                         qualification.qualificationGeneration == 0;
    const bool candidatePq = parameters.encoding == OutputSurfaceEncoding::PQ &&
                             parameters.primaries == OutputColorPrimaries::BT2020 &&
                             parameters.transfer == OutputColorTransfer::PQ;
    const bool candidateLinear = parameters.IsLinearSdrDescription() ||
                                 parameters.IsLinearHdrDescription();
    return candidateIdentity->IsValid() && noActiveOutputAuthority &&
           ((candidatePq && !parameters.linearSdrReferenceWhiteNits && !parameters.linearHdrBt2020) ||
            candidateLinear) && IsValidParameters(parameters);
  }
  return bindingGeneration != 0 && surfaceLifetimeToken != 0 &&
         outputCommandMailboxGeneration != 0 && transitionGeneration != 0 &&
         rendererGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0 &&
         revocationGeneration != 0 && qualification.IsValid() &&
         !parameters.linearSdrReferenceWhiteNits && !parameters.linearHdrBt2020 &&
         IsValidParameters(parameters);
}

CWaylandCandidateImageDescriptionOwner::CWaylandCandidateImageDescriptionOwner(
    WaylandCandidateImageDescriptionIdentity identity,
    WaylandImageDescriptionPreparationCreateStatus createStatus,
    std::shared_ptr<CWaylandImageDescriptionPreparation> preparation,
    WaylandCandidateImageDescriptionKind kind)
  : m_identity(std::move(identity)),
    m_createStatus(createStatus),
    m_preparation(std::move(preparation)),
    m_kind(kind)
{
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CWaylandCandidateImageDescriptionOwner::Prepare(
    WaylandCandidateImageDescriptionIdentity identity,
    KODI::VIDEO::OutputImageDescriptionContract parameters,
    CWaylandImageDescriptionPreparationFactory& factory)
{
  WaylandImageDescriptionPreparationRequest request;
  request.parameters = std::move(parameters);
  request.candidateIdentity = identity;
  const auto result = factory.Create(request);
  return std::shared_ptr<CWaylandCandidateImageDescriptionOwner>(
      new CWaylandCandidateImageDescriptionOwner(std::move(identity), result.status,
                                                 std::move(result.preparation),
                                                 CandidateImageDescriptionKind(request.parameters)));
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CWaylandCandidateImageDescriptionOwner::NotPrepared(
    WaylandCandidateImageDescriptionIdentity identity, WaylandCandidateImageDescriptionKind kind)
{
  if (!identity.IsValid())
    return {};
  return std::shared_ptr<CWaylandCandidateImageDescriptionOwner>(
      new CWaylandCandidateImageDescriptionOwner(
          std::move(identity), WaylandImageDescriptionPreparationCreateStatus::NOT_REQUESTED,
          nullptr, kind));
}

std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
CWaylandCandidateImageDescriptionOwner::Failed(
    WaylandCandidateImageDescriptionIdentity identity,
    WaylandImageDescriptionPreparationCreateStatus status, WaylandCandidateImageDescriptionKind kind)
{
  if (!identity.IsValid() || status == WaylandImageDescriptionPreparationCreateStatus::CREATED ||
      status == WaylandImageDescriptionPreparationCreateStatus::NOT_REQUESTED)
    return {};
  return std::shared_ptr<CWaylandCandidateImageDescriptionOwner>(
      new CWaylandCandidateImageDescriptionOwner(std::move(identity), status, nullptr, kind));
}

CWaylandCandidateImageDescriptionOwner::~CWaylandCandidateImageDescriptionOwner()
{
  if (m_preparation)
    static_cast<void>(m_preparation->Retire());
}

WaylandCandidateImageDescriptionSnapshot CWaylandCandidateImageDescriptionOwner::GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  WaylandCandidateImageDescriptionSnapshot result;
  result.identity = m_identity;
  result.createStatus = m_createStatus;
  if (m_stale)
  {
    result.state = WaylandCandidateImageDescriptionState::STALE;
    if (m_preparation)
    {
      const auto prepared = m_preparation->GetSnapshot();
      result.parameters = prepared.request.parameters;
      result.preparedResourceGeneration = prepared.preparedResourceGeneration;
      result.physicalCompletionCount = prepared.physicalCompletionCount;
      result.attachmentState = m_preparation->CandidateAttachmentState();
    }
    return result;
  }
  if (!m_preparation)
  {
    result.state = m_createStatus == WaylandImageDescriptionPreparationCreateStatus::NOT_REQUESTED
                       ? WaylandCandidateImageDescriptionState::NOT_PREPARED
                       : WaylandCandidateImageDescriptionState::FAILED;
    return result;
  }

  const auto prepared = m_preparation->GetSnapshot();
  result.parameters = prepared.request.parameters;
  result.preparedResourceGeneration = prepared.preparedResourceGeneration;
  result.physicalCompletionCount = prepared.physicalCompletionCount;
  result.attachmentState = m_preparation->CandidateAttachmentState();
  switch (prepared.state)
  {
    case WaylandImageDescriptionPreparationState::ABSENT:
    case WaylandImageDescriptionPreparationState::FAILED:
      result.state = WaylandCandidateImageDescriptionState::FAILED;
      break;
    case WaylandImageDescriptionPreparationState::PREPARING:
      result.state = WaylandCandidateImageDescriptionState::PENDING;
      break;
    case WaylandImageDescriptionPreparationState::READY:
      result.state = WaylandCandidateImageDescriptionState::READY;
      break;
    case WaylandImageDescriptionPreparationState::PROMOTED:
      result.state = WaylandCandidateImageDescriptionState::STALE;
      break;
    case WaylandImageDescriptionPreparationState::RETIRING:
      result.state = WaylandCandidateImageDescriptionState::RETIRING;
      break;
    case WaylandImageDescriptionPreparationState::COMPLETE:
      result.state = WaylandCandidateImageDescriptionState::COMPLETE;
      break;
  }
  return result;
}

WaylandImageDescriptionAttachmentResult
CWaylandCandidateImageDescriptionOwner::RequestAttachment(
    std::function<void()> ownerCompletionWake)
{
  {
    std::unique_lock lock(m_mutex);
    if (m_stale || !m_preparation)
      return WaylandImageDescriptionAttachmentResult::STALE;
  }
  const auto preparation = m_preparation->GetSnapshot();
  if (preparation.state != WaylandImageDescriptionPreparationState::READY)
    return preparation.state == WaylandImageDescriptionPreparationState::PREPARING
               ? WaylandImageDescriptionAttachmentResult::NOT_READY
               : WaylandImageDescriptionAttachmentResult::STALE;
  return m_preparation->RequestAttachment(std::move(ownerCompletionWake));
}

bool CWaylandCandidateImageDescriptionOwner::IsCurrent(
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
    uint64_t runtimeGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
    KODI::WINDOWING::PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable,
    const WaylandCandidateImageDescriptionAuthoritySnapshot& authority) const
{
  std::unique_lock lock(m_mutex);
  const bool supported = SupportsCandidateImageDescriptionKind(authority.publication, m_kind);
  return !m_stale && supported &&
         authority.colorManagerOwnerIdentity == m_identity.colorManagerOwnerIdentity &&
         authority.publication.activeGlobalName == m_identity.capabilityGlobalName &&
         authority.publication.activeBindingGeneration == m_identity.capabilityBindingGeneration &&
         authority.publication.snapshot.generation == m_identity.capabilityGeneration &&
         runtimeCandidate == m_identity.runtimeCandidate &&
         runtimeGeneration == m_identity.runtimeGeneration && outputPolicy == m_identity.outputPolicy &&
         surface == m_identity.surface && drawable == m_identity.drawable;
}

WaylandImageDescriptionRetirementResult CWaylandCandidateImageDescriptionOwner::MarkStale()
{
  {
    std::unique_lock lock(m_mutex);
    m_stale = true;
  }
  // The physical lifetime makes duplicate accepted requests idempotent. Always delegate so a
  // prior owner-task admission failure can be retried while this candidate owner is still held.
  return m_preparation ? m_preparation->Retire() : WaylandImageDescriptionRetirementResult::STALE;
}

std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
CWaylandCandidateImageDescriptionOwner::GetPhysicalCompletionRecord() const
{
  return m_preparation ? m_preparation->GetPhysicalCompletionRecord() : nullptr;
}

WaylandImageDescriptionPhysicalCompletionSnapshot CWaylandImageDescriptionPhysicalCompletionRecord::
    GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  return {m_preparedResourceGeneration, m_retirementRequested, m_complete, m_completionCount,
          m_cleanupState, m_ownerTaskSubmission};
}

bool CWaylandImageDescriptionPhysicalCompletionRecord::WaitForComplete(
    std::chrono::milliseconds timeout) const
{
  std::unique_lock lock(m_mutex);
  return m_completeCondition.wait_for(lock, timeout, [this] { return m_complete; });
}

bool CWaylandImageDescriptionPhysicalCompletionRecord::WaitForComplete() const
{
  std::unique_lock lock(m_mutex);
  m_completeCondition.wait(lock, [this] { return m_complete; });
  return true;
}

void CWaylandImageDescriptionPhysicalCompletionRecord::MarkRetirementRequested()
{
  std::unique_lock lock(m_mutex);
  m_retirementRequested = true;
}

void CWaylandImageDescriptionPhysicalCompletionRecord::RecordCleanupSubmission(
    WaylandImageDescriptionOwnerTaskEnqueueResult result)
{
  std::unique_lock lock(m_mutex);
  if (m_complete)
    return;
  m_ownerTaskSubmission = result;
  m_cleanupState =
      result == WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED
          ? WaylandImageDescriptionPhysicalCleanupState::QUEUED
          : WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED;
}

void CWaylandImageDescriptionPhysicalCompletionRecord::MarkCleanupExecutionFailed()
{
  std::unique_lock lock(m_mutex);
  if (!m_complete)
    m_cleanupState = WaylandImageDescriptionPhysicalCleanupState::EXECUTION_FAILED;
}

bool CWaylandImageDescriptionPhysicalCompletionRecord::MarkComplete()
{
  {
    std::unique_lock lock(m_mutex);
    if (m_complete)
      return false;
    m_complete = true;
    m_cleanupState = WaylandImageDescriptionPhysicalCleanupState::COMPLETE;
    ++m_completionCount;
  }
  m_completeCondition.notify_all();
  return true;
}

CWaylandImageDescriptionPreparation::CWaylandImageDescriptionPreparation(
    WaylandImageDescriptionPreparationRequest request, uint64_t preparedResourceGeneration)
  : m_request(std::move(request)),
    m_preparedResourceGeneration(preparedResourceGeneration)
{
}

CWaylandImageDescriptionPreparation::~CWaylandImageDescriptionPreparation()
{
  static_cast<void>(Retire());
}

void CWaylandImageDescriptionPreparation::AdoptPhysicalLifetime(
    std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime)
{
  std::unique_lock lock(m_mutex);
  m_completionRecord = lifetime->GetCompletionRecord();
  m_physicalLifetime = std::move(lifetime);
  m_state = WaylandImageDescriptionPreparationState::PREPARING;
}

void CWaylandImageDescriptionPreparation::AbandonPhysicalLifetimeBeforeOwnerAcceptance(
    uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  if (generation == 0 || generation != m_preparedResourceGeneration ||
      m_state != WaylandImageDescriptionPreparationState::PREPARING)
  {
    return;
  }
  m_physicalLifetime.reset();
  m_completionRecord.reset();
  m_state = WaylandImageDescriptionPreparationState::ABSENT;
}

WaylandImageDescriptionPreparationSnapshot CWaylandImageDescriptionPreparation::GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  return {m_state, m_preparedResourceGeneration, m_request, m_physicalCompletionCount};
}

std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
CWaylandImageDescriptionPreparation::GetPhysicalCompletionRecord() const
{
  std::unique_lock lock(m_mutex);
  return m_completionRecord;
}

WaylandImageDescriptionAttachmentResult CWaylandImageDescriptionPreparation::RequestAttachment(
    std::function<void()> ownerCompletionWake)
{
  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime;
  {
    std::unique_lock lock(m_mutex);
    if (m_state != WaylandImageDescriptionPreparationState::READY)
      return m_state == WaylandImageDescriptionPreparationState::PREPARING
                 ? WaylandImageDescriptionAttachmentResult::NOT_READY
                 : WaylandImageDescriptionAttachmentResult::STALE;
    lifetime = m_physicalLifetime;
  }
  return lifetime ? lifetime->RequestAttachment(std::move(ownerCompletionWake))
                  : WaylandImageDescriptionAttachmentResult::STALE;
}

WaylandCandidateImageDescriptionAttachmentState
CWaylandImageDescriptionPreparation::CandidateAttachmentState() const
{
  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime;
  {
    std::unique_lock lock(m_mutex);
    lifetime = m_physicalLifetime;
    if (!lifetime)
      return m_completedAttachmentState;
  }
  return lifetime->CandidateAttachmentState();
}

WaylandImageDescriptionPromotionTransferResult
CWaylandImageDescriptionPreparation::TransferReadyForPromotion(
    const WaylandImageDescriptionPreparationSnapshot& expected)
{
  std::unique_lock lock(m_mutex);
  if (expected.preparedResourceGeneration == 0 ||
      expected.preparedResourceGeneration != m_preparedResourceGeneration ||
      expected.request.bindingGeneration != m_request.bindingGeneration ||
      expected.request.surfaceLifetimeToken != m_request.surfaceLifetimeToken ||
      expected.request.revocationGeneration != m_request.revocationGeneration ||
      expected.request.qualification.requestGeneration != m_request.qualification.requestGeneration ||
      expected.request.qualification.qualificationGeneration !=
          m_request.qualification.qualificationGeneration)
  {
    return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};
  }

  switch (m_state)
  {
    case WaylandImageDescriptionPreparationState::READY:
      break;
    case WaylandImageDescriptionPreparationState::PROMOTED:
      return {WaylandImageDescriptionPromotionTransferStatus::DUPLICATE, std::nullopt};
    case WaylandImageDescriptionPreparationState::PREPARING:
      return {WaylandImageDescriptionPromotionTransferStatus::NOT_READY, std::nullopt};
    case WaylandImageDescriptionPreparationState::RETIRING:
    case WaylandImageDescriptionPreparationState::COMPLETE:
      return {WaylandImageDescriptionPromotionTransferStatus::RETIRING, std::nullopt};
    case WaylandImageDescriptionPreparationState::FAILED:
    case WaylandImageDescriptionPreparationState::ABSENT:
      return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};
  }

  if (!m_physicalLifetime || !m_completionRecord)
    return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};

  auto handle = CWaylandImageDescriptionPromotedPhysicalHandle{
      std::move(m_physicalLifetime), m_completionRecord, m_preparedResourceGeneration};
  m_state = WaylandImageDescriptionPreparationState::PROMOTED;
  return {WaylandImageDescriptionPromotionTransferStatus::TRANSFERRED, std::move(handle)};
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparation::HandleReady(
    uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  if (generation == 0 || generation != m_preparedResourceGeneration)
    return WaylandImageDescriptionCallbackResult::STALE;
  switch (m_state)
  {
    case WaylandImageDescriptionPreparationState::PREPARING:
      m_state = WaylandImageDescriptionPreparationState::READY;
      return WaylandImageDescriptionCallbackResult::ACCEPTED;
    case WaylandImageDescriptionPreparationState::READY:
      return WaylandImageDescriptionCallbackResult::DUPLICATE;
    case WaylandImageDescriptionPreparationState::PROMOTED:
      return WaylandImageDescriptionCallbackResult::STALE;
    case WaylandImageDescriptionPreparationState::RETIRING:
      return WaylandImageDescriptionCallbackResult::CLEANUP_ONLY;
    case WaylandImageDescriptionPreparationState::FAILED:
    case WaylandImageDescriptionPreparationState::COMPLETE:
    case WaylandImageDescriptionPreparationState::ABSENT:
      return WaylandImageDescriptionCallbackResult::STALE;
  }
  return WaylandImageDescriptionCallbackResult::STALE;
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparation::HandleFailed(
    uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  if (generation == 0 || generation != m_preparedResourceGeneration)
    return WaylandImageDescriptionCallbackResult::STALE;
  switch (m_state)
  {
    case WaylandImageDescriptionPreparationState::PREPARING:
      m_state = WaylandImageDescriptionPreparationState::FAILED;
      return WaylandImageDescriptionCallbackResult::ACCEPTED;
    case WaylandImageDescriptionPreparationState::FAILED:
      return WaylandImageDescriptionCallbackResult::DUPLICATE;
    case WaylandImageDescriptionPreparationState::RETIRING:
      return WaylandImageDescriptionCallbackResult::CLEANUP_ONLY;
    case WaylandImageDescriptionPreparationState::READY:
    case WaylandImageDescriptionPreparationState::PROMOTED:
    case WaylandImageDescriptionPreparationState::COMPLETE:
    case WaylandImageDescriptionPreparationState::ABSENT:
      return WaylandImageDescriptionCallbackResult::STALE;
  }
  return WaylandImageDescriptionCallbackResult::STALE;
}

void CWaylandImageDescriptionPreparation::HandlePhysicalComplete(uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  if (generation == 0 || generation != m_preparedResourceGeneration ||
      m_state == WaylandImageDescriptionPreparationState::COMPLETE)
    return;
  if (m_state != WaylandImageDescriptionPreparationState::RETIRING &&
      m_state != WaylandImageDescriptionPreparationState::FAILED)
    return;
  m_state = WaylandImageDescriptionPreparationState::COMPLETE;
  ++m_physicalCompletionCount;
  if (m_physicalLifetime)
    m_completedAttachmentState = m_physicalLifetime->CandidateAttachmentState();
  m_physicalLifetime.reset();
}

WaylandImageDescriptionRetirementResult CWaylandImageDescriptionPreparation::Retire()
{
  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime;
  {
    std::unique_lock lock(m_mutex);
    switch (m_state)
    {
    case WaylandImageDescriptionPreparationState::PREPARING:
    case WaylandImageDescriptionPreparationState::READY:
    case WaylandImageDescriptionPreparationState::FAILED:
        m_state = WaylandImageDescriptionPreparationState::RETIRING;
      lifetime = m_physicalLifetime;
      break;
      case WaylandImageDescriptionPreparationState::PROMOTED:
        return WaylandImageDescriptionRetirementResult::STALE;
      case WaylandImageDescriptionPreparationState::RETIRING:
        lifetime = m_physicalLifetime;
        break;
      case WaylandImageDescriptionPreparationState::COMPLETE:
      case WaylandImageDescriptionPreparationState::ABSENT:
        return WaylandImageDescriptionRetirementResult::STALE;
    }
  }
  if (!lifetime)
    return WaylandImageDescriptionRetirementResult::STALE;
  return lifetime->RequestRetirement();
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparationCallback::Ready() const
{
  const auto owner = m_owner.lock();
  if (!owner)
  {
    if (m_request.candidateIdentity)
      CLog::Log(LOGWARNING,
                "WAYLAND-CANDIDATE-IMAGE-DESCRIPTION readiness=READY_CALLBACK result=OWNER_EXPIRED "
                "resourceGeneration={} runtimeOwner={} runtimeGeneration={} surfaceGeneration={} "
                "drawable={} policy={}/{}",
                m_preparedResourceGeneration,
                m_request.candidateIdentity->runtimeCandidate.value,
                m_request.candidateIdentity->runtimeGeneration,
                m_request.candidateIdentity->surface.generation,
                m_request.candidateIdentity->drawable.value,
                m_request.candidateIdentity->outputPolicy.authorityIdentity,
                m_request.candidateIdentity->outputPolicy.generation);
    return WaylandImageDescriptionCallbackResult::OWNER_EXPIRED;
  }
  const auto result = owner->HandleReady(m_preparedResourceGeneration);
  if (m_request.candidateIdentity)
    CLog::Log(result == WaylandImageDescriptionCallbackResult::ACCEPTED ? LOGINFO : LOGWARNING,
              "WAYLAND-CANDIDATE-IMAGE-DESCRIPTION readiness=READY_CALLBACK result={} "
              "resourceGeneration={} runtimeOwner={} runtimeGeneration={} surfaceGeneration={} "
              "drawable={} policy={}/{}",
              static_cast<int>(result), m_preparedResourceGeneration,
              m_request.candidateIdentity->runtimeCandidate.value,
              m_request.candidateIdentity->runtimeGeneration,
              m_request.candidateIdentity->surface.generation,
              m_request.candidateIdentity->drawable.value,
              m_request.candidateIdentity->outputPolicy.authorityIdentity,
              m_request.candidateIdentity->outputPolicy.generation);
  if (result == WaylandImageDescriptionCallbackResult::ACCEPTED && m_eventDispatcher)
  {
    m_eventDispatcher->Post({WaylandImageDescriptionPreparationEventKind::READY,
                             m_preparedResourceGeneration, m_request,
                             WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED});
  }
  return result;
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparationCallback::Failed(
    WaylandImageDescriptionFailureDisposition disposition) const
{
  const auto owner = m_owner.lock();
  if (!owner)
  {
    if (m_request.candidateIdentity)
      CLog::Log(LOGWARNING,
                "WAYLAND-CANDIDATE-IMAGE-DESCRIPTION readiness=FAILED_CALLBACK result=OWNER_EXPIRED "
                "resourceGeneration={} runtimeOwner={} runtimeGeneration={} surfaceGeneration={} "
                "drawable={} policy={}/{} disposition={}",
                m_preparedResourceGeneration,
                m_request.candidateIdentity->runtimeCandidate.value,
                m_request.candidateIdentity->runtimeGeneration,
                m_request.candidateIdentity->surface.generation,
                m_request.candidateIdentity->drawable.value,
                m_request.candidateIdentity->outputPolicy.authorityIdentity,
                m_request.candidateIdentity->outputPolicy.generation,
                static_cast<int>(disposition));
    return WaylandImageDescriptionCallbackResult::OWNER_EXPIRED;
  }
  const auto result = owner->HandleFailed(m_preparedResourceGeneration);
  if (m_request.candidateIdentity)
    CLog::Log(LOGWARNING,
              "WAYLAND-CANDIDATE-IMAGE-DESCRIPTION readiness=FAILED_CALLBACK result={} "
              "resourceGeneration={} runtimeOwner={} runtimeGeneration={} surfaceGeneration={} "
              "drawable={} policy={}/{} disposition={}",
              static_cast<int>(result), m_preparedResourceGeneration,
              m_request.candidateIdentity->runtimeCandidate.value,
              m_request.candidateIdentity->runtimeGeneration,
              m_request.candidateIdentity->surface.generation,
              m_request.candidateIdentity->drawable.value,
              m_request.candidateIdentity->outputPolicy.authorityIdentity,
              m_request.candidateIdentity->outputPolicy.generation,
              static_cast<int>(disposition));
  if (result == WaylandImageDescriptionCallbackResult::ACCEPTED &&
      disposition == WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE)
  {
    const auto lifetime = m_physicalLifetime.lock();
    if (lifetime)
      static_cast<void>(lifetime->CompleteTerminalFailure());
  }
  if (result == WaylandImageDescriptionCallbackResult::ACCEPTED && m_eventDispatcher)
  {
    m_eventDispatcher->Post({WaylandImageDescriptionPreparationEventKind::FAILED,
                             m_preparedResourceGeneration, m_request, disposition});
  }
  return result;
}

WaylandImageDescriptionPreparationCreateResult CWaylandImageDescriptionPreparationFactory::Create(
    const WaylandImageDescriptionPreparationRequest& request)
{
  if (!request.IsValid())
    return {WaylandImageDescriptionPreparationCreateStatus::INVALID_REQUEST, nullptr};
  if (!m_ownerExecutor)
    return {WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE, nullptr};

  std::unique_lock lock(m_mutex);
  if (m_lastPreparedResourceGeneration == std::numeric_limits<uint64_t>::max())
    return {WaylandImageDescriptionPreparationCreateStatus::GENERATION_EXHAUSTED, nullptr};

  const uint64_t generation = m_lastPreparedResourceGeneration + 1;
  auto completion = std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>(
      new CWaylandImageDescriptionPhysicalCompletionRecord(generation));
  auto lifetime = std::make_shared<CWaylandImageDescriptionPhysicalLifetime>(
      generation, request.candidateIdentity.has_value(), m_ownerExecutor, completion);
  auto preparation = std::shared_ptr<CWaylandImageDescriptionPreparation>(
      new CWaylandImageDescriptionPreparation(request, generation));
  const CWaylandImageDescriptionPreparationCallback callback{
      preparation, lifetime, m_eventDispatcher, request, generation};
  auto resource = m_backend.Create(
      {WaylandImageDescriptionPreparationState::PREPARING, generation, request, 0}, callback);
  if (!resource)
    return {WaylandImageDescriptionPreparationCreateStatus::PHYSICAL_CREATE_FAILED, nullptr};

  lifetime->Adopt(resource, preparation);
  preparation->AdoptPhysicalLifetime(lifetime);

  const auto submission = m_ownerExecutor->Enqueue(
      {[resource] { resource->ArmCallbacks(); },
       [callback]
       {
         static_cast<void>(
             callback.Failed(WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED));
       }, 2});

  if (submission != WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
  {
    lifetime->AbandonBeforeOwnerAcceptance();
    preparation->AbandonPhysicalLifetimeBeforeOwnerAcceptance(generation);
    return {MapCreateStatus(submission), nullptr};
  }

  m_lastPreparedResourceGeneration = generation;
  return {WaylandImageDescriptionPreparationCreateStatus::CREATED, std::move(preparation)};
}

} // namespace KODI::WINDOWING::WAYLAND

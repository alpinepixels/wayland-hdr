/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparation.h"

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
} // namespace

class CWaylandImageDescriptionPhysicalLifetime
  : public std::enable_shared_from_this<CWaylandImageDescriptionPhysicalLifetime>
{
public:
  enum class TerminalOperationState
  {
    ACTIVE,
    TERMINAL_FAILURE_CLAIMED,
    RETIREMENT_QUEUED,
    COMPLETE,
  };

  CWaylandImageDescriptionPhysicalLifetime(
      uint64_t generation,
      std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> executor,
      std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion)
    : m_generation(generation),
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

  void RequestRetirement()
  {
    bool requested = false;
    bool enqueue = false;
    {
      std::unique_lock lock(m_mutex);
      switch (m_operationState)
      {
        case TerminalOperationState::ACTIVE:
          m_operationState = TerminalOperationState::RETIREMENT_QUEUED;
          requested = true;
          enqueue = true;
          break;
        case TerminalOperationState::TERMINAL_FAILURE_CLAIMED:
          if (!m_retirementPending)
          {
            m_retirementPending = true;
            requested = true;
          }
          break;
        case TerminalOperationState::RETIREMENT_QUEUED:
        case TerminalOperationState::COMPLETE:
          break;
      }
    }
    if (requested)
      m_completion->MarkRetirementRequested();
    if (enqueue)
      EnqueueDestruction();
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
    bool enqueueRetirement = false;
    {
      std::unique_lock lock(m_mutex);
      if (terminalComplete)
      {
        m_resource.reset();
        m_operationState = TerminalOperationState::COMPLETE;
        m_retirementPending = false;
      }
      else if (m_retirementPending)
      {
        m_retirementPending = false;
        m_operationState = TerminalOperationState::RETIREMENT_QUEUED;
        enqueueRetirement = true;
      }
      else
      {
        m_operationState = TerminalOperationState::ACTIVE;
      }
    }
    if (terminalComplete)
      RecordCompletion();
    else if (enqueueRetirement)
      EnqueueDestruction();
    return terminalComplete;
  }

  [[nodiscard]] std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
  GetCompletionRecord() const
  {
    return m_completion;
  }

private:
  void EnqueueDestruction()
  {
    const auto self = shared_from_this();
    m_executor->Enqueue([self] { self->DestroyOnOwnerThread(); });
  }

  void DestroyOnOwnerThread()
  {
    std::shared_ptr<IWaylandImageDescriptionPreparationResource> resource;
    {
      std::unique_lock lock(m_mutex);
      if (m_operationState != TerminalOperationState::RETIREMENT_QUEUED)
        return;
      resource = std::move(m_resource);
      m_operationState = TerminalOperationState::COMPLETE;
    }
    if (resource)
      resource->DestroyOnOwnerThread();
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
  const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> m_executor;
  const std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> m_completion;
  std::mutex m_mutex;
  TerminalOperationState m_operationState{TerminalOperationState::ACTIVE};
  bool m_retirementPending{false};
  std::shared_ptr<IWaylandImageDescriptionPreparationResource> m_resource;
  std::weak_ptr<CWaylandImageDescriptionPreparation> m_logicalOwner;
};

bool WaylandImageDescriptionPreparationRequest::IsValid() const
{
  return bindingGeneration != 0 && surfaceLifetimeToken != 0 && transitionGeneration != 0 &&
         rendererGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0 &&
         revocationGeneration != 0 && qualification.IsValid() && IsValidParameters(parameters);
}

WaylandImageDescriptionPhysicalCompletionSnapshot CWaylandImageDescriptionPhysicalCompletionRecord::
    GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  return {m_preparedResourceGeneration, m_retirementRequested, m_complete, m_completionCount};
}

void CWaylandImageDescriptionPhysicalCompletionRecord::MarkRetirementRequested()
{
  std::unique_lock lock(m_mutex);
  m_retirementRequested = true;
}

bool CWaylandImageDescriptionPhysicalCompletionRecord::MarkComplete()
{
  std::unique_lock lock(m_mutex);
  if (m_complete)
    return false;
  m_complete = true;
  ++m_completionCount;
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
  m_physicalLifetime.reset();
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparation::Retire()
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
      case WaylandImageDescriptionPreparationState::RETIRING:
        return WaylandImageDescriptionCallbackResult::DUPLICATE;
      case WaylandImageDescriptionPreparationState::COMPLETE:
      case WaylandImageDescriptionPreparationState::ABSENT:
        return WaylandImageDescriptionCallbackResult::STALE;
    }
  }
  lifetime->RequestRetirement();
  return WaylandImageDescriptionCallbackResult::ACCEPTED;
}

WaylandImageDescriptionCallbackResult CWaylandImageDescriptionPreparationCallback::Ready() const
{
  const auto owner = m_owner.lock();
  if (!owner)
    return WaylandImageDescriptionCallbackResult::OWNER_EXPIRED;
  const auto result = owner->HandleReady(m_preparedResourceGeneration);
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
    return WaylandImageDescriptionCallbackResult::OWNER_EXPIRED;
  const auto result = owner->HandleFailed(m_preparedResourceGeneration);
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

  std::unique_lock lock(m_mutex);
  if (m_lastPreparedResourceGeneration == std::numeric_limits<uint64_t>::max())
    return {WaylandImageDescriptionPreparationCreateStatus::GENERATION_EXHAUSTED, nullptr};

  const uint64_t generation = m_lastPreparedResourceGeneration + 1;
  auto completion = std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>(
      new CWaylandImageDescriptionPhysicalCompletionRecord(generation));
  auto lifetime = std::make_shared<CWaylandImageDescriptionPhysicalLifetime>(
      generation, m_ownerExecutor, completion);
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
  m_lastPreparedResourceGeneration = generation;
  lock.unlock();
  resource->ArmCallbacks();
  return {WaylandImageDescriptionPreparationCreateStatus::CREATED, std::move(preparation)};
}

} // namespace KODI::WINDOWING::WAYLAND

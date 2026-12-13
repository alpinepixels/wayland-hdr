/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoOutputCoordinator.h"
#include "ColorManagementCapabilities.h"
#include "windowing/PresentationGeometry.h"
#include "windowing/PresentationSurfaceIdentity.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

struct WaylandImageDescriptionRequestQualification
{
  uint64_t requestGeneration{0};
  uint64_t qualificationGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return requestGeneration != 0 && qualificationGeneration != 0;
  }
};

//! Exact immutable ownership key for a candidate-local PQ description. The physical resource
//! generation remains internal to the preparation factory and is not presentation authority.
struct WaylandCandidateImageDescriptionIdentity
{
  KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate;
  uint64_t runtimeGeneration{0};
  KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy;
  uint64_t colorManagerOwnerIdentity{0};
  uint32_t capabilityGlobalName{0};
  uint64_t capabilityBindingGeneration{0};
  uint64_t capabilityGeneration{0};
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return runtimeCandidate.IsValid() && runtimeGeneration != 0 && outputPolicy.IsValid() &&
           colorManagerOwnerIdentity != 0 && capabilityGlobalName != 0 &&
           capabilityBindingGeneration != 0 && capabilityGeneration != 0 && surface.IsValid() &&
           drawable.IsValid();
  }
  friend bool operator==(const WaylandCandidateImageDescriptionIdentity&,
                         const WaylandCandidateImageDescriptionIdentity&) = default;
};

//! Owner-thread surface write gate for the pending image-description state. A candidate owns the
//! next main-surface commit once attached; changing the drawable does not release that ownership.
//! The gate is externally serialized by its surface target while the native protocol call runs.
class WaylandCandidateImageDescriptionSurfaceGate final
{
public:
  void BindSurface(KODI::WINDOWING::PresentationSurfaceIdentity surface,
                   KODI::WINDOWING::PresentationDrawableGeneration drawable) noexcept
  {
    m_surface = surface;
    m_drawable = drawable;
    m_candidate.reset();
  }

  void UpdatePresentationTarget(KODI::WINDOWING::PresentationSurfaceIdentity surface,
                                KODI::WINDOWING::PresentationDrawableGeneration drawable) noexcept
  {
    if (surface == m_surface)
      m_drawable = drawable;
  }

  [[nodiscard]] bool SetCandidateAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity) noexcept
  {
    if (!identity.IsValid() || identity.surface != m_surface || identity.drawable != m_drawable ||
        (m_candidate && *m_candidate != identity))
      return false;
    m_candidate = identity;
    return true;
  }

  //! Replace an exact pending writer on the same wl_surface after its drawable was superseded.
  //! This is not a clear/set pair: unscoped writers remain excluded throughout.
  [[nodiscard]] bool ReplaceCandidateAuthority(
      const WaylandCandidateImageDescriptionIdentity& previous,
      const WaylandCandidateImageDescriptionIdentity& successor) noexcept
  {
    if (!m_candidate || *m_candidate != previous || !successor.IsValid() ||
        previous.surface != m_surface || successor.surface != m_surface ||
        previous.drawable == successor.drawable || successor.drawable != m_drawable)
      return false;
    m_candidate = successor;
    return true;
  }

  [[nodiscard]] bool ClearCandidateAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity) noexcept
  {
    if (!m_candidate || *m_candidate != identity)
      return false;
    m_candidate.reset();
    return true;
  }

  [[nodiscard]] bool CanMutateUnscoped() const noexcept { return !m_candidate; }

  [[nodiscard]] bool CanMutateCandidate(
      const WaylandCandidateImageDescriptionIdentity& identity) const noexcept
  {
    return m_candidate && *m_candidate == identity && identity.surface == m_surface &&
           identity.drawable == m_drawable;
  }

  [[nodiscard]] bool HasCandidateAuthority() const noexcept { return m_candidate.has_value(); }

  void ClearSurface() noexcept
  {
    m_surface = {};
    m_drawable = {};
    m_candidate.reset();
  }

private:
  KODI::WINDOWING::PresentationSurfaceIdentity m_surface;
  KODI::WINDOWING::PresentationDrawableGeneration m_drawable;
  std::optional<WaylandCandidateImageDescriptionIdentity> m_candidate;
};

struct WaylandImageDescriptionPreparationRequest
{
  uint64_t bindingGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputCommandMailboxGeneration{0};
  uint64_t transitionGeneration{0};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  uint64_t revocationGeneration{0};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  WaylandImageDescriptionRequestQualification qualification;
  std::optional<WaylandCandidateImageDescriptionIdentity> candidateIdentity;

  [[nodiscard]] bool IsValid() const;
};

enum class WaylandImageDescriptionPreparationState
{
  ABSENT,
  PREPARING,
  READY,
  // Ownership has moved to the active-output transaction. This preparation is terminal and its
  // destructor must not retire the transferred physical lifetime.
  PROMOTED,
  FAILED,
  RETIRING,
  COMPLETE,
};

enum class WaylandImageDescriptionCallbackResult
{
  ACCEPTED,
  DUPLICATE,
  CLEANUP_ONLY,
  STALE,
  OWNER_EXPIRED,
};

enum class WaylandImageDescriptionFailureDisposition
{
  CLEANUP_REQUIRED,
  TERMINAL_PHYSICAL_COMPLETE,
};

enum class WaylandImageDescriptionPreparationEventKind
{
  READY,
  FAILED,
};

struct WaylandImageDescriptionPreparationEvent
{
  WaylandImageDescriptionPreparationEventKind kind{
      WaylandImageDescriptionPreparationEventKind::FAILED};
  uint64_t preparedResourceGeneration{0};
  WaylandImageDescriptionPreparationRequest request;
  WaylandImageDescriptionFailureDisposition failureDisposition{
      WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED};
};

class IWaylandImageDescriptionPreparationEventDispatcher
{
public:
  virtual ~IWaylandImageDescriptionPreparationEventDispatcher() = default;
  virtual void Post(WaylandImageDescriptionPreparationEvent event) = 0;
};

struct WaylandImageDescriptionPreparationSnapshot
{
  WaylandImageDescriptionPreparationState state{WaylandImageDescriptionPreparationState::ABSENT};
  uint64_t preparedResourceGeneration{0};
  WaylandImageDescriptionPreparationRequest request;
  uint32_t physicalCompletionCount{0};
};

enum class WaylandImageDescriptionOwnerTaskEnqueueResult
{
  NOT_SUBMITTED,
  ACCEPTED,
  ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID_TASK,
};

struct WaylandImageDescriptionOwnerTask
{
  std::function<void()> execute;
  std::function<void()> reconcile;
  // Numeric WaylandOwnerTaskPurpose; carried only for forensic attribution.
  uint8_t diagnosticPurpose{};
  // Optional application-owner wake after the owner-thread operation publishes its result.
  std::function<void()> ownerCompletionWake{};
};

enum class WaylandCandidateImageDescriptionAttachmentExecutionResult
{
  REJECTED_BEFORE_MARSHAL,
  MARSHALLED,
  MUTATION_UNCERTAIN,
};

enum class WaylandImageDescriptionPhysicalCleanupState
{
  NOT_REQUESTED,
  SUBMISSION_REJECTED,
  QUEUED,
  EXECUTION_FAILED,
  COMPLETE,
};

struct WaylandImageDescriptionPhysicalCompletionSnapshot
{
  uint64_t preparedResourceGeneration{0};
  bool retirementRequested{false};
  bool complete{false};
  uint32_t completionCount{0};
  WaylandImageDescriptionPhysicalCleanupState cleanupState{
      WaylandImageDescriptionPhysicalCleanupState::NOT_REQUESTED};
  WaylandImageDescriptionOwnerTaskEnqueueResult ownerTaskSubmission{
      WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED};
};

// This record is the observation boundary for physical lifetime completion. It is keyed by the
// prepared resource generation and may outlive the logical preparation. It owns no activation
// authority and cannot cancel work.
class CWaylandImageDescriptionPhysicalCompletionRecord
{
public:
  [[nodiscard]] WaylandImageDescriptionPhysicalCompletionSnapshot GetSnapshot() const;
  [[nodiscard]] bool WaitForComplete(std::chrono::milliseconds timeout) const;
  [[nodiscard]] bool WaitForComplete() const;

private:
  friend class CWaylandImageDescriptionPhysicalLifetime;
  friend class CWaylandImageDescriptionPreparationFactory;

  explicit CWaylandImageDescriptionPhysicalCompletionRecord(uint64_t generation)
    : m_preparedResourceGeneration(generation)
  {
  }

  void MarkRetirementRequested();
  void RecordCleanupSubmission(WaylandImageDescriptionOwnerTaskEnqueueResult result);
  void MarkCleanupExecutionFailed();
  [[nodiscard]] bool MarkComplete();

  const uint64_t m_preparedResourceGeneration;
  mutable std::mutex m_mutex;
  mutable std::condition_variable m_completeCondition;
  bool m_retirementRequested{false};
  bool m_complete{false};
  uint32_t m_completionCount{0};
  WaylandImageDescriptionPhysicalCleanupState m_cleanupState{
      WaylandImageDescriptionPhysicalCleanupState::NOT_REQUESTED};
  WaylandImageDescriptionOwnerTaskEnqueueResult m_ownerTaskSubmission{
      WaylandImageDescriptionOwnerTaskEnqueueResult::NOT_SUBMITTED};
};

class CWaylandImageDescriptionPreparation;
class CWaylandImageDescriptionPhysicalLifetime;
enum class WaylandImageDescriptionRetirementResult;

// A non-owning-in-the-transaction sense, shared physical-lifetime reference used only by a
// queued restoration operation. It keeps the opaque lifetime alive long enough to fail closed if
// retirement wins, without transferring the coordinator's promoted-handle ownership.
class CWaylandImageDescriptionRestorationReference
{
public:
  CWaylandImageDescriptionRestorationReference() = default;
  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] uint64_t GetPreparedResourceGeneration() const noexcept;
  [[nodiscard]] bool RestoreOnOwnerThread() const;

private:
  friend class CWaylandImageDescriptionPromotedPhysicalHandle;

  CWaylandImageDescriptionRestorationReference(
      std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime,
      uint64_t preparedResourceGeneration)
    : m_lifetime(std::move(lifetime)), m_preparedResourceGeneration(preparedResourceGeneration)
  {
  }

  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> m_lifetime;
  uint64_t m_preparedResourceGeneration{0};
};

// Move-only ownership of a physical image-description lifetime after the preparation owner has
// explicitly promoted it. The protocol proxy remains encapsulated by the physical lifetime.
class CWaylandImageDescriptionPromotedPhysicalHandle
{
public:
  CWaylandImageDescriptionPromotedPhysicalHandle() = default;
  CWaylandImageDescriptionPromotedPhysicalHandle(
      CWaylandImageDescriptionPromotedPhysicalHandle&&) noexcept = default;
  CWaylandImageDescriptionPromotedPhysicalHandle& operator=(
      CWaylandImageDescriptionPromotedPhysicalHandle&&) noexcept = default;
  CWaylandImageDescriptionPromotedPhysicalHandle(
      const CWaylandImageDescriptionPromotedPhysicalHandle&) = delete;
  CWaylandImageDescriptionPromotedPhysicalHandle& operator=(
      const CWaylandImageDescriptionPromotedPhysicalHandle&) = delete;
  ~CWaylandImageDescriptionPromotedPhysicalHandle();

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] uint64_t GetPreparedResourceGeneration() const noexcept;
  [[nodiscard]] std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
  GetCompletionRecord() const;
  // Reattaches the already-promoted, retained resource on the Wayland owner thread. This is
  // deliberately distinct from candidate RequestAttachment(), which remains one-shot.
  [[nodiscard]] bool RestoreOnOwnerThread() const;
  [[nodiscard]] CWaylandImageDescriptionRestorationReference AcquireRestorationReference() const;
  [[nodiscard]] WaylandImageDescriptionRetirementResult Retire() const;

private:
  friend class CWaylandImageDescriptionPreparation;

  CWaylandImageDescriptionPromotedPhysicalHandle(
      std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime,
      std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion,
      uint64_t preparedResourceGeneration)
    : m_lifetime(std::move(lifetime)),
      m_completion(std::move(completion)),
      m_preparedResourceGeneration(preparedResourceGeneration)
  {
  }

  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> m_lifetime;
  std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> m_completion;
  uint64_t m_preparedResourceGeneration{0};
};

enum class WaylandImageDescriptionPromotionTransferStatus
{
  TRANSFERRED,
  NOT_READY,
  STALE,
  DUPLICATE,
  RETIRING,
};

struct WaylandImageDescriptionPromotionTransferResult
{
  WaylandImageDescriptionPromotionTransferStatus status{
      WaylandImageDescriptionPromotionTransferStatus::STALE};
  std::optional<CWaylandImageDescriptionPromotedPhysicalHandle> handle;

  [[nodiscard]] bool IsTransferred() const
  {
    return status == WaylandImageDescriptionPromotionTransferStatus::TRANSFERRED &&
           handle && handle->IsValid();
  }
};

class CWaylandImageDescriptionPreparationCallback
{
public:
  [[nodiscard]] WaylandImageDescriptionCallbackResult Ready() const;
  [[nodiscard]] WaylandImageDescriptionCallbackResult Failed(
      WaylandImageDescriptionFailureDisposition disposition =
          WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED) const;

private:
  friend class CWaylandImageDescriptionPreparationFactory;

  CWaylandImageDescriptionPreparationCallback(
      std::weak_ptr<CWaylandImageDescriptionPreparation> owner,
      std::weak_ptr<CWaylandImageDescriptionPhysicalLifetime> physicalLifetime,
      std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher> eventDispatcher,
      WaylandImageDescriptionPreparationRequest request,
      uint64_t preparedResourceGeneration)
    : m_owner(std::move(owner)),
      m_physicalLifetime(std::move(physicalLifetime)),
      m_eventDispatcher(std::move(eventDispatcher)),
      m_request(std::move(request)),
      m_preparedResourceGeneration(preparedResourceGeneration)
  {
  }

  std::weak_ptr<CWaylandImageDescriptionPreparation> m_owner;
  std::weak_ptr<CWaylandImageDescriptionPhysicalLifetime> m_physicalLifetime;
  std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher> m_eventDispatcher;
  WaylandImageDescriptionPreparationRequest m_request;
  uint64_t m_preparedResourceGeneration{0};
};

// All accepted work is executed on the protocol resource's designated event-owner thread.
// Reconciliation is mandatory because callable destruction is not terminal physical cleanup.
class IWaylandImageDescriptionOwnerExecutor
{
public:
  virtual ~IWaylandImageDescriptionOwnerExecutor() = default;
  [[nodiscard]] virtual WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      WaylandImageDescriptionOwnerTask task) = 0;
};

// Destruction is deliberately explicit: the physical lifetime control block invokes
// DestroyOnOwnerThread only from owner-executor work. A terminal failure may bypass retirement
// only when ReleaseAfterTerminalFailure proves that the backend no longer owns physical state.
class IWaylandImageDescriptionPreparationResource
{
public:
  virtual ~IWaylandImageDescriptionPreparationResource() = default;
  virtual void ArmCallbacks() = 0;
  [[nodiscard]] virtual bool AttachOnOwnerThread() = 0;
  [[nodiscard]] virtual WaylandCandidateImageDescriptionAttachmentExecutionResult
  AttachCandidateOnOwnerThread()
  {
    return AttachOnOwnerThread()
               ? WaylandCandidateImageDescriptionAttachmentExecutionResult::MARSHALLED
               : WaylandCandidateImageDescriptionAttachmentExecutionResult::MUTATION_UNCERTAIN;
  }
  [[nodiscard]] virtual bool RestoreOnOwnerThread() = 0;
  virtual void DestroyOnOwnerThread() = 0;
  [[nodiscard]] virtual bool ReleaseAfterTerminalFailure() = 0;
};

class IWaylandImageDescriptionPreparationBackend
{
public:
  virtual ~IWaylandImageDescriptionPreparationBackend() = default;

  [[nodiscard]] virtual std::shared_ptr<IWaylandImageDescriptionPreparationResource> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) = 0;
};

enum class WaylandImageDescriptionPreparationCreateStatus
{
  NOT_REQUESTED,
  CREATED,
  INVALID_REQUEST,
  PHYSICAL_CREATE_FAILED,
  OWNER_ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID_OWNER_TASK,
  GENERATION_EXHAUSTED,
};

struct WaylandImageDescriptionPreparationCreateResult
{
  WaylandImageDescriptionPreparationCreateStatus status{
      WaylandImageDescriptionPreparationCreateStatus::INVALID_REQUEST};
  std::shared_ptr<CWaylandImageDescriptionPreparation> preparation;

  [[nodiscard]] bool IsCreated() const
  {
    return status == WaylandImageDescriptionPreparationCreateStatus::CREATED && preparation;
  }
};

enum class WaylandImageDescriptionRetirementResult
{
  ACCEPTED,
  DUPLICATE,
  STALE,
  ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID_OWNER_TASK,
};

enum class WaylandImageDescriptionAttachmentResult
{
  ACCEPTED,
  DUPLICATE,
  STALE,
  NOT_READY,
  ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID_OWNER_TASK,
  MUTATION_UNCERTAIN,
};

enum class WaylandCandidateImageDescriptionAttachmentState
{
  NOT_REQUESTED,
  QUEUED,
  MARSHALLED,
  REJECTED_BEFORE_MARSHAL,
  MUTATION_UNCERTAIN,
};

class CWaylandImageDescriptionPreparation
  : public std::enable_shared_from_this<CWaylandImageDescriptionPreparation>
{
public:
  // Final logical-owner release abandons observation and authority. The destructor requests
  // retirement, but the independent physical lifetime retains the resource until owner-executor
  // destruction and writes the terminal completion record without reacquiring this object.
  ~CWaylandImageDescriptionPreparation();

  [[nodiscard]] WaylandImageDescriptionPreparationSnapshot GetSnapshot() const;
  [[nodiscard]] std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
  GetPhysicalCompletionRecord() const;
  [[nodiscard]] WaylandCandidateImageDescriptionAttachmentState
  CandidateAttachmentState() const;
  [[nodiscard]] WaylandImageDescriptionAttachmentResult RequestAttachment(
      std::function<void()> ownerCompletionWake = {});
  // expected carries the immutable creation-time identity captured by the retained protocol
  // object. READY is validated from this preparation's current authoritative state because an
  // attachment handler legitimately runs with its captured snapshot still marked PREPARING.
  [[nodiscard]] WaylandImageDescriptionPromotionTransferResult TransferReadyForPromotion(
      const WaylandImageDescriptionPreparationSnapshot& expected);
  [[nodiscard]] WaylandImageDescriptionRetirementResult Retire();

private:
  friend class CWaylandImageDescriptionPreparationCallback;
  friend class CWaylandImageDescriptionPreparationFactory;
  friend class CWaylandImageDescriptionPhysicalLifetime;

  CWaylandImageDescriptionPreparation(WaylandImageDescriptionPreparationRequest request,
                                      uint64_t preparedResourceGeneration);

  void AdoptPhysicalLifetime(std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> lifetime);
  void AbandonPhysicalLifetimeBeforeOwnerAcceptance(uint64_t generation);
  [[nodiscard]] WaylandImageDescriptionCallbackResult HandleReady(uint64_t generation);
  [[nodiscard]] WaylandImageDescriptionCallbackResult HandleFailed(uint64_t generation);
  void HandlePhysicalComplete(uint64_t generation);

  const WaylandImageDescriptionPreparationRequest m_request;
  const uint64_t m_preparedResourceGeneration;
  mutable std::mutex m_mutex;
  WaylandImageDescriptionPreparationState m_state{WaylandImageDescriptionPreparationState::ABSENT};
  uint32_t m_physicalCompletionCount{0};
  // Destroying a description resource does not undo a marshalled wl_surface mutation.
  WaylandCandidateImageDescriptionAttachmentState m_completedAttachmentState{
      WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED};
  std::shared_ptr<CWaylandImageDescriptionPhysicalLifetime> m_physicalLifetime;
  std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> m_completionRecord;
};

struct WaylandImageDescriptionPreparationGenerationState
{
  uint64_t lastPreparedResourceGeneration{0};
};

class CWaylandImageDescriptionPreparationFactory
{
public:
  CWaylandImageDescriptionPreparationFactory(
      IWaylandImageDescriptionPreparationBackend& backend,
      std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> ownerExecutor,
      std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher> eventDispatcher = {},
      WaylandImageDescriptionPreparationGenerationState generations = {})
    : m_backend(backend),
      m_ownerExecutor(std::move(ownerExecutor)),
      m_eventDispatcher(std::move(eventDispatcher)),
      m_lastPreparedResourceGeneration(generations.lastPreparedResourceGeneration)
  {
  }

  [[nodiscard]] WaylandImageDescriptionPreparationCreateResult Create(
      const WaylandImageDescriptionPreparationRequest& request);

private:
  IWaylandImageDescriptionPreparationBackend& m_backend;
  // Every physical lifetime retains this handle, so queued cleanup cannot outlive its dispatcher.
  const std::shared_ptr<IWaylandImageDescriptionOwnerExecutor> m_ownerExecutor;
  const std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher> m_eventDispatcher;
  std::mutex m_mutex;
  uint64_t m_lastPreparedResourceGeneration{0};
};

enum class WaylandCandidateImageDescriptionState
{
  NOT_PREPARED,
  PENDING,
  READY,
  FAILED,
  STALE,
  RETIRING,
  COMPLETE,
};

struct WaylandCandidateImageDescriptionSnapshot
{
  WaylandCandidateImageDescriptionIdentity identity;
  std::optional<KODI::VIDEO::OutputImageDescriptionContract> parameters;
  WaylandCandidateImageDescriptionState state{
      WaylandCandidateImageDescriptionState::NOT_PREPARED};
  WaylandImageDescriptionPreparationCreateStatus createStatus{
      WaylandImageDescriptionPreparationCreateStatus::NOT_REQUESTED};
  uint64_t preparedResourceGeneration{0};
  uint32_t physicalCompletionCount{0};
  WaylandCandidateImageDescriptionAttachmentState attachmentState{
      WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED};
};

enum class WaylandCandidateImageDescriptionKind
{
  PQ,
  LINEAR_SDR,
  LINEAR_HDR,
};

[[nodiscard]] inline WaylandCandidateImageDescriptionKind CandidateImageDescriptionKind(
    const KODI::VIDEO::OutputImageDescriptionContract& parameters) noexcept
{
  if (parameters.linearHdrBt2020)
    return WaylandCandidateImageDescriptionKind::LINEAR_HDR;
  if (parameters.linearSdrReferenceWhiteNits)
    return WaylandCandidateImageDescriptionKind::LINEAR_SDR;
  return WaylandCandidateImageDescriptionKind::PQ;
}

[[nodiscard]] inline bool SupportsCandidateImageDescriptionKind(
    const WaylandColorCapabilityPublication& publication,
    WaylandCandidateImageDescriptionKind kind) noexcept
{
  switch (kind)
  {
    case WaylandCandidateImageDescriptionKind::LINEAR_HDR:
      return publication.SupportsLinearHdrImageDescription();
    case WaylandCandidateImageDescriptionKind::LINEAR_SDR:
      return publication.SupportsLinearSdrImageDescription();
    case WaylandCandidateImageDescriptionKind::PQ:
      return publication.SupportsPqImageDescription();
  }
  return false;
}

//! Candidate-lifetime wrapper. Candidate attachment is a separate exact owner-thread operation;
//! it does not promote the resource into active-output ownership.
class CWaylandCandidateImageDescriptionOwner final
{
public:
  [[nodiscard]] static std::shared_ptr<CWaylandCandidateImageDescriptionOwner> Prepare(
      WaylandCandidateImageDescriptionIdentity identity,
      KODI::VIDEO::OutputImageDescriptionContract parameters,
      CWaylandImageDescriptionPreparationFactory& factory);
  [[nodiscard]] static std::shared_ptr<CWaylandCandidateImageDescriptionOwner> NotPrepared(
      WaylandCandidateImageDescriptionIdentity identity,
      WaylandCandidateImageDescriptionKind kind = WaylandCandidateImageDescriptionKind::PQ);
  [[nodiscard]] static std::shared_ptr<CWaylandCandidateImageDescriptionOwner> Failed(
      WaylandCandidateImageDescriptionIdentity identity,
      WaylandImageDescriptionPreparationCreateStatus status,
      WaylandCandidateImageDescriptionKind kind = WaylandCandidateImageDescriptionKind::PQ);

  CWaylandCandidateImageDescriptionOwner(const CWaylandCandidateImageDescriptionOwner&) = delete;
  CWaylandCandidateImageDescriptionOwner& operator=(
      const CWaylandCandidateImageDescriptionOwner&) = delete;
  ~CWaylandCandidateImageDescriptionOwner();

  [[nodiscard]] WaylandCandidateImageDescriptionSnapshot GetSnapshot() const;
  [[nodiscard]] WaylandImageDescriptionAttachmentResult RequestAttachment(
      std::function<void()> ownerCompletionWake = {});
  [[nodiscard]] bool IsCurrent(
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable,
      const WaylandCandidateImageDescriptionAuthoritySnapshot& authority) const;
  [[nodiscard]] WaylandImageDescriptionRetirementResult MarkStale();
  [[nodiscard]] std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord>
  GetPhysicalCompletionRecord() const;

private:
  CWaylandCandidateImageDescriptionOwner(
      WaylandCandidateImageDescriptionIdentity identity,
      WaylandImageDescriptionPreparationCreateStatus createStatus,
      std::shared_ptr<CWaylandImageDescriptionPreparation> preparation,
      WaylandCandidateImageDescriptionKind kind);

  const WaylandCandidateImageDescriptionIdentity m_identity;
  const WaylandImageDescriptionPreparationCreateStatus m_createStatus;
  const std::shared_ptr<CWaylandImageDescriptionPreparation> m_preparation;
  const WaylandCandidateImageDescriptionKind m_kind;
  mutable std::mutex m_mutex;
  bool m_stale{false};
};

} // namespace KODI::WINDOWING::WAYLAND

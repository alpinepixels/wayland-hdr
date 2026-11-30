/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "VulkanCompletedVideoTarget.h"
#include "VulkanLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"

#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompletedVideoTargetPublicationStatus
{
  SUCCESS,
  // The graph owner could not acquire its prepared-read transaction. No
  // publication or preparation state was changed; retry the same snapshot.
  CPU_BUSY,
  ALREADY_CURRENT,
  INVALID_CANDIDATE,
  PENDING_COMPLETION,
  STALE_SOURCE,
  STALE_CONTEXT,
  STALE_TARGET,
  CONTAINED_TARGET,
  NOT_POOL_TARGET,
  RETENTION_FAILED,
};

enum class VulkanCompletedVideoTargetReadStatus
{
  ACQUIRED,
  // A CPU graph transaction prevented the exact read attempt. No read lease
  // was created, and the caller must retry the same exact snapshot.
  CPU_BUSY,
  PENDING,
  COMPLETE,
  INVALID_CURRENT,
  STALE_SOURCE,
  STALE_CONTEXT,
  STALE_TARGET,
  INVALID_LEASE,
  STALE_PUBLICATION,
  CONTAINED,
  PROVISIONAL,
  ALLOCATION_FAILED,
};

namespace TEST
{
class VulkanCompletedVideoTargetPublicationTestAccess;
}

class VulkanCompletedVideoTargetPublication;
class VulkanCompletedVideoTargetLeaseOperationScope;

//! The publication's owner orders its own transactions with a CPU operation order. A read lease
//! is held by a different consumer (composition), so every lease operation that reaches back
//! into the publication, its records, or the pool targets those records name must hold that same
//! order. Without a bound order (standalone tests) lease operations are not ordered.
class IVulkanCompletedVideoTargetOperationOrder
{
public:
  virtual ~IVulkanCompletedVideoTargetOperationOrder() = default;
  //! Waits for the exact current holder, if any. Returns true when this call acquired the order
  //! and must be paired with LeaveLeaseOperation(); false when the caller already held it.
  [[nodiscard]] virtual bool EnterLeaseOperation() noexcept = 0;
  virtual void LeaveLeaseOperation() noexcept = 0;
};

class VulkanCompletedVideoTargetPreparationReadLease final
{
public:
  VulkanCompletedVideoTargetPreparationReadLease() = default;
  ~VulkanCompletedVideoTargetPreparationReadLease();
  VulkanCompletedVideoTargetPreparationReadLease(
      const VulkanCompletedVideoTargetPreparationReadLease&) = delete;
  VulkanCompletedVideoTargetPreparationReadLease& operator=(
      const VulkanCompletedVideoTargetPreparationReadLease&) = delete;
  VulkanCompletedVideoTargetPreparationReadLease(
      VulkanCompletedVideoTargetPreparationReadLease&&) noexcept;
  VulkanCompletedVideoTargetPreparationReadLease& operator=(
      VulkanCompletedVideoTargetPreparationReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_publication && m_lease.IsValid(); }
  [[nodiscard]] const VulkanCompletedVideoTargetView& View() const noexcept { return m_view; }
  [[nodiscard]] const KODI::VIDEO::VideoPresentationWorkTicket& WorkTicket() const noexcept
  {
    return m_preparationSnapshot.workTicket;
  }
  [[nodiscard]] const KODI::VIDEO::VideoPresentationPreparationSnapshot& PreparationSnapshot()
      const noexcept
  {
    return m_preparationSnapshot;
  }
  [[nodiscard]] const KODI::VIDEO::LIBPLACEBO::RendererPreparationReadIdentity& Identity()
      const noexcept
  {
    return m_lease.Identity();
  }
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ReleaseUnconsumed() noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkReadPending(
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ContainAfterIssue() noexcept;

private:
  friend class VulkanCompletedVideoTargetPublication;
  VulkanCompletedVideoTargetPreparationReadLease(
      VulkanCompletedVideoTargetPublication* publication,
      KODI::VIDEO::LIBPLACEBO::LibplaceboTargetPreparationReadLease lease,
      VulkanCompletedVideoTargetView view,
      KODI::VIDEO::VideoPresentationPreparationSnapshot preparationSnapshot,
      VulkanCompletionAuthority* completion) noexcept;
  VulkanCompletedVideoTargetPublication* m_publication{};
  KODI::VIDEO::LIBPLACEBO::LibplaceboTargetPreparationReadLease m_lease;
  VulkanCompletedVideoTargetView m_view;
  KODI::VIDEO::VideoPresentationPreparationSnapshot m_preparationSnapshot;
  VulkanCompletionAuthority* m_completion{};
};

class VulkanCompletedVideoTargetReadLease final
{
public:
  VulkanCompletedVideoTargetReadLease() = default;
  ~VulkanCompletedVideoTargetReadLease();
  VulkanCompletedVideoTargetReadLease(const VulkanCompletedVideoTargetReadLease&) = delete;
  VulkanCompletedVideoTargetReadLease& operator=(const VulkanCompletedVideoTargetReadLease&) = delete;
  VulkanCompletedVideoTargetReadLease(VulkanCompletedVideoTargetReadLease&&) noexcept;
  VulkanCompletedVideoTargetReadLease& operator=(VulkanCompletedVideoTargetReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_publication != nullptr && m_active; }
  [[nodiscard]] const VulkanCompletedVideoTargetView View() const noexcept { return m_view; }
  [[nodiscard]] uint64_t TargetGeneration() const noexcept { return m_targetGeneration; }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept { return m_imageGeneration; }
  [[nodiscard]] uint64_t PublicationIdentity() const noexcept { return m_publicationIdentity; }
  [[nodiscard]] const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity& Work() const noexcept
  {
    return m_use.renderedWork;
  }

  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ReleaseUnconsumed() noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkReadPending(
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ContainAfterIssue() noexcept;

private:
  friend class VulkanCompletedVideoTargetPublication;
  VulkanCompletedVideoTargetReadLease(VulkanCompletedVideoTargetPublication* publication,
                                      KODI::VIDEO::LIBPLACEBO::RendererPresentationUseIdentity use,
                                      VulkanCompletedVideoTargetView view,
                                      uint64_t targetGeneration,
                                      uint64_t imageGeneration,
                                      uint64_t publicationIdentity,
                                      VulkanCompletionAuthority* completion) noexcept;
  VulkanCompletedVideoTargetPublication* m_publication{};
  KODI::VIDEO::LIBPLACEBO::RendererPresentationUseIdentity m_use;
  VulkanCompletedVideoTargetView m_view;
  uint64_t m_targetGeneration{};
  uint64_t m_imageGeneration{};
  uint64_t m_publicationIdentity{};
  VulkanCompletionAuthority* m_completion{};
  bool m_active{};
};

struct VulkanCompletedVideoTargetCandidate
{
  VideoPictureIdentity source;
  KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
  KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity content;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  VulkanCompletionToken producerCompletion;
  KODI::VIDEO::GuiCompositionColorDomain color;
  bool referenceWhiteIsSdr{};
  bool alphaOpaque{};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  KODI::VIDEO::LinearSignalEnvelopePolicyIdentity signalEnvelopePolicy;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  std::optional<bool> qualifiedRpuRenderInputAttached{};
};

/*! Producer-side semantic CURRENT publication over an isolated-pool target. */
class VulkanCompletedVideoTargetPublication final
{
public:
  friend class TEST::VulkanCompletedVideoTargetPublicationTestAccess;
  friend class VulkanCompletedVideoTargetReadLease;
  friend class VulkanCompletedVideoTargetPreparationReadLease;
  friend class VulkanCompletedVideoTargetLeaseOperationScope;
  VulkanCompletedVideoTargetPublication() = default;

  //! Bound by the owner before any lease is issued and cleared before the owner is destroyed.
  void BindOperationOrder(IVulkanCompletedVideoTargetOperationOrder* order) noexcept
  {
    m_operationOrder = order;
  }

  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus Publish(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
      const VulkanCompletedVideoTargetCandidate& candidate,
      const VideoSourceLifetimeIdentity& currentLifetime);

  //! Retain one completed, ticketed T for preparation without replacing CURRENT.
  //! The target remains governed by the same pool lifetime record as publication.
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus RetainForPreparation(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
      const VulkanCompletedVideoTargetCandidate& candidate,
      const VideoSourceLifetimeIdentity& currentLifetime);
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPrepared(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const VideoSourceLifetimeIdentity& currentLifetime);
  [[nodiscard]] bool HasPrepared(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return m_prepared && m_prepared->candidate.workTicket == ticket;
  }
  //! Exact ticket for the one producer-owned completed preparation candidate, if present.
  //! This is a read-only projection of the publication's existing candidate authority.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  PreparedCandidateTicket() const noexcept
  {
    return m_prepared ? m_prepared->candidate.workTicket : std::nullopt;
  }
  [[nodiscard]] std::optional<KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity> PreparedWork(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return HasPrepared(ticket) ? std::optional{m_prepared->candidate.work} : std::nullopt;
  }

  void Invalidate();
  [[nodiscard]] bool RetireSource(const VideoPictureIdentity& source);
  [[nodiscard]] bool RetireOutput(
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation);
  // Retire every progressive publication of source whose work ticket is not retainedTicket.
  // A successor-ticket re-execution leaves its predecessor's publication retained until the
  // successor is promoted; the predecessor retires here, exactly like a retired source.
  [[nodiscard]] bool RetireSupersededSourceWork(
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& retainedTicket);
  // Newest retained publication of this exact work ticket and field (or progressive frame).
  [[nodiscard]] const VulkanCompletedVideoTarget* FindExactForTicket(
      const VideoPictureIdentity& source,
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field = {}) const noexcept;

  [[nodiscard]] const VulkanCompletedVideoTarget* FindExact(
      const VideoPictureIdentity& source) const noexcept;
  [[nodiscard]] const VulkanCompletedVideoTarget* FindExact(
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation) const noexcept;
  //! Completed publication that represents \p source for output preparation. Output
  //! preparation qualifies the physical render-target facts (execution context, encoding,
  //! range, extent, format), which every field output of one source shares. A progressive
  //! source resolves to its unfielded publication; a field-processed (Bob) source resolves to
  //! its most recent field output. Presentation selection still uses the exact FindExact().
  [[nodiscard]] const VulkanCompletedVideoTarget* FindForOutputPreparation(
      const VideoPictureIdentity& source) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExact(
      const VideoPictureIdentity& source,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
      uint64_t runtimeGeneration,
      uint64_t rendererExecutionGeneration = 0) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveCurrent(
      uint64_t runtimeGeneration,
      uint64_t rendererExecutionGeneration = 0) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveForOutputPreparation(
      const VideoPictureIdentity& source,
      uint64_t runtimeGeneration,
      uint64_t rendererExecutionGeneration = 0) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current,
      uint64_t runtimeGeneration) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
      uint64_t runtimeGeneration) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrentSource(
      const KODI::VIDEO::VideoPresentationInfo& current,
      uint64_t runtimeGeneration) const noexcept;
  //! Exact completed publication eligible for the supplied semantic CURRENT identity.
  //! This is a read-only lookup: it neither reconciles producer work nor changes publication.
  [[nodiscard]] const VulkanCompletedVideoTarget* FindExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current) const noexcept
  {
    if (!current.IsCurrent() || !current.workTicket)
      return nullptr;
    const auto* const target = FindExactForTicket(current.identity, current.workTicket);
    return target && target->IsStructurallyValid() && target->source == current.identity
               ? target
               : nullptr;
  }

  [[nodiscard]] const VulkanCompletedVideoTarget* FindExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation) const noexcept
  {
    if (!current.IsCurrent() || !current.workTicket || !operation.IsValid() ||
        current.identity != operation.source ||
        current.workTicket->rendererExecutionGeneration !=
            operation.rendererExecutionGeneration ||
        current.workTicket->runtimeGeneration != operation.runtimeGeneration)
      return nullptr;
    const auto* const target = FindExact(current.identity, operation);
    return target && target->IsStructurallyValid() && target->source == current.identity &&
                   target->workTicket == current.workTicket
               ? target
               : nullptr;
  }

  //! Exact source publication for a CURRENT snapshot, including the legitimate NORMAL-mode
  //! ticketless path. This is only a structural/source match; callers must validate a present
  //! RenderManager ticket against its authority before using it for admission.
  [[nodiscard]] const VulkanCompletedVideoTarget* FindExactCurrentSource(
      const KODI::VIDEO::VideoPresentationInfo& current) const noexcept
  {
    if (!current.IsCurrent())
      return nullptr;
    const auto* const target = FindExactForTicket(current.identity, current.workTicket);
    return target && target->IsStructurallyValid() && target->source == current.identity
               ? target
               : nullptr;
  }

  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireStableRead(
      const GraphicsExecutionContextIdentity& context,
      const VideoPictureIdentity& source,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireStableRead(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      const GraphicsExecutionContextIdentity& context,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] bool IsExactReadLease(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      const VulkanCompletedVideoTargetReadLease& lease) const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireStableReadForOutput(
      const GraphicsExecutionContextIdentity& context,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationRead(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
      const VulkanCompletedVideoTargetCandidate& candidate,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& preparationSnapshot,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationRead(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& preparationSnapshot,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ReleaseUnconsumed(
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkReadPending(
      VulkanCompletedVideoTargetReadLease& lease,
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ContainRead(
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus PollReadCompletions() noexcept;

  [[nodiscard]] const std::optional<VulkanCompletedVideoTarget>& Current() const noexcept
  {
    return m_current;
  }
  [[nodiscard]] bool HasOutstandingReadOwnership() const noexcept
  {
    return !m_readOwnership.empty() || m_pendingPreparationRead.has_value() ||
           m_preparationReadActive;
  }
  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& context,
                                  const VideoPictureIdentity& source) const noexcept;

private:
  enum class ReadOwnershipState
  {
    PROVISIONAL,
    ABANDONED_PROVISIONAL,
    PENDING,
    CONTAINED,
  };

  struct ReadOwnershipRecord
  {
    KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool* pool{};
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* target{};
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
    KODI::VIDEO::LIBPLACEBO::RendererPresentationUseIdentity use;
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
    VkImage image{};
    VkImageView imageView{};
    uint64_t publicationIdentity{};
    VulkanCompletionAuthority* completion{};
    VulkanCompletionToken token;
    ReadOwnershipState state{ReadOwnershipState::PROVISIONAL};
  };

  struct RetainedPublication
  {
    VulkanCompletedVideoTarget target;
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
    KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool* pool{};
  };

  struct PendingPreparationRead
  {
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
    KODI::VIDEO::LIBPLACEBO::RendererPreparationReadIdentity use;
    VulkanCompletionAuthority* completion{};
    VulkanCompletionToken token;
  };

  struct PreparedCandidate
  {
    VulkanCompletedVideoTargetCandidate candidate;
  };

  void AbandonRead(VulkanCompletedVideoTargetReadLease& lease) noexcept;
  void ClearPoolIfUnowned() noexcept;
  [[nodiscard]] bool IsExactReadTarget(const ReadOwnershipRecord& read) const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireStableReadImpl(
      const GraphicsExecutionContextIdentity& context,
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity* operation,
      uint64_t publicationIdentity,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ReleasePreparationRead(
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkPreparationReadPending(
      VulkanCompletedVideoTargetPreparationReadLease& lease,
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ContainPreparationRead(
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool* m_pool{};
  std::vector<RetainedPublication> m_retained;
  std::optional<VulkanCompletedVideoTarget> m_current;
  std::optional<PreparedCandidate> m_prepared;
  uint64_t m_nextReadGeneration{};
  std::vector<ReadOwnershipRecord> m_readOwnership;
  std::optional<PendingPreparationRead> m_pendingPreparationRead;
  bool m_preparationReadActive{};
  uint64_t m_nextPublicationIdentity{};
  bool m_failNextReadOwnershipRegistrationForTesting{};
  bool m_failNextReadReleaseForTesting{};
  IVulkanCompletedVideoTargetOperationOrder* m_operationOrder{};
};
} // namespace KODI::RENDERING::VULKAN

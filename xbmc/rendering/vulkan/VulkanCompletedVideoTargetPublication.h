/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "VulkanCompletedVideoTarget.h"
#include "VulkanLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"

#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompletedVideoTargetPublicationStatus
{
  SUCCESS,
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
  PENDING,
  COMPLETE,
  INVALID_CURRENT,
  STALE_SOURCE,
  STALE_CONTEXT,
  STALE_TARGET,
  INVALID_LEASE,
  CONTAINED,
};

class VulkanCompletedVideoTargetPublication;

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
                                      VulkanCompletionAuthority* completion) noexcept;
  VulkanCompletedVideoTargetPublication* m_publication{};
  KODI::VIDEO::LIBPLACEBO::RendererPresentationUseIdentity m_use;
  VulkanCompletedVideoTargetView m_view;
  uint64_t m_targetGeneration{};
  uint64_t m_imageGeneration{};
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
};

/*! Producer-side semantic CURRENT publication over an isolated-pool target. */
class VulkanCompletedVideoTargetPublication final
{
public:
  friend class VulkanCompletedVideoTargetReadLease;
  VulkanCompletedVideoTargetPublication() = default;

  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus Publish(
      KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& pool,
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
      const VulkanCompletedVideoTargetCandidate& candidate,
      const VideoSourceLifetimeIdentity& currentLifetime);

  void Invalidate();
  [[nodiscard]] bool RetireSource(const VideoPictureIdentity& source);

  [[nodiscard]] const VulkanCompletedVideoTarget* FindExact(
      const VideoPictureIdentity& source) const noexcept;

  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireStableRead(
      const GraphicsExecutionContextIdentity& context,
      const VideoPictureIdentity& source,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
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
    return !m_pendingReads.empty();
  }
  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& context,
                                  const VideoPictureIdentity& source) const noexcept;

private:
  struct PendingRead
  {
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
    KODI::VIDEO::LIBPLACEBO::RendererPresentationUseIdentity use;
    VulkanCompletionAuthority* completion{};
    VulkanCompletionToken token;
  };

  struct RetainedPublication
  {
    VulkanCompletedVideoTarget target;
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
  };

  void AbandonRead(VulkanCompletedVideoTargetReadLease& lease) noexcept;
  KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool* m_pool{};
  std::vector<RetainedPublication> m_retained;
  std::optional<VulkanCompletedVideoTarget> m_current;
  uint64_t m_nextReadGeneration{};
  std::vector<PendingRead> m_pendingReads;
};
} // namespace KODI::RENDERING::VULKAN

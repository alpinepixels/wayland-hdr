/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboCompletion.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"

#include <cstdint>
#include <memory>
#include <optional>

#include <libplacebo/gpu.h>

namespace KODI::VIDEO::LIBPLACEBO
{
struct VulkanLibplaceboCompletionApi
{
  void (*flush)(pl_gpu gpu){pl_gpu_flush};
};

class VulkanLibplaceboCompletionProvider final : public IRendererCompletionProvider
{
public:
  VulkanLibplaceboCompletionProvider(
      pl_gpu gpu,
      KODI::RENDERING::VULKAN::VulkanCompletionAuthority& authority,
      GraphicsExecutionContextIdentity context,
      const LibplaceboExecutionDomain& domain,
      uint32_t capacity,
      VulkanLibplaceboCompletionApi api = {});
  ~VulkanLibplaceboCompletionProvider() override;

  VulkanLibplaceboCompletionProvider(const VulkanLibplaceboCompletionProvider&) = delete;
  VulkanLibplaceboCompletionProvider& operator=(const VulkanLibplaceboCompletionProvider&) = delete;

  [[nodiscard]] RendererCompletionReservationResult Reserve(
      const RendererCompletionKey& key,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) override;
  [[nodiscard]] RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation,
      const LibplaceboPostRenderReceipt& receipt) override;
  [[nodiscard]] RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                                 const LibplaceboExecutionDomain& domain) override;
  [[nodiscard]] RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionRegistrySnapshot Snapshot() const override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanCompletionAuthority* Authority() noexcept
  {
    return m_authority;
  }
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanCompletionToken> CompletionToken(
      const RendererCompletionReservation& reservation) const;
  // Accepted GPU dependency, not terminal completion or publication evidence.
  // Caller must hold the same producer ownership as Poll/CompletionToken.
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
  ObservePendingCompletion(const RendererCompletionReservation& reservation) const;
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
  ObservePendingRenderCompletion(const RendererWorkIdentity& work) const;
  // A read-only fast path for ordinary owner reconciliation. Never defer
  // terminal, contained, reserved or additional completion obligations.
  [[nodiscard]] bool IsSoleRenderCompletionPending(
      const RendererWorkIdentity& work,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) const;

  //! Accepted marker for this exact reservation, including while it is pending.
  //! Does not observe completion and does not relax CompletionToken's terminal-only contract.
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
  AcceptedCompletionDependency(const RendererCompletionReservation& reservation) const;

private:
  struct NativeRegistry;

  pl_gpu m_gpu{};
  KODI::RENDERING::VULKAN::VulkanCompletionAuthority* m_authority{};
  GraphicsExecutionContextIdentity m_context;
  LibplaceboExecutionDomain m_domain;
  VulkanLibplaceboCompletionApi m_api;
  uint32_t m_capacity{};
  std::unique_ptr<NativeRegistry> m_registry;
};
} // namespace KODI::VIDEO::LIBPLACEBO

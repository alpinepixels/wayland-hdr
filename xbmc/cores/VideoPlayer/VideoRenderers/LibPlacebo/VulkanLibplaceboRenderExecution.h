/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboRenderCore.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"
#include "rendering/vulkan/VulkanWaylandFrameLifecycle.h"

#include <libplacebo/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
class VulkanGuiLibplaceboReadAccess;
class VulkanOutputTargetLease;
class VulkanLibplaceboBackend;
}
namespace KODI::VIDEO::LIBPLACEBO
{
struct VulkanLibplaceboRenderExecutionNativeApi
{
  void (*flush)(pl_gpu gpu){pl_gpu_flush};
  VkSemaphore (*createSemaphore)(pl_gpu gpu, const pl_vulkan_sem_params* params){
      pl_vulkan_sem_create};
  void (*destroySemaphore)(pl_gpu gpu, VkSemaphore* semaphore){pl_vulkan_sem_destroy};
};

/*! \brief Owns one Vulkan release/hold transaction around the shared render core. */
class CVulkanLibplaceboRenderExecution final
{
public:
  CVulkanLibplaceboRenderExecution(
      pl_gpu gpu,
      KODI::RENDERING::VULKAN::CVulkanLibplaceboRenderTargetPhysicalResource& target,
      KODI::RENDERING::VULKAN::VulkanCompletionAuthority& completion,
      KODI::RENDERING::VULKAN::VulkanQueueAuthority& queueAuthority,
      KODI::RENDERING::VULKAN::VulkanQueueCoordinate queue,
      GraphicsExecutionContextIdentity identity,
      uint64_t targetGeneration,
      VulkanLibplaceboRenderExecutionNativeApi api = {}) noexcept;
  ~CVulkanLibplaceboRenderExecution();

  CVulkanLibplaceboRenderExecution(const CVulkanLibplaceboRenderExecution&) = delete;
  CVulkanLibplaceboRenderExecution& operator=(const CVulkanLibplaceboRenderExecution&) = delete;

  [[nodiscard]] bool Initialize() noexcept;
  [[nodiscard]] LibplaceboRenderExecutionApi Api() noexcept
  {
    return {Prepare, Finalize, this, ValidateComposition};
  }
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership Ownership() const noexcept
  {
    return m_target.Ownership();
  }
  [[nodiscard]] VkImageLayout Layout() const noexcept { return m_target.Layout(); }
  [[nodiscard]] bool PollCompletion() noexcept;
  [[nodiscard]] bool IsInitialized() const noexcept { return m_semaphore != VK_NULL_HANDLE; }
  void SetFlightVideoIdentity(KODI::UTILS::FlightVideoWorkIdentity identity) noexcept
  {
    m_flightVideoIdentity = identity;
  }
  //! Bind the exact GUI reader for the immediately following render operation.
  //! The caller owns the access until this operation returns.
  [[nodiscard]] bool SetGuiReadAccess(
      KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess* access) noexcept;

private:
  static bool ValidateComposition(void* context, pl_tex gui, pl_tex target) noexcept;
  static bool Prepare(void* context, void** transaction) noexcept;
  static bool Finalize(void* context,
                       void* transaction,
                       bool submitted,
                       const LibplaceboRenderExecutionRequest& request) noexcept;
  static bool ValidateReceipt(void* context,
                              const RendererCompletionReservation& reservation) noexcept;
  static void CompleteReceipt(void* context) noexcept;
  static bool AcceptNativeCompletion(
      void* context,
      const RendererCompletionReservation& reservation,
      const void* acceptedProof) noexcept;
  static void ContainAfterIssue(void* context, const void* acceptedProof) noexcept;
  bool PrepareTransaction(void** transaction) noexcept;
  bool FinalizeTransaction(void* transaction,
                           bool submitted,
                           const LibplaceboRenderExecutionRequest& request) noexcept;
  bool ValidateReceiptFor(const RendererCompletionReservation& reservation) noexcept;
  void CompleteReceiptFor() noexcept;
  void Contain() noexcept;

  pl_gpu m_gpu{};
  KODI::RENDERING::VULKAN::CVulkanLibplaceboRenderTargetPhysicalResource& m_target;
  KODI::RENDERING::VULKAN::VulkanCompletionAuthority& m_completion;
  KODI::RENDERING::VULKAN::VulkanQueueAuthority& m_queueAuthority;
  KODI::RENDERING::VULKAN::VulkanQueueCoordinate m_queue;
  GraphicsExecutionContextIdentity m_identity;
  uint64_t m_targetGeneration{};
  VulkanLibplaceboRenderExecutionNativeApi m_api;
  VkSemaphore m_semaphore{};
  uint64_t m_semaphoreValue{};
  bool m_releaseIssued{};
  std::optional<RendererWorkIdentity> m_receiptWork;
  std::optional<RendererWorkIdentity> m_guiReadWork;
  std::optional<KODI::UTILS::FlightVideoWorkIdentity> m_flightVideoIdentity;
  KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess* m_guiReadAccess{};
  bool m_receiptValid{};
  bool m_compositionAdmitted{};
};
//! One joined render call into an existing output-pool allocation or a claimed WSI image.
//! The caller owns the GUI and destination wrapper; WSI owns the return semaphore. Keep them alive
//! through synchronous receipt attachment and exact native completion. A WSI destination
//! has no output-pool handle and cannot be published as a retained offscreen product.
class CVulkanLibplaceboOutputRenderExecution final
{
public:
  CVulkanLibplaceboOutputRenderExecution(
      KODI::RENDERING::VULKAN::VulkanLibplaceboBackend& backend,
      KODI::RENDERING::VULKAN::VulkanCompletionAuthority& completion,
      KODI::RENDERING::VULKAN::VulkanOutputTargetLease& output,
      KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess& gui,
      pl_tex texture) noexcept;
  CVulkanLibplaceboOutputRenderExecution(
      KODI::RENDERING::VULKAN::VulkanLibplaceboBackend& backend,
      KODI::RENDERING::VULKAN::VulkanCompletionAuthority& completion,
      KODI::RENDERING::VULKAN::VulkanWaylandFrameLifecycle& lifecycle,
      KODI::RENDERING::VULKAN::VulkanWaylandSwapchain& swapchain,
      const KODI::RENDERING::VULKAN::VulkanWaylandDirectWriteTarget& direct,
      KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess& gui,
      pl_tex texture) noexcept;
  ~CVulkanLibplaceboOutputRenderExecution();
  CVulkanLibplaceboOutputRenderExecution(const CVulkanLibplaceboOutputRenderExecution&) = delete;
  CVulkanLibplaceboOutputRenderExecution& operator=(const CVulkanLibplaceboOutputRenderExecution&) = delete;
  [[nodiscard]] LibplaceboRenderExecutionApi Api() noexcept
  {
    return {Prepare, Finalize, this, ValidateComposition, ValidateTarget};
  }
private:
  static bool ValidateComposition(void*, pl_tex, pl_tex) noexcept;
  static bool ValidateTarget(void*, const LibplaceboRenderTargetIdentity&) noexcept;
  static bool Prepare(void*, void**) noexcept;
  static bool Finalize(void*, void*, bool, const LibplaceboRenderExecutionRequest&) noexcept;
  static bool ValidateReceipt(void*, const RendererCompletionReservation&) noexcept;
  static bool NativeWaits(void*, void*) noexcept;
  static bool Accept(void*, const RendererCompletionReservation&, const void*) noexcept;
  static void Contain(void*, const void*) noexcept;
  KODI::RENDERING::VULKAN::VulkanLibplaceboBackend& m_backend;
  KODI::RENDERING::VULKAN::VulkanCompletionAuthority& m_completion;
  [[nodiscard]] uint64_t TargetGeneration() const noexcept;
  [[nodiscard]] bool MatchesOutputWrite(pl_tex texture) const noexcept;
  [[nodiscard]] bool MatchesDirectClaim() const noexcept;
  [[nodiscard]] bool ReturnOutputWrite() noexcept;
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanCompletionWait>
  ReturnedOutputWait() const noexcept;
  void ContainOutput() noexcept;
  KODI::RENDERING::VULKAN::VulkanOutputTargetLease* m_output{};
  KODI::RENDERING::VULKAN::VulkanWaylandFrameLifecycle* m_lifecycle{};
  KODI::RENDERING::VULKAN::VulkanWaylandSwapchain* m_swapchain{};
  std::optional<KODI::RENDERING::VULKAN::VulkanWaylandDirectWriteTarget> m_direct;
  bool m_directReleased{};
  bool m_directReturned{};
  bool m_directRenderSucceeded{};
  KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess& m_gui;
  pl_tex m_texture{};
  KODI::RENDERING::VULKAN::VulkanCompletionWaits m_waits{};
  std::optional<RendererWorkIdentity> m_work;
  bool m_admitted{};
  bool m_prepared{};
  bool m_receiptValidated{};
  bool m_done{};
};
} // namespace KODI::VIDEO::LIBPLACEBO
